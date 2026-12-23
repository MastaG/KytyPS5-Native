#include "graphics/picture/upscale/helperProcess.h"

#if defined(__linux__)
#include "graphics/picture/base/base.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/upscale/hlxSkipNote.h"

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstring>
#include <mutex>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace Picture::Upscale {

// KYTY_UPSCALER for the helper: hlx_vulkan.cpp takes its Vulkan route for "hlx_dlss_e" only. (FSR 3.1 has no helper process.)
const char* HelperName(Network network) {
	return network == Network::Dlss ? "hlx_dlss_e" : network == Network::Fsr4Full ? "hlx_fsr4_full" : "hlx_fsr4";
}
bool EndedForMemory(int wait_status) {
	if (!WIFSIGNALED(wait_status) || WTERMSIG(wait_status) != SIGKILL) return false;
	LogJson("{\"event\":\"hlx_killed\",\"available_mib\":%ld}", Memory::AvailableMiB());
	return true;
}

namespace {
// HLX FSR 4's running shader set when HelixSR's skip list made it leave out one it tries first (NativeUpscaler::HlxSkip::Note, e.g.
// "tier 1 (skip list)": PPSA38500 10.4 instead of 5.0 ms a frame), for the menu's status line. Read from HLX_FSR.log next to
// the DLL once per helper start, right after the layout reply (the context exists then, and the log's line with it);
// a log not yet written for this start (older than the spawn) or without a running tier is looked at again by HlxTierNote
// at most every 3 s, kHlxTierTries times in all. Cleared when the helper stops. Never on the frame path.
constexpr int kHlxTierTries = 10;
std::mutex    g_hlx_tier_mutex;
std::string   g_hlx_tier_note;      // empty: tier 0, no skip list, or not known
int           g_hlx_tier_tries = 0; // reads left for this helper start
double        g_hlx_tier_next  = 0.0;
std::optional<std::string> g_hlx_home;
int64_t                    g_hlx_spawn_time = 0; // when the running helper was started (time(), 0: not by us)
// Caller holds g_hlx_tier_mutex.
void HlxTierRead() {
	g_hlx_tier_tries = std::max(g_hlx_tier_tries - 1, 0);
	g_hlx_tier_next  = MonoSec() + 3.0;
	if (!g_hlx_home) {
		g_hlx_tier_tries = 0;
		return;
	}
	const std::string path = *g_hlx_home + "/dlls/hlx/HLX_FSR.log";
	struct stat       st {};
	if (stat(path.c_str(), &st) != 0 || static_cast<int64_t>(st.st_mtime) < g_hlx_spawn_time) {
		return; // none yet, or a previous load's
	}
	const NativeUpscaler::HlxSkip::LogFacts f = NativeUpscaler::HlxSkip::Parse(NativeUpscaler::HlxSkip::ReadTail(path.c_str()));
	if (f.active_tier < 0) {
		return;
	}
	g_hlx_tier_tries = 0;
	g_hlx_tier_note  = NativeUpscaler::HlxSkip::Note(f);
	std::string set, skipped;
	for (char c: f.active_set.substr(0, 64)) set += (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' || c == '.') ? c : '?';
	for (int t: f.skipped) skipped += (skipped.empty() ? "" : ",") + std::to_string(t);
	LogJson("{\"event\":\"hlx_tier\",\"tier\":%d,\"set\":\"%s\",\"skip_list\":[%s]}", f.active_tier, set.c_str(), skipped.c_str());
}
} // namespace
void HlxTierStart(const HelperPaths& paths, int64_t spawn_time) { // a helper serving HLX FSR 4 is connected
	std::lock_guard lock(g_hlx_tier_mutex);
	g_hlx_home       = paths.home;
	g_hlx_spawn_time = spawn_time;
	g_hlx_tier_note.clear();
	g_hlx_tier_tries = kHlxTierTries;
	HlxTierRead();
}
void HlxTierStop() {
	std::lock_guard lock(g_hlx_tier_mutex);
	g_hlx_tier_note.clear();
	g_hlx_tier_tries = 0;
}
std::string HlxTierNote() { // from Status() and FallbackTick(), never per frame
	std::lock_guard lock(g_hlx_tier_mutex);
	if (g_hlx_tier_tries > 0 && MonoSec() >= g_hlx_tier_next) {
		HlxTierRead();
	}
	return g_hlx_tier_note;
}

// Starts helper/hlx_server.exe.so under the validated Proton 11.0 runtime (the server checks its Wine version
// itself). Paths: KYTY_HLX_HOME (the experiment directory: helper/, dlls/hlx/, wine-prefix/, cache/) and
// KYTY_HLX_PROTON. The server exits when this process closes the socket.
// HLX DLSS's network is built on each PC (kytyps5-setup-helix-dlss.sh, HelixSR's own setup from NVIDIA's DLL): until
// then dlls/hlx-dlss/helixsr.dll is missing and the helper cannot load it.
bool HlxDlssMissing(const HelperPaths& paths) {
	return paths.home && access((*paths.home + "/dlls/hlx-dlss/helixsr.dll").c_str(), R_OK) != 0;
}
// HLX FSR 4 Full: the DLL and its hlx_fsr4.ini (DeepReuse) that kytyps5-run.sh unpacks from the HelixSR release's
// HelixSR Scaler folder into dlls/hlx-full/ (a release without it: no such DLL, the upscaler is not offered). The
// DLL reads the ini and writes HLX_FSR.log next to itself.
bool HlxFullMissing(const HelperPaths& paths) {
	return !paths.home || access((*paths.home + "/dlls/hlx-full/amd_fidelityfx_upscaler_dx12.dll").c_str(), R_OK) != 0;
}

// The run script sets the helper up and names both; without them there is no helper to start.
bool HlxNotSetUp(const HelperPaths& paths) {
	if (paths.external_socket) return false; // (a helper somebody else has started)
	return !paths.home || !paths.proton;
}
std::string SpawnHlxServer(const HelperPaths& paths, Network network, const std::vector<std::string>& environment, Common::ChildLauncher::Child* child) {
	if (!paths.home || !paths.proton) {
		LogJson("{\"event\":\"hlx_start_failed\",\"why\":\"not_set_up\",\"home\":%d,\"proton\":%d}", paths.home ? 1 : 0, paths.proton ? 1 : 0);
		return {};
	}
	const std::string h = *paths.home;
	const std::string w = *paths.proton + "/bin/wine";
	const std::string sock = paths.runtime_dir.value_or("/tmp") + "/kyty-hlx-" + std::to_string(getpid()) + ".sock";
	// HLX FSR 4 Full: the same helper and FidelityFX calls, its own DLL.
	const bool        full = network == Network::Fsr4Full;
	std::string       dll  = "Z:" + h + (full ? "/dlls/hlx-full/amd_fidelityfx_upscaler_dx12.dll" : "/dlls/hlx/amd_fidelityfx_upscaler_dx12.dll");
	for (char& c: dll) {
		if (c == '/') c = '\\';
	}
	std::vector<std::string> env;
	for (const std::string& e: environment) {
		if (std::strncmp(e.c_str(), "WINE", 4) != 0 && std::strncmp(e.c_str(), "KYTY_HLX_SOCKET=", 16) != 0 && std::strncmp(e.c_str(), "KYTY_UPSCALER=", 14) != 0) {
			env.push_back(e);
		}
	}
	// The upscaler this helper is started for: it picks its Vulkan or D3D12 route by it (hlx_vulkan.cpp). Kyty's own variable is
	// the one the game started with.
	env.push_back(std::string("KYTY_UPSCALER=") + HelperName(network));
	env.push_back("WINEPREFIX=" + h + "/wine-prefix");
	env.push_back("WINEDEBUG=-all");
	// Off: Wine's services and touch keyboard the helper never uses (~40 MB, tools/helper_bench.py). explorer.exe stays:
	// DXGI waits for its desktop.
	env.push_back("WINEDLLOVERRIDES=d3d12,d3d12core,dxgi=n;mscoree,mshtml=;tabtip.exe,winedevice.exe,plugplay.exe,rpcss.exe,svchost.exe=d");
	env.push_back("VKD3D_SHADER_CACHE_PATH=" + h + "/cache/hlx-game/vkd3d");
	env.push_back("MESA_SHADER_CACHE_DIR=" + h + "/cache/hlx-game/mesa");
	env.push_back("KYTY_HLX_SOCKET=" + sock);
	const std::string exe = h + "/helper/hlx_server.exe.so";
	std::string dlss = "Z:" + h + "/dlls/hlx-dlss/helixsr.dll", ngx = "Z:" + h + "/logs/ngx";
	for (char& c: dlss) {
		if (c == '/') c = '\\';
	}
	for (char& c: ngx) {
		if (c == '/') c = '\\';
	}
	mkdir((h + "/logs/ngx").c_str(), 0755);
	env.push_back("KYTY_HLX_NGX_DIR=" + ngx);
	// Through /bin/sh, which marks itself (and so Wine, its server and the helper, which inherit it) as the kernel's
	// first choice should memory run out: the helper goes, its ~0.5 GB with it, and the title's FSR3 takes over,
	// instead of the kernel taking something else or evicting GPU buffers under the native rings. (Raising one's own
	// oom_score_adj needs no privilege.)
	// Not by this process: a child of it would wait in the GPU driver for the game's work to end (common/childLauncher.h).
	Common::ChildLauncher::Request start;
	start.program      = "/bin/sh";
	start.args         = {"/bin/sh", "-c", "echo 1000 > /proc/self/oom_score_adj; exec \"$0\" \"$@\"", w, exe, dll, dlss};
	start.env          = std::move(env);
	start.log          = h + "/logs/hlx_server-" + std::to_string(getpid()) + ".log";
	start.ends_with_us = true;
	const std::string& log = start.log;
	const int r   = Common::ChildLauncher::Spawn(start, child);
	const int pid = child->pid;
	LogJson("{\"event\":\"hlx_spawn\",\"status\":%d,\"pid\":%d,\"socket\":\"%s\",\"log\":\"%s\",\"fsr4_dll\":\"%s\"}", r, pid, sock.c_str(),
	        log.c_str(), full ? "hlx-full" : "hlx");
	return r == 0 ? sock : std::string();
}

} // namespace Picture::Upscale

#endif
