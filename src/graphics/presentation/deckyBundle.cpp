#include "graphics/presentation/deckyBundle.h"

#include "common/childLauncher.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace Libs::Graphics::DeckyBundle {

namespace {

namespace fs = std::filesystem;

constexpr const char* kPluginName = "KytyPS5-Native";
constexpr uint64_t    kRefreshNs  = 2000000000ull;
constexpr uintmax_t   kLogMax     = 256u * 1024u; // decky-install.log starts again above this
constexpr uintmax_t   kFileMax    = 16u * 1024u * 1024u;

fs::path ProgramDir() {
	std::error_code ec;
	const fs::path  exe = fs::read_symlink("/proc/self/exe", ec);
	return ec ? fs::path() : exe.parent_path();
}

fs::path Home() {
	const char* h = std::getenv("HOME");
	return h != nullptr ? fs::path(h) : fs::path();
}

fs::path Homebrew() {
	const char* d = std::getenv("KYTYPS5_DECKY_HOME");
	return d != nullptr && d[0] != '\0' ? fs::path(d) : Home() / "homebrew";
}

fs::path Share() {
	const char* x = std::getenv("XDG_DATA_HOME");
	return (x != nullptr && x[0] != '\0' ? fs::path(x) : Home() / ".local/share") / "KytyPS5-Native";
}

fs::path Bundle() { return ProgramDir() / "decky" / kPluginName; }
fs::path Helper() { return ProgramDir() / "kytyps5-decky.py"; }

std::optional<std::string> ReadFile(const fs::path& p) {
	std::error_code ec;
	const auto      size = fs::file_size(p, ec);
	if (ec || size > kFileMax) return std::nullopt;
	std::ifstream f(p, std::ios::binary);
	if (!f) return std::nullopt;
	std::string s(static_cast<size_t>(size), '\0');
	f.read(s.data(), static_cast<std::streamsize>(size));
	if (static_cast<uintmax_t>(f.gcount()) != size) return std::nullopt;
	return s;
}

std::string Trim(std::string s) {
	const auto b = s.find_first_not_of(" \t\r\n");
	if (b == std::string::npos) return {};
	const auto e = s.find_last_not_of(" \t\r\n");
	return s.substr(b, e - b + 1);
}

// The string value of "key" in a small flat JSON text (plugin.json, kyty-bundle.json): enough for the files we write
// and Decky's, no escapes in the values we read.
std::string JsonString(const std::string& text, const char* key) {
	const std::string k = std::string("\"") + key + "\"";
	auto              at = text.find(k);
	if (at == std::string::npos) return {};
	at = text.find(':', at + k.size());
	if (at == std::string::npos) return {};
	const auto open = text.find('"', at + 1);
	if (open == std::string::npos || text.find_first_not_of(" \t\r\n", at + 1) != open) return {};
	const auto close = text.find('"', open + 1);
	return close == std::string::npos ? std::string() : text.substr(open + 1, close - open - 1);
}

long long JsonNumber(const std::string& text, const char* key) {
	const std::string k  = std::string("\"") + key + "\"";
	auto              at = text.find(k);
	if (at == std::string::npos) return 0;
	at = text.find(':', at + k.size());
	return at == std::string::npos ? 0 : std::strtoll(text.c_str() + at + 1, nullptr, 10);
}

struct Build {
	std::string release;
	long long   time = 0;
};

// As kytyps5-decky.py build_info: kyty-bundle.json, else RELEASE without a time.
Build BuildOf(const fs::path& dir) {
	Build b;
	if (const auto j = ReadFile(dir / "kyty-bundle.json")) {
		b.release = JsonString(*j, "release");
		b.time    = JsonNumber(*j, "time");
	}
	if (b.release.empty()) {
		if (const auto r = ReadFile(dir / "RELEASE")) b.release = Trim(*r);
	}
	return b;
}

bool IsPlugin(const fs::path& dir) {
	const auto j = ReadFile(dir / "plugin.json");
	return j && JsonString(*j, "name") == kPluginName;
}

// The plugin's own files (as kytyps5-decky.py plugin_files): no RELEASE / kyty-bundle.json, source maps, __pycache__.
std::vector<fs::path> PluginFiles(const fs::path& dir) {
	std::vector<fs::path> files;
	std::error_code       ec;
	for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
		const auto name = it->path().filename().string();
		if (it->is_directory(ec)) {
			if (name == "__pycache__") it.disable_recursion_pending();
			continue;
		}
		const auto rel = it->path().lexically_relative(dir);
		if (rel == "RELEASE" || rel == "kyty-bundle.json") continue;
		const auto ext = it->path().extension();
		if (ext == ".map" || ext == ".pyc") continue;
		files.push_back(rel);
	}
	return files;
}

bool SameFiles(const fs::path& src, const fs::path& dst) {
	const auto files = PluginFiles(src);
	if (files.empty()) return false;
	return std::all_of(files.begin(), files.end(), [&](const fs::path& rel) {
		const auto a = ReadFile(src / rel);
		const auto b = ReadFile(dst / rel);
		return a && b && *a == *b;
	});
}

fs::path InstalledFolder() {
	std::vector<fs::path> dirs;
	std::error_code       ec;
	for (const auto& e: fs::directory_iterator(Homebrew() / "plugins", ec)) {
		if (e.is_directory(ec)) dirs.push_back(e.path());
	}
	std::sort(dirs.begin(), dirs.end());
	for (const auto& d: dirs) {
		if (IsPlugin(d)) return d;
	}
	return {};
}

fs::path NewestBackup() {
	std::vector<fs::path> dirs;
	std::error_code       ec;
	for (const auto& e: fs::directory_iterator(Share() / "decky-backup", ec)) {
		if (e.is_directory(ec) && IsPlugin(e.path())) dirs.push_back(e.path());
	}
	if (dirs.empty()) return {};
	return *std::max_element(dirs.begin(), dirs.end()); // (names start with the time they were made)
}

// Whether a kytyps5-decky.py holds its lock now.
bool HelperBusy() {
	const auto path = (Share() / "decky.lock").string();
	const int  fd   = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	const bool busy = ::flock(fd, LOCK_EX | LOCK_NB) != 0;
	if (!busy) ::flock(fd, LOCK_UN);
	::close(fd);
	return busy;
}

uint64_t NowNs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::mutex            g_mutex;
Status                g_status;
uint64_t              g_read_ns = 0;     // when g_status was read (0: read again)
uint64_t              g_started_ns = 0;  // when the menu started a helper (it may not hold its lock yet)
std::atomic<uint64_t> g_revision {0};
std::atomic<bool>     g_watching {false};

Status Read(uint64_t started_ns) {
	Status         s;
	const fs::path bundle = Bundle();
	s.shipped             = BuildOf(bundle).release;
	if (s.shipped.empty()) s.shipped = "local";
	const fs::path hb = Homebrew();
	std::error_code ec;
	if (fs::exists(hb / "services/PluginLoader", ec)) {
		if (const auto v = ReadFile(hb / "services/.loader.version")) s.decky_version = Trim(*v);
		const fs::path inst = InstalledFolder();
		if (inst.empty()) {
			s.state = State::NotInstalled;
		} else {
			const Build ib = BuildOf(inst);
			const Build bb = BuildOf(bundle);
			s.installed    = ib.release.empty() ? std::string("unknown") : ib.release;
			if (SameFiles(bundle, inst)) {
				s.state = State::Same;
			} else if (ib.time > 0 && bb.time > 0 && ib.time != bb.time) {
				s.state = ib.time < bb.time ? State::Older : State::Newer;
			} else {
				s.state = State::Differs;
			}
		}
	}
	if (const fs::path b = NewestBackup(); !b.empty()) {
		s.has_backup = true;
		s.backup     = BuildOf(b).release;
		if (s.backup.empty()) s.backup = "unknown";
	}
	if (const auto r = ReadFile(Share() / "decky-install-request")) s.pending = Trim(*r);
	const fs::path result = Share() / "decky-install.result";
	if (const auto r = ReadFile(result)) {
		const std::string line = Trim(*r);
		const auto        sp   = line.find(' ');
		const std::string word = line.substr(0, sp);
		const std::string rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
		struct stat       st {};
		const bool        recent = ::stat(result.c_str(), &st) == 0 && std::time(nullptr) - st.st_mtime < 24 * 3600;
		if (word == "running") {
			const bool just = started_ns != 0 && NowNs() - started_ns < 5000000000ull;
			s.job           = just || HelperBusy() ? Job::Running : Job::Stopped;
			s.job_what      = rest;
		} else if ((word == "ok" || word == "error") && recent) {
			s.job      = word == "ok" ? Job::Done : Job::Failed;
			s.job_text = rest;
			char       hm[8] {};
			std::tm    tm {};
			if (localtime_r(&st.st_mtime, &tm) != nullptr) std::strftime(hm, sizeof(hm), "%H:%M", &tm);
			s.job_time = hm;
		}
	}
	return s;
}

bool WriteFile(const fs::path& p, const std::string& text) {
	std::error_code ec;
	fs::create_directories(p.parent_path(), ec);
	const fs::path tmp = p.string() + ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) return false;
		f << text;
		if (!f) return false;
	}
	fs::rename(tmp, p, ec);
	return !ec;
}

void Changed() {
	{
		std::scoped_lock lock(g_mutex);
		g_read_ns = 0;
	}
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

// While a helper runs: the result file every 0.5 s, the menu drawn again when it changes. Ends with the helper (10 min
// at most).
void Watch() {
	if (g_watching.exchange(true)) return;
	std::thread([] {
		const fs::path result = Share() / "decky-install.result";
		std::string    last   = ReadFile(result).value_or("");
		for (int i = 0; i < 1200; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			const std::string now = ReadFile(result).value_or("");
			if (now != last) {
				last = now;
				Changed();
			}
			if (now.rfind("running", 0) != 0 && i >= 10) break;
			if (now.rfind("running", 0) == 0 && i >= 10 && !HelperBusy()) { // (stopped without a result)
				Changed();
				break;
			}
		}
		g_watching.store(false);
	}).detach();
}

} // namespace

bool Available() {
	static const bool available = [] {
		const char* e = std::getenv("KYTY_MENU_DECKY_ROW");
		if (e != nullptr && std::strcmp(e, "0") == 0) return false;
		std::error_code ec;
		return fs::exists(Bundle() / "plugin.json", ec) && fs::exists(Helper(), ec);
	}();
	return available;
}

Status Get() {
	uint64_t started = 0;
	{
		std::scoped_lock lock(g_mutex);
		if (g_read_ns != 0 && NowNs() - g_read_ns < kRefreshNs) return g_status;
		started = g_started_ns;
	}
	Status s = Read(started); // (outside the lock: file reads)
	std::scoped_lock lock(g_mutex);
	g_status  = s;
	g_read_ns = NowNs();
	return s;
}

bool StartNow(const char* what) {
	if (!Available() || what == nullptr) return false;
	const fs::path share = Share();
	std::error_code ec;
	fs::create_directories(share, ec);
	fs::remove(share / "decky-install-request", ec);
	const fs::path log = share / "decky-install.log";
	if (fs::file_size(log, ec) > kLogMax && !ec) fs::remove(log, ec);
	WriteFile(share / "decky-install.result", std::string("running ") + what + "\n");
	// In a systemd unit of its own: the game's unit (kytyps5-run.sh) ends with the game and would take the helper with
	// it. Without systemd: setsid. The game's preloads and library path are not the system Python's.
	static const char* kScript =
	    "unset LD_LIBRARY_PATH LD_PRELOAD PYTHONHOME PYTHONPATH\n"
	    "c='exec python3 \"$1\" \"$2\" </dev/null >>\"$3\" 2>&1'\n"
	    "systemd-run --user --collect --quiet /bin/sh -c \"$c\" sh \"$@\" 2>/dev/null || setsid -f /bin/sh -c \"$c\" sh \"$@\"\n";
	const std::string helper = Helper().string();
	const std::string log_s  = log.string();
	Common::ChildLauncher::Request start; // (not by this process: childLauncher.h)
	start.program = "/bin/sh";
	start.args    = {"sh", "-c", kScript, "sh", helper, what, log_s};
	start.env     = Common::ChildLauncher::Environment();
	Common::ChildLauncher::Child child;
	if (Common::ChildLauncher::Spawn(start, &child) != 0) {
		WriteFile(share / "decky-install.result", "error could not start kytyps5-decky.py\n");
		Changed();
		return false;
	}
	std::fprintf(stderr, "game menu: Decky plugin %s started (%s)\n", what, helper.c_str());
	{
		std::scoped_lock lock(g_mutex);
		g_started_ns = NowNs();
	}
	std::thread([child]() mutable {
		while (!Common::ChildLauncher::Exited(child, 60000)) { // (the sh returns once the unit runs)
		}
	}).detach();
	Changed();
	Watch();
	return true;
}

bool RequestAfterGame(const char* what) {
	if (!Available() || what == nullptr) return false;
	const bool ok = WriteFile(Share() / "decky-install-request", std::string(what) + "\n");
	std::fprintf(stderr, "game menu: Decky plugin %s after the game%s\n", what, ok ? "" : ": could not write the request");
	Changed();
	return ok;
}

void CancelRequest() {
	std::error_code ec;
	fs::remove(Share() / "decky-install-request", ec);
	Changed();
}

uint64_t Revision() noexcept {
	return g_revision.load(std::memory_order_acquire);
}

} // namespace Libs::Graphics::DeckyBundle
