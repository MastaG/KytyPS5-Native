#include "graphics/picture/upscale/helperProcess.h"

#if defined(__linux__)
#include "graphics/picture/base/base.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/upscale/hlxSkipNote.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <tuple>

#include <dirent.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Picture::Upscale {
namespace {
constexpr const char* kFsr4Log = "/dlls/hlx/HLX_FSR.log"; // under the home: each library writes its log next to itself

constexpr const char* kProgram = "hlx_server";       // how its process is called
constexpr const char* kSocket  = "KYTY_HLX_SOCKET="; // tells it where to listen
constexpr int         kPollMs  = 50;
constexpr int         kKillMs  = 2000;

constexpr size_t kLongestPath = sizeof(sockaddr_un::sun_path) - 1;

constexpr int    kTierReads        = 10;
constexpr double kTierReadEverySec = 3.0;

// What comes up for a kind. For the game's own too: the choice went back while the start was on its way, and what has come up is stopped.
const Description& StartedFor(Kind kind) {
	return Of(kind == Kind::Game ? Kind::Hlx : kind);
}
// The libraries that the helper is started with, whichever of them it serves: HLX FSR 4's and HLX DLSS's, and at its place among them that of `d`. It takes
// so many and no more: with a third it ends at once (beta/hlx-helper/hlx_server.cpp, main).
using Libraries = std::array<const char*, 2>;
static_assert(std::all_of(std::begin(kUpscalers), std::end(kUpscalers),
                          [](const Description& d) { return d.server != Server::Helper || d.argument < std::tuple_size_v<Libraries>; }),
              "the helper has to take a library at this place first: Description::argument");
Libraries LibrariesFor(const Description& d) {
	Libraries all {Of(Kind::Hlx).library, Of(Kind::HlxDlss).library};
	all[d.argument] = d.library;
	return all;
}
std::string FolderOf(const std::string& path) {
	return std::filesystem::path(path).parent_path().filename().string();
}
bool Readable(const std::string& path) {
	return access(path.c_str(), R_OK) == 0;
}
// Whether `pid` was started with this variable, NAME=value; its own children have it too. Not for one that has ended, or is another user's.
bool StartedWith(int pid, const std::string& variable) {
	std::ifstream environment("/proc/" + std::to_string(pid) + "/environ", std::ios::binary);
	for (std::string e; std::getline(environment, e, '\0');) {
		if (e == variable) return true;
	}
	return false;
}
} // namespace

std::string WinePath(const std::string& path) {
	std::string out = "Z:" + path;
	std::replace(out.begin(), out.end(), '/', '\\');
	return out;
}
std::string HelperProgram(const std::string& home) {
	return home + "/helper/hlx_server.exe.so";
}

std::vector<std::string> HelperCommand(const std::string& home, const std::string& proton) {
	// The helper goes, its half GB with it, and the game's own upscaler takes over, instead of another program going or GPU buffers being moved under the
	// native rings. (Raising one's own oom_score_adj needs no privilege.)
	return {"/bin/sh", "-c", "echo 1000 > /proc/self/oom_score_adj; exec \"$0\" \"$@\"", proton + "/bin/wine", HelperProgram(home)};
}

std::vector<std::string> HelperEnvironment(const std::string& home, const std::vector<std::string>& environment, std::vector<std::string> more) {
	more.insert(more.end(), {"WINEPREFIX=" + home + "/wine-prefix", "WINEDEBUG=-all",
	                         // Off (=d): Wine's services and touch keyboard, about 40 MB the helper never uses. explorer.exe stays: DXGI waits for its desktop.
	                         "WINEDLLOVERRIDES=d3d12,d3d12core,dxgi=n;mscoree,mshtml=;tabtip.exe,winedevice.exe,plugplay.exe,rpcss.exe,svchost.exe=d",
	                         "VKD3D_SHADER_CACHE_PATH=" + home + "/cache/hlx-game/vkd3d", "MESA_SHADER_CACHE_DIR=" + home + "/cache/hlx-game/mesa"});
	std::vector<std::string> all;
	for (const std::string& e: environment) { // no name twice, and none of Wine's
		const std::string name = e.substr(0, e.find('=')) + "=";
		if (!e.starts_with("WINE") && std::none_of(more.begin(), more.end(), [&](const std::string& o) { return o.starts_with(name); })) all.push_back(e);
	}
	all.insert(all.end(), more.begin(), more.end());
	return all;
}

bool SocketPathFits(const std::string& path) {
	return path.size() <= kLongestPath;
}

bool HelperSetUp(const HelperPaths& paths) {
	return paths.external_socket || (paths.home && paths.proton);
}

bool LibraryMissing(const HelperPaths& paths, Kind kind) {
	const auto& d = Of(kind);
	if (d.comes == Library::WithTheHelper || d.comes == Library::FromAGame) return false;
	return paths.home ? !Readable(*paths.home + d.library) : d.comes != Library::BuiltHere;
}

HelperStart PrepareHelper(const HelperPaths& paths, Kind kind, const std::vector<std::string>& environment, int own_pid) {
	const std::string& home = *paths.home;
	const std::string  pid  = std::to_string(own_pid);
	const Description& d    = StartedFor(kind);
	HelperStart        start;
	start.socket = paths.runtime_dir.value_or("/tmp") + "/kyty-hlx-" + pid + ".sock";

	Common::ChildLauncher::Request& r = start.request;
	r.program = "/bin/sh";
	r.args    = HelperCommand(home, *paths.proton);
	for (const char* library: LibrariesFor(d)) r.args.push_back(WinePath(home + library));
	r.env = HelperEnvironment(home, environment,
	                          {std::string("KYTY_UPSCALER=") + d.key, // (Kyty's is what the game started with, not the present choice)
	                           kSocket + start.socket, "KYTY_HLX_NGX_DIR=" + WinePath(home + "/logs/ngx")});
	r.log          = home + "/logs/hlx_server-" + pid + ".log";
	r.ends_with_us = true;
	return start;
}

std::string StartHelper(const HelperPaths& paths, Kind kind, const std::vector<std::string>& environment, Common::ChildLauncher::Child* child) {
	if (!paths.home || !paths.proton) {
		LogJson("{\"event\":\"hlx_start_failed\",\"why\":\"not_set_up\",\"home\":%d,\"proton\":%d}", paths.home ? 1 : 0, paths.proton ? 1 : 0);
		return {};
	}
	const HelperStart start = PrepareHelper(paths, kind, environment, getpid());
	if (!SocketPathFits(start.socket)) { // (a longer one would be cut, by the helper too: it would listen at another place, or at one that two of them share)
		LogJson("{\"event\":\"hlx_start_failed\",\"why\":\"socket_path_too_long\",\"bytes\":%zu,\"most\":%zu}", start.socket.size(), kLongestPath);
		return {};
	}
	const std::string logs = *paths.home + "/logs"; // (not in a home that has just been unpacked; a helper whose log cannot be opened is not started)
	mkdir(logs.c_str(), 0755);
	mkdir((logs + "/ngx").c_str(), 0755); // (KYTY_HLX_NGX_DIR)
	const int status = Common::ChildLauncher::Spawn(start.request, child);
	LogJson("{\"event\":\"hlx_spawn\",\"status\":%d,\"pid\":%d,\"socket\":\"%s\",\"log\":\"%s\",\"fsr4_dll\":\"%s\"}", status, child->pid, start.socket.c_str(),
	        start.request.log.c_str(), FolderOf(LibrariesFor(StartedFor(kind)).front()).c_str());
	return status == 0 ? start.socket : std::string();
}

bool EndedForMemory(int wait_status) {
	if (!WIFSIGNALED(wait_status) || WTERMSIG(wait_status) != SIGKILL) return false;
	LogJson("{\"event\":\"hlx_killed\",\"available_mib\":%ld}", Memory::AvailableMiB());
	return true;
}

int HelperEnd::ExitCode() const {
	return known && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
int HelperEnd::Signal() const {
	return known && WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

OwnedFd ConnectToHelper(const std::string& socket, Common::ChildLauncher::Child* child, double limit_sec, int* err, HelperEnd* end) {
	if (!SocketPathFits(socket)) {
		*err = ENAMETOOLONG;
		return {};
	}
	OwnedFd     s(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
	sockaddr_un at {};
	at.sun_family = AF_UNIX;
	std::memcpy(at.sun_path, socket.c_str(), socket.size());
	const double until = MonoSec() + limit_sec;
	while (!end->known && MonoSec() < until) {
		if (connect(s.Get(), reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0) return s;
		*err = errno;
		if (child != nullptr) {
			end->known = Common::ChildLauncher::Exited(*child, kPollMs, &end->status);
		} else {
			std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
		}
	}
	return {};
}

HelperEnd StopHelper(Common::ChildLauncher::Child* child, int wait_ms) {
	HelperEnd end;
	if (child->pid <= 0) return end;
	end.known = Common::ChildLauncher::Exited(*child, wait_ms, &end.status);
	if (!end.known && !Common::ChildLauncher::Kill(*child, kKillMs)) LogJson("{\"event\":\"error\",\"what\":\"the helper does not end after SIGKILL\"}");
	return end;
}

std::string ProcessName(int pid) {
	char  name[32] = "";
	FILE* f        = pid > 0 ? std::fopen(("/proc/" + std::to_string(pid) + "/comm").c_str(), "r") : nullptr;
	if (f == nullptr) return {};
	if (std::fgets(name, sizeof(name), f) != nullptr) name[std::strcspn(name, "\n\"\\")] = 0;
	std::fclose(f);
	return name;
}

void AwaitHelperGone(const std::string& socket, double until) {
	const auto any = [mark = kSocket + socket] {
		bool found = false;
		if (DIR* d = opendir("/proc")) {
			while (const dirent* e = readdir(d)) {
				const int pid = std::atoi(e->d_name);
				found         = found || (ProcessName(pid).starts_with(kProgram) && StartedWith(pid, mark));
			}
			closedir(d);
		}
		return found;
	};
	while (any() && MonoSec() < until) std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
}

TierNote::TierNote(const HelperPaths& paths): log_(paths.home ? *paths.home + kFsr4Log : std::string()) {}

void TierNote::Started(int64_t process_start, double now) {
	{
		std::lock_guard lock(mutex_);
		note_.clear();
		start_++;
		process_start_ = process_start;
		reads_left_    = log_.empty() ? 0 : kTierReads;
		next_read_     = now;
	}
	(void)Look(now);
}

void TierNote::Stopped() {
	std::lock_guard lock(mutex_);
	note_.clear();
	start_++;
	reads_left_ = 0;
}

std::string TierNote::Note() const {
	std::lock_guard lock(mutex_);
	return note_;
}

bool TierNote::Look(double now) {
	uint32_t start         = 0;
	int64_t  process_start = 0;
	{
		std::lock_guard lock(mutex_);
		if (reads_left_ == 0) return false;
		if (now < next_read_) return true;
		reads_left_--;
		next_read_    = now + kTierReadEverySec;
		start         = start_;
		process_start = process_start_;
	}
	struct stat       file {};
	HlxSkip::LogFacts facts;
	if (stat(log_.c_str(), &file) == 0 && static_cast<int64_t>(file.st_mtime) >= process_start) facts = HlxSkip::Parse(HlxSkip::ReadTail(log_.c_str())); // (else none yet, or a former helper's)
	{
		std::lock_guard lock(mutex_);
		if (start != start_ || facts.active_tier < 0) return reads_left_ != 0;
		reads_left_ = 0;
		note_       = HlxSkip::Note(facts);
	}
	std::string set, skipped;
	for (const char c: facts.active_set.substr(0, 64)) { // (somebody else's text, in a JSON string)
		set += std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' || c == '.' ? c : '?';
	}
	for (const int tier: facts.skipped) skipped += (skipped.empty() ? "" : ",") + std::to_string(tier);
	LogJson("{\"event\":\"hlx_tier\",\"tier\":%d,\"set\":\"%s\",\"skip_list\":[%s]}", facts.active_tier, set.c_str(), skipped.c_str());
	return false;
}

} // namespace Picture::Upscale

#endif
