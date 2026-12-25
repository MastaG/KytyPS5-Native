#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/base/base.h"
#include "picture/check.h"
#include "picture/meanwhile.h"

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace Picture;
using namespace Picture::Upscale;

namespace {
namespace fs = std::filesystem;

std::vector<std::string> g_log; // what was logged since the last Listen

// A home of its own for each test, gone after it; and the log lines come here.
struct Home {
	explicit Home(const char* name): dir(fs::temp_directory_path() / ("kyty-helper-tests-" + std::to_string(getpid()) + "-" + name)) {
		fs::create_directories(dir);
		g_log.clear();
		LogSetSink([](const char* line) { g_log.emplace_back(line); });
	}
	~Home() {
		LogSetSink(nullptr);
		fs::remove_all(dir);
	}
	void Write(const std::string& file, const std::string& text) const {
		fs::create_directories((dir / file).parent_path());
		std::ofstream(dir / file) << text;
	}
	std::string Read(const std::string& file) const {
		std::ifstream in(dir / file);
		return {std::istreambuf_iterator<char>(in), {}};
	}
	fs::path dir;
};

} // namespace

// The whole request.
PICTURE_TEST(HelperStartRequest) {
	HelperPaths p;
	p.home = "/h";
	p.proton = "/p/files";
	p.runtime_dir = "/run/user/1000";
	const std::vector<std::string> environment {"A=1", "WINEPREFIX=/x", "WINEFSYNC=1", "WINDOW=2", "KYTY_HLX_SOCKET=/old", "KYTY_HLX_SOCKET_X=3", "KYTY_UPSCALER=dlss",
	                                            "KYTY_UPSCALER_FIT=1", "MESA_SHADER_CACHE_DIR=/m", "KYTY_HLX_BACKEND=vulkan"};
	struct Case {
		Kind        kind;
		const char *dll, *name;
	};
	for (const Case& c: {Case {Kind::Hlx, "Z:\\h\\dlls\\hlx\\amd_fidelityfx_upscaler_dx12.dll", "KYTY_UPSCALER=hlx_fsr4"},
	                     Case {Kind::HlxFull, "Z:\\h\\dlls\\hlx-full\\amd_fidelityfx_upscaler_dx12.dll", "KYTY_UPSCALER=hlx_fsr4_full"},
	                     Case {Kind::HlxDlss, "Z:\\h\\dlls\\hlx\\amd_fidelityfx_upscaler_dx12.dll", "KYTY_UPSCALER=hlx_dlss_e"},
	                     // The choice went back to the game's own while the start was on its way: FSR 4 comes up, and is stopped.
	                     Case {Kind::Game, "Z:\\h\\dlls\\hlx\\amd_fidelityfx_upscaler_dx12.dll", "KYTY_UPSCALER=hlx_fsr4"}}) {
		const HelperStart s = PrepareHelper(p, c.kind, environment, 4242);
		CHECK(s.socket == "/run/user/1000/kyty-hlx-4242.sock");
		CHECK(s.request.program == "/bin/sh" && s.request.log == "/h/logs/hlx_server-4242.log");
		CHECK(s.request.fd == -1 && s.request.fd_as == -1 && s.request.ends_with_us);
		CHECK(s.request.args == (std::vector<std::string> {"/bin/sh", "-c", "echo 1000 > /proc/self/oom_score_adj; exec \"$0\" \"$@\"", "/p/files/bin/wine",
		                                                   "/h/helper/hlx_server.exe.so", c.dll, "Z:\\h\\dlls\\hlx-dlss\\helixsr.dll"}));
		// (of Kyty's own what the helper gets another value for is left out: no name comes twice)
		CHECK(s.request.env == (std::vector<std::string> {
		                           "A=1", "WINDOW=2", "KYTY_HLX_SOCKET_X=3", "KYTY_UPSCALER_FIT=1", "KYTY_HLX_BACKEND=vulkan", c.name,
		                           "WINEPREFIX=/h/wine-prefix", "WINEDEBUG=-all",
		                           "WINEDLLOVERRIDES=d3d12,d3d12core,dxgi=n;mscoree,mshtml=;tabtip.exe,winedevice.exe,plugplay.exe,rpcss.exe,svchost.exe=d",
		                           "VKD3D_SHADER_CACHE_PATH=/h/cache/hlx-game/vkd3d", "MESA_SHADER_CACHE_DIR=/h/cache/hlx-game/mesa",
		                           "KYTY_HLX_SOCKET=/run/user/1000/kyty-hlx-4242.sock", "KYTY_HLX_NGX_DIR=Z:\\h\\logs\\ngx"}));
	}
	p.runtime_dir.reset();
	CHECK(PrepareHelper(p, Kind::Hlx, {}, 7).socket == "/tmp/kyty-hlx-7.sock");
	p.runtime_dir = "";
	CHECK(PrepareHelper(p, Kind::Hlx, {}, 7).socket == "/kyty-hlx-7.sock"); // set to nothing is set
}

PICTURE_TEST(HelperFiles) {
	const Home  home("files");
	HelperPaths p;
	CHECK(!HelperSetUp(p) && LibraryMissing(p, Kind::HlxFull) && !LibraryMissing(p, Kind::HlxDlss) && !LibraryMissing(p, Kind::Hlx));
	p.home = home.dir.string();
	CHECK(!HelperSetUp(p)); // both are needed
	p.proton = "/p";
	CHECK(HelperSetUp(p));
	CHECK(LibraryMissing(p, Kind::HlxFull) && LibraryMissing(p, Kind::HlxDlss) && !LibraryMissing(p, Kind::Hlx) && !LibraryMissing(p, Kind::Fsr3));
	home.Write("dlls/hlx-dlss/helixsr.dll", "x"); // (built while Kyty runs: seen at the next question)
	CHECK(LibraryMissing(p, Kind::HlxFull) && !LibraryMissing(p, Kind::HlxDlss));
	home.Write("dlls/hlx-full/amd_fidelityfx_upscaler_dx12.dll", "x");
	CHECK(!LibraryMissing(p, Kind::HlxFull));
	HelperPaths external;
	external.external_socket = "/s";
	CHECK(HelperSetUp(external));
}

// A shell script in Wine's place says what it was given: the start as it really happens, without the helper. The home has no logs folder yet.
PICTURE_TEST(HelperStarts) {
	const Home home("starts");
	Common::ChildLauncher::Start(0, nullptr);
	home.Write("proton/bin/wine", "#!/bin/sh\ncat /proc/self/oom_score_adj\nprintf '%s\\n' \"$KYTY_UPSCALER|$KYTY_HLX_SOCKET|$KEPT|$#|$3\"\nkill -9 $$\n");
	fs::permissions(home.dir / "proton/bin/wine", fs::perms::owner_all);
	HelperPaths p;
	p.home = home.dir.string();
	Common::ChildLauncher::Child child;
	CHECK(StartHelper(p, Kind::HlxDlss, {}, &child).empty() && child.pid == 0);
	CHECK(g_log.size() == 1 && g_log[0] == "{\"event\":\"hlx_start_failed\",\"why\":\"not_set_up\",\"home\":1,\"proton\":0}");

	p.proton = (home.dir / "proton").string();
	const std::string pid = std::to_string(getpid()), socket = StartHelper(p, Kind::HlxDlss, {"KEPT=yes", "PATH=/usr/bin:/bin"}, &child);
	CHECK(socket == "/tmp/kyty-hlx-" + pid + ".sock" && child.pid > 0);
	CHECK(g_log.size() == 2 && g_log[1] == "{\"event\":\"hlx_spawn\",\"status\":0,\"pid\":" + std::to_string(child.pid) + ",\"socket\":\"" + socket + "\",\"log\":\"" + *p.home +
	                                           "/logs/hlx_server-" + pid + ".log\",\"fsr4_dll\":\"hlx\"}");
	CHECK(fs::is_directory(home.dir / "logs/ngx"));
	int status = 0;
	CHECK(Common::ChildLauncher::Exited(child, 10000, &status));
	std::string dlss = "Z:" + *p.home + "/dlls/hlx-dlss/helixsr.dll";
	for (char& c: dlss) c = c == '/' ? '\\' : c;
	CHECK(home.Read("logs/hlx_server-" + pid + ".log") == "1000\nhlx_dlss_e|" + socket + "|yes|3|" + dlss + "\n");
	CHECK(EndedForMemory(status));
	// Not started, here for an environment longer than the launcher takes: no socket to wait for.
	CHECK(StartHelper(p, Kind::HlxDlss, {"LONG=" + std::string(300 * 1024, 'x')}, &child).empty() && child.pid == 0);
	CHECK(g_log.back().starts_with("{\"event\":\"hlx_spawn\",\"status\":" + std::to_string(E2BIG) + ","));
}

// XDG_RUNTIME_DIR so deep that the socket's path does not fit into an address: no helper is started, and the log says why. The longest that fits is taken whole.
PICTURE_TEST(HelperSocketPathTooLong) {
	const Home home("socket");
	Common::ChildLauncher::Start(0, nullptr);
	home.Write("proton/bin/wine", "#!/bin/sh\nexit 3\n");
	fs::permissions(home.dir / "proton/bin/wine", fs::perms::owner_all);
	HelperPaths p;
	p.home   = home.dir.string();
	p.proton = (home.dir / "proton").string();
	const size_t                 name = ("/kyty-hlx-" + std::to_string(getpid()) + ".sock").size();
	Common::ChildLauncher::Child child;
	int                          status = 0, err = 0;
	HelperEnd                    end;
	p.runtime_dir = "/" + std::string(107 - name - 1, 'd');
	const std::string fits = StartHelper(p, Kind::Hlx, {}, &child);
	CHECK(fits.size() == 107 && child.pid > 0 && Common::ChildLauncher::Exited(child, 10000, &status));
	CHECK(!ConnectToHelper(fits, nullptr, 0.01, &err, &end) && err == ENOENT);
	p.runtime_dir = *p.runtime_dir + "d";
	child         = {};
	g_log.clear();
	CHECK(StartHelper(p, Kind::Hlx, {}, &child).empty() && child.pid <= 0);
	CHECK(g_log == std::vector<std::string> {"{\"event\":\"hlx_start_failed\",\"why\":\"socket_path_too_long\",\"bytes\":108,\"most\":107}"});
	const double began = MonoSec();
	CHECK(!ConnectToHelper(fits + "d", nullptr, 10, &err, &end) && err == ENAMETOOLONG && MonoSec() - began < 5); // (somebody else's: KYTY_HLX_SOCKET)
}

PICTURE_TEST(HelperEndedForMemory) {
	const Home home("end");
	// waitpid's words: exit 0, exit 3, exit 137 (a shell that tells of a killed child), SIGTERM, SIGSEGV with a core, and the launcher's "not known"
	for (const int status: {0, 3 << 8, 137 << 8, 15, 11 | 0x80, -1}) CHECK(!EndedForMemory(status));
	CHECK(g_log.empty());
	CHECK(EndedForMemory(9));
	Common::ChildLauncher::Child none;
	CHECK(!StopHelper(&none, 0).known); // no helper of Kyty's: nothing is known of an end
	CHECK(g_log.size() == 1 && g_log[0].starts_with("{\"event\":\"hlx_killed\",\"available_mib\":"));
}

namespace {
const char* const kLoaded = "[..] [I] HLX-FSR-4 loaded (build Nov 15 2026 19:28:31)\n";
const char* const kTier1  = "[..] [I] HLX-FSR-4 own runtime: tier 0 skipped, the game ended while it was being built on this Proton or driver\n"
                            "[..] [I] HLX-FSR-4 own runtime active: pascal-m\"std k03 (tier 1), output 3840x2160\n";
const char* const kLogFile = "dlls/hlx/HLX_FSR.log";

void WriteLog(const Home& home, const std::string& text, time_t written) {
	home.Write(kLogFile, text);
	timespec times[2] {{written, 0}, {written, 0}};
	CHECK(utimensat(AT_FDCWD, (home.dir / kLogFile).c_str(), times, 0) == 0);
}
} // namespace

PICTURE_TEST(HelperTierNote) {
	const Home  home("tier");
	HelperPaths p;
	p.home = home.dir.string();
	TierNote tier(p);
	const auto look = [&tier](double now) { return (void)tier.Look(now), tier.Note(); };
	CHECK(!tier.Look(0) && tier.Note().empty()); // nothing has been started
	WriteLog(home, std::string(kLoaded) + kTier1, 999);
	tier.Started(1000, 0.0);
	CHECK(look(2.0).empty()); // the log of a former helper
	WriteLog(home, std::string(kLoaded) + kTier1, 1000);
	CHECK(look(2.9).empty()); // not looked at again before its time
	CHECK(tier.Note().empty()); // (nor by one who only asks, whenever that is)
	CHECK(look(3.0) == "tier 1 (skip list)");
	CHECK(g_log.size() == 1 && g_log[0] == "{\"event\":\"hlx_tier\",\"tier\":1,\"set\":\"pascal-m?std?k03\",\"skip_list\":[0]}");
	CHECK(!tier.Look(100.0) && tier.Note() == "tier 1 (skip list)" && g_log.size() == 1); // known: not read again
	tier.Stopped();
	CHECK(look(200.0).empty());
	WriteLog(home, kLoaded, 1000);
	tier.Started(1000, 200.0);
	tier.Stopped(); // before the log said anything: what it says now is no longer asked
	WriteLog(home, std::string(kLoaded) + kTier1, 1000);
	CHECK(look(300.0).empty() && g_log.size() == 1);

	tier.Started(0, 300.0); // (somebody else's helper: any log is its own) read at once
	CHECK(look(300.0) == "tier 1 (skip list)");
	WriteLog(home, std::string(kLoaded) + "[..] own runtime active: fast-m-std-k03 (tier 0), output\n", 2000);
	tier.Started(1500, 400.0);
	CHECK(look(400.0).empty()); // the first set: nothing to say, but the log line is written
	CHECK(g_log.size() == 3 && g_log[2] == "{\"event\":\"hlx_tier\",\"tier\":0,\"set\":\"fast-m-std-k03\",\"skip_list\":[]}");
}

PICTURE_TEST(HelperTierNoteLockIsFreeForTheLog) { // (lockTests.cpp)
	const Home  home("tier-lock");
	HelperPaths p;
	p.home = home.dir.string();
	WriteLog(home, std::string(kLoaded) + kTier1, 1000);
	TierNote                      at_start(p), later(p);
	const PictureTests::Meanwhile other([&] { (void)at_start.Note(), (void)later.Look(0); });
	at_start.Started(1000, 0);
	CHECK(other.AtOnce(1));
	later.Started(2000, 0); // (what is there is a former helper's)
	WriteLog(home, std::string(kLoaded) + kTier1, 2000);
	CHECK(!later.Look(3.0) && !later.Note().empty() && other.AtOnce(2));
}

// A log that never says it is not read for ever: 10 times, the first at the start.
PICTURE_TEST(HelperTierNoteGivesUp) {
	const Home  home("gives-up");
	HelperPaths p;
	p.home = home.dir.string();
	for (const int looks: {9, 10}) {
		TierNote tier(p);
		WriteLog(home, kLoaded, 1000);
		tier.Started(1000, 0.0);
		for (int i = 1; i < looks; i++) CHECK(tier.Look(i * 3.0) == (i < 9) && tier.Note().empty());
		WriteLog(home, std::string(kLoaded) + kTier1, 1000);
		CHECK(!tier.Look(looks * 3.0) && tier.Note() == (looks < 10 ? "tier 1 (skip list)" : ""));
	}
	TierNote none((HelperPaths()));
	none.Started(0, 0.0);
	CHECK(!none.Look(3.0) && none.Note().empty());
}
