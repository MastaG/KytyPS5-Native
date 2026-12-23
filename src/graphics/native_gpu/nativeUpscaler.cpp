#include "graphics/native_gpu/nativeUpscaler.h"
#include "common/childLauncher.h"
#include "graphics/native_gpu/imageOptionsCatalog.h"
#include "graphics/native_gpu/imagePipeline.h"
#include "graphics/presentation/postFx.h" // (the Sharpening row in both branches)

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/nativeFsr3.h"
#include "graphics/native_gpu/nativeShaderPatches.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/upscaler/frameGenGuard.h"
#include "graphics/native_gpu/upscaler/helperPolicy.h"
#include "graphics/native_gpu/upscaler/hlxSkipNote.h"
#include "graphics/native_gpu/upscaler/hlxWire.h"
#include "graphics/native_gpu/upscaler/pssrBridge.h"
#include "graphics/native_gpu/upscaler/taaCalibration.h"
#include "graphics/native_gpu/upscaler/temporalInputs.h"
#include "loader/systemContent.h"
#include "graphics/native_gpu/upscaler/titleProfile.h"
#include "graphics/native_gpu/upscaler/upscalerShaders.h"
#include "graphics/picture/frameLedgerShadow.h"
#include "graphics/shader/shaderBindings.h"
#include "graphics/presentation/window/makoFrameGen.h"
#include "graphics/presentation/window/makoRuntime.h"
#include "kernel/memory.h"
#include "loader/renderDrsBounds.h"
#include "loader/renderModeTable.h"
#include "loader/renderResolution.h"
#include "loader/pssrUnlock.h"

#include <dirent.h>
#include <limits>
#include <fcntl.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <linux/dma-buf.h>
#include <linux/kfd_ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <nlohmann/json.hpp>

extern char** environ;

namespace NativeUpscaler {
namespace {
using Libs::Graphics::ShaderTextureResource;
namespace Prospero = Libs::Graphics::Prospero;
bool CalibratedHlxFlags(uint32_t* flags); // (taa_static_v1 calibration; defined with it)
bool CompositeRouteWanted();               // (the startup-preset composite route; defined with TakeComposite's helpers)
bool Ppsa38500TemporalWanted();                  // (KYTY_PPSA38500_TEMPORAL; defined with TakeComposite's helpers)
bool PssrSession();                        // (KYTY_NATIVE_PSSR=hlx-hdr in Pro mode on PPSA38500; defined with PssrPacket)
bool PssrMakoFg();                         // (KYTY_FRAMEGEN=mako on that route; defined with PssrSession)
bool PssrFrameGen();                       // (PssrMakoFg or FSR 3 FG on that route; defined with PssrSession)
void FgWhenSlow(int fg, const std::atomic<int>& frames); // (KYTY_FRAMEGEN=auto; defined before OnVerified)
int  DespeckleMode();                      // (the composite route's colour copy; defined with TakeComposite's helpers)
void DespeckleStore(int mode);
int  TargetHeight(UpscalerKind u, int output_h); // (the composite route's HLX output)
bool PssrTonemapBridgeWanted();                   // (KYTY_PSSR_TONEMAP_BRIDGE; defined with the PSSR route)
thread_local bool       t_blocking_reads = false; // a thread that may wait for GemBacking's lock (never the translator)
thread_local bool       t_no_retry       = false; // one attempt only (the calibration snapshot's size-halving reads on the translator)

// ---- Guest reads (same bounded reader as the verified FSR3 host capture) ----------------------
bool Read(uint64_t va, void* dst, size_t n) {
	if (va < 0x10000 || va > 0x7fffffffffffULL || n > 0x10000) {
		return false;
	}
	if (auto* gem = Libs::LibKernel::Memory::GetGemBacking(); gem != nullptr && gem->ReadGuest(va, dst, n) == n) {
		return true;
	}
	iovec local {dst, n}, remote {reinterpret_cast<void*>(va), n};
	return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}
template <class T>
T At(uint64_t va) {
	T v {};
	Read(va, &v, sizeof(v));
	return v;
}
void Name(uint64_t va, char (&out)[65]) {
	uint16_t s[64] {};
	Read(va, s, sizeof(s));
	for (unsigned i = 0; i < 64; i++) {
		out[i] = s[i] != 0 && s[i] < 128 ? static_cast<char>(s[i]) : 0;
	}
	out[64] = 0;
}

// ---- Named FSR3 host contract (verified offsets from the dispatch description at 0x900014fd0) ---
// The first seven come from the dispatch description; the last two are FSR3's own prepare_inputs
// outputs (named UAV bindings of that job), captured only as a cross-check of the input reads.
enum Res : unsigned { kColor, kDepth, kMotion, kExposure, kReactive, kComposition, kOutput, kDilatedMotion, kDilatedDepth, kResCount };
constexpr unsigned    kSourceCount        = 7;
constexpr unsigned    kOffsets[kResCount] = {8, 0xb8, 0x168, 0x218, 0x2c8, 0x378, 0x638};
constexpr const char* kNames[kResCount]   = {"r_input_color_jittered", "r_input_depth",
                                             "r_input_motion_vectors", "r_input_exposure",
                                             "r_reactive_mask",        "r_transparency_and_composition_mask",
                                             "rw_upscaled_output", "rw_dilated_motion_vectors", "rw_dilated_depth"};

struct Resource {
	uint64_t              handle = 0;
	ShaderTextureResource t {};
	bool                  present = false;
};
// Snapshot::stage of a PSSR packet's boundary (KYTY_NATIVE_PSSR=hlx-hdr); 0..4 FSR3 jobs, 4 a TAA, 5 a final composite.
constexpr uint32_t kPssrStage = 6;
struct Snapshot {
	uint64_t                   id = 0, params = 0, packet = 0, shader = 0;
	uint32_t                   stage = 0;
	Resource                   raster_history; // second MRT, kept current for native-TAA fallback
	std::array<uint64_t, 4>    job_packets {}; // each verified job's DISPATCH_DIRECT in the guest command buffer
	int                        use_hlx = -1;   // decided once, at the first translated job: 1 HLX replaces FSR3
	int                        fg_set  = -1;   // frame generation guide set written at this boundary
	bool                       gated   = true; // false: a guide copy only (no CPU-held gate, nothing to release)
	bool                       keep_taa = false; // title constant flag requires keeping TAA this frame (e.g. auxiliary masks)
	bool                       compute_ring   = false; // the boundary is on a compute ring (KYTY_HLX_EARLY_RELEASE: not released early)
	bool                       released_early = false; // KYTY_HLX_EARLY_RELEASE: its rest went to the GPU at the helper's note
	// KYTY_PPSA38500_TEMPORAL: the TAA invocation's index, whether the early copies hold its depth/motion, and the live camera
	uint64_t                   source_id    = 0;
	bool                       early_guides = false, live_camera = false;
	Temporal::CameraPlanes     camera {};
	float                      pssr_range[2] {}; // (stage kPssrStage) the packet's depth_range, for FSR 3 FG's camera planes
	float                      pssr_fov = 0;     // (stage kPssrStage, KYTY_PSSR_FG_LIVE_FOV) the matched projection's vertical FOV
	uint32_t                   pssr_flags = 0; // (KYTY_NATIVE_PSSR=hlx-hdr, stage kPssrStage) the helper's creation flags
	uint32_t                   pssr_pack  = 0; // (stage kPssrStage) pssr_pack.s's mode bits for the colour copy (PssrBridge::PackMode); 0 copy4
	ShaderTextureResource      pssr_exposure {}; // (KYTY_PSSR_TONEMAP_BRIDGE, mode bit kPackTonemap) the packet's 1x1 exposure image
	std::array<Resource, kResCount> res {};
	std::array<std::array<uint32_t, 2>, kResCount> dims {}; // this frame's packed extent per resource
	std::array<uint32_t, 4>    mv_view {}; // (taa.motion_reconstruction) the view constant buffer's V#, read at the TAA's dispatch
	std::array<uint8_t, 0x730> p {};
	template <class T>
	T Field(unsigned o) const {
		T x {};
		std::memcpy(&x, p.data() + o, sizeof(x));
		return x;
	}
};

enum class Mode { Off, Probe, Roundtrip, Passthrough, Hlx };
std::atomic<int> g_upscaler {0};   // UpscalerKind, set by the settings (menu, file, KYTY_NATIVE_UPSCALER=hlx)
std::atomic<int> g_level {-1};     // -1 dynamic, else a level of the 128x72 grid (LevelSize; 16+ below the title's table)
std::atomic<int> g_preset {0};     // Preset
std::atomic<int> g_output_h {0};   // HLX output height (1440, 1800); 0 the title's own output
std::atomic<bool> g_output_kept_told {false}; // hlx_output_kept logged (once a run)
std::atomic<bool> g_full_missing {false};     // HLX FSR 4 Full asked for at start, its DLL missing: Lite runs (FallbackTick)
std::atomic<uint32_t> g_hlx_runs {0};         // the helper's backend from its layout reply (Wire::Runs; 0 unknown: G50)
std::mutex            g_hlx_runs_mutex;
std::string           g_hlx_runs_why;         // (g_hlx_runs_mutex) why not the backend asked for
std::atomic<int> g_sharpness {-1}; // FSR 3.1.4 (Kyty) RCAS sharpness in tenths (0 off .. 10); -1 what the title passes
std::atomic<bool> g_hlx_reset {true}; // the next HLX frame starts a new history (activation, resolution change)
// KYTY_NATIVE_UPSCALER: test modes (probe/roundtrip/passthrough) fix the mode; "hlx" only sets the initial choice.
Mode EnvMode() {
	static const Mode m = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER");
		if (v == nullptr) {
			return Mode::Off;
		}
		if (!std::strcmp(v, "probe")) return Mode::Probe;
		if (!std::strcmp(v, "roundtrip")) return Mode::Roundtrip;
		if (!std::strcmp(v, "passthrough")) return Mode::Passthrough;
		if (!std::strcmp(v, "hlx")) return Mode::Hlx;
		std::fprintf(stderr, "[native upscaler] unknown KYTY_NATIVE_UPSCALER=%s: off\n", v);
		return Mode::Off;
	}();
	return m;
}
Mode GetMode() {
	const Mode env = EnvMode();
	if (env == Mode::Probe || env == Mode::Roundtrip || env == Mode::Passthrough) {
		return env;
	}
	const int u = g_upscaler.load(std::memory_order_relaxed);
	// (FSR 3.1.4 (Kyty) is served through the same boundary as HLX: Mode::Hlx, an in-process server.)
	return u == static_cast<int>(UpscalerKind::Hlx) || u == static_cast<int>(UpscalerKind::HlxDlss) || u == static_cast<int>(UpscalerKind::Fsr3) ||
	               u == static_cast<int>(UpscalerKind::HlxFull)
	           ? Mode::Hlx
	           : Mode::Off;
}
// Last seen per frame, for the menu's status line.
std::atomic<uint32_t> g_last_render {0}, g_last_output {0}; // (w << 16) | h
std::atomic<float>    g_last_hlx_ms {0.0f};
std::mutex            g_up_note_mutex; // a message for the menu's status line (a refused or stopped upscaler)
std::string           g_up_note;
std::atomic<int>      g_server_state {0}; // 0 not started, 1 starting, 2 connected, -1 failed
const char* ModeName(Mode m) {
	switch (m) {
		case Mode::Probe: return "probe";
		case Mode::Roundtrip: return "roundtrip";
		case Mode::Passthrough: return "passthrough";
		case Mode::Hlx: return "hlx";
		default: return "off";
	}
}

void LogJson(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void LogJson(const char* fmt, ...) {
	static std::mutex m;
	static FILE*      f = [] {
        const char* p = std::getenv("KYTY_NATIVE_UPSCALER_LOG");
        return p != nullptr ? std::fopen(p, "a") : nullptr;
	}();
	char    buf[8192];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	std::lock_guard g(m);
	std::fprintf(stderr, "[native upscaler] %s\n", buf);
	if (f != nullptr) {
		std::fprintf(f, "%s\n", buf);
		std::fflush(f);
	}
}

double MonoSec() {
	timespec ts {};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

// ---- Title profile (upscaler/titleProfile.h) ------------------------------------------------------------------
using Profiles::Json;
using Profiles::JGet;
using Profiles::JStr;
using Profiles::TitleProfile;
// Without KYTY_UPSCALER_PROFILE only the title the built-in profile was made for gets it; any other title runs with
// no profile (no upscaler), instead of checking another title's addresses and logging its name.
// The upscaler scanner's store (KYTY_UPSCALER_PROFILE_DIR or KYTYPS5_UPSCALER_PROFILE_DIR, else
// ~/.config/KytyPS5-Native/upscaler-profiles) holds "<title>-<version>-<sha>.json" profiles, but only KYTY_UPSCALER_PROFILE
// selects one: a log line says when the running title has one there unselected. From David's 4ed7d8297 (ebowwa's PR #20).
static void NoteUnselectedProfile(const std::string& title_id) {
	if (title_id.empty()) return;
	const char* env = std::getenv("KYTY_UPSCALER_PROFILE_DIR");
	if (env == nullptr || env[0] == 0) env = std::getenv("KYTYPS5_UPSCALER_PROFILE_DIR");
	const char*       home = std::getenv("HOME");
	const std::string dir  = env != nullptr && env[0] != 0 ? std::string(env)
	                                                       : std::string(home != nullptr ? home : "/tmp") + "/.config/KytyPS5-Native/upscaler-profiles";
	DIR* d = opendir(dir.c_str());
	if (d == nullptr) return;
	while (const dirent* e = readdir(d)) {
		const std::string name = e->d_name;
		if (name.size() <= title_id.size() || name.compare(0, title_id.size(), title_id) != 0 || name[title_id.size()] != '-' ||
		    !name.ends_with(".json") || name.ends_with(".runtime.json") || name.ends_with(".calibration.json")) {
			continue;
		}
		LogJson("{\"event\":\"profile_available\",\"title\":\"%s\",\"path\":\"%s\",\"set\":\"KYTY_UPSCALER_PROFILE\"}", title_id.c_str(),
		        (dir + "/" + name).c_str());
		break;
	}
	closedir(d);
}
TitleProfile LoadProfile() {
	const char* path = std::getenv("KYTY_UPSCALER_PROFILE");
	if (path != nullptr && path[0] != 0) return Profiles::LoadProfileFile(path);
	std::string title_id;
	Loader::SystemContentParamSfoGetString("TITLE_ID", &title_id);
	NoteUnselectedProfile(title_id);
	if (title_id.empty() || title_id == "PPSA26344") return Profiles::BuiltinYotei();
	TitleProfile none;
	none.title = title_id + " (no profile)";
	none.why   = "no upscaler profile for this title";
	return none;
}

const TitleProfile& Prof() {
	static const TitleProfile p = [] {
		TitleProfile q = LoadProfile();
		LogJson("{\"event\":\"profile\",\"source\":\"%s\",\"title\":\"%s\",\"usable\":%d,\"returns\":%u,\"drs\":%d,\"why\":\"%s\"}",
		        q.builtin ? "builtin" : q.path.c_str(), q.title.c_str(), q.usable ? 1 : 0, q.return_count, q.drs ? 1 : 0, q.why.c_str());
		return q;
	}();
	return p;
}

// KYTY_UPSCALER_RR_COMPOSITE=1 (the title's env file; off by default): a Render resolution choice that the start-only
// backend wrote (renderModeTable.cpp, Demon's Souls 01.007.000: Fixed, every display mode) counts as a startup render
// preset for the profile's composite route. That title's TAA writes at its render size (render = output, 1920x1080 at
// fixed:1080, measured 2026-12-12), so HLX / FSR 3.1.4 (Kyty) placed at the TAA would upscale nothing; on the composite
// route they take the post-processed render-size scene at the final composite (upscale_composite) and write the
// composite's scene at the output size, as PPSA38500's startup presets do. Before this, only a KYTY_RENDER_PRESET_PATCH
// plan (taa_startup_presets) opened the route. The grid level of the written size (> 0), or -1; decided once, after the
// executable was patched (LoadSettings), and logged with the reason when it does not apply.
// The written sizes, decided once: the Performance mode's (or every mode's, Fixed) and, with Scale and
// KYTY_RENDER_SCALE_CINEMATIC=1, the Cinematic mode's own. A size counts when it is a level below 4K. Scale writes the
// Performance mode only without the Cinematic switch: before 2026-12-14 that kept the route off ("applies to one display
// mode only"), and the upscaler sat at the TAA, where this title writes at its render size (DLAA at the render size,
// then the game's own bicubic stretch to 4K). A frame of another size never takes the route: the TAA hand-off keeps the
// title's TAA and TakeComposite refuses the scene ("scene size"), so a mode whose size was not written keeps the game's path.
int LevelOfSize(int w, int h) {
	if (h <= 0 || h >= 2160 || (2160 - h) % 72 != 0) return -1;
	const int l = (2160 - h) / 72;
	return LevelSize(l).first == static_cast<uint32_t>(w) ? l : -1;
}
struct RrLevels {
	int first = -1, second = -1; // the Performance (every mode) level, the Cinematic level; -1 none
};
const RrLevels& RrCompositeLevels() {
	static const RrLevels levels = [] {
		RrLevels    r;
		const char* v = std::getenv("KYTY_UPSCALER_RR_COMPOSITE");
		if (v == nullptr || std::strcmp(v, "1") != 0) return r;
		const TitleProfile& P = Prof();
		const auto          i = Loader::RenderModeTable::State();
		const char*         why = "";
		if (!P.usable || !P.taa || P.taa_composite_hash == 0) {
			why = "the profile has no final composite";
		} else if (P.taa_startup_presets) {
			why = "a startup render preset plan decides the render size";
		} else if (i.status != 1 || i.height <= 0 || i.width <= 0) {
			why = "the render mode table wrote no render size at this start";
		} else {
			r.first  = LevelOfSize(i.width, i.height);
			r.second = i.cin_height > 0 ? LevelOfSize(i.cin_width, i.cin_height) : -1;
			if (r.first < 0 && r.second < 0) why = "the written size is not a level below 4K";
			else if (r.first < 0) why = "the Performance size is not a level below 4K (only the Cinematic one is used)";
			else if (i.cin_height > 0 && r.second < 0) why = "the Cinematic size is not a level below 4K (that mode keeps the game's path)";
			else if (!i.every_mode && i.cin_height <= 0) why = "Performance mode only (the Cinematic mode keeps the game's path)";
		}
		LogJson("{\"event\":\"rr_composite\",\"level\":%d,\"render\":[%d,%d],\"cinematic_level\":%d,\"cinematic\":[%d,%d],\"why\":\"%s\"}",
		        r.first, i.width, i.height, r.second, i.cin_width, i.cin_height, why);
		return r;
	}();
	return levels;
}
// The level the route works at now: the first written level that exists, then whichever written level the title's TAA
// was last seen rendering at (RrFollowSize, at the TAA hand-off). -1: the route is off. Bounded: only the two written
// levels, so a mode switch flips it once and restarts the helper at the new size.
std::atomic<int> g_rr_level {-2}; // -2 not decided yet
int RrCompositeLevel() {
	int l = g_rr_level.load(std::memory_order_acquire);
	if (l == -2) {
		const auto& r = RrCompositeLevels();
		l             = r.first > 0 ? r.first : r.second > 0 ? r.second : -1;
		int expect    = -2;
		if (!g_rr_level.compare_exchange_strong(expect, l)) l = expect;
	}
	return l;
}
// The render size is fixed for this start: a startup render preset plan, or the render mode table's (above).
bool StartupSized() {
	return Prof().taa_startup_presets || RrCompositeLevel() > 0;
}

// The title's final composite pass: the SDR one (upscale_composite) or its HDR one (upscale_composite.hdr). Which one
// runs is the title's choice (its own HDR setting), not only what videoOut told it: the pass that matched decides
// (g_composite_seen); before any did, what videoOut told the title (NoteTitleHdr). The HDR scene is scene-referred: no
// HUD-less frame is made from it (FidelityFX interpolates without one). HLX's colour flags follow the variant at its
// start (g_layout_hdr); a pass of the other variant restarts the helper once with the right ones.
std::atomic<bool> g_title_hdr {false};
std::atomic<int>  g_composite_seen {-1}; // -1 none matched yet, 0 SDR, 1 HDR
std::atomic<int>  g_layout_hdr {-1};     // the variant HLX's flags were sent for
// The PSSR context's output size the running helper was laid out for. Its own output image is smaller with Upscale to
// 1800p / 1440p, so QueuePssrHlx compares the packets with this, not with the helper's output region.
std::atomic<uint32_t> g_pssr_layout_out_w {0}, g_pssr_layout_out_h {0};
// (the PSSR route's spatial frames in a row: FallbackTick's notice) the time the run of them began (ms, 0: HLX runs)
// and the last reason.
std::atomic<int64_t>     g_pssr_spatial_since_ms {0};
std::atomic<const char*> g_pssr_spatial_reason {nullptr};
std::atomic<uint32_t> g_layout_flags {0}; // the creation flags the running helper got (KYTY_PPSA38500_TEMPORAL's camera convention)
bool CompositeHdr() {
	if (Prof().taa_composite_hash_hdr == 0) return false;
	const int seen = g_composite_seen.load(std::memory_order_relaxed);
	return seen >= 0 ? seen == 1 : g_title_hdr.load(std::memory_order_relaxed);
}
uint32_t CompositeSceneFormat() {
	return CompositeHdr() ? Prof().taa_composite_scene_format_hdr : Prof().taa_composite_scene_format;
}
bool CompositeLdr() {
	return CompositeHdr() ? Prof().taa_composite_ldr_hdr : Prof().taa_composite_ldr;
}

// ---- Kyty-owned GPU memory: code + descriptor tables (uncached) and linear staging (cached) ------
struct KfdBuffer {
	uint32_t handle = 0;
	int      fd     = -1;
	uint64_t va = 0, kfd = 0, size = 0;
	uint8_t* cpu = nullptr;
	bool     Create(uint64_t bytes, bool uncached) {
		auto* gem = Libs::LibKernel::Memory::GetGemBacking();
		if (gem == nullptr || !gem->CreateKfdBuffer(bytes, uncached, &handle, &fd, &va, &kfd)) {
			return false;
		}
		size = bytes;
		void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (p == MAP_FAILED) {
			LogJson("{\"event\":\"error\",\"what\":\"mmap staging\",\"errno\":%d}", errno);
			return false;
		}
		cpu = static_cast<uint8_t*>(p);
		return true;
	}
	void Sync(bool start, bool read) const {
		dma_buf_sync s {};
		s.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | (read ? DMA_BUF_SYNC_READ : DMA_BUF_SYNC_RW);
		ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
	}
};

constexpr uint32_t kSlots        = 64; // in-flight boundaries (each holds its frame: one at a time in practice)
constexpr uint32_t kTablesPerSlot = 10;
constexpr uint64_t kCodePack     = 0x0000;
constexpr uint64_t kCodeUnpack   = 0x0100;
constexpr uint64_t kCodePackRg   = 0x0200; // two-channel 16-bit float (pack_rg16f.s)
constexpr uint64_t kCodeUnpackA0 = 0x0300; // unpack writing alpha 0 (unpack_rgb0.s)
constexpr uint64_t kCodeCopy4    = 0x0400; // image -> image (copy*.s): HLX mode, both sides through T#s
constexpr uint64_t kCodeCopy2    = 0x0500;
constexpr uint64_t kCodeCopy1    = 0x0600;
constexpr uint64_t kCodeCopy4A0  = 0x0700;
constexpr uint64_t kCodeFgGuides = 0x0800; // frame generation guides, reduced (fg_guides.s; up to 0x800 bytes)
constexpr uint64_t kTables       = 0x1000; // kSlots * kTablesPerSlot * 64 bytes
constexpr uint64_t kFlags        = 0x10000; // one dword per slot: 1 = run the unpack
constexpr uint64_t kFailFlags    = kFlags + 0x100;
constexpr uint64_t kStamps       = 0x10400; // KYTY_NATIVE_UPSCALER_STALL: two GPU clocks per slot (16 bytes)
constexpr uint64_t kRefDone      = 0x10800; // KYTY_HLX_DEFER_FREE: per ring (graphics, compute) the last boundary id whose HLX reads ended,
                                            // then per ring the last TAA invocation whose early copies ended (four dwords)
constexpr uint64_t kCodeScale4A0 = 0x11000;
constexpr uint64_t kCodeClear1   = 0x12000; // clear1.s: HLX's reactive / composition masks for titles without them (TAA)
constexpr uint64_t kCodeCopy4Scale = 0x12100; // copy4_scale.s: HLX output x the TAA's exposure into the title's output
constexpr uint64_t kCodeFgHudless = 0x12200;  // fg_hudless.s: frame generation's HUD-less frame at the UI composite
constexpr uint64_t kHudlessTables = 0x12400;  // its tables: one 64-byte table per HUD-less slot
constexpr uint64_t kCompositeTables = 0x12800; // kSlots private {root pointers, scene/UI composite globals}, 128 bytes each
constexpr uint64_t kPassthroughTables = 0x14800; // render-sized TAA exposure copies, separate from the final composite
constexpr uint64_t kCodeCopy4A1 = 0x17000;
constexpr uint64_t kCodeCopy1Rz = 0x17100;      // copy1_rz.s: linear view depth -> reversed-Z (taa depth_linear)
constexpr uint64_t kCodeDespeckle4 = 0x17200;   // despeckle4.s: the composite route's colour copy with a 3x3 neighbour clamp
constexpr uint64_t kCodeGlintTaa = 0x17800;     // despeckle4gs.s: the route's TAA stand-in (copy4_scale) with KYTY_HLX_GLINT_RANK's clamp (up to 0x800 bytes)
constexpr uint64_t kCodeDespeckle4G = 0x17400;  // despeckle4g.s: as despeckle4, capped at the second brightest neighbour (up to 0x400 bytes)
constexpr uint64_t kCodeCalLuma = 0x16800;      // cal_luma.s: TAA calibration luminance planes (taa_static_v1)
constexpr uint64_t kCalTables   = 0x16A00;      // its tables: two 64-byte tables per frame generation guide set
bool StallWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_NATIVE_UPSCALER_STALL");
		return e != nullptr && e[0] == '1';
	}();
	return v;
}
 // HLX output -> the title's output at another size (scale4_a0.s; up to 0x1000 bytes)
constexpr uint64_t kTransparentUi = 0x18000; // linear 32x32 RGBA16F; Astro UI alpha is transmittance
// upscale_composite table_bicubic_v1 (the open-world title): kSlots private {table (64 bytes), constants (256 bytes)}, 320 bytes each
constexpr uint64_t kCompositeWideTables = 0x1A000;
constexpr uint64_t kCompositeWideBytes  = 320;
// (KYTY_NATIVE_PSSR=linear) scale4_a0 tables for the spatial write: a ring of kPssrTableCount, 128 bytes each (the
// translator runs at most a few frames ahead).
constexpr uint64_t kPssrTables     = 0x20000;
constexpr uint32_t kPssrTableCount = 32;
// (KYTY_NATIVE_PSSR=hlx-hdr, KYTY_PSSR_CB_SIL) pssr_pack.s, the route's colour copy with its opt-in repairs, and its
// tables: one 128-byte table per slot {colour T#, HLX colour T#, depth T#, exposure T#} (kept with the slot until its
// retire point, as the slot's own tables).
constexpr uint64_t kCodePssrPack   = 0x21000; // (up to 0x800 bytes)
constexpr uint64_t kPssrPackTables = 0x21800;
// (KYTY_PSSR_TONEMAP_BRIDGE) pssr_tm_unpack_a0.s, the inverse of pssr_pack.s's exposure compression into the title's
// output; per slot the exposure the frame was compressed with (16 bytes, pack.s from the exposure image) and 192 bytes
// of tables: the unpack's {HLX output T#, title output T#, exposure T#} at +0, that exposure copy's table at +128.
constexpr uint64_t kCodePssrTmUnpackA0  = 0x23800; // (up to 0x200 bytes)
constexpr uint64_t kPssrExposureSamples = 0x23A00;
constexpr uint64_t kPssrTmTables        = 0x24000;
constexpr uint64_t kPssrTmTableBytes    = 192;
// taa.motion_vectors ue4_velocity_depth_v1: mv_ue4.s (up to 0x200 bytes) and its tables, one per slot (motionReconstruct.h)
constexpr uint64_t kCodeMvUe4 = 0x27000;
constexpr uint64_t kMvTables  = 0x27200;
constexpr uint64_t kControlSize  = 0x2A000;
static_assert(kPssrTables + kPssrTableCount * 128u <= kCodePssrPack && kPssrPackTables + kSlots * 128u <= kCodePssrTmUnpackA0 &&
              kPssrExposureSamples + kSlots * 16u <= kPssrTmTables && kPssrTmTables + kSlots * kPssrTmTableBytes <= kCodeMvUe4);
static_assert(kMvTables + kSlots * MotionReconstruct::kTableBytes <= kControlSize);
// (KYTY_PPSA38500_TEMPORAL) The early reactive-mask copy: one 64-byte table per slot, after the composite tables.
constexpr uint64_t kEarlyMaskTables = 0x1F000;
static_assert(kCompositeWideTables + kSlots * kCompositeWideBytes <= kEarlyMaskTables && kEarlyMaskTables + kSlots * 64u <= kControlSize);
// (2026-11-28) Early guides: the TAA pass's depth/motion copies into HLX's regions, two 64-byte tables per slot.
constexpr uint64_t kEarlyTables  = 0xB000;
static_assert(kTables + kSlots * kTablesPerSlot * 64u <= kEarlyTables && kEarlyTables + kSlots * 128u <= kFlags);

struct Region {
	uint64_t offset = 0, bytes = 0;
	uint32_t w = 0, h = 0, bpp = 0, pitch = 0, format = 0; // capacity; pitch in elements, 256-byte rows
};

struct Device {
	std::atomic<int>       state {0}; // 0 none, 1 allocating (own thread), 2 ready, -1 failed
	bool                   ok = false;
	KfdBuffer              control, staging;
	std::array<Region, kResCount> region {}; // by Res; kExposure unused
	std::array<ShaderTextureResource, kResCount> hlx {}; // HLX mode: the server's shared textures, by Res
	uint64_t               staging_need = 0;
} g_dev;

alignas(64) uint32_t g_gates[kSlots] {};
std::atomic<bool> g_hlx_healthy {true}; // cleared by the first failed HLX frame: FSR3 runs again from then on

std::mutex                            g_mutex;
std::map<uint64_t, Snapshot>          g_building;
std::deque<std::shared_ptr<Snapshot>> g_pending;
std::map<uint64_t, std::shared_ptr<Snapshot>> g_inflight;
// (KYTY_NATIVE_PSSR=hlx-hdr) A PSSR boundary's unpack reads the helper's output after the gate: its slot's tables and the
// helper's imports stay until its retire point passes (OutputComplete). Per slot the id of the HLX boundary or of the
// spatial write still reading. Under g_mutex.
std::array<uint64_t, kSlots> g_pssr_readers {}, g_pssr_spatial {};
// (KYTY_PSSR_TONEMAP_BRIDGE) Per slot whether its HLX boundary went through the bridge (its exposure is in
// kPssrExposureSamples), and the exposure of the last bridged frame that retired. Under g_mutex.
std::array<bool, kSlots> g_pssr_slot_tm {};
float                    g_pssr_last_exposure = 0.0f;
uint64_t                 g_pssr_exposure_resets = 0;
uint64_t                              g_sequence = 0;

uint32_t BytesPerElement(uint32_t format) {
	switch (format) {
		case 1: return 1;  // 8_UNORM
		case 13: return 2; // 16_FLOAT (Marvel's Wolverine's TAA depth)
		case 22: return 4; // 32_FLOAT
		case 29: return 4; // 16_16_FLOAT
		case 36: return 4; // 11_11_10_FLOAT (HLX: R11G11B10_FLOAT; Marvel's Wolverine's scene colour)
		case 50: return 4; // 2_10_10_10_UNORM (the open-world title's display-referred composite scene; copy4 converts it into an RGBA16F region)
		case 71: return 8; // 16_16_16_16_FLOAT
		default: return 0; // deliberately narrow: each additional encoding needs its own check
	}
}
// A 2D colour view of the whole first level, whatever its format: for an input a shader of ours loads through the
// title's own T# and converts (taa.motion_reconstruction's velocity, mv_ue4.s), so no byte copy depends on the format.
bool Plain2DShape(const ShaderTextureResource& t) {
	return t.Type() == Prospero::ImageType::kColor2D && t.BaseLevel() == 0 && t.Depth() == 0 && t.BaseArray5() == 0 &&
	       t.Width5() + 1u >= 32 && t.Height5() + 1u >= 18;
}
bool Plain2D(const ShaderTextureResource& t) {
	return Plain2DShape(t) && BytesPerElement(static_cast<uint32_t>(t.Format())) != 0;
}

// ---- HLX server (helper/hlx_server.cpp) or the in-process FSR 3.1 server (nativeFsr3.cpp): upscaler/hlxWire.h ----
using Wire::kDoneMagic;
using Wire::kFrameMagic;
using Wire::kLayoutMagic;
using Wire::WireDone;
using Wire::WireFrame;
using Wire::WireLayout;
using Wire::WireLayoutReply;
constexpr unsigned kHlxOrder[6] = {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}; // (Wire::Region order)
static_assert(Wire::kRegions == 6);
int g_hlx = -1; // connected socket
// ---- HLX pipelining (dmorazasanchez's; upscaler/hlxWire.h): each switch off unless set to 1 ----------------------
// KYTY_HLX_PRERECORD: when the title's translator reaches a gated boundary, the helper records the frame's command list
// (kPrepMagic) while the GPU still renders up to it; at the boundary a WireGo submits it. dmorazasanchez's default is on;
// here off. Only once a note (WireSubmitted) showed the helper takes it (g_prep_ok; the request for notes goes with it).
// KYTY_HLX_EARLY_RELEASE: at the helper's note the boundary's rest goes to the GPU at once, its CS waiting in the kernel
// for the helper's job (the fence on the shared output image, DMA_BUF_IOCTL_EXPORT_SYNC_FILE), instead of after Done.
// KYTY_HLX_EARLY_START: the fence of the title's CS holding the boundary goes to the helper (kGoFenceMagic), which
// submits the prepared job at once, waiting for it on the GPU (needs KYTY_HLX_PRERECORD: only a prepared job starts so).
// KYTY_HLX_END_AT_BOUNDARY (with EARLY_START, nativeShadow.cpp): the stream chain ends right after a gated boundary.
// KYTY_HLX_RT: the hand-off worker runs SCHED_FIFO 15 (the helper's Vulkan route reads the same variable).
bool HlxEnvOn(const char* name) {
	const char* v = std::getenv(name);
	return v != nullptr && v[0] == '1';
}
bool HlxPrerecordWanted() {
	static const bool on = HlxEnvOn("KYTY_HLX_PRERECORD");
	return on;
}
bool EarlyStartOn() {
	static const bool on = HlxEnvOn("KYTY_HLX_EARLY_START");
	return on;
}
bool EarlyReleaseWanted() {
	static const bool on = HlxEnvOn("KYTY_HLX_EARLY_RELEASE");
	return on;
}
int               g_hlx_out_fd = -1;        // KYTY_HLX_EARLY_RELEASE: a dup of the output image's dma-buf; -1 when off
std::atomic<bool> g_early_ok {true};        // cleared for the session when early release does not work here
std::atomic<bool> g_prep_ok {false};        // the connected helper sent a WireSubmitted note (takes kPrepMagic, WireGo)
std::atomic<bool> g_start_ok {false};       // and its notes say it takes kGoFenceMagic (status bit 1)
uint64_t          g_early_released = 0, g_early_checked = 0, g_early_suspect = 0, g_early_failed = 0, g_early_started = 0;
// The helper's lifecycle. A switch between HLX networks restarts it (freed memory is not given back inside it:
// vkd3d pools and the networks keep it), a switch to the title's FSR3 or an HLX failure stops it: it never holds
// two networks, and nothing when HLX is not in use.
Common::ChildLauncher::Child g_hlx_child; // the helper's process, when this Kyty started it
std::atomic<int>      g_hlx_kind {0};             // the upscaler (UpscalerKind) the helper was started for; the choice may be another by now
std::vector<uint64_t> g_hlx_imports;              // KFD handles of the imported shared textures
// KYTY_HLX_DEFER_FREE=1: a stopped helper's imports wait here until the GPU has passed the last boundary (and composite
// draw) that reads them; the translator's RELEASE_MEM writes kRefDone. Bounded: at most kDeferredMax sets, each at most
// kDeferredMaxSec old; past either, or before a new helper imports at the same addresses, the oldest is freed anyway.
struct DeferredImports {
	std::vector<uint64_t> handles;
	uint32_t              ref[4] {}; // the last reader per ring (graphics, compute), then the last early copies per ring, when the helper stopped; 0: none
	double                since = 0;
};
constexpr size_t             kDeferredMax    = 2;
constexpr double             kDeferredMaxSec = 10.0;
std::mutex                   g_deferred_mutex;
std::vector<DeferredImports> g_deferred;
std::atomic<uint32_t>        g_ref_last[4] {}; // the latest boundary id the translator marked, per ring; [2], [3]: the latest early copies
bool                         DeferFreeOn();
void                         ReapDeferredHlx(double wait_s);
std::atomic<int>      g_hlx_backend {-1};         // the network the running helper serves (-1: none yet)
std::atomic<bool>     g_hlx_retire {false};       // stop the helper once no HLX frame is in flight (asked for with RequestHlxStop)
void                  RequestHlxStop();
std::atomic<int>      g_hlx_spawned_full {-1};    // the running helper was given HLX FSR 4 Full's DLL (1) or HLX FSR 4's (0)
std::atomic<double>   g_hlx_last_release {0.0};   // when the last HLX boundary was released (its unpack follows)
std::atomic<int64_t>  g_hlx_spawn_time {0};       // when SpawnHlxServer started the running helper (time(), 0: not by us)

// HLX FSR 4's running shader set when HelixSR's skip list made it leave out one it tries first (HlxSkip::Note, e.g.
// "tier 1 (skip list)": PPSA38500 10.4 instead of 5.0 ms a frame), for the menu's status line. Read from HLX_FSR.log next to
// the DLL once per helper start, right after the layout reply (the context exists then, and the log's line with it);
// a log not yet written for this start (older than the spawn) or without a running tier is looked at again from Status()
// at most every 3 s, kHlxTierTries times in all. Cleared when the helper stops. Never on the frame path.
constexpr int kHlxTierTries = 10;
std::mutex    g_hlx_tier_mutex;
std::string   g_hlx_tier_note;      // empty: tier 0, no skip list, or not known
int           g_hlx_tier_tries = 0; // reads left for this helper start
double        g_hlx_tier_next  = 0.0;
// Caller holds g_hlx_tier_mutex.
void HlxTierRead() {
	g_hlx_tier_tries = std::max(g_hlx_tier_tries - 1, 0);
	g_hlx_tier_next  = MonoSec() + 3.0;
	const char* home = std::getenv("KYTY_HLX_HOME");
	if (home == nullptr) {
		g_hlx_tier_tries = 0;
		return;
	}
	const std::string path = std::string(home) + "/dlls/hlx/HLX_FSR.log";
	struct stat       st {};
	if (stat(path.c_str(), &st) != 0 || static_cast<int64_t>(st.st_mtime) < g_hlx_spawn_time.load()) {
		return; // none yet, or a previous load's
	}
	const HlxSkip::LogFacts f = HlxSkip::Parse(HlxSkip::ReadTail(path.c_str()));
	if (f.active_tier < 0) {
		return;
	}
	g_hlx_tier_tries = 0;
	g_hlx_tier_note  = HlxSkip::Note(f);
	std::string set, skipped;
	for (char c: f.active_set.substr(0, 64)) set += (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' || c == '.') ? c : '?';
	for (int t: f.skipped) skipped += (skipped.empty() ? "" : ",") + std::to_string(t);
	LogJson("{\"event\":\"hlx_tier\",\"tier\":%d,\"set\":\"%s\",\"skip_list\":[%s]}", f.active_tier, set.c_str(), skipped.c_str());
}
void HlxTierStart() { // a helper serving HLX FSR 4 is connected
	std::lock_guard lock(g_hlx_tier_mutex);
	g_hlx_tier_note.clear();
	g_hlx_tier_tries = kHlxTierTries;
	HlxTierRead();
}
void HlxTierStop() {
	std::lock_guard lock(g_hlx_tier_mutex);
	g_hlx_tier_note.clear();
	g_hlx_tier_tries = 0;
}
std::string HlxTierNote() { // from Status() (the menu), never per frame
	std::lock_guard lock(g_hlx_tier_mutex);
	if (g_hlx_tier_tries > 0 && MonoSec() >= g_hlx_tier_next) {
		HlxTierRead();
	}
	return g_hlx_tier_note;
}

// KYTY_UPSCALER_FIT=1 (default off; upscaler memory diet, upscaler-memory-diet.md): the six shared textures, and with
// them every server's context (all three size theirs from the layout), take the job's extents instead of
// max(extent, output, 3840x2160): inputs the title's own render target (a dynamic-resolution title moves its viewport
// inside it), the output its output target. Measured, no game (native_fsr3_bench, 2026-12-12): FSR 3.1.4 (Kyty)
// 706 -> 334 MiB, HLX FSR 4 677 -> 477 MiB for Demon's Souls' 2560x1440 job.
// A later frame larger than the layout keeps the title's own output (as without the switch) and is counted; after
// kFitMisses consecutive ones the server is retired (TeardownHlx frees everything first) and the next invocation sets
// it up again at max(old, needed), rounded up to the 128x72 grid. Grows only, never shrinks; after kFitMaxGrows grows the
// next one takes the layout the switch replaces, so the worst case is today's memory.
bool FitOn() {
	static const bool on = HlxEnvOn("KYTY_UPSCALER_FIT");
	return on;
}
constexpr int         kFitMisses = 8, kFitMaxGrows = 2;
std::atomic<uint32_t> g_fit_need_in {0};   // (w << 16) | h: the input capacity a grow asks for (0: none)
std::atomic<uint32_t> g_fit_need_out {0};  // the same for the output
std::atomic<int>      g_fit_misses {0};    // consecutive invocations a too-small layout kept the title's output
std::atomic<int>      g_fit_grows {0};     // grows requested this session
std::atomic<bool>     g_fit_full {false};  // past kFitMaxGrows: the layout without the switch
std::atomic<bool>     g_fit_out_extent {false}; // the output region took the output target's extent (no output setting)
uint32_t FitRound(uint32_t v, uint32_t step) {
	return std::min<uint32_t>(8192, (v + step - 1) / step * step);
}
void FitRaise(std::atomic<uint32_t>& need, uint32_t w, uint32_t h) {
	uint32_t old = need.load();
	for (;;) {
		const uint32_t nw = std::max(old >> 16u, FitRound(w, 128)), nh = std::max(old & 0xffffu, FitRound(h, 72));
		const uint32_t v  = (nw << 16u) | nh;
		if (v == old || need.compare_exchange_weak(old, v)) return;
	}
}
void FitFitted() {
	if (FitOn()) g_fit_misses.store(0, std::memory_order_relaxed);
}
long MemAvailableMiB(); // (below)
// A frame the layout is too small for: `w`x`h` is what the region would need (`output`: the output region).
void FitMisfit(bool output, uint32_t w, uint32_t h, uint32_t have_w, uint32_t have_h) {
	if (!FitOn() || g_fit_full.load() || g_hlx_retire.load()) return;
	FitRaise(output ? g_fit_need_out : g_fit_need_in, w, h);
	if (g_fit_misses.fetch_add(1) + 1 < kFitMisses) return;
	g_fit_misses.store(0);
	const int grows = g_fit_grows.fetch_add(1) + 1;
	if (grows > kFitMaxGrows) g_fit_full.store(true);
	LogJson("{\"event\":\"upscaler_fit_grow\",\"region\":\"%s\",\"need\":[%u,%u],\"had\":[%u,%u],\"grow\":%d,\"full_layout\":%d,"
	        "\"available_mib\":%ld}",
	        output ? "output" : "inputs", w, h, have_w, have_h, grows, g_fit_full.load() ? 1 : 0, MemAvailableMiB());
	RequestHlxStop(); // TeardownHlx between frames; the next invocation runs InitDevice with the new needs
}

// Maps one of the server's shared textures (a DMA-BUF of RADV's) into this process's GPU VM through
// KFD, far above Kyty's own KFD allocations, and builds its T# from the image descriptor RADV keeps in
// the BO's metadata (ac_surface_compute_umd_metadata: [0] version, [1] vendor/device, [2..9] the
// descriptor with the base address cleared). Refuses anything compressed or not a plain 2D image.
int KfdFd() {
	static const int kfd = open("/dev/kfd", O_RDWR | O_CLOEXEC); // the same KFD process as GemBacking's fd
	return kfd;
}
bool ImportTexture(int fd, uint64_t va, uint64_t size, uint32_t format, uint32_t w, uint32_t h, ShaderTextureResource* out) {
	auto*     gem = Libs::LibKernel::Memory::GetGemBacking();
	const int kfd = KfdFd();
	if (gem == nullptr || kfd < 0) {
		return false;
	}
	drm_prime_handle ph {};
	ph.fd = fd;
	if (ioctl(gem->DrmFd(), DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"prime import\",\"errno\":%d}", errno);
		return false;
	}
	drm_amdgpu_gem_metadata md {};
	md.handle = ph.handle;
	md.op     = AMDGPU_GEM_METADATA_OP_GET_METADATA;
	const int mr = ioctl(gem->DrmFd(), DRM_IOCTL_AMDGPU_GEM_METADATA, &md);
	drm_gem_close gc {};
	gc.handle = ph.handle;
	ioctl(gem->DrmFd(), DRM_IOCTL_GEM_CLOSE, &gc);
	if (mr != 0 || md.data.data_size_bytes < 40 || (md.data.data[0] != 1 && md.data.data[0] != 2) || (md.data.data[1] & 0xffffu) != 0x13fe) {
		LogJson("{\"event\":\"error\",\"what\":\"radv metadata\",\"bytes\":%u}", md.data.data_size_bytes);
		return false;
	}
	ShaderTextureResource t {};
	std::memcpy(t.fields, &md.data.data[2], 32);
	if (static_cast<uint32_t>(t.Format()) != format || t.Width5() + 1u != w || t.Height5() + 1u != h ||
	    t.Type() != Prospero::ImageType::kColor2D || t.MetaCompress() || t.LastLevel() != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"radv descriptor mismatch\",\"format\":%u,\"size\":[%u,%u],\"compress\":%d}",
		        static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u, t.MetaCompress() ? 1 : 0);
		return false;
	}
	kfd_ioctl_import_dmabuf_args a {};
	a.va_addr   = va;
	a.gpu_id    = gem->KfdGpuId();
	a.dmabuf_fd = static_cast<uint32_t>(fd);
	if (ioctl(kfd, AMDKFD_IOC_IMPORT_DMABUF, &a) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"kfd import dmabuf\",\"errno\":%d}", errno);
		return false;
	}
	uint32_t                         gpu = gem->KfdGpuId();
	kfd_ioctl_map_memory_to_gpu_args m {};
	m.handle               = a.handle;
	m.device_ids_array_ptr = reinterpret_cast<uintptr_t>(&gpu);
	m.n_devices            = 1;
	if (ioctl(kfd, AMDKFD_IOC_MAP_MEMORY_TO_GPU, &m) != 0) {
		LogJson("{\"event\":\"error\",\"what\":\"kfd map imported\",\"errno\":%d}", errno);
		kfd_ioctl_free_memory_of_gpu_args fr {};
		fr.handle = a.handle;
		ioctl(kfd, AMDKFD_IOC_FREE_MEMORY_OF_GPU, &fr);
		return false;
	}
	g_hlx_imports.push_back(a.handle);
	t.fields[0] = static_cast<uint32_t>(va >> 8u);
	t.fields[1] = (t.fields[1] & ~0xffu) | static_cast<uint32_t>((va >> 40u) & 0xffu);
	*out        = t;
	LogJson("{\"event\":\"hlx_texture\",\"va\":\"0x%llx\",\"bytes\":%llu,\"format\":%u,\"size\":[%u,%u],\"tile\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
	        static_cast<unsigned long long>(va), static_cast<unsigned long long>(size), format, w, h, static_cast<unsigned>(t.TileMode()),
	        t.fields[0], t.fields[1], t.fields[2], t.fields[3], t.fields[4], t.fields[5], t.fields[6], t.fields[7]);
	return true;
}

// Starts helper/hlx_server.exe.so under the validated Proton 11.0 runtime (the server checks its Wine version
// itself). Paths: KYTY_HLX_HOME (the experiment directory: helper/, dlls/hlx/, wine-prefix/, cache/) and
// KYTY_HLX_PROTON. The server exits when this process closes the socket.
// HLX DLSS's network is built on each PC (kytyps5-setup-helix-dlss.sh, HelixSR's own setup from NVIDIA's DLL): until
// then dlls/hlx-dlss/helixsr.dll is missing and the helper cannot load it.
static bool HlxDlssMissing() {
	const char* home = std::getenv("KYTY_HLX_HOME");
	return home != nullptr && access((std::string(home) + "/dlls/hlx-dlss/helixsr.dll").c_str(), R_OK) != 0;
}
// HLX FSR 4 Full: the DLL and its hlx_fsr4.ini (DeepReuse) that kytyps5-run.sh unpacks from the HelixSR release's
// HelixSR Scaler folder into dlls/hlx-full/ (a release without it: no such DLL, the upscaler is not offered). The
// DLL reads the ini and writes HLX_FSR.log next to itself. Checked once a run (the run script unpacks before the game).
static bool HlxFullMissing() {
	static const bool missing = [] {
		const char* home = std::getenv("KYTY_HLX_HOME");
		return home == nullptr || access((std::string(home) + "/dlls/hlx-full/amd_fidelityfx_upscaler_dx12.dll").c_str(), R_OK) != 0;
	}();
	return missing;
}

// The run script sets the helper up and names both; without them there is no helper to start.
static bool HlxNotSetUp() {
	if (std::getenv("KYTY_HLX_SOCKET") != nullptr) return false; // (a helper somebody else has started)
	return std::getenv("KYTY_HLX_HOME") == nullptr || std::getenv("KYTY_HLX_PROTON") == nullptr;
}
std::string SpawnHlxServer(UpscalerKind up) {
	const char* home   = std::getenv("KYTY_HLX_HOME");
	const char* proton = std::getenv("KYTY_HLX_PROTON");
	if (HlxNotSetUp()) {
		LogJson("{\"event\":\"hlx_start_failed\",\"why\":\"not_set_up\",\"home\":%d,\"proton\":%d}", home != nullptr ? 1 : 0, proton != nullptr ? 1 : 0);
		return {};
	}
	const std::string h = home;
	const std::string w = std::string(proton) + "/bin/wine";
	const char*       run  = std::getenv("XDG_RUNTIME_DIR");
	const std::string sock = std::string(run != nullptr ? run : "/tmp") + "/kyty-hlx-" + std::to_string(getpid()) + ".sock";
	// HLX FSR 4 Full: the same helper and FidelityFX calls, its own DLL (a switch between the two restarts the helper,
	// as between any two networks: ApplySettings, Decide).
	const bool        full = up == UpscalerKind::HlxFull;
	std::string       dll  = "Z:" + h + (full ? "/dlls/hlx-full/amd_fidelityfx_upscaler_dx12.dll" : "/dlls/hlx/amd_fidelityfx_upscaler_dx12.dll");
	for (char& c: dll) {
		if (c == '/') c = '\\';
	}
	std::vector<std::string> env;
	for (char** e = environ; *e != nullptr; e++) {
		if (std::strncmp(*e, "WINE", 4) != 0 && std::strncmp(*e, "KYTY_HLX_SOCKET=", 16) != 0 && std::strncmp(*e, "KYTY_UPSCALER=", 14) != 0) {
			env.emplace_back(*e);
		}
	}
	// The upscaler this helper is started for: it picks its Vulkan or D3D12 route by it (hlx_vulkan.cpp). Kyty's own variable is
	// the one the game started with.
	env.push_back(std::string("KYTY_UPSCALER=") + HelperPolicy::HelperName(up));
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
	g_hlx_spawn_time.store(static_cast<int64_t>(std::time(nullptr))); // (HlxTierRead: HLX_FSR.log of this load only)
	const int r   = Common::ChildLauncher::Spawn(start, &g_hlx_child);
	const int pid = g_hlx_child.pid;
	g_hlx_spawned_full.store(r == 0 ? (full ? 1 : 0) : -1);
	LogJson("{\"event\":\"hlx_spawn\",\"status\":%d,\"pid\":%d,\"socket\":\"%s\",\"log\":\"%s\",\"fsr4_dll\":\"%s\"}", r, pid, sock.c_str(),
	        log.c_str(), full ? "hlx-full" : "hlx");
	return r == 0 ? sock : std::string();
}

void FreeImports(const std::vector<uint64_t>& handles);

// The helper's answer to the layout: it makes its D3D12 or Vulkan device and the shared images first; the network itself is
// built at the first frame (hlx_first_frame). dmorazasanchez waits 20 or 40 s; hlx_connected says what is normal here.
constexpr int kLayoutReplyLimitSec = 40;
// From the start of the process until it takes the connection: 0.4 s from a shell on the BC-250.
constexpr double kConnectLimitSec = 40.0;

bool ConnectHlx(uint64_t total, uint32_t pssr_flags) {
	g_server_state = 1;
	const double t_start    = MonoSec();
	const auto   kind       = static_cast<UpscalerKind>(g_upscaler.load()); // (once: the choice may change during the start)
	const bool   in_process = kind == UpscalerKind::Fsr3;
	g_hlx_kind.store(static_cast<int>(kind));
	int s          = -1;
	auto cleanup   = [&]() {
		if (s >= 0) {
			close(s);
			s = -1;
		}
		if (g_hlx_out_fd >= 0) {
			close(g_hlx_out_fd);
			g_hlx_out_fd = -1;
		}
		if (!g_hlx_imports.empty()) {
			FreeImports(g_hlx_imports);
			g_hlx_imports.clear();
		}
		g_dev.hlx = {};
		g_hlx_spawned_full.store(-1); // (no helper: Decide compares the DLL of a running one only)
		if (in_process) {
			Fsr3::Join(5.0);
		}
		if (!Common::ChildLauncher::Exited(g_hlx_child, 0) && !Common::ChildLauncher::Kill(g_hlx_child, 2000)) {
			LogJson("{\"event\":\"error\",\"what\":\"the helper does not end after SIGKILL\"}");
		}
	};
	struct Result {
		bool ok = false;
		~Result() { g_server_state = ok ? 2 : -1; }
	} result;
	int  st     = 0; // the helper's wait status, once it has ended during the start
	bool exited = false;
	auto failed = [&](const char* why, int err) { // (before the layout reply; that and the import have their own line below)
		LogJson("{\"event\":\"hlx_start_failed\",\"why\":\"%s\",\"errno\":%d,\"exited\":%d,\"exit_code\":%d,\"signal\":%d,\"ms\":%.0f}", why, err, exited ? 1 : 0,
		        exited && WIFEXITED(st) ? WEXITSTATUS(st) : -1, exited && WIFSIGNALED(st) ? WTERMSIG(st) : 0, (MonoSec() - t_start) * 1e3);
		cleanup();
		return false;
	};
	if (in_process) {
		// FSR 3.1.4 (Kyty): the in-process server, the same protocol over a socketpair.
		s = Fsr3::Start([](const char* line) { LogJson("%s", line); });
		if (s < 0) return failed("fsr3_start", errno);
	} else {
		std::string spawned;
		const char* path = std::getenv("KYTY_HLX_SOCKET"); // a server started by the launcher
		const bool  ours = path == nullptr;
		g_hlx_spawn_time.store(0); // (SpawnHlxServer sets it for its own)
		if (ours) {
			spawned = SpawnHlxServer(kind);
			if (spawned.empty()) {
				return false;
			}
			path = spawned.c_str();
		}
		s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		sockaddr_un addr {};
		addr.sun_family = AF_UNIX;
		std::strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
		bool ok  = false;
		int  err = 0;
		const double until = MonoSec() + kConnectLimitSec;
		while (!ok && !exited && MonoSec() < until) { // the server may still be starting (Wine, vkd3d, HLX context)
			ok = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
			if (ok) break;
			err = errno;
			if (ours) { // (the process is the server itself, hlx_connected's "process": once it has ended nobody will answer)
				exited = Common::ChildLauncher::Exited(g_hlx_child, 50, &st);
			} else {
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}
		}
		if (!ok) return failed(exited ? "exited" : "connect_timeout", err);
	}
	WireLayout l {};
	l.magic = kLayoutMagic;
	l.count = 6;
	l.total = total;
	// HDR, depth inverted, infinite far, dynamic resolution. No auto exposure: the title's FSR3 reads its default exposure
	// (FidelityFX's 1x1 R32G32 "DefaultExposure", 0 = exposure 1; its accumulate binding, handle 18, held 0 through two minutes
	// of play, logs/yotei-off-C2WzrB) with the title's own pre-exposure; auto exposure would bind the per-frame FRAME_INFO.
	// (HDR, inverted and infinite depth are not verified from the title's context flags.)
	l.flags = 0x1u | 0x8u | 0x10u | 0x40u;
	if (Prof().taa && Prof().taa_hlx_flags != 0) l.flags = Prof().taa_hlx_flags; // (the TAA title's depth / HDR conventions)
	CalibratedHlxFlags(&l.flags); // (a calibrated static TAA: its measured depth convention)
	g_layout_hdr.store(CompositeHdr() ? 1 : 0);
	if (Ppsa38500TemporalWanted() && CompositeLdr() && CompositeRouteWanted()) {
		// (KYTY_PPSA38500_TEMPORAL) The display-referred scene is gamma-encoded; FidelityFX's LDR default is linear. FSR 4 (HLX FSR 4
		// and Full) gets the perceptual-colour flag: PPSA38500's calibrated 0x79 becomes 0x158. DLSS (its LDR mode expects
		// encoded colour already) and FSR 3.1.4 (Kyty) get 0x58, as without the switch. (David's 68c0ce0f5.)
		l.flags = Temporal::DisplayFlags(l.flags, kind == UpscalerKind::Hlx || kind == UpscalerKind::HlxFull);
	} else if (CompositeLdr() && CompositeRouteWanted()) {
		l.flags &= ~(0x1u | 0x20u); // (display-referred scene: no HDR, no auto exposure)
	}
	if (const char* f = std::getenv("KYTY_NATIVE_UPSCALER_HLX_FLAGS")) l.flags = static_cast<uint32_t>(std::strtoul(f, nullptr, 0));
	if (pssr_flags != 0) l.flags = pssr_flags; // (KYTY_NATIVE_PSSR=hlx-hdr: the PSSR Request's conventions, PssrBridge::HlxFlags)
	g_layout_flags.store(l.flags, std::memory_order_release);
	// HLX pipelining: notes for any of the three switches, early start for its own. A server without them ignores pad.
	// The in-process FSR 3.1 server gets none of it.
	// (KYTY_NATIVE_PSSR=hlx-hdr: none of it either; its boundary is released at Done.)
	const bool pipelining = !in_process && pssr_flags == 0;
	l.pad = pipelining ? ((HlxPrerecordWanted() || EarlyReleaseWanted() || EarlyStartOn() ? Wire::kLayoutWantSubmitted : 0u) |
	                      (EarlyStartOn() ? Wire::kLayoutEarlyStart : 0u))
	                   : 0u;
	g_prep_ok.store(false);
	g_start_ok.store(false);
	for (unsigned k = 0; k < 6; k++) {
		const auto& r = g_dev.region[kHlxOrder[k]];
		l.r[k]        = {r.offset, r.w, r.h, r.pitch, r.format, r.bpp, 0};
	}
	const double t_connected = MonoSec();
	if (send(s, &l, sizeof(l), MSG_NOSIGNAL) != sizeof(l)) return failed("layout_send", errno);
	WireLayoutReply rep {};
	char            ctl[CMSG_SPACE(sizeof(int) * 6)] {};
	iovec           io {&rep, sizeof(rep)};
	msghdr          m {};
	m.msg_iov        = &io;
	m.msg_iovlen     = 1;
	m.msg_control    = ctl;
	m.msg_controllen = sizeof(ctl);
	int  fds[6]      = {-1, -1, -1, -1, -1, -1};
	bool got         = false;
	ssize_t      rn    = -1;
	const double until = t_connected + kLayoutReplyLimitSec;
	do { // (the time that is left each time: a signal does not start the limit again)
		const double left = std::max(0.001, until - MonoSec());
		timeval      wait {static_cast<time_t>(left), static_cast<suseconds_t>((left - std::floor(left)) * 1e6)};
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
		rn = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
	} while (rn < 0 && errno == EINTR && MonoSec() < until);
	const int    rn_errno  = rn < 0 ? errno : 0;
	const double t_replied = MonoSec();
	if ((rn == static_cast<ssize_t>(sizeof(rep)) || rn == static_cast<ssize_t>(Wire::kLayoutReplyV1)) && rep.status == 0) {
		// (an older helper's reply ends before runs: unknown, G50)
		const bool known = rn == static_cast<ssize_t>(sizeof(rep)) && rep.runs_magic == Wire::kRunsMagic;
		g_hlx_runs       = known ? rep.runs : static_cast<uint32_t>(Wire::kRunsUnknown);
		{
			std::lock_guard lock(g_hlx_runs_mutex);
			g_hlx_runs_why = known ? std::string(rep.why, strnlen(rep.why, sizeof(rep.why))) : std::string();
		}
		if (auto* c = CMSG_FIRSTHDR(&m); c != nullptr && c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof(fds))) {
			std::memcpy(fds, CMSG_DATA(c), sizeof(fds));
			got = true;
		}
	}
	const bool fds_ok = got; // (what fails after this is the import)
	if (got && DeferFreeOn()) ReapDeferredHlx(2.0); // (a stopped helper's imports at these addresses go first)
	for (unsigned k = 0; k < 6 && got; k++) {
		const unsigned i = kHlxOrder[k];
		const auto&    r = g_dev.region[i];
		got = ImportTexture(fds[k], 0x640000000000ull + k * 0x10000000ull, rep.size[k], r.format, r.w, r.h, &g_dev.hlx[i]);
	}
	if (g_hlx_out_fd >= 0) {
		close(g_hlx_out_fd);
		g_hlx_out_fd = -1;
	}
	if (got && pipelining && EarlyReleaseWanted() && fds[5] >= 0) { // kHlxOrder[5] = kOutput
		g_hlx_out_fd = fcntl(fds[5], F_DUPFD_CLOEXEC, 3);
	}
	for (int fd: fds) {
		if (fd >= 0) close(fd); // KFD holds its own reference
	}
	if (!got) {
		const bool late = rn < 0 && (rn_errno == EAGAIN || rn_errno == EWOULDBLOCK || rn_errno == EINTR);
		LogJson("{\"event\":\"hlx_start_failed\",\"why\":\"%s\",\"errno\":%d,\"status\":%d,\"connect_ms\":%.0f,\"layout_ms\":%.0f,\"limit_ms\":%d}",
		        late ? "layout_timeout" : rn < 0 ? "layout_recv" : rn == 0 ? "closed" : rep.status != 0 ? "layout_status" : !fds_ok ? "layout_reply" : "import", rn_errno,
		        static_cast<int>(rep.status), (t_connected - t_start) * 1e3, (t_replied - t_connected) * 1e3, kLayoutReplyLimitSec * 1000);
		cleanup();
		return false;
	}
	timeval tv {0, 500000}; // a frame the server cannot finish in 0.5 s keeps the title's FSR3 output
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	g_hlx = s;
	char comm[32] = ""; // (what the spawned process is by now: Wine's loader or the server itself, gaps.md G135)
	if (FILE* c = g_hlx_child.pid > 0 ? std::fopen(("/proc/" + std::to_string(g_hlx_child.pid) + "/comm").c_str(), "r") : nullptr; c != nullptr) {
		if (std::fgets(comm, sizeof(comm), c) != nullptr) comm[std::strcspn(comm, "\n\"\\")] = 0;
		std::fclose(c);
	}
	LogJson("{\"event\":\"hlx_connected\",\"process\":\"%s\",\"flags\":\"0x%x\",\"runs\":\"%s\",\"connect_ms\":%.0f,\"layout_ms\":%.0f,\"import_ms\":%.0f}", comm, l.flags,
	        g_hlx_runs.load() == Wire::kRunsVulkan ? "vulkan" : g_hlx_runs.load() == Wire::kRunsD3d12 ? "d3d12" : "unknown", (t_connected - t_start) * 1e3,
	        (t_replied - t_connected) * 1e3, (MonoSec() - t_replied) * 1e3);
	if (kind == UpscalerKind::Hlx) {
		HlxTierStart(); // (HLX FSR 4 only: Full, DLSS and FSR 3.1 have no tiers)
	}
	g_hlx_last_release.store(MonoSec()); // (a stop before the first frame waits its second too: early copies may be queued)
	result.ok = true;
	return true;
}

// The control buffer (shader code, descriptor tables, flags): once, for the upscaler and frame generation.
bool EnsureControl() {
	static std::mutex m;
	std::lock_guard   lock(m);
	if (g_dev.control.cpu != nullptr) {
		return true;
	}
	KfdBuffer control;
	if (!control.Create(kControlSize, true)) {
		LogJson("{\"event\":\"error\",\"what\":\"control buffer\"}");
		return false;
	}
	std::memset(control.cpu, 0, kControlSize);
	// Astro's composite is UI.rgb + scene.rgb * UI.a. A UI-free texel has alpha 1, not 0.
	if (Prof().taa_hl_replay) {
		auto* rgba = reinterpret_cast<uint16_t*>(control.cpu + kTransparentUi);
		for (unsigned i = 0; i < 32u * 32u; ++i) rgba[4u * i + 3u] = 0x3c00; // FP16 1.0
	}
	std::memcpy(control.cpu + kCodePack, k_upscaler_pack, sizeof(k_upscaler_pack));
	std::memcpy(control.cpu + kCodeUnpack, k_upscaler_unpack, sizeof(k_upscaler_unpack));
	std::memcpy(control.cpu + kCodePackRg, k_upscaler_pack_rg16f, sizeof(k_upscaler_pack_rg16f));
	std::memcpy(control.cpu + kCodeUnpackA0, k_upscaler_unpack_rgb0, sizeof(k_upscaler_unpack_rgb0));
	std::memcpy(control.cpu + kCodeCopy4, k_upscaler_copy4, sizeof(k_upscaler_copy4));
	std::memcpy(control.cpu + kCodeCopy2, k_upscaler_copy2, sizeof(k_upscaler_copy2));
	std::memcpy(control.cpu + kCodeCopy1, k_upscaler_copy1, sizeof(k_upscaler_copy1));
	std::memcpy(control.cpu + kCodeCopy4A0, k_upscaler_copy4_a0, sizeof(k_upscaler_copy4_a0));
	static_assert(sizeof(k_upscaler_copy4_a1) <= 0x100);
	std::memcpy(control.cpu + kCodeCopy4A1, k_upscaler_copy4_a1, sizeof(k_upscaler_copy4_a1));
	static_assert(sizeof(k_upscaler_copy1_rz) <= 0x100 && kCodeCopy1Rz + 0x100 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeCopy1Rz, k_upscaler_copy1_rz, sizeof(k_upscaler_copy1_rz));
	static_assert(sizeof(k_upscaler_despeckle4) <= 0x200 && kCodeDespeckle4 + 0x200 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeDespeckle4, k_upscaler_despeckle4, sizeof(k_upscaler_despeckle4));
	static_assert(sizeof(k_upscaler_despeckle4g) <= 0x400 && kCodeDespeckle4G + 0x400 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeDespeckle4G, k_upscaler_despeckle4g, sizeof(k_upscaler_despeckle4g));
	static_assert(sizeof(k_upscaler_despeckle4gs) <= 0x800 && kCodeGlintTaa + 0x800 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeGlintTaa, k_upscaler_despeckle4gs, sizeof(k_upscaler_despeckle4gs));
	static_assert(sizeof(k_upscaler_fg_guides) <= 0x800);
	std::memcpy(control.cpu + kCodeFgGuides, k_upscaler_fg_guides, sizeof(k_upscaler_fg_guides));
	static_assert(sizeof(k_upscaler_scale4_a0) <= 0x1000 && kCodeScale4A0 + 0x1000 <= kControlSize);
	std::memcpy(control.cpu + kCodeScale4A0, k_upscaler_scale4_a0, sizeof(k_upscaler_scale4_a0));
	static_assert(sizeof(k_upscaler_clear1) <= 0x100 && kCodeClear1 + 0x100 <= kControlSize);
	std::memcpy(control.cpu + kCodeClear1, k_upscaler_clear1, sizeof(k_upscaler_clear1));
	static_assert(sizeof(k_upscaler_copy4_scale) <= 0x100 && kCodeCopy4Scale + 0x100 <= kControlSize);
	std::memcpy(control.cpu + kCodeCopy4Scale, k_upscaler_copy4_scale, sizeof(k_upscaler_copy4_scale));
	static_assert(sizeof(k_upscaler_fg_hudless) <= 0x200 && kCodeFgHudless + 0x200 <= kHudlessTables);
	std::memcpy(control.cpu + kCodeFgHudless, k_upscaler_fg_hudless, sizeof(k_upscaler_fg_hudless));
	static_assert(sizeof(k_upscaler_cal_luma) <= 0x200 && kCodeCalLuma + 0x200 <= kCalTables && kCalTables + 0x300 <= kControlSize);
	std::memcpy(control.cpu + kCodeCalLuma, k_upscaler_cal_luma, sizeof(k_upscaler_cal_luma));
	static_assert(sizeof(k_upscaler_pssr_pack) <= 0x800 && kCodePssrPack + 0x800 <= kPssrPackTables);
	std::memcpy(control.cpu + kCodePssrPack, k_upscaler_pssr_pack, sizeof(k_upscaler_pssr_pack));
	static_assert(sizeof(k_upscaler_pssr_tm_unpack_a0) <= 0x200 && kCodePssrTmUnpackA0 + 0x200 <= kPssrExposureSamples);
	std::memcpy(control.cpu + kCodePssrTmUnpackA0, k_upscaler_pssr_tm_unpack_a0, sizeof(k_upscaler_pssr_tm_unpack_a0));
	static_assert(sizeof(k_upscaler_mv_ue4) <= 0x200 && kCodeMvUe4 + 0x200 <= kMvTables);
	std::memcpy(control.cpu + kCodeMvUe4, k_upscaler_mv_ue4, sizeof(k_upscaler_mv_ue4));
	*reinterpret_cast<volatile uint32_t*>(control.cpu + kRefDone)      = 0;
	*reinterpret_cast<volatile uint32_t*>(control.cpu + kRefDone + 4u) = 0;
	__builtin_ia32_sfence();
	g_dev.control = control; // (readers test control.cpu, written last below)
	return true;
}

// A PSSR packet's render-size regions: the packet's size; on a base-console entry whose title sets its own render size
// frame by frame (loader/pssrUnlock.h DynamicInputs, PPSA07631), at least the largest size its dynamic resolution allows
// now, so the size can change without a new layout (as the TAA route lays out for dynamic resolution).
void PssrRegionSize(const Snapshot& s, uint32_t* w, uint32_t* h) {
	*w = s.Field<uint32_t>(0x6f8);
	*h = s.Field<uint32_t>(0x6fc);
	if (Loader::PssrUnlock::DynamicInputs()) {
		uint32_t mw = 0, mh = 0;
		Loader::PssrUnlock::MaxRender(&mw, &mh);
		*w = std::max(*w, mw);
		*h = std::max(*h, mh);
	}
}

bool InitDevice(const Snapshot& s) {
	if (g_dev.ok) {
		return true;
	}
	g_fit_out_extent.store(false);
	if (!EnsureControl()) {
		return false;
	}
	// Staging capacity: formats from the first verified invocation's descriptors; extents at least the
	// output size, because dynamic resolution resizes the render-size views (Codex saw 3328x1872..3840x2160).
	const uint32_t out_w = s.Field<uint32_t>(0x700), out_h = s.Field<uint32_t>(0x704);
	// A preset fixes the render size (4K output): render-size inputs need only that, ~110 MB less than 4K at
	// Performance. RAM is this machine's tightest resource (Yotei leaves ~1 GB of 16 GB). The title's own
	// dynamic resolution renders up to the output size.
	const auto level = LevelSize(g_level.load());
	const bool fixed = level.first != 0 && ((out_w == 3840 && out_h == 2160) || StartupSized());
	// HLX's output at the chosen output resolution (a fixed preset only: the title's own dynamic resolution renders
	// up to 4K): its network and its output texture at that size, scaled into the title's 4K output (scale4_a0).
	const auto target = TargetSize();
	uint64_t   at     = 0;
	// KYTY_UPSCALER_FIT: job-sized extents (FitOn); at_full is what the layout without the switch would take (the log).
	const bool     fit      = FitOn() && GetMode() == Mode::Hlx && !g_fit_full.load();
	const uint32_t need_in  = g_fit_need_in.load(), need_out = g_fit_need_out.load();
	uint64_t       at_full  = 0;
	auto           fit_size = [](auto& r, uint32_t w, uint32_t h, uint32_t need) {
		r.w = std::max<uint32_t>(w, need >> 16u);
		r.h = std::max<uint32_t>(h, need & 0xffffu);
	};
	auto full_bytes = [&](uint32_t w, uint32_t h, uint32_t bpp) {
		const uint32_t pitch = ((w * bpp + 255u) & ~255u) / bpp;
		at_full              = (at_full + static_cast<uint64_t>(pitch) * h * bpp + 0xffffu) & ~0xffffull;
	};
	g_fit_out_extent.store(false); // (set below only when this layout's output took the target's extent)
	for (unsigned i = 0; i < kResCount; i++) {
		// A TAA title supplies no reactive / composition masks: HLX gets its own, cleared every frame (clear1.s).
		// (KYTY_PPSA38500_TEMPORAL: the reactive region keeps this layout when the title's own mask is present; the TAA pass copies
		// that mask into it, a frame without one gets the clear.)
		// (the PSSR route: the packet has no masks either, also on a title without a TAA profile, PPSA07631; the helper
		// takes no 0x0 region: run ip-sp-f4-195442 ended its layout there)
		const bool mask = GetMode() == Mode::Hlx && (Prof().taa || s.stage == kPssrStage) && (i == kReactive || i == kComposition) &&
		                  (!s.res[i].present || (i == kReactive && Ppsa38500TemporalWanted()));
		// (KYTY_NATIVE_PSSR=hlx-hdr: a PSSR packet's images are copied through their own T#s, which convert any 2D view.)
		const bool pssr = s.stage == kPssrStage;
		const bool mv_src = Prof().taa_mv_reconstruct && i == kMotion; // (its format is the profile's, checked at capture)
		if (i == kExposure || (!mask && (!s.res[i].present || (!pssr && !(mv_src ? Plain2DShape(s.res[i].t) : Plain2D(s.res[i].t))))) ||
		    (GetMode() == Mode::Hlx && (i == kDilatedMotion || i == kDilatedDepth))) {
			continue;
		}
		auto& r  = g_dev.region[i];
		if (mask) {
			r.w      = std::max<uint32_t>({s.res[kColor].t.Width5() + 1u, std::min<uint32_t>(out_w, 8192), 3840u});
			r.h      = std::max<uint32_t>({s.res[kColor].t.Height5() + 1u, std::min<uint32_t>(out_h, 8192), 2160u});
			if (fixed) {
				r.w = level.first;
				r.h = level.second;
			}
			if (pssr) PssrRegionSize(s, &r.w, &r.h); // the packet's render size (the clear runs over it)
			full_bytes(r.w, r.h, 1);
			if (fit && !fixed && !pssr) fit_size(r, s.res[kColor].t.Width5() + 1u, s.res[kColor].t.Height5() + 1u, need_in); // (the colour's extent)
			r.format = 1; // 8_UNORM
			r.bpp    = 1;
			r.pitch  = ((r.w * r.bpp + 255u) & ~255u) / r.bpp;
			r.offset = at;
			r.bytes  = static_cast<uint64_t>(r.pitch) * r.h * r.bpp;
			at       = (at + r.bytes + 0xffffu) & ~0xffffull;
			continue;
		}
		r.w      = std::max<uint32_t>(s.res[i].t.Width5() + 1u, std::min<uint32_t>(out_w, 8192));
		r.h      = std::max<uint32_t>(s.res[i].t.Height5() + 1u, std::min<uint32_t>(out_h, 8192));
		if (Prof().taa) { // a TAA title changes its frame size (Demon's Souls: 2560x1440 in its intro, then 3840x2160)
			r.w = std::max<uint32_t>(r.w, 3840);
			r.h = std::max<uint32_t>(r.h, 2160);
		}
		const uint32_t base_w = r.w, base_h = r.h; // (before a preset or the output setting sizes it)
		if (pssr) {
			// The packet's render size for the inputs, its context's output size for the output; none of the presets, output
			// settings or KYTY_UPSCALER_FIT below. The helper's fixed formats; the copies convert through the title's T#s.
			PssrRegionSize(s, &r.w, &r.h);
			if (i == kOutput) {
				r.w = out_w;
				r.h = out_h;
				g_pssr_layout_out_w.store(out_w);
				g_pssr_layout_out_h.store(out_h);
				// Upscale to 1800p / 1440p (KYTY_UPSCALE_OUTPUT): HLX makes that size at the output's aspect, scale4_a0 takes
				// it into the title's output image (the write-back's scaled path). Not below the largest render size (HLX
				// does not downscale) and not with the tonemap bridge (its unpack writes at the output's size): 4K then,
				// logged once.
				const int  oh       = g_output_h.load();
				const bool tm       = PssrTonemapBridgeWanted();
				const auto in_h     = g_dev.region[kColor].h;
				if ((oh == 1800 || oh == 1440) && static_cast<uint32_t>(oh) < out_h && out_h != 0) {
					if (!tm && in_h <= static_cast<uint32_t>(oh)) {
						r.w = static_cast<uint32_t>(static_cast<uint64_t>(out_w) * static_cast<uint32_t>(oh) / out_h);
						r.h = static_cast<uint32_t>(oh);
						LogJson("{\"event\":\"pssr_upscale_to\",\"size\":[%u,%u],\"render_max\":[%u,%u]}", r.w, r.h,
						        g_dev.region[kColor].w, in_h);
					} else {
						LogJson("{\"event\":\"hlx_output_kept\",\"route\":\"pssr\",\"why\":\"%s\",\"render_max_h\":%u,\"output_h\":%d}",
						        tm ? "tonemap bridge" : "render above output", in_h, oh);
					}
				}
			}
			r.format = i == kDepth ? 22u : i == kMotion ? 29u : 71u;
			r.bpp    = BytesPerElement(r.format);
			full_bytes(r.w, r.h, r.bpp);
			r.pitch  = ((r.w * r.bpp + 255u) & ~255u) / r.bpp;
			r.offset = at;
			r.bytes  = static_cast<uint64_t>(r.pitch) * r.h * r.bpp;
			at       = (at + r.bytes + 0xffffu) & ~0xffffull;
			continue;
		}
		if (fixed && i != kOutput) {
			r.w = level.first;
			r.h = level.second;
		}
		if (fixed && i == kOutput && GetMode() == Mode::Hlx && target.first != 0 && target.first < out_w) {
			r.w = target.first;
			r.h = target.second;
		}
		// The composite route: the TAA's output is render-sized, so the target above never applies. HLX's output there is
		// the composite's scene, whose bicubic stretch takes it to the display: KYTY_UPSCALE_OUTPUT 1440 / 1800 sizes it
		// (HLX 1080p -> 1440p, the title's composite -> 4K), at the display's aspect ratio. An output equal to the render
		// height (PPSA38500 quality 2560x1440 at output 1440) is HLX at 1:1 (anti-aliasing only); an output below the render
		// height is not applied (HLX does not downscale): HLX keeps the 4K output then, and the log says so once.
		if (fixed && i == kOutput && GetMode() == Mode::Hlx && CompositeRouteWanted()) {
			const int h = TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load());
			if (h < 2160 && static_cast<uint32_t>(h) >= level.second) {
				r.w = out_h != 0 ? static_cast<uint32_t>(static_cast<uint64_t>(out_w) * static_cast<uint32_t>(h) / out_h)
				                 : static_cast<uint32_t>(h) * 16u / 9u;
				r.h = static_cast<uint32_t>(h);
			} else if (h < 2160 && !g_output_kept_told.exchange(true)) {
				LogJson("{\"event\":\"hlx_output_kept\",\"why\":\"render above output\",\"render\":[%u,%u],\"output_h\":%d}",
				        level.first, level.second, h);
			}
		}
		r.format = static_cast<uint32_t>(s.res[i].t.Format());
		// Astro stores motion.xy in RGBA16F. The helper needs those two channels only; image_load/store converts
		// through their real descriptors, avoiding a redundant 32 MiB at maximum resolution.
		if (Prof().taa_raster && i == kMotion && r.format == 71u) r.format = 29u;
		// (taa.motion_reconstruction) mv_ue4.s writes the motion field as two 16-bit floats, whatever the velocity's format.
		if (Prof().taa_mv_reconstruct && i == kMotion) r.format = 29u;
		r.bpp    = BytesPerElement(r.format);
		full_bytes(r.w, r.h, r.bpp);
		// KYTY_UPSCALER_FIT: the title's own target extent where neither a preset nor the output setting sized the region.
		// The output keeps the output setting's size (a deliberate scale, scale4_a0); only an extent-sized output can grow.
		// Not the composite route's output: the TAA's output target is render-sized there, and HLX's output is the
		// composite's scene at the output setting's height or 4K (PPSA38500: fitted, HLX ran 1:1 at the render size).
		const bool composite_out = i == kOutput && fixed && GetMode() == Mode::Hlx && CompositeRouteWanted();
		if (fit && (r.w == base_w && r.h == base_h) && !(fixed && i != kOutput) && !composite_out) {
			fit_size(r, s.res[i].t.Width5() + 1u, s.res[i].t.Height5() + 1u, i == kOutput ? need_out : need_in);
			if (i == kOutput) g_fit_out_extent.store(true);
		}
		r.pitch  = ((r.w * r.bpp + 255u) & ~255u) / r.bpp;
		r.offset = at;
		r.bytes  = static_cast<uint64_t>(r.pitch) * r.h * r.bpp;
		at       = (at + r.bytes + 0xffffu) & ~0xffffull;
	}
	if (fit) {
		LogJson("{\"event\":\"upscaler_fit\",\"bytes\":%llu,\"bytes_without\":%llu,\"saved_mib\":%.1f,\"color\":[%u,%u],\"output\":[%u,%u],"
		        "\"output_from_extent\":%d,\"grows\":%d}",
		        static_cast<unsigned long long>(at), static_cast<unsigned long long>(at_full),
		        (static_cast<double>(at_full) - static_cast<double>(at)) / 1048576.0, g_dev.region[kColor].w, g_dev.region[kColor].h,
		        g_dev.region[kOutput].w, g_dev.region[kOutput].h, g_fit_out_extent.load() ? 1 : 0, g_fit_grows.load());
	}
	if (GetMode() == Mode::Off) {
		at = 0; // frame generation alone: its guide buffer is its own (FgInit)
	} else if (GetMode() == Mode::Hlx) {
		if (at == 0 || !ConnectHlx(at, s.stage == kPssrStage ? s.pssr_flags : 0u)) {
			LogJson("{\"event\":\"error\",\"what\":\"hlx server\",\"bytes\":%llu}", static_cast<unsigned long long>(at));
			return false;
		}
	} else if (at == 0 || !g_dev.staging.Create(at, false)) {
		LogJson("{\"event\":\"error\",\"what\":\"staging buffer\",\"bytes\":%llu}", static_cast<unsigned long long>(at));
		return false;
	} else if (std::getenv("KYTY_NATIVE_UPSCALER_STAGING_FILL") != nullptr) {
		// (diagnostic) a recognisable pattern: a dump still showing it means no pack dispatch wrote there
		g_dev.staging.Sync(true, false);
		std::memset(g_dev.staging.cpu, 0xAB, at);
		g_dev.staging.Sync(false, false);
	}
	g_dev.staging_need = at;
	g_dev.ok           = true;
	LogJson("{\"event\":\"device\",\"mode\":\"%s\",\"control_va\":\"0x%llx\",\"staging_va\":\"0x%llx\",\"staging_bytes\":%llu}",
	        ModeName(GetMode()), static_cast<unsigned long long>(g_dev.control.va), static_cast<unsigned long long>(g_dev.staging.va),
	        static_cast<unsigned long long>(at));
	return true;
}

uint32_t Pkt3(uint32_t op, uint32_t body_dw, bool compute) {
	return (3u << 30u) | (((body_dw - 1u) & 0x3fffu) << 16u) | ((op & 0xffu) << 8u) | (compute ? 2u : 0u);
}
void SetSh(std::vector<uint32_t>& ib, uint32_t off, std::initializer_list<uint32_t> v) {
	ib.push_back(Pkt3(0x76, 1u + static_cast<uint32_t>(v.size()), true));
	ib.push_back(off);
	ib.insert(ib.end(), v.begin(), v.end());
}

// One 8x8-tile dispatch of `code` over `r`, table at `table_off` in the control buffer.
void EmitDispatch(std::vector<uint32_t>& ib, uint64_t code_off, uint64_t table_off, const Region& r, uint32_t w, uint32_t h,
                  bool compute_ring, uint32_t vgprs = 8) {
	const uint64_t code  = g_dev.control.va + code_off;
	const uint64_t table = g_dev.control.va + table_off;
	const uint32_t rsrc1 = ((vgprs / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // VGPRs (wave64), denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (5u << 1u) | (1u << 7u) | (1u << 8u);                         // 5 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u}); // START_X/Y/Z, NUM_THREAD_X/Y/Z
	SetSh(ib, 0x240u, {static_cast<uint32_t>(table), static_cast<uint32_t>(table >> 32u), w, h, r.pitch});
	ib.push_back(Pkt3(0x15, 4, compute_ring)); // DISPATCH_DIRECT
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u)); // COMPUTE_SHADER_EN | FORCE_START_AT_0 | ORDER_MODE (wave64)
}

// Table: the game's T# (8 dwords, unchanged) and a typed V# over the staging region.
void WriteTableAt(uint64_t table_off, const ShaderTextureResource& t, const Region& r, uint64_t base) {
	uint32_t w[16] {};
	std::memcpy(w, t.fields, 32);
	w[8]  = static_cast<uint32_t>(base);
	w[9]  = static_cast<uint32_t>(base >> 32u) & 0xffffu;
	w[9] |= (r.bpp & 0x3fffu) << 16u;                       // STRIDE
	w[10] = r.pitch * r.h;                                  // NUM_RECORDS (elements)
	w[11] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) |     // DST_SEL XYZW
	        ((r.format & 0x7fu) << 12u) | (1u << 24u);      // FORMAT, RESOURCE_LEVEL; OOB_SELECT 0 (structured)
	auto* dst = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table_off);
	for (unsigned i = 0; i < 16; i++) {
		dst[i] = w[i];
	}
}
void WriteTable(uint64_t table_off, const ShaderTextureResource& t, const Region& r) {
	WriteTableAt(table_off, t, r, g_dev.staging.va + r.offset);
}

// Table for the copy shaders: source T# at +0, destination T# at +32.
void WriteCopyTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst) {
	auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]     = src.fields[i];
		p[8 + i] = dst.fields[i];
	}
}
// Table for pssr_pack.s (128 bytes): source colour T# at +0, destination T# at +32, depth T# at +64 (read with mode
// bit 0), exposure T# at +96 (read with mode bit 1). After David's c4afec49e (WritePssrPackTable).
void WritePssrPackTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst,
                        const ShaderTextureResource& depth, const ShaderTextureResource& exposure) {
	auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]      = src.fields[i];
		p[8 + i]  = dst.fields[i];
		p[16 + i] = depth.fields[i];
		p[24 + i] = exposure.fields[i];
	}
}
// Table for pssr_tm_unpack_a0.s (96 bytes): source T# (HLX's output) at +0, destination T# at +32, exposure T# at +64.
void WritePssrTmUnpackTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst,
                            const ShaderTextureResource& exposure) {
	auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]      = src.fields[i];
		p[8 + i]  = dst.fields[i];
		p[16 + i] = exposure.fields[i];
	}
}
// Table for scale4_a0 (two 64-byte entries): source T#, destination T#, a bilinear clamp-to-edge S#, the scale.
// The source region is the top-left sw x sh of the source image (its T# size, e.g. a render-size frame in a 4K
// target); the destination is its top-left dw x dh.
void WriteScaleTable(uint64_t table_off, const ShaderTextureResource& src, uint32_t sw, uint32_t sh, const ShaderTextureResource& dst,
                     uint32_t dw, uint32_t dh) {
	const uint32_t tw = src.Width5() + 1u, th = src.Height5() + 1u;
	auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]     = src.fields[i];
		p[8 + i] = dst.fields[i];
	}
	const auto clamp  = static_cast<uint32_t>(Prospero::SamplerClampMode::kClampLastTexel);
	const auto linear = static_cast<uint32_t>(Prospero::SamplerFilter::kBilinear);
	p[16] = clamp | (clamp << 3u) | (clamp << 6u); // CLAMP_X/Y/Z; normalized coordinates, no aniso
	p[17] = 0u;                                    // MIN_LOD = MAX_LOD = 0
	p[18] = (linear << 20u) | (linear << 22u);     // XY_MAG/MIN_FILTER bilinear, MIP_FILTER none
	p[19] = 0u;
	const float f[4] = {static_cast<float>(sw) / static_cast<float>(dw), static_cast<float>(sh) / static_cast<float>(dh),
	                    1.0f / static_cast<float>(tw), 1.0f / static_cast<float>(th)};
	for (unsigned i = 0; i < 4; i++) {
		uint32_t u;
		std::memcpy(&u, &f[i], 4);
		p[20 + i] = u;
	}
	p[24] = sw - 1u;
	p[25] = sh - 1u;
}
uint64_t CopyCode(uint32_t format) {
	// (by channels: the texture unit converts each side's encoding; 11_11_10 holds three)
	return format == 71 || format == 36 ? kCodeCopy4 : format == 29 ? kCodeCopy2 : kCodeCopy1;
}

// The upscaler's motion input, written into HLX's motion region: a copy of the title's motion image through
// `copy_table`, or, for a profile with taa.motion_reconstruction, the full motion field mv_ue4.s computes from the
// title's velocity and depth and the view's ClipToPrevClip (motionReconstruct.h; its own table per slot). Every path
// that fills the motion region goes through here.
void EmitMotionInput(std::vector<uint32_t>& ib, const Snapshot& s, uint32_t slot, uint64_t copy_table, uint32_t w, uint32_t h,
                     bool compute_ring) {
	const auto& r = g_dev.region[kMotion];
	if (!Prof().taa_mv_reconstruct) {
		WriteCopyTable(copy_table, s.res[kMotion].t, g_dev.hlx[kMotion]);
		EmitDispatch(ib, CopyCode(r.format), copy_table, r, w, h, compute_ring);
		return;
	}
	static std::atomic<bool> noted {false};
	if (!noted.exchange(true)) {
		LogJson("{\"event\":\"motion_reconstruct\",\"kind\":\"ue4_velocity_depth_v1\",\"size\":[%u,%u],\"velocity_format\":%u,"
		        "\"depth_format\":%u,\"matrix_off\":%u,\"scale\":%.6f,\"bias\":%.6f}",
		        w, h, static_cast<unsigned>(s.res[kMotion].t.Format()), static_cast<unsigned>(s.res[kDepth].t.Format()),
		        Prof().taa_mv_params.matrix_off, Prof().taa_mv_params.velocity_scale, Prof().taa_mv_params.velocity_bias);
	}
	const uint64_t t = kMvTables + static_cast<uint64_t>(slot % kSlots) * MotionReconstruct::kTableBytes;
	MotionReconstruct::WriteTable(g_dev.control.cpu + t, s.res[kMotion].t.fields, g_dev.hlx[kMotion].fields, s.res[kDepth].t.fields,
	                              s.mv_view.data(), Prof().taa_mv_params);
	EmitDispatch(ib, kCodeMvUe4, t, r, w, h, compute_ring, MotionReconstruct::kVgprs);
}

// ---- Diagnostics: bounded CPU dumps of what pack produced -----------------------------------------
float Half(uint16_t h) {
	uint32_t s = (h & 0x8000u) << 16u, e = (h >> 10u) & 0x1fu, m = h & 0x3ffu, x;
	if (e == 0) {
		float f = std::ldexp(static_cast<float>(m), -24);
		return s ? -f : f;
	}
	x = e == 31 ? (s | 0x7f800000u | (m << 13u)) : (s | ((e - 15u + 127u) << 23u) | (m << 13u));
	float f;
	std::memcpy(&f, &x, 4);
	return f;
}
void Dump(const Snapshot& s, unsigned which) {
	const uint64_t id  = s.id;
	const char*    dir = std::getenv("KYTY_NATIVE_UPSCALER_DUMP_DIR");
	Region         r   = g_dev.region[which];
	r.w                = s.dims[which][0];
	r.h                = s.dims[which][1];
	if (r.bytes == 0 || r.w == 0 || r.h == 0) {
		return;
	}
	if (g_dev.staging.cpu == nullptr) { // (a Kyty upscaler: the inputs go into images shared with the helper, no staging buffer)
		static std::atomic<bool> told {false};
		if (!told.exchange(true)) LogJson("{\"event\":\"dump_refused\",\"why\":\"no staging buffer with this upscaler\"}");
		return;
	}
	// Copied out first (tens of ms), then analysed on a thread of its own: the GPU waits on this boundary's gate
	// until the Worker releases it, and statistics plus a PFM over 4K images take seconds (Demon's Souls stopped on
	// the watchdog while a dump held its gate).
	g_dev.staging.Sync(true, true);
	auto copy = std::make_shared<std::vector<uint8_t>>(g_dev.staging.cpu + r.offset,
	                                                   g_dev.staging.cpu + r.offset + static_cast<uint64_t>(r.pitch) * r.h * r.bpp);
	g_dev.staging.Sync(false, true);
	std::thread([copy, r, id, which, dir_s = std::string(dir != nullptr ? dir : "")] {
	const char*    dir  = dir_s.empty() ? nullptr : dir_s.c_str();
	const uint8_t* base = copy->data();
	// Statistics over every pixel (CPU, diagnostic only).
	double         sum[4] {}, mn[4], mx[4];
	uint64_t       nonzero = 0, finite = 0;
	const unsigned comps   = r.format == 71 ? 4 : r.format == 29 ? 2 : 1;
	for (unsigned c = 0; c < 4; c++) {
		mn[c] = 1e30;
		mx[c] = -1e30;
	}
	auto value = [&](uint32_t x, uint32_t y, unsigned c) -> float {
		const uint8_t* px = base + (static_cast<uint64_t>(y) * r.pitch + x) * r.bpp;
		switch (r.format) {
			case 1: return px[0] / 255.0f;
			case 22: { float f; std::memcpy(&f, px, 4); return f; }
			default: { uint16_t h; std::memcpy(&h, px + 2 * c, 2); return Half(h); }
		}
	};
	for (uint32_t y = 0; y < r.h; y++) {
		for (uint32_t x = 0; x < r.w; x++) {
			bool any = false, fin = true;
			for (unsigned c = 0; c < comps; c++) {
				const float v = value(x, y, c);
				if (!std::isfinite(v)) { fin = false; continue; }
				sum[c] += v; mn[c] = std::min<double>(mn[c], v); mx[c] = std::max<double>(mx[c], v);
				any = any || v != 0.0f;
			}
			nonzero += any; finite += fin;
		}
	}
	const double n = static_cast<double>(r.w) * r.h;
	LogJson("{\"event\":\"pack_stats\",\"invocation\":%llu,\"name\":\"%s\",\"size\":[%u,%u],\"format\":%u,\"finite\":%llu,\"nonzero\":%llu,"
	        "\"pixels\":%.0f,\"mean\":[%.6g,%.6g,%.6g,%.6g],\"min\":[%.6g,%.6g,%.6g,%.6g],\"max\":[%.6g,%.6g,%.6g,%.6g]}",
	        static_cast<unsigned long long>(id), kNames[which], r.w, r.h, r.format, static_cast<unsigned long long>(finite),
	        static_cast<unsigned long long>(nonzero), n, sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n, mn[0], mn[1], mn[2], mn[3], mx[0],
	        mx[1], mx[2], mx[3]);
	if (dir != nullptr) {
		// Half-resolution PFM (point sampled), linear values; converted offline for viewing.
		char path[512];
		std::snprintf(path, sizeof(path), "%s/inv%04llu_%s.pfm", dir, static_cast<unsigned long long>(id), kNames[which]);
		if (FILE* f = std::fopen(path, "wb")) {
			const uint32_t w = r.w / 2, h = r.h / 2;
			std::fprintf(f, "PF\n%u %u\n-1.0\n", w, h);
			std::vector<float> row(static_cast<size_t>(w) * 3);
			for (uint32_t y = 0; y < h; y++) {
				const uint32_t sy = (h - 1 - y) * 2; // PFM is bottom-up
				for (uint32_t x = 0; x < w; x++) {
					for (unsigned c = 0; c < 3; c++) {
						row[x * 3 + c] = c < comps ? value(x * 2, sy, c) : (comps == 1 ? value(x * 2, sy, 0) : 0.0f);
					}
				}
				std::fwrite(row.data(), sizeof(float), row.size(), f);
			}
			std::fclose(f);
		}
	}
	}).detach();
}

// ---- Worker: everything after the boundary EOP, off the tracker thread ----------------------------
struct Work {
	uint64_t id;
	bool     reached;
	bool     prepare_only = false; // KYTY_HLX_PRERECORD: the translator reached the boundary; the helper may record it now
	bool     start        = false; // KYTY_HLX_EARLY_START: the CS holding the boundary was submitted (BoundarySubmitted)
	int      start_fd     = -1;    // its fence (sync_file), -1: none; the worker closes it
};
std::mutex              g_work_mutex;
std::condition_variable g_work_cv;
std::deque<Work>        g_work;

// ---- FSR3 working memory reclaim ----------------------------------------------------------------------
// While HLX replaces the title's FSR3, FSR3's own working memory (Yotei: one ~508 MB pool of history, luma, lock,
// dilated and accumulation images in its guest memory) is unused. After a few seconds of healthy HLX frames its
// blocks give their RAM back (GemBacking::DemoteGuestRange: data paged out to swap, kept); before FSR3 runs again
// (Game FSR3 selected, an HLX failure) they are promoted back with their data, and until then every FSR3 pass is
// skipped (the last HLX frame stays on screen meanwhile). The pool is located from the four verified jobs' own
// bindings; inputs, output and exposure are protected (their blocks are never released). KYTY_NATIVE_UPSCALER_RECLAIM=0: off.
struct PoolPlan {
	std::vector<std::pair<uint64_t, uint64_t>> ranges; // guest [start, end)
	uint64_t                                   lo = 0, hi = 0, covered = 0;
	bool                                       ready = false;
};
std::mutex                                                   g_pool_mutex;
PoolPlan                                                     g_pool;
std::map<std::string, std::pair<uint64_t, uint64_t>>         g_pool_res; // name -> (base, bytes), from the jobs' bindings
std::atomic<int>                                             g_pool_state {0}; // 0 resident, 1 demoting, 2 demoted, 3 promoting
std::atomic<uint32_t>                                        g_hlx_good {0};   // consecutive healthy HLX frames

long MemAvailableMiB(); // (frame generation's memory guard, below)
bool ReclaimWanted() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_RECLAIM");
		return v == nullptr || v[0] != '0';
	}();
	return on;
}
uint32_t FormatBytes(uint32_t f) {
	switch (f) {
		case 1: return 1;                  // 8_UNORM
		case 13: return 2;                 // 16_FLOAT
		case 20: case 22: case 29: case 56: return 4; // 32_UINT, 32_FLOAT, 16_16_FLOAT, 8_8_8_8_UNORM
		case 64: case 71: return 8;        // 32_32_FLOAT, 16_16_16_16_FLOAT
		default: return 0;                 // unknown: not counted (the plan stays inside known extents)
	}
}
// Only FSR3's persistent images may go: its history (internal upscaled colour, two) and luma history (two), which
// FidelityFX never declares aliasable. Its aliasable ones (dilated, reactive, luma instability, locks...) are scratch
// the title can share with its own transient render targets: Yotei does (releasing them corrupted its particles).
bool PoolPersistent(const std::string& name) {
	return name.find("internal_upscaled_color") != std::string::npos || name.find("luma_history") != std::string::npos;
}
bool PoolProtected(const std::string& name) {
	if (name == "r_shading_change" || name.rfind("r_input", 0) == 0) {
		return true;
	}
	for (unsigned i = 0; i < kSourceCount; i++) {
		if (name == kNames[i]) return true;
	}
	return false;
}
// From CaptureHost (game thread, g_mutex held): one binding of a verified FSR3 job.
void PoolNote(const char* name, const ShaderTextureResource& t) {
	if (g_pool.ready || !ReclaimWanted()) return;
	const uint64_t base  = t.Base40();
	const uint64_t bytes = static_cast<uint64_t>(t.Width5() + 1u) * (t.Height5() + 1u) * FormatBytes(static_cast<uint32_t>(t.Format()));
	if (base != 0) g_pool_res[name] = {base, bytes};
}
// After a few dozen invocations: the pool's extent from the internal resources, minus every protected one.
void PoolPlanNow() {
	if (g_pool.ready || !ReclaimWanted() || g_pool_res.empty()) return;
	uint64_t lo = ~0ull, hi = 0, covered = 0;
	std::vector<std::pair<uint64_t, uint64_t>> prot;
	for (const auto& [name, r]: g_pool_res) {
		if (!PoolPersistent(name)) {
			// Everything else the jobs bind, FSR3's scratch included, is protected: its blocks stay.
			prot.emplace_back(r.first, r.first + std::max<uint64_t>(r.second, 1));
		} else if (r.second != 0) {
			lo = std::min(lo, r.first);
			hi = std::max(hi, r.first + r.second);
		}
	}
	// Coverage of the span by distinct internal images (aliases share an address: counted once).
	std::map<uint64_t, uint64_t> extent;
	for (const auto& [name, r]: g_pool_res) {
		if (PoolPersistent(name) && r.second != 0) extent[r.first] = std::max(extent[r.first], r.second);
	}
	for (const auto& [b, n]: extent) covered += n;
	PoolPlan plan;
	plan.lo = lo, plan.hi = hi, plan.covered = covered;
	if (hi > lo && covered * 100 >= (hi - lo) * 98) { // the persistent images are one contiguous run (nothing else between)
		std::vector<std::pair<uint64_t, uint64_t>> ranges {{lo, hi}};
		for (const auto& p: prot) {
			std::vector<std::pair<uint64_t, uint64_t>> next;
			for (const auto& r: ranges) {
				if (p.second <= r.first || p.first >= r.second) {
					next.push_back(r);
					continue;
				}
				if (p.first > r.first) next.emplace_back(r.first, p.first);
				if (p.second < r.second) next.emplace_back(p.second, r.second);
			}
			ranges = std::move(next);
		}
		plan.ranges = std::move(ranges);
	}
	plan.ready = true;
	{
		std::lock_guard lock(g_pool_mutex);
		g_pool = plan;
	}
	std::string list;
	for (const auto& r: plan.ranges) {
		char b[64];
		std::snprintf(b, sizeof(b), "%s[\"0x%llx\",\"0x%llx\"]", list.empty() ? "" : ",", static_cast<unsigned long long>(r.first),
		              static_cast<unsigned long long>(r.second));
		list += b;
	}
	LogJson("{\"event\":\"fsr3_pool\",\"span\":[\"0x%llx\",\"0x%llx\"],\"span_mib\":%.1f,\"covered_mib\":%.1f,\"ranges\":[%s]}",
	        static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), (hi - lo) / 1048576.0, covered / 1048576.0, list.c_str());
}
bool PoolBlocksFsr3() {
	return g_pool_state.load(std::memory_order_acquire) != 0;
}
void PoolPromoteAsync();
void PoolDemoteAsync() {
	int expect = 0;
	if (!ReclaimWanted() || !g_pool.ready || g_pool.ranges.empty() || !g_pool_state.compare_exchange_strong(expect, 1)) return;
	std::thread([] {
		auto*          gem      = Libs::LibKernel::Memory::GetGemBacking();
		const auto     before   = MemAvailableMiB();
		uint64_t       released = 0;
		if (gem != nullptr) {
			for (const auto& r: g_pool.ranges) released += gem->DemoteGuestRange(r.first, r.second - r.first);
		}
		g_pool_state.store(2, std::memory_order_release);
		LogJson("{\"event\":\"fsr3_pool\",\"demoted_mib\":%.1f,\"available_mib_before\":%ld,\"available_mib_after\":%ld}",
		        released / 1048576.0, before, MemAvailableMiB());
	}).detach();
}
void PoolPromoteAsync() {
	int expect = 2;
	if (!g_pool_state.compare_exchange_strong(expect, 3)) return;
	std::thread([] {
		// A helper being stopped goes first (5 s at most): its ~0.5 GB is free before FSR3's memory comes back.
		for (int i = 0; i < 100 && g_hlx_retire.load(); i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		if (GetMode() == Mode::Hlx && g_hlx_healthy.load() && g_dev.state.load() != -1) {
			// A Kyty upscaler was chosen again meanwhile: FSR3's memory stays out, or it would come back beside the helper that
			// starts now. (Decide asks for it again should that start fail.)
			g_pool_state.store(2, std::memory_order_release);
			return;
		}
		auto*    gem      = Libs::LibKernel::Memory::GetGemBacking();
		uint32_t promoted = 0;
		if (gem != nullptr) {
			for (const auto& r: g_pool.ranges) promoted += gem->PromoteGuestRange(r.first, r.second - r.first);
		}
		g_hlx_good.store(0);
		g_pool_state.store(0, std::memory_order_release);
		LogJson("{\"event\":\"fsr3_pool\",\"promoted_blocks\":%u,\"available_mib\":%ld}", promoted, MemAvailableMiB());
	}).detach();
}

// ---- Frame generation guides --------------------------------------------------------------------------
// (KYTY_FRAMEGEN=mako is set here: it needs no title profile, so LoadSettings may never run.)
std::atomic<int> g_framegen {Libs::Graphics::MakoFrameGen::Selected()
                                 ? static_cast<int>(Libs::Graphics::MakoFrameGen::DynamicSelected() ? FrameGenMode::MakoDynamic : FrameGenMode::Mako)
                                 : 0}; // FrameGenMode
// Memory guard. On the BC-250 the GPU's memory is the system's: Yotei holds ~12.7 GB of 15.2. Running out
// makes the kernel evict GPU buffers under the native rings (GPU page fault, reset) and kill processes.
// Frame generation needs about 260 MB (FidelityFX 145, guides 50, images 30, one more 4K frame 33).
// It runs continuously: Linux makes room by moving other programs to swap (short stalls while it does are expected and
// ignored). It pauses (frees its memory) only in an emergency: the headroom (free memory plus what Linux can still swap
// out, ReadMemState) below kFgPauseMiB (the OOM killer next), thrashing (PSI above kFgStallPause % for
// kFgStallChecks checks in a row); it resumes after kFgResumeChecks checks
// in a row with kFgResumeMiB of headroom and calm memory. GPU usage is logged, but is not an FG requirement.
// Checked every 250 ms: a title loading an area can take hundreds of MB within a second.
// A last resort only: in Gaming Mode (nothing but the emulator) it never acts; it keeps a cluttered session from
// the kernel's OOM killer. KYTY_FRAMEGEN_MEMORY_GUARD=0: off.
constexpr long     kFgPauseMiB     = 64;
constexpr long     kFgResumeMiB    = 320; // the pause level, its own ~200 MB (freed while paused) and a margin
constexpr int      kFgResumeChecks = 20;  // 5 s
constexpr double   kFgStallPause   = 40.0; // % of the last 10 s with every task waiting on memory: thrashing
constexpr int      kFgStallChecks  = 8;    // 2 s of it
constexpr double   kFgStallResume  = 1.0;
constexpr long     kFgGpuMiB       = 260;  // its GPU buffers (FidelityFX, images, guides, a 4K frame)
std::atomic<bool>  g_fg_paused {false};
std::mutex     g_fg_status_mutex;
std::string    g_fg_status;
long MemAvailableMiB() {
	FILE* f = std::fopen("/proc/meminfo", "r");
	if (f == nullptr) return -1;
	char line[128];
	long kb = -1;
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		if (std::sscanf(line, "MemAvailable: %ld kB", &kb) == 1) break;
	}
	std::fclose(f);
	return kb < 0 ? -1 : kb / 1024;
}
// What Linux can give a new allocation, and how close the GPU buffers are to the kernel's GPU-buffer ceiling.
// - available: MemAvailable (free memory and reclaimable cache).
// - swappable: other programs' anonymous memory, which the kernel moves to swap as a new allocation needs it (the
//   background goes to sleep, as in any Linux session), at most the free swap. This process's own is not counted.
// - stall: the share of the last 10 s in which every task waited on memory (PSI "full" avg10): reclaim falling behind.
// - gpu / gpu_limit (MiB, when asked): amdgpu's GTT use and size. amdgpu has no buffer shrinker here (kallsyms,
//   7.3.3): memory pressure never swaps GPU buffers, but a full GTT evicts them, and an evicted buffer under the
//   native rings is a GPU page fault.
struct MemState {
	long   available = -1, swappable = 0, headroom = -1;
	double stall     = 0;
	long   gpu = -1, gpu_limit = -1;
};
MemState ReadMemState(bool gpu) {
	MemState m;
	long     anon = 0, swap_free = 0, own_anon = 0;
	if (FILE* f = std::fopen("/proc/meminfo", "r")) {
		char line[128];
		long kb = 0;
		while (std::fgets(line, sizeof(line), f) != nullptr) {
			if (std::sscanf(line, "MemAvailable: %ld kB", &kb) == 1) m.available = kb / 1024;
			if (std::sscanf(line, "AnonPages: %ld kB", &kb) == 1) anon = kb / 1024;
			if (std::sscanf(line, "SwapFree: %ld kB", &kb) == 1) swap_free = kb / 1024;
		}
		std::fclose(f);
	}
	if (FILE* f = std::fopen("/proc/self/status", "r")) {
		char line[128];
		long kb = 0;
		while (std::fgets(line, sizeof(line), f) != nullptr) {
			if (std::sscanf(line, "RssAnon: %ld kB", &kb) == 1) own_anon = kb / 1024;
		}
		std::fclose(f);
	}
	m.swappable = std::max(0L, std::min(swap_free, anon - own_anon));
	m.headroom  = m.available < 0 ? -1 : m.available + m.swappable;
	if (FILE* f = std::fopen("/proc/pressure/memory", "r")) {
		char line[160];
		while (std::fgets(line, sizeof(line), f) != nullptr) {
			double v = 0;
			if (std::sscanf(line, "full avg10=%lf", &v) == 1) m.stall = v;
		}
		std::fclose(f);
	}
	if (gpu) {
		// amdgpu's GTT manager: every buffer in the GPU's system-memory window, the kernel's own included (page tables,
		// queue state), against its size (gttsize; ttm.pages_limit is the same 14 GiB here). Past it, amdgpu evicts
		// buffers out of the window: one under Kyty's native rings is a GPU page fault and a board reset (11:15 on
		// 2026-11-09: an HLX FSR 4 -> DLSS switch with frame generation on, at 13.4-13.7 of 14 GiB).
		static const std::string dir = [] {
			for (int i = 0; i < 8; i++) {
				const std::string d = "/sys/class/drm/card" + std::to_string(i) + "/device/";
				unsigned          dev = 0;
				if (FILE* f = std::fopen((d + "device").c_str(), "r")) {
					if (std::fscanf(f, "%x", &dev) != 1) dev = 0;
					std::fclose(f);
				}
				if (dev == 0x13fe) return d;
			}
			return std::string();
		}();
		auto read_mib = [](const std::string& path) -> long {
			unsigned long long v = 0;
			FILE*              f = std::fopen(path.c_str(), "r");
			if (f == nullptr) return -1;
			const bool ok = std::fscanf(f, "%llu", &v) == 1;
			std::fclose(f);
			return ok ? static_cast<long>(v >> 20u) : -1;
		};
		if (!dir.empty()) {
			m.gpu       = read_mib(dir + "mem_info_gtt_used");
			m.gpu_limit = read_mib(dir + "mem_info_gtt_total");
		}
	}
	return m;
}
// A GPU-buffer allocation of `need_mib` would stay below the ceiling with a margin (unknown: assumed fine).
// Frame generation's GPU memory: kFgGpuMiB, and the HUD-less frames when the profile has them (three 4K slots in GTT
// and the presenter's copy: ~135 MB).
long FgGpuMiB() {
	return kFgGpuMiB + (Prof().taa_hl_hash != 0 ? 135 : 0);
}
bool GpuRoomFor(const MemState& m, long need_mib) {
	return m.gpu < 0 || m.gpu_limit <= 0 || m.gpu + need_mib <= m.gpu_limit - 256;
}
void SetFgStatus(const std::string& s) {
	{
		std::lock_guard lock(g_fg_status_mutex);
		if (g_fg_status == s) return;
		g_fg_status = s;
	}
	// A pause (memory, pressure, HLX starting: inventory C1) is a fallback while it lasts (G47)
	if (s.empty()) {
		ImagePipeline::ClearFallback("framegen");
	} else {
		ImagePipeline::ReportFallback("framegen", FrameGenName(static_cast<FrameGenMode>(g_framegen.load())), "paused", s);
	}
}
struct FgState {
	std::atomic<int>                      state {0}; // 0 none, 1 allocating (own thread), 2 ready, -1 failed
	KfdBuffer                             buf;
	uint32_t                              cap_w = 0, cap_h = 0, pitch = 0; // per plane; pitch in 4-byte elements
	uint64_t                              plane_bytes = 0;
	std::atomic<uint64_t>                 generation {0};
	std::array<std::atomic<int>, kFgSets> set {}; // 0 free, 1 copy queued, 2 complete, 3 held by the presenter
	std::array<FgFrame, kFgSets>          frame {};
	std::mutex                            mutex; // frame[]
	// HUD-less frames (profile's UI composite): kFgHudless slots of hl_bytes after the guide sets, each the frame of
	// boundary hl_id[i] (written at that frame's composite draw, complete by its flip).
	uint32_t                                    planes  = 2; // per set (FgInit)
	uint64_t                                    hl_base = 0, hl_bytes = 0;
	uint32_t                                    hl_w = 0, hl_h = 0;
	std::array<std::atomic<uint64_t>, kFgSets>  hl_id {};
	std::array<uint32_t, kFgSets>               hl_fw {}, hl_fh {};
	std::atomic<unsigned>                       hl_next {0};
	std::atomic<uint64_t>                       hl_last {0}; // the boundary of the last composite saved
} g_fg;
// The newest boundary whose guides were emitted, in translation order (FgEmit): a display buffer the title draws
// into after it holds that frame's image (FgNoteDisplayWrite).
std::atomic<uint64_t> g_fg_translated {0};

bool Calibrating(); // (taa_static_v1: the title's TAA is still being calibrated; defined with the calibration below)
// Guide / calibration planes hold at most this many lines: the profile's (the open-world title 1080, full resolution for the
// image-measured jitter) while calibrating; 720 for frame generation (its factor-2 path, tested on DeS and Wolverine;
// the open-world title's full-resolution guides gave speckled generated frames, 11-27). The buffer is sized for the larger.
//
// KYTY_MAKO_FG_GUIDE_LINES=<360..2160> (off by default): with MAKO FG the planes hold at most this many lines instead
// of 720 (the profile's guide_lines does not cap it). The factor stays a whole number, ceil(h / lines): a 1080p render
// gets 960x540 guides at 720 and 1920x1080 at 1080. MAKO builds its flow at the guide size and warps the output-sized
// frames with it, so the cap sets the flow's resolution. Costs: the guide buffer and MAKO's flow tensor grow with the
// lines (1080p render, 1080 lines: planes 2.2x those at 540; the flow tensor 66 MB instead of 17 MB). Read once.
uint32_t MakoGuideLinesEnv() {
	static const uint32_t v = [] {
		const char* e = std::getenv("KYTY_MAKO_FG_GUIDE_LINES");
		const long  n = e != nullptr ? std::strtol(e, nullptr, 10) : 0;
		return n >= 360 && n <= 2160 ? static_cast<uint32_t>(n) : 0u;
	}();
	return v;
}
inline uint32_t GuideLines() {
	if (Calibrating()) return Prof().taa_guide_lines;
	if (const uint32_t m = MakoGuideLinesEnv(); m != 0 && IsMako(static_cast<FrameGenMode>(g_framegen.load(std::memory_order_relaxed)))) {
		return m;
	}
	return std::min<uint32_t>(720u, Prof().taa_guide_lines);
}
// The whole-number reduction of a w x h render for the guide planes: ceil(h / GuideLines()), raised until it fits
// the buffer made at FgInit (the lines can differ from then on: frame generation switched live between MAKO with
// KYTY_MAKO_FG_GUIDE_LINES and another mode, or a calibration that finished).
uint32_t GuideFactor(uint32_t w, uint32_t h) {
	uint32_t f = std::max<uint32_t>(1, (h + GuideLines() - 1) / GuideLines());
	while (f < 16 && g_fg.cap_h != 0 && ((w + f - 1) / f > g_fg.cap_w || (h + f - 1) / f > g_fg.cap_h)) f++;
	return f;
}
// Frame generation for the presenter: on, not paused, and (a statically discovered TAA) calibrated.
bool FgWanted() {
	const int m = g_framegen.load(std::memory_order_relaxed);
	return m != static_cast<int>(FrameGenMode::Off) && !g_fg_paused.load(std::memory_order_relaxed) &&
	       (IsMako(static_cast<FrameGenMode>(m)) || !Calibrating());
}
// The guide planes: for frame generation, or for the calibration (which reads them itself). MAKO FG's program reads
// none; Kyty's MAKO FG runtime (KYTY_MAKO_FG_VARIANT=flow or game: makoVariant.h) reads the depth and motion vectors.
bool FgGuidesWanted() {
	return (FgWanted() && (!IsMako(static_cast<FrameGenMode>(g_framegen.load(std::memory_order_relaxed))) ||
	                       Libs::Graphics::MakoFrameGen::LocalSelected())) ||
	       Calibrating();
}
// KYTY_FRAMEGEN_TRIM_CAL_PLANES=1 (dmorazasanchez, 4ef35f53): the calibration's two luminance planes per guide set only
// when the guide buffer is made while the calibration still collects (Calibrating()), not for every profile with a
// calibration block. A loaded or finished calibration never reads or writes them (the guide pack writes planes 2 and 3
// only under Calibrating() && planes >= 4), and the calibration state never returns to collecting (0 -> 1 -> 2). Saves
// 2 planes x kFgSets: about 45 MiB GTT at 720 guide lines and a 16:9 render. Unset: 4 planes for any profile with a
// calibration block, as before. Read once.
bool TrimCalPlanesWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_FRAMEGEN_TRIM_CAL_PLANES");
		return e != nullptr && e[0] == '1';
	}();
	return v;
}
// Depth and motion planes of kFgSets sets, GTT, at the render size the chosen preset fixes (the output size
// for the title's own dynamic resolution, which renders up to it). RAM is the BC-250's tightest resource:
// Yotei leaves about 100 MB of the 16 GB free, so nothing here is sized for 4K unless it renders at 4K.
bool FgInit(uint32_t render_w, uint32_t render_h, uint32_t out_w, uint32_t out_h) {
	if (!EnsureControl()) {
		return false;
	}
	// Planes are 1/factor of the render size with factor = ceil(height / 720): never more than 720 lines, and
	// never wider than 720 lines at the largest render size's aspect (a margin for the rounding up). (GuideLines():
	// the profile's lines while calibrating, KYTY_MAKO_FG_GUIDE_LINES with MAKO FG.)
	const uint32_t rw = std::clamp<uint32_t>(render_w, 64, 8192), rh = std::clamp<uint32_t>(render_h, 64, 8192);
	const uint32_t lines = GuideLines(); // (720; the open-world title 1080 while calibrating: full-resolution planes for the image-measured jitter)
	g_fg.cap_h       = std::min<uint32_t>(rh, lines);
	g_fg.cap_w       = std::min<uint32_t>(rw, static_cast<uint32_t>((static_cast<uint64_t>(lines) * rw + rh - 1) / rh) + 2);
	g_fg.pitch       = ((g_fg.cap_w * 4u + 255u) & ~255u) / 4u;
	g_fg.plane_bytes = (static_cast<uint64_t>(g_fg.pitch) * g_fg.cap_h * 4u + 0xffffu) & ~0xffffull;
	// The HUD-less slots (titles whose profile names their UI composite): output-sized, 4 bytes a pixel, pitch = width.
	// Planes per set: depth and motion; with a calibration also the colour input's and the output's luminance.
	// (KYTY_FRAMEGEN_TRIM_CAL_PLANES=1: the luminance planes only while the calibration collects.)
	g_fg.planes   = (TrimCalPlanesWanted() ? Calibrating() : Prof().taa_calibrate) ? 4u : 2u;
	g_fg.hl_base  = g_fg.plane_bytes * g_fg.planes * kFgSets;
	g_fg.hl_bytes = 0;
	if (Prof().taa_hl_hash != 0) {
		g_fg.hl_w     = out_w;
		g_fg.hl_h     = out_h;
		g_fg.hl_bytes = (static_cast<uint64_t>(out_w) * out_h * 4u + 0xffffu) & ~0xffffull;
	}
	if (!g_fg.buf.Create(g_fg.hl_base + g_fg.hl_bytes * g_fg.hl_id.size(), false)) {
		LogJson("{\"event\":\"error\",\"what\":\"frame generation guide buffer\"}");
		return false;
	}
	g_fg.generation.fetch_add(1);
	LogJson("{\"event\":\"framegen_guides\",\"sets\":%d,\"capacity\":[%u,%u],\"lines\":%u,\"planes\":%u,\"bytes\":%llu,\"va\":\"0x%llx\"}",
	        kFgSets, g_fg.cap_w, g_fg.cap_h, lines, g_fg.planes, static_cast<unsigned long long>(g_fg.buf.size),
	        static_cast<unsigned long long>(g_fg.buf.va));
	return true;
}
// Never allocates on the translation worker (see DeviceReady): the buffer comes from its own thread.
bool FgReady(const Snapshot& s) {
	int st = g_fg.state.load(std::memory_order_acquire);
	if (st == 0 && FgGuidesWanted()) {
		g_fg.state.store(1, std::memory_order_release);
		const uint32_t out_w = Prof().taa_hl_hash != 0 ? std::max(3840u, s.Field<uint32_t>(0x700)) : s.Field<uint32_t>(0x700);
		const uint32_t out_h = Prof().taa_hl_hash != 0 ? std::max(2160u, s.Field<uint32_t>(0x704)) : s.Field<uint32_t>(0x704);
		uint32_t       w = out_w, h = out_h;
		const auto     level = LevelSize(g_level.load()); // (presets apply to 4K output only: see ApplyLevel)
		if (w == 3840 && h == 2160 && level.first != 0) {
			w = level.first;
			h = level.second;
		}
		std::thread([w, h, out_w, out_h] {
			const bool ok = FgInit(w, h, out_w, out_h);
			g_fg.state.store(ok ? 2 : -1, std::memory_order_release);
			if (!ok) { // (inventory C2: off for the session, the menu still showed it on)
				ImagePipeline::ReportFallback("framegen", FrameGenName(static_cast<FrameGenMode>(g_framegen.load())), "Off",
				                              "its guide buffer could not be set up (see the log)");
			}
		}).detach();
	}
	return st == 2;
}
// The title's depth and motion vectors into a free set: two pack dispatches after the accumulate dispatch.
// Caller holds g_mutex. Sets s.fg_set on success.
// TAA calibration (taa_static_v1): where each guide set's luminance planes are, for the calibration to read.
struct CalPlanes {
	uint64_t in_off = 0, out_off = 0;
	uint32_t in_w = 0, in_h = 0, out_w = 0, out_h = 0;
	bool     valid = false;
};
std::array<CalPlanes, kFgSets> g_cal_planes {}; // (g_fg.mutex)
// One cal_luma.s dispatch: `t`'s luminance at the centre of each `factor` block into the plane at `off` (w x h).
void EmitCalLuma(const ShaderTextureResource& t, uint64_t table_off, uint64_t off, uint32_t w, uint32_t h, uint32_t factor,
                 bool compute_ring, std::vector<uint32_t>& ib) {
	auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table_off);
	for (unsigned i = 0; i < 8; i++) p[i] = t.fields[i];
	const uint64_t base = g_fg.buf.va + off;
	p[8]  = static_cast<uint32_t>(base);
	p[9]  = (static_cast<uint32_t>(base >> 32u) & 0xffffu) | (4u << 16u); // STRIDE 4
	p[10] = g_fg.pitch * g_fg.cap_h;                                        // NUM_RECORDS
	p[11] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | (22u << 12u) | (1u << 24u);
	const uint64_t code = g_dev.control.va + kCodeCalLuma, tva = g_dev.control.va + table_off;
	const uint32_t rsrc1 = ((16u / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u);
	const uint32_t rsrc2 = (6u << 1u) | (1u << 7u) | (1u << 8u); // 6 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u});
	SetSh(ib, 0x240u, {static_cast<uint32_t>(tva), static_cast<uint32_t>(tva >> 32u), w, h, g_fg.pitch, factor});
	ib.push_back(Pkt3(0x15, 4, compute_ring)); // DISPATCH_DIRECT
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u));
}
void FgEmit(Snapshot& s, uint32_t slot, unsigned& table, bool compute_ring, std::vector<uint32_t>& ib) {
	const auto& d = s.res[kDepth];
	const auto& m = s.res[kMotion];
	// (a statically discovered TAA: any plain 2D formats, fg_guides.s reads them through image_load)
	const bool formats_ok = Prof().taa_calibrate || (static_cast<uint32_t>(d.t.Format()) == 22u &&
	                         (static_cast<uint32_t>(m.t.Format()) == 29u || (Prof().taa_raster && static_cast<uint32_t>(m.t.Format()) == 71u)));
	if (!d.present || !m.present || !Plain2D(d.t) || !Plain2D(m.t) || !formats_ok) {
		static std::atomic<unsigned> told {0};
		if (told.fetch_add(1) < 3) {
			LogJson("{\"event\":\"framegen_guides\",\"skipped\":\"inputs\",\"depth_present\":%d,\"motion_present\":%d,\"depth_plain\":%d,"
			        "\"motion_plain\":%d,\"depth_format\":%u,\"motion_format\":%u,\"depth_type\":%u,\"motion_type\":%u}",
			        d.present ? 1 : 0, m.present ? 1 : 0, Plain2D(d.t) ? 1 : 0, Plain2D(m.t) ? 1 : 0, static_cast<unsigned>(d.t.Format()),
			        static_cast<unsigned>(m.t.Format()), static_cast<unsigned>(d.t.Type()), static_cast<unsigned>(m.t.Type()));
		}
		// (diagnostic) What the title bound as motion instead: its layout, and how much of its start is not zero.
		if (static std::atomic<unsigned> told_motion {0}; m.present && told_motion.fetch_add(1) < 3) {
			const uint64_t base = m.t.Base40();
			uint32_t       nonzero = 0, first = 0;
			const auto*    p       = reinterpret_cast<const volatile uint32_t*>(base);
			for (uint32_t i = 0; base != 0 && i < 65536; i++) {
				const uint32_t v = p[i];
				if (v != 0 && nonzero++ == 0) first = v;
			}
			LogJson("{\"event\":\"motion_input\",\"invocation\":%llu,\"base\":\"0x%llx\",\"size\":[%u,%u],\"depth_size\":[%u,%u],"
			        "\"format\":%u,\"tile\":%u,\"dims\":[%u,%u],\"nonzero_of_65536\":%u,\"first_nonzero\":\"0x%08x\","
			        "\"fields\":[\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\",\"0x%08x\"]}",
			        static_cast<unsigned long long>(s.id), static_cast<unsigned long long>(base), m.t.Width5() + 1u, m.t.Height5() + 1u,
			        d.t.Width5() + 1u, d.t.Height5() + 1u, static_cast<unsigned>(m.t.Format()), static_cast<unsigned>((m.t.fields[3] >> 20u) & 31u),
			        s.dims[kMotion][0], s.dims[kMotion][1], nonzero, first, m.t.fields[0], m.t.fields[1], m.t.fields[2], m.t.fields[3],
			        m.t.fields[4], m.t.fields[5], m.t.fields[6], m.t.fields[7]);
		}
		return;
	}
	const uint32_t w = s.dims[kDepth][0], h = s.dims[kDepth][1];
	const uint32_t fit_factor = GuideFactor(w, h);
	if ((w + fit_factor - 1) / fit_factor > g_fg.cap_w || (h + fit_factor - 1) / fit_factor > g_fg.cap_h || s.dims[kMotion] != s.dims[kDepth] ||
	    table + 2 > kTablesPerSlot) {
		static std::atomic<unsigned> told {0};
		if (told.fetch_add(1) < 3) {
			LogJson("{\"event\":\"framegen_guides\",\"skipped\":\"sizes\",\"depth\":[%u,%u],\"motion\":[%u,%u],\"color\":[%u,%u],"
			        "\"capacity\":[%u,%u],\"depth_format\":%u,\"motion_format\":%u}",
			        w, h, s.dims[kMotion][0], s.dims[kMotion][1], s.dims[kColor][0], s.dims[kColor][1], g_fg.cap_w, g_fg.cap_h,
			        static_cast<unsigned>(d.t.Format()), static_cast<unsigned>(m.t.Format()));
		}
		return;
	}
	int k = -1;
	for (int i = 0; i < kFgSets && k < 0; i++) {
		int expect = 0;
		if (g_fg.set[i].compare_exchange_strong(expect, 1)) k = i;
	}
	if (k < 0) { // all busy: the oldest complete set the presenter has not taken, never the newest one (its flip
		         // may not have come yet: taking it would leave that flip without guides)
		uint64_t oldest   = ~0ull;
		int      pick     = -1;
		int      complete = 0;
		{
			std::lock_guard lock(g_fg.mutex);
			for (int i = 0; i < kFgSets; i++) {
				if (g_fg.set[i].load() == 2) {
					complete++;
					if (g_fg.frame[i].seq < oldest) {
						oldest = g_fg.frame[i].seq;
						pick   = i;
					}
				}
			}
		}
		if (complete < 2) {
			pick = -1;
		}
		int expect = 2;
		if (pick >= 0 && g_fg.set[pick].compare_exchange_strong(expect, 1)) k = pick;
		static std::atomic<uint64_t> recycled {0}; // (each one leaves that set's flip without guides)
		const uint64_t               n = recycled.fetch_add(1) + 1;
		if (n <= 3 || n % 300 == 0) {
			LogJson("{\"event\":\"framegen_guides\",\"recycled\":%llu,\"invocation\":%llu,\"got\":%d}", static_cast<unsigned long long>(n),
			        static_cast<unsigned long long>(s.id), k >= 0 ? 1 : 0);
		}
	}
	if (k < 0) {
		return;
	}
	const uint32_t factor = GuideFactor(w, h);
	const uint32_t ow = (w + factor - 1) / factor, oh = (h + factor - 1) / factor;
	const uint64_t depth_off = static_cast<uint64_t>(g_fg.planes) * k * g_fg.plane_bytes, motion_off = depth_off + g_fg.plane_bytes;
	// Table (two slots): depth T#, motion T#, then a V# over each plane (4-byte elements, untyped stores).
	const uint64_t t = kTables + (slot * kTablesPerSlot + table) * 64u;
	table += 2;
	{
		auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + t);
		for (unsigned i = 0; i < 8; i++) {
			p[i]     = d.t.fields[i];
			p[8 + i] = m.t.fields[i];
		}
		const uint64_t bases[2] = {g_fg.buf.va + depth_off, g_fg.buf.va + motion_off};
		const uint32_t fmts[2]  = {22u, 29u};
		for (unsigned v = 0; v < 2; v++) {
			p[16 + v * 4 + 0] = static_cast<uint32_t>(bases[v]);
			p[16 + v * 4 + 1] = (static_cast<uint32_t>(bases[v] >> 32u) & 0xffffu) | (4u << 16u); // STRIDE 4
			p[16 + v * 4 + 2] = g_fg.pitch * g_fg.cap_h;                                        // NUM_RECORDS
			p[16 + v * 4 + 3] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | ((fmts[v] & 0x7fu) << 12u) | (1u << 24u);
		}
		p[24] = w - 1u;
		p[25] = Prof().taa_display_mirror_x && s.stage != 5 && s.stage != kPssrStage ? 1u : 0u;
		p[26] = FgDepthFlags() & 1u;
		p[27] = Prof().taa_depth_linear ? 1u : 0u; // fg_guides.s converts linear view depth
	}
	const uint64_t code = g_dev.control.va + kCodeFgGuides, tva = g_dev.control.va + t;
	const uint32_t rsrc1 = ((16u / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // 16 VGPRs wave64, denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (6u << 1u) | (1u << 7u) | (1u << 8u);                          // 6 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u});
	SetSh(ib, 0x240u, {static_cast<uint32_t>(tva), static_cast<uint32_t>(tva >> 32u), ow, oh, g_fg.pitch, factor});
	ib.push_back(Pkt3(0x15, 4, compute_ring)); // DISPATCH_DIRECT
	ib.push_back((ow + 7u) / 8u);
	ib.push_back((oh + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u));
	// Calibration: the colour input's luminance at the guides' size, and the output's at its own (an upscaling TAA's
	// output is larger); both after the title's TAA ran (this pack follows its dispatch).
	CalPlanes cp {};
	if (Calibrating() && g_fg.planes >= 4 && s.res[kColor].present && s.res[kOutput].present && Plain2D(s.res[kColor].t) &&
	    Plain2D(s.res[kOutput].t)) {
		const uint32_t cw = s.dims[kColor][0], ch = s.dims[kColor][1], xw = s.dims[kOutput][0], xh = s.dims[kOutput][1];
		const uint32_t fo = std::max<uint32_t>(1, (xh + 719) / 720);
		const uint32_t ow2 = (xw + fo - 1) / fo, oh2 = (xh + fo - 1) / fo;
		if (cw == w && ch == h && ow2 <= g_fg.cap_w && oh2 <= g_fg.cap_h) {
			cp = {depth_off + 2u * g_fg.plane_bytes, depth_off + 3u * g_fg.plane_bytes, ow, oh, ow2, oh2, true};
			EmitCalLuma(s.res[kColor].t, kCalTables + (k * 2u) * 64u, cp.in_off, ow, oh, factor, compute_ring, ib);
			EmitCalLuma(s.res[kOutput].t, kCalTables + (k * 2u + 1u) * 64u, cp.out_off, ow2, oh2, fo, compute_ring, ib);
		}
	}
	FgFrame f {};
	f.seq        = s.id;
	f.set        = k;
	f.depth      = {depth_off, ow, oh, g_fg.pitch};
	f.motion     = {motion_off, ow, oh, g_fg.pitch};
	f.capacity_w = g_fg.cap_w;
	f.capacity_h = g_fg.cap_h;
	f.render_w   = w;
	f.render_h   = h;
	f.factor     = factor;
	f.output_w   = s.Field<uint32_t>(0x700);
	f.output_h   = s.Field<uint32_t>(0x704);
	// The title's vectors are in UV units, its scale and jitter in render pixels: both for the reduced size here.
	f.jitter[0]  = s.Field<float>(0x6e8) * static_cast<float>(ow) / static_cast<float>(w);
	f.jitter[1]  = s.Field<float>(0x6ec) * static_cast<float>(oh) / static_cast<float>(h);
	f.mv_scale[0] = s.Field<float>(0x6f0) * static_cast<float>(ow) / static_cast<float>(w);
	f.mv_scale[1] = s.Field<float>(0x6f4) * static_cast<float>(oh) / static_cast<float>(h);
	if (Prof().taa_display_mirror_x && s.stage != 5) {
		// The guides' samples were mirrored by fg_guides.s. Reflect X displacements and jitter too; their Y convention
		// stays the title's. Keep the title's native convention for HLX, which operates before the final composite.
		f.mv_scale[0] = -f.mv_scale[0];
		f.jitter[0]   = -f.jitter[0];
	}
	f.frame_ms   = s.Field<float>(0x710);
	f.reset      = s.Field<uint8_t>(0x718) != 0;
	f.near_plane = s.Field<float>(0x71c);
	f.far_plane  = s.Field<float>(0x720);
	f.fov_y      = s.Field<float>(0x724);
	if (s.stage == kPssrStage && s.pssr_range[0] > 0.0f && s.pssr_range[1] > s.pssr_range[0]) {
		// (PSSR route) The packet's depth_range: PPSA38500's projection near and far planes (David's 1c53e545a matched them
		// against the scene's projection matrix). The FOV stays the profile's: the packet carries none.
		f.near_plane = s.pssr_range[0];
		f.far_plane  = s.pssr_range[1];
	}
	if (s.stage == kPssrStage && s.pssr_fov > 0.0f) f.fov_y = s.pssr_fov; // (KYTY_PSSR_FG_LIVE_FOV: the scene's projection)
	{
		std::lock_guard lock(g_fg.mutex);
		g_fg.frame[k]      = f;
		g_cal_planes[k]    = cp;
	}
	s.fg_set = k;
	g_fg_translated.store(s.id, std::memory_order_release);
}
// ---- TAA calibration (taa_static_v1, taaCalibration.h) --------------------------------------------------------------
// While it runs the title's TAA stays (no HLX, no frame generation): each TAA invocation snapshots the constants the
// TAA reads (TaaCapture), each finished guide set gives the luminance planes (CalFeed). The verdicts replace what a
// hand-made profile would say (jitter, exposure, vector convention, depth convention) and are kept next to the profile
// (<profile>.calibration.json), so the next launch starts calibrated.
namespace Cal = TaaCalibration;
using Profiles::JFloat;
using Profiles::JU64;
size_t TryRead(uint64_t va, void* dst, size_t n);
bool   ResolvePath(const uint32_t* ud, uint32_t have, const TitleProfile::Path& path, uint64_t* out);
bool   ReadPath(const uint32_t* ud, uint32_t have, const TitleProfile::Path& path, void* dst, size_t n, uint64_t* where = nullptr);
struct CalResult {
	bool               jitter_buffer = false;
	TitleProfile::Path jitter_path;
	uint32_t           jitter_dword = 0, jitter_dword_y = 1;
	Cal::JitterUnits   jitter_units = Cal::JitterUnits::Uv;
	double             jitter_kx = 0, jitter_ky = 0; // image-measured: render pixels per constant unit, sign included (0: units)
	bool               exposure_none = true, exposure_buffer = false;
	TitleProfile::Path exposure_path;
	uint32_t           exposure_dword = 0;
	Cal::Convention    mv {};
	bool               depth_inverted = true;
};
std::mutex                                           g_cal_mutex;
std::atomic<int>                                     g_cal_state {0}; // 0 not loaded, 1 collecting, 2 done
CalResult                                            g_cal;            // (g_cal_mutex until done; read-only after)
std::map<uint64_t, std::vector<std::vector<float>>> g_cal_snaps;      // TAA invocation -> constant blocks
std::map<uint64_t, double>                           g_cal_ratio;      // TAA invocation -> output / input luminance
std::vector<float>                                   g_cal_prev_luma;  // the last fed frame's input luminance
uint64_t                                             g_cal_prev_id = 0;
Cal::VectorVotes                                     g_cal_votes;
std::optional<bool>                                  g_cal_depth;
uint32_t                                             g_cal_rw = 0, g_cal_rh = 0;
uint64_t                                             g_cal_fed = 0;
std::atomic<uint64_t>                                g_cal_snap_failures {0}, g_cal_ratio_rejects {0};
std::map<uint64_t, Cal::Shift>                       g_cal_shifts;     // TAA invocation -> its content displacement from the previous one (static pixels)
std::vector<Cal::JitterFit>                          g_cal_fits;       // the image-measured jitter's best candidates (last verdict)
size_t                                               g_cal_fit_pairs = 0; // the static frame pairs that fit used

std::string CalPath() {
	const TitleProfile& P = Prof();
	if (const char* e = std::getenv("KYTY_UPSCALER_CALIBRATION")) return e;
	if (P.path.empty()) return {};
	std::string out = P.path;
	if (out.size() > 5 && out.compare(out.size() - 5, 5, ".json") == 0) out.resize(out.size() - 5);
	return out + ".calibration.json";
}
const char* UnitsName(Cal::JitterUnits u) {
	return u == Cal::JitterUnits::Uv ? "uv" : u == Cal::JitterUnits::Ndc ? "ndc" : "pixels";
}
bool UnitsFrom(const std::string& s, Cal::JitterUnits* u) {
	if (s == "uv") *u = Cal::JitterUnits::Uv;
	else if (s == "ndc") *u = Cal::JitterUnits::Ndc;
	else if (s == "pixels") *u = Cal::JitterUnits::Pixels;
	else return false;
	return true;
}
nlohmann::json PathJson(const TitleProfile::Path& p) {
	nlohmann::json j = nlohmann::json::array({p.ud});
	for (uint32_t o: p.offs) j.push_back(o);
	return j;
}
// A block of the calibration snapshot: the buffers first, then the tables (TitleProfile taa_cal_*).
bool BlockIsBuffer(uint32_t b) {
	return b < Prof().taa_cal_buffers.size();
}
const TitleProfile::Path& BlockPath(uint32_t b) {
	const TitleProfile& P = Prof();
	return b < P.taa_cal_buffers.size() ? P.taa_cal_buffers[b] : P.taa_cal_tables[b - P.taa_cal_buffers.size()];
}
constexpr size_t kCalBufferBytes = 2048, kCalTableBytes = 1024; // (2 KiB: Marvel's Wolverine's TAA reads its constants up to +1760)
// The float at dword `d` of block (`is_buffer`, `path`) for this invocation's user data.
bool ReadCalFloat(const uint32_t* ud, uint32_t have, bool is_buffer, const TitleProfile::Path& path, uint32_t d, float* out) {
	if (is_buffer) {
		uint32_t v[4] {};
		if (!ReadPath(ud, have, path, v, 16)) return false;
		const uint64_t base = static_cast<uint64_t>(v[0]) | (static_cast<uint64_t>(v[1] & 0xffffu) << 32u);
		return base >= 0x10000 && TryRead(base + d * 4u, out, 4) == 4 && std::isfinite(*out);
	}
	uint64_t at = 0;
	return ResolvePath(ud, have, path, &at) && TryRead(at + d * 4u, out, 4) == 4 && std::isfinite(*out);
}

void CalPersist() {
	const std::string out = CalPath();
	if (out.empty()) return;
	const TitleProfile& P = Prof();
	nlohmann::json      j;
	j["schema"]      = "kyty-taa-calibration";
	j["sha256"]      = P.sha256;
	j["shader_hash"] = [&] {
		char b[24];
		std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(P.taa_hash));
		return std::string(b);
	}();
	j["jitter"] = {{"block", g_cal.jitter_buffer ? "buffer" : "table"}, {"path", PathJson(g_cal.jitter_path)},
	               {"dword", g_cal.jitter_dword}, {"units", UnitsName(g_cal.jitter_units)}, {"dword_y", g_cal.jitter_dword_y}};
	if (g_cal.jitter_kx != 0) {
		j["jitter"]["method"] = "image_shift";
		j["jitter"]["scale"]  = {g_cal.jitter_kx, g_cal.jitter_ky};
	}
	if (g_cal.exposure_none) {
		j["exposure"] = nullptr;
	} else {
		j["exposure"] = {{"block", g_cal.exposure_buffer ? "buffer" : "table"}, {"path", PathJson(g_cal.exposure_path)},
		                 {"dword", g_cal.exposure_dword}};
	}
	j["motion_vectors"] = {{"sx", g_cal.mv.sx}, {"sy", g_cal.mv.sy}, {"units", UnitsName(g_cal.mv.units)}};
	j["depth_inverted"] = g_cal.depth_inverted;
	const std::string tmp = out + ".tmp" + std::to_string(getpid());
	if (FILE* f = std::fopen(tmp.c_str(), "w")) {
		const std::string text = j.dump(1) + "\n";
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
		std::rename(tmp.c_str(), out.c_str());
	}
}
// A calibration saved by an earlier launch of this executable and TAA shader.
bool CalLoad() {
	const std::string path = CalPath();
	std::ifstream     in(path);
	if (path.empty() || !in) return false;
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const Json        j = Json::parse(text, nullptr, false);
	const TitleProfile& P = Prof();
	if (j.is_discarded() || JStr(JGet(&j, "sha256")) != P.sha256 ||
	    std::strtoull(JStr(JGet(&j, "shader_hash")).c_str(), nullptr, 16) != P.taa_hash) {
		return false;
	}
	CalResult   r;
	const Json* ji = JGet(&j, "jitter");
	uint64_t    d  = 0;
	if (!JPath(JGet(ji, "path"), &r.jitter_path) || !JU64(JGet(ji, "dword"), &d) || !UnitsFrom(JStr(JGet(ji, "units")), &r.jitter_units)) {
		return false;
	}
	r.jitter_dword  = static_cast<uint32_t>(d);
	r.jitter_dword_y = JU64(JGet(ji, "dword_y"), &d) ? static_cast<uint32_t>(d) : r.jitter_dword + 1u;
	r.jitter_buffer = JStr(JGet(ji, "block")) == "buffer";
	if (const Json* sc = JGet(ji, "scale"); JStr(JGet(ji, "method")) == "image_shift" && sc != nullptr && sc->is_array() && sc->size() == 2) {
		r.jitter_kx = JFloat(&(*sc)[0], 0.0f);
		r.jitter_ky = JFloat(&(*sc)[1], 0.0f);
	}
	// A profile that wants the jitter measured from the image does not take an older, constant-only calibration.
	if (P.taa_jitter_from_image && (r.jitter_kx == 0 || r.jitter_ky == 0)) return false;
	const Json* ex  = JGet(&j, "exposure");
	r.exposure_none = ex == nullptr || ex->is_null();
	if (!r.exposure_none) {
		if (!JPath(JGet(ex, "path"), &r.exposure_path) || !JU64(JGet(ex, "dword"), &d)) return false;
		r.exposure_dword  = static_cast<uint32_t>(d);
		r.exposure_buffer = JStr(JGet(ex, "block")) == "buffer";
	}
	const Json* mv = JGet(&j, "motion_vectors");
	if (mv == nullptr || !UnitsFrom(JStr(JGet(mv, "units")), &r.mv.units)) return false;
	r.mv.sx            = JFloat(JGet(mv, "sx"), -1.0f) < 0 ? -1 : 1;
	r.mv.sy            = JFloat(JGet(mv, "sy"), -1.0f) < 0 ? -1 : 1;
	const Json* di     = JGet(&j, "depth_inverted");
	r.depth_inverted   = di == nullptr || !di->is_boolean() || di->get<bool>();
	g_cal              = r;
	return true;
}
void CalLog(const char* how) {
	char ex[160] = "none";
	if (!g_cal.exposure_none) {
		std::snprintf(ex, sizeof(ex), "{\"block\":\"%s\",\"dword\":%u}", g_cal.exposure_buffer ? "buffer" : "table", g_cal.exposure_dword);
	}
	LogJson("{\"event\":\"taa_calibration\",\"how\":\"%s\",\"jitter\":{\"block\":\"%s\",\"path\":\"%s\",\"dword\":%u,\"dword_y\":%u,\"units\":\"%s\",\"scale\":[%.6g,%.6g]},"
	        "\"exposure\":%s,\"motion_vectors\":{\"sx\":%d,\"sy\":%d,\"units\":\"%s\"},\"depth_inverted\":%d,\"frames\":%zu,\"shifts\":%zu}",
	        how, g_cal.jitter_buffer ? "buffer" : "table", PathJson(g_cal.jitter_path).dump().c_str(), g_cal.jitter_dword, g_cal.jitter_dword_y,
	        UnitsName(g_cal.jitter_units), g_cal.jitter_kx, g_cal.jitter_ky, g_cal.exposure_none ? "null" : ex,
	        g_cal.mv.sx, g_cal.mv.sy, UnitsName(g_cal.mv.units), g_cal.depth_inverted ? 1 : 0, g_cal_snaps.size(), g_cal_shifts.size());
}

bool Calibrating() {
	const TitleProfile& P = Prof();
	if (!P.taa_calibrate) return false;
	int st = g_cal_state.load(std::memory_order_acquire);
	if (st == 0) {
		std::lock_guard lock(g_cal_mutex);
		st = g_cal_state.load(std::memory_order_relaxed);
		if (st == 0) {
			if (CalLoad()) {
				CalLog("loaded");
				st = 2;
			} else {
				st = 1;
				LogJson("{\"event\":\"taa_calibration\",\"how\":\"started\",\"buffers\":%zu,\"tables\":%zu}", P.taa_cal_buffers.size(),
				        P.taa_cal_tables.size());
			}
			g_cal_state.store(st, std::memory_order_release);
		}
	}
	return st == 1;
}
// Calibrated with an exposure factor (the title's TAA writes colour x exposure): HLX's output is scaled likewise.
bool CalibratedExposure() {
	return Prof().taa_calibrate && g_cal_state.load(std::memory_order_acquire) == 2 && !g_cal.exposure_none;
}
// Calibrated: HDR colour, the measured depth convention (reversed Z taken as infinite), auto exposure, dynamic res.
bool CalibratedHlxFlags(uint32_t* flags) {
	if (!Prof().taa_calibrate || g_cal_state.load(std::memory_order_acquire) != 2) return false;
	*flags = 0x1u | (g_cal.depth_inverted || Prof().taa_depth_linear ? 0x18u : 0u) | 0x20u | 0x40u;
	return true;
}

// TaaCapture, while calibrating: this invocation's constants (fixed-size blocks; a frame whose reads fail is skipped).
void CalSnapshot(uint64_t id, const uint32_t* ud, uint32_t have, uint32_t rw, uint32_t rh) {
	const TitleProfile&             P = Prof();
	// On the translator: one lock attempt per read, as before (its size-halving retries would each wait 1.5 ms: the open-world title
	// 11-27 went to 51 ms per frame). The snapshot thread (t_blocking_reads) waits for the lock instead.
	struct NoRetry {
		bool prev = t_no_retry;
		NoRetry() { t_no_retry = !t_blocking_reads; }
		~NoRetry() { t_no_retry = prev; }
	} no_retry;
	std::vector<std::vector<float>> blocks;
	// Fixed-size blocks; what cannot be read stays zero (a table ending before 1 KiB, a buffer smaller than 256 bytes):
	// zeros never pass as jitter or exposure. A frame where nothing could be read is skipped.
	bool any = false;
	for (const auto& path: P.taa_cal_buffers) {
		const size_t       cap = P.taa_cal_buffer_bytes; // (profile constants.buffer_bytes; 2 KiB unless it says more)
		std::vector<float> b(cap / 4, P.taa_jitter_from_image ? NAN : 0.0f);
		uint32_t           v[4] {};
		if (ReadPath(ud, have, path, v, 16)) {
			const uint64_t base = static_cast<uint64_t>(v[0]) | (static_cast<uint64_t>(v[1] & 0xffffu) << 32u);
			size_t         n    = std::min<size_t>(cap, v[2] >= 16 ? v[2] : cap);
			for (; base >= 0x10000 && n >= 16; n /= 2) {
				if (TryRead(base, b.data(), n) == n) {
					any = true;
					break;
				}
			}
		}
		blocks.push_back(std::move(b));
	}
	for (const auto& path: P.taa_cal_tables) {
		std::vector<float> b(kCalTableBytes / 4, P.taa_jitter_from_image ? NAN : 0.0f);
		uint64_t           at = 0;
		if (ResolvePath(ud, have, path, &at)) {
			for (size_t n = kCalTableBytes; n >= 64; n /= 2) {
				if (TryRead(at, b.data(), n) == n) {
					any = true;
					break;
				}
			}
		}
		blocks.push_back(std::move(b));
	}
	if (!any) {
		g_cal_snap_failures.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	std::lock_guard lock(g_cal_mutex);
	g_cal_snaps[id] = std::move(blocks);
	g_cal_rw        = rw;
	g_cal_rh        = rh;
	while (g_cal_snaps.size() > 96) g_cal_snaps.erase(g_cal_snaps.begin());
}
// The snapshot thread: CalSnapshot with reads that wait for GemBacking's lock (t_blocking_reads), so a busy lock does not
// lose the frame's constants (the open-world title 11-27: 40 % of the translator's snapshots failed). The user data are copied.
void CalSnapshotAsync(uint64_t id, const uint32_t* ud, uint32_t have, uint32_t rw, uint32_t rh) {
	struct Job {
		uint64_t                 id = 0;
		std::array<uint32_t, 16> ud {};
		uint32_t                 have = 0, rw = 0, rh = 0;
	};
	static std::mutex              m;
	static std::condition_variable cv;
	static std::deque<Job>         jobs;
	static std::once_flag          start;
	std::call_once(start, [] {
		std::thread([] {
			t_blocking_reads = true;
			for (;;) {
				Job j;
				{
					std::unique_lock lock(m);
					cv.wait(lock, [] { return !jobs.empty(); });
					j = jobs.back(); // the newest frame: its constants are still the ones it used (older ones are skipped)
					jobs.clear();
				}
				if (g_cal_state.load(std::memory_order_acquire) != 1) continue;
				CalSnapshot(j.id, j.ud.data(), j.have, j.rw, j.rh);
			}
		}).detach();
	});
	Job j;
	j.id = id;
	std::memcpy(j.ud.data(), ud, sizeof(uint32_t) * 16);
	j.have = have & 0xffffu;
	j.rw   = rw;
	j.rh   = rh;
	{
		std::lock_guard lock(m);
		if (jobs.size() > 8) jobs.pop_front(); // (behind: the oldest goes)
		jobs.push_back(j);
	}
	cv.notify_one();
}
float HalfToFloat(uint16_t h) {
	const uint32_t sign = (h >> 15u) & 1u, e = (h >> 10u) & 0x1fu, m = h & 0x3ffu;
	float          v;
	if (e == 0) v = std::ldexp(static_cast<float>(m), -24);
	else if (e == 31) v = m ? NAN : INFINITY;
	else v = std::ldexp(static_cast<float>(m | 0x400u), static_cast<int>(e) - 25);
	return sign ? -v : v;
}
// With g_cal_mutex: the verdicts, once every measurement has one.
void CalVerdict() {
	std::vector<std::vector<std::vector<float>>> frames;
	std::vector<double>                          ratio;
	for (const auto& [id, snap]: g_cal_snaps) {
		if (auto it = g_cal_ratio.find(id); it != g_cal_ratio.end()) {
			frames.push_back(snap);
			ratio.push_back(it->second);
		}
	}
	const auto jitter   = Cal::FindJitter(frames, g_cal_rw, g_cal_rh);
	// (jitter_from_image) the constant pair whose change is the measured content displacement on static pixels
	std::optional<Cal::JitterFit> fit;
	if (Prof().taa_jitter_from_image && (g_cal_fed % 15) == 0) { // (every 15th fed frame: the fit copies the snapshots)
		std::vector<std::vector<std::vector<float>>> cur, prev;
		std::vector<Cal::Shift>                      sh;
		uint64_t last = 0;
		for (const auto& [id, snap]: g_cal_snaps) {
			if (last != 0 && id > last && id - last <= 4) {
				Cal::Shift sum;
				bool       all = true;
				for (uint64_t k = last + 1; k <= id && all; k++) {
					const auto s = g_cal_shifts.find(k);
					all = s != g_cal_shifts.end();
					if (all) {
						sum.dx += s->second.dx;
						sum.dy += s->second.dy;
						sum.n = std::max(sum.n, s->second.n);
					}
				}
				if (all) {
					cur.push_back(snap);
					prev.push_back(g_cal_snaps[last]);
					sh.push_back(sum);
				}
			}
			last = id;
		}
		g_cal_fits = Cal::FitJitter(cur, prev, sh, g_cal_rw, g_cal_rh);
		g_cal_fit_pairs = sh.size();
		if ((g_cal_fed % 60) == 0) {
			std::string top;
			for (const auto& f: g_cal_fits) {
				char b[320];
				std::snprintf(b, sizeof(b), "%s{\"block\":%u,\"dword\":[%u,%u],\"k\":[%.4g,%.4g],\"fit\":[%.4g,%.4g],\"r\":[%.4f,%.4f],\"max\":[%.3g,%.3g],\"pairs\":%d}",
				              top.empty() ? "" : ",", f.block, f.dword_x, f.dword_y, f.kx, f.ky, f.fit_kx, f.fit_ky, f.rx, f.ry, f.max_x, f.max_y, f.pairs);
				top += b;
			}
			LogJson("{\"event\":\"taa_calibration\",\"how\":\"jitter_from_image\",\"static_pairs\":%zu,\"usable\":%zu,\"candidates\":[%s]}", g_cal_shifts.size(),
			        sh.size(), top.c_str());
		}
	}
	const auto exposure = Cal::FindExposure(ratio, frames);
	const auto vectors  = g_cal_votes.Verdict();
	if ((g_cal_fed % 120) == 0) {
		LogJson("{\"event\":\"taa_calibration\",\"how\":\"progress\",\"frames\":%zu,\"snapshots\":%zu,\"ratios\":%zu,\"snapshot_failures\":%llu,"
		        "\"ratio_rejects\":%llu,\"jitter\":%d,\"exposure\":%d,\"vector_pairs\":%d,\"decisive\":%d,\"depth\":%d}",
		        frames.size(), g_cal_snaps.size(), g_cal_ratio.size(), static_cast<unsigned long long>(g_cal_snap_failures.load()),
		        static_cast<unsigned long long>(g_cal_ratio_rejects.load()), jitter ? 1 : 0, exposure ? 1 : 0, g_cal_votes.pairs,
		        g_cal_votes.decisive, g_cal_depth ? 1 : 0);
	}
	// The measured displacement (r >= 0.9 both axes, 16+ frame pairs, a unit that fits), ahead of the runner-up, and the
	// same constant pair three evaluations running (the open-world title 11-27: r 0.93..0.98 window to window, the same dwords each time).
	if (Prof().taa_jitter_from_image && (g_cal_fed % 15) == 0) {
		static uint64_t  stable_key = ~0ull;
		static int       stable_n   = 0;
		const bool good = !g_cal_fits.empty() && g_cal_fits[0].Score() >= 0.9 && g_cal_fits[0].pairs >= 16 &&
		                  (g_cal_fits.size() < 2 || g_cal_fits[1].Score() < g_cal_fits[0].Score() - 0.05);
		const uint64_t key = good ? (static_cast<uint64_t>(g_cal_fits[0].block) << 40u) | (static_cast<uint64_t>(g_cal_fits[0].dword_x) << 20u) |
		                                g_cal_fits[0].dword_y
		                          : ~0ull;
		stable_n   = good && key == stable_key ? stable_n + 1 : (good ? 1 : 0);
		stable_key = key;
		if (stable_n >= 3) fit = g_cal_fits[0];
	}
	if (frames.size() < 32 || !(Prof().taa_jitter_from_image ? fit.has_value() : jitter.has_value()) || !exposure || !vectors || !g_cal_depth) return;
	CalResult r;
	if (fit) {
		r.jitter_buffer  = BlockIsBuffer(fit->block);
		r.jitter_path    = BlockPath(fit->block);
		r.jitter_dword   = fit->dword_x;
		r.jitter_dword_y = fit->dword_y;
		r.jitter_units   = Cal::JitterUnits::Pixels;
		r.jitter_kx      = fit->kx;
		r.jitter_ky      = fit->ky;
	} else {
		r.jitter_buffer   = BlockIsBuffer(jitter->source);
		r.jitter_path     = BlockPath(jitter->source);
		r.jitter_dword    = jitter->dword;
		r.jitter_dword_y  = jitter->dword + 1u;
		r.jitter_units    = jitter->units;
	}
	r.exposure_none   = exposure->none;
	if (!exposure->none) {
		r.exposure_buffer = BlockIsBuffer(exposure->source);
		r.exposure_path   = BlockPath(exposure->source);
		r.exposure_dword  = exposure->dword;
	}
	r.mv             = *vectors;
	r.depth_inverted = *g_cal_depth;
	g_cal            = r;
	g_cal_state.store(2, std::memory_order_release);
	CalLog("measured");
	std::thread(CalPersist).detach();
}
// The worker, as guide set `k` completes while calibrating: its luminance planes, vectors and depth.
void CalFeed(int k) {
	FgFrame   f;
	CalPlanes cp;
	{
		std::lock_guard lock(g_fg.mutex);
		f  = g_fg.frame[k];
		cp = g_cal_planes[k];
	}
	if (!cp.valid || g_fg.buf.cpu == nullptr) return;
	g_fg.buf.Sync(true, true);
	const uint8_t* base  = g_fg.buf.cpu;
	const uint32_t pitch = g_fg.pitch;
	auto mean = [&](uint64_t off, uint32_t w, uint32_t h) {
		const float* p = reinterpret_cast<const float*>(base + off);
		double       s = 0;
		size_t       n = 0;
		for (uint32_t y = 0; y < h; y += 2) {
			for (uint32_t x = 0; x < w; x += 2) {
				const float v = p[static_cast<size_t>(y) * pitch + x];
				if (std::isfinite(v) && v >= 0.0f && v < 65504.0f) {
					s += v;
					n++;
				}
			}
		}
		return n > 0 ? s / static_cast<double>(n) : 0.0;
	};
	const double in_mean = mean(cp.in_off, cp.in_w, cp.in_h), out_mean = mean(cp.out_off, cp.out_w, cp.out_h);
	std::vector<float> luma(static_cast<size_t>(pitch) * cp.in_h);
	std::memcpy(luma.data(), base + cp.in_off, luma.size() * 4);
	std::vector<float> mv(static_cast<size_t>(pitch) * f.motion.height * 2);
	{
		const uint32_t* m = reinterpret_cast<const uint32_t*>(base + f.motion.offset);
		for (size_t i = 0; i < static_cast<size_t>(pitch) * f.motion.height; i++) {
			mv[i * 2]     = HalfToFloat(static_cast<uint16_t>(m[i] & 0xffffu));
			mv[i * 2 + 1] = HalfToFloat(static_cast<uint16_t>(m[i] >> 16u));
		}
	}
	std::optional<bool> depth;
	{
		const float* d = reinterpret_cast<const float*>(base + f.depth.offset);
		std::vector<float> rows;
		rows.reserve(static_cast<size_t>(f.depth.width) * f.depth.height);
		for (uint32_t y = 0; y < f.depth.height; y++) rows.insert(rows.end(), d + static_cast<size_t>(y) * pitch, d + static_cast<size_t>(y) * pitch + f.depth.width);
		depth = Cal::DepthInverted(rows.data(), rows.size());
	}
	g_fg.buf.Sync(false, true);
	std::lock_guard lock(g_cal_mutex);
	if (g_cal_state.load(std::memory_order_relaxed) != 1) return;
	g_cal_fed++;
	if (in_mean > 1e-6 && out_mean > 0.0) {
		g_cal_ratio[f.seq] = out_mean / in_mean;
	} else {
		g_cal_ratio_rejects.fetch_add(1, std::memory_order_relaxed);
	}
	while (g_cal_ratio.size() > 96) g_cal_ratio.erase(g_cal_ratio.begin());
	if (!g_cal_depth && depth) g_cal_depth = depth;
	if (Prof().taa_jitter_from_image && g_cal_prev_id != 0 && g_cal_prev_id + 1 == f.seq && g_cal_prev_luma.size() == luma.size() && f.factor == 1) {
		// With the vectors' convention known: the previous frame moved by them, the remainder is the jitter's change
		// (the camera never quite stands still in the open-world title). Before: "no motion" = a hundredth of a render pixel.
		std::optional<Cal::Shift> sh;
		if (const auto conv = g_cal_votes.Verdict()) {
			sh = Cal::CompensatedShift(g_cal_prev_luma.data(), luma.data(), mv.data(), cp.in_w, cp.in_h, pitch, f.factor,
			                           conv->sx * conv->Ux(f.render_w) / f.factor, conv->sy * conv->Uy(f.render_h) / f.factor, 12.0);
		} else {
			sh = Cal::StaticShift(g_cal_prev_luma.data(), luma.data(), mv.data(), cp.in_w, cp.in_h, pitch, f.factor, 0.01f);
		}
		if (sh) {
			g_cal_shifts[f.seq] = *sh;
			while (g_cal_shifts.size() > 96) g_cal_shifts.erase(g_cal_shifts.begin());
		}
	}
	if (g_cal_prev_id != 0 && g_cal_prev_id + 1 == f.seq && g_cal_prev_luma.size() == luma.size()) {
		g_cal_votes.Add(Cal::ScorePair(g_cal_prev_luma.data(), luma.data(), mv.data(), cp.in_w, cp.in_h, pitch, f.factor, f.render_w,
		                               f.render_h));
	}
	g_cal_prev_luma = std::move(luma);
	g_cal_prev_id   = f.seq;
	CalVerdict();
}
} // namespace

namespace {
// From the worker: the boundary's EOP passed (the copies are in memory) or the boundary was abandoned.
void FgComplete(int k, bool reached) {
	if (reached && Calibrating()) {
		CalFeed(k);
		g_fg.set[k].store(0, std::memory_order_release); // (no frame generation while calibrating: the set is free again)
		return;
	}
	int expect = 1;
	g_fg.set[k].compare_exchange_strong(expect, reached ? 2 : 0);
}

void Release(const Snapshot& s, bool run_unpack) {
	g_hlx_last_release.store(MonoSec());
	const uint32_t slot = static_cast<uint32_t>(s.id % kSlots);
	auto* flag = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kFlags + slot * 4u);
	*flag      = run_unpack ? 1u : 0u;
	*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kFailFlags + slot * 4u) = run_unpack ? 0u : 1u;
	__builtin_ia32_sfence(); // the flag (write-combined) lands before the gate opens the segment that reads it
	std::atomic_ref<uint32_t>(g_gates[slot]).store(static_cast<uint32_t>(s.id), std::memory_order_release);
	Libs::Graphics::NativeGpu::ShadowWakeHeld();
}

// KYTY_HLX_EARLY_RELEASE (dmorazasanchez's EarlyRelease): the helper has submitted this boundary's job. The fence on the
// shared output image is that job's; the next CS on the title's gfx ring waits for it in the kernel
// (ShadowSetGfxInFence), and the boundary is released now, so its rest is submitted while the helper's job still runs.
// False: release the old way, after Done. A fence already signalled right after the submission means the job is not on
// the image (the job takes ms): after a few, early release is off for the session.
void EarlyReleaseOff(const char* why, int err) {
	if (g_early_ok.exchange(false)) {
		LogJson("{\"event\":\"hlx_early_release_off\",\"why\":\"%s\",\"errno\":%d,\"released\":%llu,\"checked\":%llu,\"suspect\":%llu}", why, err,
		        static_cast<unsigned long long>(g_early_released), static_cast<unsigned long long>(g_early_checked),
		        static_cast<unsigned long long>(g_early_suspect));
	}
}
bool EarlyRelease(const Snapshot& s) {
	if (s.stage == kPssrStage) return false; // (KYTY_NATIVE_PSSR=hlx-hdr: released at Done only)
	if (!g_early_ok.load(std::memory_order_relaxed) || g_hlx_out_fd < 0) {
		return false;
	}
	if (s.compute_ring) {
		// The kernel wait goes on the gfx ring only (ShadowSetGfxInFence): a boundary on a compute ring is released the
		// old way, after the helper's Done.
		static std::atomic<bool> told {false};
		if (!told.exchange(true)) LogJson("{\"event\":\"hlx_early_release_skipped\",\"why\":\"compute ring boundary\"}");
		return false;
	}
	dma_buf_export_sync_file e {};
	e.flags = DMA_BUF_SYNC_READ; // the fences a reader of the image waits for: its writers'
	e.fd    = -1;
	if (ioctl(g_hlx_out_fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &e) != 0 || e.fd < 0) {
		EarlyReleaseOff("export_sync_file", errno);
		return false;
	}
	g_early_checked++;
	pollfd pf {e.fd, POLLIN, 0};
	if (poll(&pf, 1, 0) != 0) {
		close(e.fd);
		if (++g_early_suspect >= 8 && g_early_suspect * 4 > g_early_checked) {
			EarlyReleaseOff("fence_already_signalled", 0);
		}
		return false;
	}
	const bool set = Libs::Graphics::NativeGpu::ShadowSetGfxInFence(e.fd);
	close(e.fd);
	if (!set) {
		EarlyReleaseOff("import", 0);
		return false;
	}
	Release(s, true);
	if (++g_early_released <= 2 || g_early_released % 3000 == 0) {
		LogJson("{\"event\":\"hlx_early_release\",\"invocation\":%llu,\"released\":%llu,\"checked\":%llu,\"suspect\":%llu,\"failed\":%llu}",
		        static_cast<unsigned long long>(s.id), static_cast<unsigned long long>(g_early_released),
		        static_cast<unsigned long long>(g_early_checked), static_cast<unsigned long long>(g_early_suspect),
		        static_cast<unsigned long long>(g_early_failed));
	}
	return true;
}

// Stops the helper: closes its socket (it exits), unmaps and frees the imported textures, waits for its process
// to go, and leaves the device to be set up again (a new helper) when HLX is wanted next. Worker thread only.
bool DeferFreeOn() {
	static const bool on = HlxEnvOn("KYTY_HLX_DEFER_FREE");
	return on;
}
void FreeImports(const std::vector<uint64_t>& handles) {
	auto*    gem = Libs::LibKernel::Memory::GetGemBacking();
	uint32_t gpu = gem != nullptr ? gem->KfdGpuId() : 0;
	for (const uint64_t h: handles) {
		kfd_ioctl_unmap_memory_from_gpu_args um {};
		um.handle               = h;
		um.device_ids_array_ptr = reinterpret_cast<uintptr_t>(&gpu);
		um.n_devices            = 1;
		ioctl(KfdFd(), AMDKFD_IOC_UNMAP_MEMORY_FROM_GPU, &um);
		kfd_ioctl_free_memory_of_gpu_args fr {};
		fr.handle = h;
		ioctl(KfdFd(), AMDKFD_IOC_FREE_MEMORY_OF_GPU, &fr);
	}
}
// Has the GPU written (at end of pipe) every ring's last reader id of `d`?
bool RefsPassed(const DeferredImports& d) {
	if (g_dev.control.cpu == nullptr) return true;
	for (unsigned r = 0; r < std::size(d.ref); r++) {
		const uint32_t done = *reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kRefDone + r * 4u);
		if (d.ref[r] != 0 && static_cast<int32_t>(done - d.ref[r]) < 0) return false;
	}
	return true;
}
// Its marks, wanted and reached: graphics, compute, then the early copies on graphics and on compute.
std::string RefsJson(const DeferredImports& d) {
	std::string ref, done;
	for (unsigned r = 0; r < std::size(d.ref); r++) {
		const uint32_t v = g_dev.control.cpu != nullptr ? *reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kRefDone + r * 4u) : 0u;
		ref += (r != 0 ? "," : "") + std::to_string(d.ref[r]);
		done += (r != 0 ? "," : "") + std::to_string(v);
	}
	return "\"ref\":[" + ref + "],\"done\":[" + done + "]";
}
// Frees the deferred sets the GPU is done with, and those past the bound. wait_s > 0 (a new helper is about to import
// at the same addresses): waits up to wait_s for the GPU, then frees whatever is left.
void ReapDeferredHlx(double wait_s) {
	std::lock_guard lock(g_deferred_mutex);
	const double    t0 = MonoSec();
	for (;;) {
		const double now = MonoSec();
		for (auto it = g_deferred.begin(); it != g_deferred.end();) {
			const bool passed  = RefsPassed(*it);
			const bool evicted = !passed && (now - it->since > kDeferredMaxSec || (wait_s > 0 && now - t0 >= wait_s));
			if (passed || evicted) {
				FreeImports(it->handles);
				LogJson("{\"event\":\"hlx_deferred_free\",\"ms\":%.0f,\"evicted\":%d,%s}", (now - it->since) * 1e3, evicted ? 1 : 0, RefsJson(*it).c_str());
				it = g_deferred.erase(it);
			} else {
				++it;
			}
		}
		if (g_deferred.empty() || wait_s <= 0) return;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
}
void TeardownHlx() {
	if (g_hlx_out_fd >= 0) {
		close(g_hlx_out_fd);
		g_hlx_out_fd = -1;
	}
	g_prep_ok.store(false);
	g_start_ok.store(false);
	const long before = MemAvailableMiB();
	if (g_hlx >= 0) {
		close(g_hlx);
		g_hlx = -1;
	}
	// Without KYTY_HLX_DEFER_FREE the imports go now (as before). With it they wait until the GPU has passed the last
	// boundary or composite draw that reads them: work queued behind a held gate can still run after this point.
	if (DeferFreeOn() && !g_hlx_imports.empty()) {
		DeferredImports d;
		d.handles = g_hlx_imports;
		for (unsigned r = 0; r < std::size(d.ref); r++) d.ref[r] = g_ref_last[r].load();
		d.since   = MonoSec();
		if (RefsPassed(d)) {
			FreeImports(d.handles);
			LogJson("{\"event\":\"hlx_deferred_free\",\"ms\":0,\"evicted\":0,%s}", RefsJson(d).c_str());
		} else {
			{
				std::lock_guard lock(g_deferred_mutex);
				while (g_deferred.size() >= kDeferredMax) { // the bound: the oldest goes first
					FreeImports(g_deferred.front().handles);
					LogJson("{\"event\":\"hlx_deferred_free\",\"ms\":%.0f,\"evicted\":1,%s,\"why\":\"full\"}",
					        (MonoSec() - g_deferred.front().since) * 1e3, RefsJson(g_deferred.front()).c_str());
					g_deferred.erase(g_deferred.begin());
				}
				g_deferred.push_back(d);
			}
			LogJson("{\"event\":\"hlx_deferred\",\"handles\":%zu,%s}", d.handles.size(), RefsJson(d).c_str());
		}
	} else {
		FreeImports(g_hlx_imports);
	}
	g_hlx_imports.clear();
	g_dev.hlx = {};
	// The helper exits once its socket closes; its Wine process tree goes with it. Wait (5 s at most) so the next
	// helper never overlaps it.
	const double t0 = MonoSec();
	Fsr3::Join(5.0); // (the in-process FSR 3.1 server, when it was the one: its thread releases its device)
	if (!Common::ChildLauncher::Exited(g_hlx_child, 5000) && !Common::ChildLauncher::Kill(g_hlx_child, 2000)) {
		LogJson("{\"event\":\"error\",\"what\":\"the helper does not end after SIGKILL\"}");
	}
	for (bool alive = true; alive && MonoSec() - t0 < 5.0;) { // the server process proper (Wine's loader may differ)
		alive = false;
		if (DIR* d = opendir("/proc")) {
			while (dirent* e = readdir(d)) {
				char path[64], comm[32] {};
				std::snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
				if (FILE* f = std::fopen(path, "r")) {
					alive = alive || (std::fgets(comm, sizeof(comm), f) != nullptr && std::strncmp(comm, "hlx_server", 10) == 0);
					std::fclose(f);
				}
			}
			closedir(d);
		}
		if (alive) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	g_hlx_backend.store(-1);
	g_hlx_spawned_full.store(-1);
	HlxTierStop();
	g_dev.ok = false;
	g_fit_out_extent.store(false);
	g_server_state.store(0);
	// (the state first: with the request cleared before it, a frame could still be admitted to the helper that is gone)
	g_dev.state.store(0, std::memory_order_release); // set up again (a new helper) when HLX is wanted next
	g_hlx_retire.store(false);
	LogJson("{\"event\":\"hlx_stopped\",\"ms\":%.0f,\"available_mib_before\":%ld,\"available_mib_after\":%ld}", (MonoSec() - t0) * 1e3,
	        before, MemAvailableMiB());
}
// From the worker, between frames: a requested stop happens once no HLX boundary is in flight and the last one's
// unpack (it reads the shared output right after its release) has long run.
void MaybeRetireHlx() {
	if (DeferFreeOn()) ReapDeferredHlx(0);
	switch (HelperPolicy::StopStep(g_hlx_retire.load(), g_dev.state.load(std::memory_order_acquire))) { // (the state once: a start may end meanwhile)
		case HelperPolicy::Stop::Keep: return;
		case HelperPolicy::Stop::Clear: {
			int failed = -1; // (a start that failed after another choice was made: that choice has not been tried)
			if (g_dev.state.compare_exchange_strong(failed, 0)) g_server_state.store(0); // (the status and the notice read both)
			g_hlx_retire.store(false);
			return;
		}
		case HelperPolicy::Stop::Check: break;
	}
	{
		std::lock_guard g(g_mutex);
		for (const auto& [id, snap]: g_inflight) {
			if (snap->gated) return;
		}
		for (const uint64_t reader: g_pssr_readers) { // (KYTY_NATIVE_PSSR=hlx-hdr: an unpack not yet past its retire point)
			if (reader != 0) return;
		}
	}
	if (MonoSec() - g_hlx_last_release.load() < 1.0) return;
	TeardownHlx();
}

void Worker() {
	// KYTY_HLX_RT=1 (dmorazasanchez's): this hand-off worker runs SCHED_FIFO 15, as the helper's Vulkan route raises its
	// frame loop. SCHED_RESET_ON_FORK: the helper, Wine and its server started from here stay normal threads.
	if (HlxEnvOn("KYTY_HLX_RT")) {
		sched_param rt {};
		rt.sched_priority = 15;
		const int r       = sched_setscheduler(0, SCHED_FIFO | 0x40000000 /* SCHED_RESET_ON_FORK */, &rt);
		std::fprintf(stderr, "[native upscaler] KYTY_HLX_RT: hand-off worker %s\n", r == 0 ? "SCHED_FIFO 15" : std::strerror(errno));
	}
	static const unsigned dump_count = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DUMP_COUNT");
		return v != nullptr ? std::min(8u, static_cast<unsigned>(std::strtoul(v, nullptr, 10))) : 0u;
	}();
	static const unsigned dump_every = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DUMP_EVERY");
		return v != nullptr ? std::max(1u, static_cast<unsigned>(std::strtoul(v, nullptr, 10))) : 60u;
	}();
	unsigned dumped = 0;
	// The frame message for boundary `s` (kFrameMagic, or kPrepMagic for KYTY_HLX_PRERECORD).
	auto build_wire_frame = [](Snapshot& s, uint32_t magic) -> WireFrame {
		WireFrame f {};
		f.magic        = magic;
		f.id           = s.id;
		f.rw           = s.dims[kColor][0];
		f.rh           = s.dims[kColor][1];
		f.ow           = std::min(s.dims[kOutput][0], g_dev.region[kOutput].w); // (the output resolution setting)
		f.oh           = std::min(s.dims[kOutput][1], g_dev.region[kOutput].h);
		f.jitter[0]    = s.Field<float>(0x6e8);
		f.jitter[1]    = s.Field<float>(0x6ec);
		f.mv_scale[0]  = s.Field<float>(0x6f0);
		f.mv_scale[1]  = s.Field<float>(0x6f4);
		f.frame_ms     = s.Field<float>(0x710);
		f.pre_exposure = s.Field<float>(0x714);
		// A history reset is taken by the first message of the frame (a recorded one keeps it in the snapshot, so the
		// frame sent instead of a prepared one carries it too).
		if (g_hlx_reset.exchange(false)) {
			s.p[0x718] = 1u;
		}
		f.reset        = s.Field<uint8_t>(0x718);
		const int up   = g_hlx_kind.load(); // (not the choice: a frame let in before a change still goes to the old helper)
		f.backend      = up == static_cast<int>(UpscalerKind::HlxDlss) ? Wire::kBackendHlxDlss
		                 : up == static_cast<int>(UpscalerKind::Fsr3)  ? Wire::kBackendFsr3
		                                                               : Wire::kBackendHlxFsr4;
		f.camera_near     = s.Field<float>(0x71c);
		f.camera_far      = s.Field<float>(0x720);
		f.fov_y           = s.Field<float>(0x724);
		f.meters_per_unit = s.Field<float>(0x728);
		f.sharpen         = s.Field<uint8_t>(0x708);
		f.sharpness       = s.Field<float>(0x70c);
		// A Kyty upscaler (FSR 3.1's RCAS, the HLX helper's FSR 4 and DLSS sharpening, hlx_server.cpp): the Sharpening
		// row's for this game, else (-1, Game) what the title passes its own upscaler (a TAA title passes none:
		// TaaCapture fills its description with sharpening off).
		if (const int sharp = g_sharpness.load(); up != static_cast<int>(UpscalerKind::Game) && sharp >= 0) {
			f.sharpen   = sharp > 0 ? 1u : 0u;
			f.sharpness = static_cast<float>(sharp) / 10.0f;
		}
		return f;
	};
	// KYTY_HLX_PRERECORD: the boundary whose frame the helper holds recorded (0: none), and (KYTY_HLX_EARLY_START) the one
	// already sent with its fence. At most one: a new frame, a failure or a lost connection drops it (a WireGo cancel).
	uint64_t prepared_id = 0, started_id = 0;
	auto     send_go     = [](uint32_t magic, uint32_t cancel, uint64_t id) {
        Wire::WireGo g {magic, cancel, id};
        ssize_t      r;
        do {
            r = g_hlx >= 0 ? send(g_hlx, &g, sizeof(g), MSG_NOSIGNAL) : -1;
        } while (r < 0 && errno == EINTR);
        return r == static_cast<ssize_t>(sizeof(g));
	};
	auto cancel_prepared = [&]() {
		started_id = 0;
		if (prepared_id != 0) {
			send_go(Wire::kGoMagic, 1u, prepared_id);
		}
		prepared_id = 0;
	};
	for (;;) {
		Work w;
		{
			std::unique_lock lock(g_work_mutex);
			if (!g_work_cv.wait_for(lock, std::chrono::milliseconds(100), [] { return !g_work.empty(); })) {
				lock.unlock();
				if (g_hlx < 0) prepared_id = started_id = 0;
				MaybeRetireHlx();
				continue;
			}
			w = g_work.front();
			g_work.pop_front();
		}
		MaybeRetireHlx(); // (every notice: at 60 frames a second the wait above never times out)
		if (g_hlx < 0) prepared_id = started_id = 0;
		if (w.start) {
			// KYTY_HLX_EARLY_START: the CS holding the boundary is submitted. The helper, which recorded this frame
			// (kPrepMagic), gets the CS's fence and submits now, its job waiting for the fence on the GPU; the WireGo at the
			// boundary is then not needed. Otherwise nothing changes: the WireGo follows when the boundary is reached.
			bool sent = false;
			if (g_start_ok.load(std::memory_order_relaxed) && prepared_id == w.id && started_id != w.id && g_hlx >= 0 &&
			    GetMode() == Mode::Hlx) {
				Wire::WireGo g {Wire::kGoFenceMagic, 0u, w.id};
				iovec        iov {&g, sizeof(g)};
				char         ctl[CMSG_SPACE(sizeof(int))] {};
				msghdr       m {};
				m.msg_iov        = &iov;
				m.msg_iovlen     = 1;
				m.msg_control    = ctl;
				m.msg_controllen = sizeof(ctl);
				cmsghdr* c       = CMSG_FIRSTHDR(&m);
				c->cmsg_level    = SOL_SOCKET;
				c->cmsg_type     = SCM_RIGHTS;
				c->cmsg_len      = CMSG_LEN(sizeof(int));
				std::memcpy(CMSG_DATA(c), &w.start_fd, sizeof(int));
				ssize_t r;
				do {
					r = sendmsg(g_hlx, &m, MSG_NOSIGNAL);
				} while (r < 0 && errno == EINTR);
				sent = r == static_cast<ssize_t>(sizeof(g));
			}
			if (w.start_fd >= 0) close(w.start_fd);
			if (sent && EarlyReleaseWanted()) {
				// The helper submits at once and notes it: release the boundary's rest now, so the whole chain (the title's
				// job, the helper's job waiting for it, the rest waiting for the helper's) is queued in the kernel before the
				// GPU gets there. Only the note is taken (MSG_PEEK first); anything else stays for the boundary's turn.
				// 20 ms at most: the note normally follows within a fraction of a millisecond.
				pollfd pf {g_hlx, POLLIN, 0};
				if (poll(&pf, 1, 20) == 1) {
					Wire::WireSubmitted note {};
					const ssize_t       got = recv(g_hlx, &note, sizeof(note), MSG_PEEK | MSG_DONTWAIT);
					if (got == static_cast<ssize_t>(sizeof(note)) && note.magic == Wire::kSubmittedMagic && note.id == w.id) {
						(void)recv(g_hlx, &note, sizeof(note), MSG_DONTWAIT);
						std::shared_ptr<Snapshot> early;
						{
							std::lock_guard g(g_mutex);
							if (auto it = g_inflight.find(w.id); it != g_inflight.end()) early = it->second;
						}
						if (early != nullptr && early->gated && !early->released_early && EarlyRelease(*early)) {
							early->released_early = true;
						}
					}
				}
			}
			if (sent) {
				started_id = w.id;
				if (++g_early_started <= 2 || g_early_started % 3000 == 0) {
					LogJson("{\"event\":\"hlx_early_start\",\"invocation\":%llu,\"started\":%llu}", static_cast<unsigned long long>(w.id),
					        static_cast<unsigned long long>(g_early_started));
				}
			}
			continue;
		}
		if (w.prepare_only) {
			// KYTY_HLX_PRERECORD: the helper records the frame's command list while the GPU still renders up to the
			// boundary. One prepared frame at a time; not before a helper's note said it takes them, not for the first
			// frame of a network (its start or a switch: that one builds pipelines) and not after a failure.
			if (prepared_id != 0 || g_hlx < 0 || !g_prep_ok.load() || !g_hlx_healthy.load() || GetMode() != Mode::Hlx) continue;
			std::shared_ptr<Snapshot> ps;
			{
				std::lock_guard g(g_mutex);
				auto it = g_inflight.find(w.id);
				if (it == g_inflight.end()) continue;
				// Only the oldest gated boundary still owed to the helper: with an earlier one not yet sent (its EOP
				// not reached), this frame's job would go ahead of it (KYTY_HLX_EARLY_START) on the output image.
				bool older = false;
				for (auto o = g_inflight.begin(); o != it && !older; ++o) older = o->second->gated;
				if (older) continue;
				ps = it->second;
			}
			if (!ps->gated) continue;
			WireFrame f = build_wire_frame(*ps, Wire::kPrepMagic);
			if (static_cast<int>(f.backend) != g_hlx_backend.load()) continue;
			ssize_t sent;
			do {
				sent = send(g_hlx, &f, sizeof(f), MSG_NOSIGNAL);
			} while (sent < 0 && errno == EINTR);
			if (sent == sizeof(f)) {
				prepared_id = ps->id;
			}
			continue;
		}
		std::shared_ptr<Snapshot> s;
		{
			std::lock_guard g(g_mutex);
			auto it = g_inflight.find(w.id);
			if (it == g_inflight.end()) {
				continue;
			}
			s = it->second;
			g_inflight.erase(it);
		}
		if (s->fg_set >= 0) {
			FgComplete(s->fg_set, w.reached);
		}
		if (!s->gated) {
			if (w.id <= 4 || w.id % 600 == 0) {
				LogJson("{\"event\":\"framegen_boundary\",\"invocation\":%llu,\"reached\":%d,\"set\":%d,\"render\":[%u,%u],"
				        "\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"frame_ms\":%.4g,\"mv_scale\":[%.6g,%.6g],\"jitter\":[%.4g,%.4g]}",
				        static_cast<unsigned long long>(w.id), w.reached ? 1 : 0, s->fg_set, s->dims[kDepth][0], s->dims[kDepth][1],
				        s->Field<float>(0x71c), s->Field<float>(0x720), s->Field<float>(0x724), s->Field<float>(0x710),
				        s->Field<float>(0x6f0), s->Field<float>(0x6f4), s->Field<float>(0x6e8), s->Field<float>(0x6ec));
			}
			continue;
		}
		const Mode mode = GetMode();
		if (!w.reached) {
			if (prepared_id == s->id) cancel_prepared();
			if (s->stage == kPssrStage) g_hlx_reset.store(true); // (a PSSR frame the helper never saw: its history restarts)
			LogJson("{\"event\":\"fallback\",\"invocation\":%llu,\"why\":\"boundary_not_reached\"}", static_cast<unsigned long long>(w.id));
			if (!s->released_early) Release(*s, false); // (released early: its rest is on the GPU already)
			continue;
		}
		if (w.id <= 2) {
			// For tools/verify_contract.py --log: decoded from the descriptors the named jobs were verified with.
			std::string list;
			for (unsigned i = 0; i < kResCount; i++) {
				const auto& r = s->res[i];
				char        buf[320];
				std::snprintf(buf, sizeof(buf),
				              "%s{\"name\":\"%s\",\"present\":%s,\"gpu_va\":\"0x%llx\",\"size\":[%u,%u],\"format\":%u,\"tile\":%u,\"dcc\":%d,"
				              "\"write_compress\":%d,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u]}",
				              i ? "," : "", kNames[i], r.present ? "true" : "false", static_cast<unsigned long long>(r.t.Base40()),
				              r.t.Width5() + 1u, r.t.Height5() + 1u, static_cast<unsigned>(r.t.Format()), static_cast<unsigned>(r.t.TileMode()),
				              r.t.MetaCompress() ? 1 : 0, r.t.WriteCompress() ? 1 : 0, r.t.fields[0], r.t.fields[1], r.t.fields[2],
				              r.t.fields[3], r.t.fields[4], r.t.fields[5], r.t.fields[6], r.t.fields[7]);
				list += buf;
			}
			LogJson("{\"event\":\"resources\",\"invocation\":%llu,\"resources\":[%s]}", static_cast<unsigned long long>(w.id), list.c_str());
		}
		if (dumped < dump_count && (w.id == 1 || w.id % dump_every == 0)) {
			dumped++;
			for (unsigned i = 0; i < kResCount; i++) {
				if (i != kExposure) {
					Dump(*s, i);
				}
			}
		}
		if (w.id <= 4 || w.id % 600 == 0) {
			LogJson("{\"event\":\"camera\",\"invocation\":%llu,\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"meters\":%.6g,\"sharpen\":%u,\"sharpness\":%.4g}",
			        static_cast<unsigned long long>(w.id), s->Field<float>(0x71c), s->Field<float>(0x720), s->Field<float>(0x724),
			        s->Field<float>(0x728), s->Field<uint8_t>(0x708), s->Field<float>(0x70c));
			LogJson("{\"event\":\"boundary\",\"invocation\":%llu,\"mode\":\"%s\",\"render\":[%u,%u],\"output\":[%u,%u],\"jitter\":[%.6g,%.6g],"
			        "\"mv_scale\":[%.6g,%.6g],\"pre_exposure\":%.6g,\"reset\":%d,\"frame_ms\":%.4g}",
			        static_cast<unsigned long long>(w.id), ModeName(mode), s->Field<uint32_t>(0x6f8), s->Field<uint32_t>(0x6fc),
			        s->Field<uint32_t>(0x700), s->Field<uint32_t>(0x704), s->Field<float>(0x6e8), s->Field<float>(0x6ec),
			        s->Field<float>(0x6f0), s->Field<float>(0x6f4), s->Field<float>(0x714), s->Field<uint8_t>(0x718),
			        s->Field<float>(0x710));
		}
		if (mode == Mode::Hlx) {
			static double   sum_rt = 0, sum_gpu = 0, sum_hlx = 0, max_rt = 0;
			static unsigned n = 0, win_n = 0, failures = 0;
			const double    t0 = MonoSec();
			WireFrame       f  = build_wire_frame(*s, kFrameMagic);
			WireDone        d {};
			auto            io = [](ssize_t r) { return r; };
			// KYTY_HLX_PRERECORD: a frame the helper holds recorded goes with a WireGo (KYTY_HLX_EARLY_START: or went with
			// its fence already); any other prepared frame is dropped first, and this one is sent whole.
			const bool first   = static_cast<int>(f.backend) != g_hlx_backend.load();
			const bool use_go  = !first && prepared_id == s->id && g_hlx >= 0;
			const bool started = use_go && started_id == s->id;
			if (!use_go && prepared_id != 0) cancel_prepared();
			prepared_id = started_id = 0;
			ssize_t sent;
			bool    ok = false;
			// (hlx_failed says which way a frame failed: the send, a timeout, another receive error, a closed socket, a
			// malformed reply, a reply for another frame, or the server's status.)
			bool    send_ok = true;
			int     io_errno = 0;
			ssize_t last_got = 1;
			if (started) {
				ok = true; // its note and Done come on the socket as usual
			} else if (use_go) {
				ok      = send_go(Wire::kGoMagic, 0u, s->id);
				send_ok = ok;
				if (!ok) io_errno = errno;
			} else {
				do {
					sent = g_hlx >= 0 ? send(g_hlx, &f, sizeof(f), MSG_NOSIGNAL) : -1;
				} while (sent < 0 && errno == EINTR);
				ok      = sent == sizeof(f);
				send_ok = ok;
				if (!ok) io_errno = errno;
			}
			// The first frame of a network (start, or a switch: the history reset) builds its pipelines and, for
			// HLX DLSS, its NGX feature: seconds once. Every other frame keeps the 0.5 s limit.
			if (first) {
				timeval slow {15, 0};
				setsockopt(g_hlx, SOL_SOCKET, SO_RCVTIMEO, &slow, sizeof(slow));
			}
			bool released_early = s->released_early; // KYTY_HLX_EARLY_START: already at the helper's note
			while (ok) { // a late reply to an abandoned frame is skipped by id; EINTR is retried, the timeout is not
				ssize_t got;
				do {
					got = io(recv(g_hlx, &d, sizeof(d), 0));
				} while (got < 0 && errno == EINTR);
				last_got = got;
				if (got < 0) io_errno = errno;
				// A WireSubmitted note (requested by any of the pipelining switches): the helper submitted a job. It takes
				// kPrepMagic and WireGo (g_prep_ok); status bit 1, kGoFenceMagic too. KYTY_HLX_EARLY_RELEASE: this frame's
				// rest goes now and waits on the GPU.
				if (got == static_cast<ssize_t>(sizeof(Wire::WireSubmitted)) && d.magic == Wire::kSubmittedMagic) {
					if (!g_prep_ok.exchange(true)) {
						LogJson("{\"event\":\"hlx_pipelining_ready\",\"prerecord\":%d,\"early_release\":%d,\"early_start\":%d}",
						        HlxPrerecordWanted() ? 1 : 0, EarlyReleaseWanted() ? 1 : 0, EarlyStartOn() && (d.status & 2) != 0 ? 1 : 0);
					}
					if (EarlyStartOn() && (d.status & 2) != 0) g_start_ok.store(true);
					if (d.id == s->id && !released_early && EarlyRelease(*s)) {
						released_early = true;
					}
					continue;
				}
				ok = got == sizeof(d) && d.magic == kDoneMagic;
				if (!ok || d.id >= s->id) break;
			}
			ok              = ok && d.id == s->id && d.status == 0;
			if (first) {
				timeval normal {0, 500000};
				setsockopt(g_hlx, SOL_SOCKET, SO_RCVTIMEO, &normal, sizeof(normal));
			}
			const double rt = (MonoSec() - t0) * 1e3;
			if (ok) {
				// Ready means a completed frame, not merely a request sent to the helper.
				g_hlx_backend.store(static_cast<int>(f.backend));
				if (first) { // (it builds the network and its pipelines while this frame's gate is held)
					LogJson("{\"event\":\"hlx_first_frame\",\"invocation\":%llu,\"backend\":%d,\"ms\":%.0f}", static_cast<unsigned long long>(s->id),
					        static_cast<int>(f.backend), rt);
				}
				g_last_hlx_ms = d.gpu_ms_hlx;
				n++;
				win_n++;
				sum_rt += rt;
				sum_gpu += d.gpu_ms_total;
				sum_hlx += d.gpu_ms_hlx;
				max_rt = std::max(max_rt, rt);
			} else {
				failures++;
			}
			if (!ok || n == 1 || win_n >= 300) {
				LogJson("{\"event\":\"hlx\",\"invocation\":%llu,\"ok\":%d,\"frames\":%u,\"failures\":%u,\"roundtrip_ms_mean\":%.3f,"
				        "\"roundtrip_ms_max\":%.3f,\"gpu_ms_total_mean\":%.3f,\"gpu_ms_hlx_mean\":%.3f,\"render\":[%u,%u],\"output\":[%u,%u]}",
				        static_cast<unsigned long long>(s->id), ok ? 1 : 0, win_n, failures, win_n ? sum_rt / win_n : 0.0, max_rt,
				        win_n ? sum_gpu / win_n : 0.0, win_n ? sum_hlx / win_n : 0.0, f.rw, f.rh, f.ow, f.oh);
				if (ok) {
					sum_rt = sum_gpu = sum_hlx = max_rt = 0;
					win_n                               = 0;
				}
			}
			if (!ok) {
				const long  avail = MemAvailableMiB();
				const char* why   = !send_ok        ? "send"
				                    : last_got < 0  ? (io_errno == EAGAIN || io_errno == EWOULDBLOCK ? "timeout" : "recv_error")
				                    : last_got == 0 ? "closed"
				                    : last_got != static_cast<ssize_t>(sizeof(d)) || d.magic != kDoneMagic ? "bad_reply"
				                    : d.id != s->id ? "other_frame"
				                                    : "status";
				LogJson("{\"event\":\"hlx_failed\",\"invocation\":%llu,\"available_mib\":%ld,\"why\":\"%s\",\"errno\":%d,\"status\":%d,"
				        "\"reply_id\":%llu,\"waited_ms\":%.1f,\"limit_ms\":%d}",
				        static_cast<unsigned long long>(s->id), avail, why, send_ok && last_got >= 0 ? 0 : io_errno, static_cast<int>(d.status),
				        static_cast<unsigned long long>(d.id), rt, first ? 15000 : 500);
				if (avail >= 0 && avail < 200) {
					std::lock_guard lock(g_up_note_mutex);
					g_up_note = std::string(UpscalerName(static_cast<UpscalerKind>(g_upscaler.load()))) +
					            " stopped: the system ran out of memory. The game's own upscaler is running; select it again to retry.";
				}
				g_hlx_healthy.store(false); // FSR3 runs again from the next invocation on
				g_hlx_good.store(0);
				RequestHlxStop();  // and the helper's memory goes
			} else if (g_hlx_good.fetch_add(1) + 1 >= 180 && s->stage != kPssrStage) {
				PoolDemoteAsync(); // FSR3's working memory has been idle for ~3 s
			}
			if (!ok && s->stage == kPssrStage) {
				std::fprintf(stderr, "[native PSSR] helper failed for boundary %llu (packet %llu): spatial output\n",
				             static_cast<unsigned long long>(s->id), static_cast<unsigned long long>(s->source_id));
			}
			if (!released_early) {
				Release(*s, ok); // not ok: the unpack is skipped and the title's own FSR3 output stays
			} else if (!ok) {
				// KYTY_HLX_EARLY_RELEASE: released early, then the helper's job failed or never answered: this frame shows
				// what the output image holds.
				g_early_failed++;
				LogJson("{\"event\":\"hlx_early_release_failed_frame\",\"invocation\":%llu}", static_cast<unsigned long long>(s->id));
			}
			if (StallWanted() && s->id > 8) { // a frame 8 boundaries back has long resumed: its whole stall
				static double   sum_stall = 0, max_stall = 0;
				static unsigned stalls    = 0;
				auto*           p         = reinterpret_cast<volatile uint64_t*>(g_dev.control.cpu + kStamps + ((s->id - 8) % kSlots) * 16u);
				const uint64_t  a = p[0], b = p[1];
				p[0] = 0;
				p[1] = 0;
				if (a != 0 && b > a && b - a < 100000000ull) {
					const double ms = static_cast<double>(b - a) * 1e3 / 100e6; // 100 MHz GPU clock (BC-250)
					sum_stall += ms;
					max_stall = std::max(max_stall, ms);
					if (++stalls % 300 == 0) {
						LogJson("{\"event\":\"hlx_stall\",\"invocation\":%llu,\"stall_ms_mean\":%.3f,\"stall_ms_max\":%.3f,\"hlx_gpu_ms_last\":%.3f}",
						        static_cast<unsigned long long>(s->id), sum_stall / 300, max_stall, static_cast<double>(d.gpu_ms_hlx));
						sum_stall = max_stall = 0;
					}
				}
			}
			continue;
		}
		Release(*s, mode == Mode::Roundtrip || mode == Mode::Passthrough);
	}
}
void StartWorker() {
	static std::once_flag once;
	std::call_once(once, [] { std::thread(Worker).detach(); });
}
// Asks for the running helper to go: MaybeRetireHlx, on the worker, once no frame of it is in flight. The worker is started
// here too: it otherwise starts with the first frame a route hands over, and a stop asked for before that was never carried
// out (dmorazasanchez's RequestHlxRetirement; gaps.md G132).
void RequestHlxStop() {
	g_hlx_retire.store(true);
	StartWorker();
}
// KYTY_HLX_PRERECORD: the translator has reached a gated boundary (its jobs are in the translated buffer, the GPU has
// not run them yet): the worker may have the helper record the frame now. The queue holds at most one such hint per
// boundary and the worker keeps at most one recorded frame (prepared_id).
void PrerecordHint(uint64_t id) {
	if (!HlxPrerecordWanted() || !g_prep_ok.load(std::memory_order_relaxed)) {
		return;
	}
	{
		std::lock_guard wg(g_work_mutex);
		g_work.push_back({id, true, true});
	}
	g_work_cv.notify_one();
}

} // namespace

namespace {
// The title's render-resolution controller (Yotei: 16 levels (w, h) in rodata and the renderer's fixed-level
// override), from the profile. Without one nothing is written and presets stay the game's dynamic resolution.

// Automatic mode (KYTY_UPSCALER=auto, the launcher's default for a game whose profile has a supported route): the
// game's own upscaler runs until the runtime self-check has passed (RuntimeVerified), then HLX FSR 4 (or
// KYTY_UPSCALER_AUTO=hlx_dlss_e) and the requested frame generation start by themselves.
std::atomic<bool> g_auto {false};
std::atomic<int>  g_auto_upscaler {static_cast<int>(UpscalerKind::Hlx)};
std::atomic<int>  g_auto_framegen {0};
// KYTY_FRAMEGEN=auto: FSR 3 2x paces the title at half the refresh rate, so it starts only for a title that stays
// below kFgAutoBelowFps real frames a second with its upscaler running (a 60 FPS title keeps its own frames).
std::atomic<bool> g_fg_when_slow {false};
std::atomic<int>  g_fg_changes {0}; // SetFrameGen calls: a choice in the menu ends the automatic watch
constexpr double  kFgAutoBelowFps = 50.0;

// The per-game profile of the frontend (SharpEmu bridge) passes KYTY_UPSCALER=game|hlx_fsr4 and
// KYTY_UPSCALE_PRESET=dynamic|dlaa|quality|balanced|performance|ultra_performance. KYTY_NATIVE_UPSCALER=hlx and
// KYTY_NATIVE_UPSCALER_DRS_INDEX (experiment launcher) override. Nothing is written by Kyty.
// The menu file's / launcher's upscaler keys (gameMenu.cpp SaveMenuChoice, decky-plugin UPSCALERS).
UpscalerKind UpscalerFromKey(const char* k) {
	return std::strcmp(k, "hlx_fsr4") == 0        ? UpscalerKind::Hlx
	       : std::strcmp(k, "hlx_dlss_e") == 0    ? UpscalerKind::HlxDlss
	       : std::strcmp(k, "fsr3") == 0          ? UpscalerKind::Fsr3
	       : std::strcmp(k, "hlx_fsr4_full") == 0 ? UpscalerKind::HlxFull
	                                              : UpscalerKind::Game;
}
// ---- The Home menu's Render resolution rows on a mapped table (loader/renderResolution.h) ----
// The choice in effect (KYTY_RENDER_RESOLUTION at start, or the menu's), the current graphics mode's best level as a
// probe saw it, and what ApplyLevel saw the game render (for the menu's status line).
namespace RR = RenderResolution;
std::atomic<int>  g_rr_kind {0}, g_rr_value {0}; // RR::Kind, its value
std::atomic<int>  g_rr_best {-1};                // the mode's best level; -1 unknown
std::atomic<bool> g_rr_probe {false};            // asked for: find the mode's best level at the next frames
std::atomic<bool> g_rr_probing {false};
std::atomic<int>  g_rr_lo {0}, g_rr_hi {0}, g_rr_now {0}; // heights: the game's own lately (no override), now
RR::Choice RrChoice() {
	return {static_cast<RR::Kind>(g_rr_kind.load()), g_rr_value.load()};
}
int  RrLevel(const RR::Choice& c); // (after TargetHeight)
int  PresetOfLevel(int level);
void RrResolve(uint32_t h, int32_t index, bool steady);
// The Sharpening row to the upscaler in use: its own sharpening (g_sharpness, the frame message) and CAS off, or CAS.
void ApplySharpen() {
	const int  step = Libs::Graphics::PostFx::SharpenStep();
	const bool kyty = g_upscaler.load() != static_cast<int>(UpscalerKind::Game);
	g_sharpness     = kyty ? step : -1;
	Libs::Graphics::PostFx::SetSharpenStep(step, kyty);
	// Where the Sharpening row's step went (gaps.md G40): the upscaler's own (FSR 3.1's RCAS, HLX's), PostFX CAS (0..100),
	// off, or none of ours (Game: what the game asks for). Logged at start and on each change of the row or the upscaler.
	LogJson("{\"event\":\"sharpen\",\"step\":%d,\"to\":\"%s\",\"upscaler\":\"%s\",\"cas\":%d}", step,
	        ImagePipeline::SharpenTarget(step, kyty), UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())),
	        !kyty && step > 0 ? step * 10 : 0);
}

void LoadSettings() {
	if (const char* u = std::getenv("KYTY_UPSCALER")) {
		g_upscaler = static_cast<int>(UpscalerFromKey(u));
		if (std::strcmp(u, "auto") == 0) {
			g_auto = true;
			const char* a = std::getenv("KYTY_UPSCALER_AUTO");
			const auto  k = a != nullptr ? UpscalerFromKey(a) : UpscalerKind::Game;
			g_auto_upscaler = static_cast<int>(k == UpscalerKind::Game ? UpscalerKind::Hlx : k);
		}
		// HLX FSR 4 Full without its DLL (a HelixSR release without it): HLX FSR 4, which takes the same inputs.
		for (auto* a: {&g_upscaler, &g_auto_upscaler}) {
			if (a->load() == static_cast<int>(UpscalerKind::HlxFull) && HlxFullMissing()) {
				a->store(static_cast<int>(UpscalerKind::Hlx));
				g_full_missing = true;
				LogJson("{\"event\":\"settings\",\"hlx_full_missing\":\"dlls/hlx-full\",\"upscaler\":\"HLX FSR 4\"}");
			}
		}
	}
	// The Sharpening row (KYTY_SHARPEN, else the former KYTY_UPSCALER_SHARPNESS: PostFx::SharpenStep) goes to the
	// upscaler in use (ApplySharpen, at the end).
	if (const char* o = std::getenv("KYTY_UPSCALE_OUTPUT")) { // 2160 (or native) | 1800 | 1440: HLX's output resolution
		const int h = std::atoi(o);
		g_output_h  = h == 1800 || h == 1440 ? h : 0;
	}
	if (EnvMode() == Mode::Hlx) g_upscaler = static_cast<int>(UpscalerKind::Hlx);
	if (const char* p = std::getenv("KYTY_UPSCALE_PRESET")) {
		static const char* const kKeys[] = {"dynamic", "dlaa", "ultra_quality", "quality", "balanced", "performance", "ultra_performance"};
		static_assert(std::size(kKeys) == static_cast<size_t>(Preset::Custom));
		for (int i = 0; i < static_cast<int>(std::size(kKeys)); i++) {
			if (std::strcmp(p, kKeys[i]) == 0) {
				g_preset = i;
				g_level  = PresetLevel(static_cast<Preset>(i));
			}
		}
	}
	// KYTY_RENDER_RESOLUTION (the Render resolution rows' choice, the menu file; no line: as before, e.g. Ghost of
	// Yotei's title-default preset): game = the game's own dynamic resolution; fixed:<H> = the level nearest not above
	// H; scale:<N> = N percent of the current mode's best size, found by a probe at the first frames (ApplyLevel; the
	// game's own until then). Mapped tables only; the PPSA38500 backend reads it itself (runtimeLinker.cpp).
	if (Prof().drs) {
		const char* rr = std::getenv("KYTY_RENDER_RESOLUTION");
		const auto  c  = RR::Parse(rr);
		if (c.kind != RR::Kind::Default) {
			g_rr_kind  = static_cast<int>(c.kind);
			g_rr_value = c.value;
			const int level = c.kind == RR::Kind::Fixed ? RrLevel(c) : -1;
			g_level         = level;
			g_preset        = level >= 0 ? PresetOfLevel(level) : static_cast<int>(Preset::Dynamic);
			if (c.kind == RR::Kind::Scale) g_rr_probe = true;
			LogJson("{\"event\":\"settings\",\"render_resolution\":\"%s\",\"level\":%d,\"probe\":%d}", rr, level,
			        c.kind == RR::Kind::Scale ? 1 : 0);
			std::fprintf(stderr, "[native upscaler] render resolution: KYTY_RENDER_RESOLUTION=%s, level %d%s\n", rr, level,
			             c.kind == RR::Kind::Scale ? " (the game's own until the mode's best level is found)" : "");
		}
	}
	if (const char* f = std::getenv("KYTY_FRAMEGEN")) { // per-game profile: off | fsr3 | auto | fsr3_dynamic | mako | mako_dynamic
		g_framegen = std::strcmp(f, "fsr3") == 0 || std::strcmp(f, "auto") == 0 ? static_cast<int>(FrameGenMode::Fsr3)
		             : std::strcmp(f, "fsr3_dynamic") == 0                      ? static_cast<int>(FrameGenMode::Fsr3Dynamic)
		             : std::strcmp(f, "mako") == 0                              ? static_cast<int>(FrameGenMode::Mako)
		             : std::strcmp(f, "mako_dynamic") == 0                      ? static_cast<int>(FrameGenMode::MakoDynamic)
		                                                                        : 0;
		g_fg_when_slow = std::strcmp(f, "auto") == 0;
	}
	if (const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DRS_INDEX")) {
		const int l = std::atoi(v);
		if (l >= 0 && l <= kLevelLowest) {
			g_level  = l;
			g_preset = static_cast<int>(Preset::Custom);
			for (int p = 1; p < static_cast<int>(Preset::Custom); p++) {
				if (PresetLevel(static_cast<Preset>(p)) == l) g_preset = p;
			}
		}
	}
	if (Prof().taa_dynamic_framegen_only && g_framegen.load() == static_cast<int>(FrameGenMode::Fsr3)) {
		g_framegen = static_cast<int>(FrameGenMode::Fsr3Dynamic);
		ImagePipeline::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
		                              "this game's profile takes FSR 3.1.4 FG in the dynamic mode only"); // (G47 C9)
	}
	if (const int l = RrCompositeLevel(); l > 0) { // the render mode table's size, whatever a preset line asked
		g_level  = l;
		g_preset = PresetOfLevel(l);
	}
	if (!Prof().drs && !StartupSized()) { // otherwise the title keeps its own dynamic resolution
		if (g_level.load() >= 0 || g_preset.load() != static_cast<int>(Preset::Dynamic)) {
			LogJson("{\"event\":\"settings\",\"preset_ignored\":\"%s\",\"why\":\"render-resolution controller not mapped for this executable\"}",
			        PresetName(static_cast<Preset>(g_preset.load())));
		}
		g_level    = -1;
		g_preset   = static_cast<int>(Preset::Dynamic);
		g_output_h = 0;
	}
	if (g_auto.load()) g_upscaler = static_cast<int>(UpscalerKind::Game); // the game's upscaler until the self-check passes
	if ((g_auto.load() || g_fg_when_slow.load()) && !IsMako(static_cast<FrameGenMode>(g_framegen.load()))) { // frame generation starts from OnVerified
		g_auto_framegen = g_framegen.load();
		g_framegen      = static_cast<int>(FrameGenMode::Off);
	}
	ApplySharpen(); // (before the settings line, so its "sharpness" is the step in effect: G40)
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"auto\":%d,\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d,\"framegen\":\"%s\"}",
	        UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())), g_auto.load() ? 1 : 0, PresetName(static_cast<Preset>(g_preset.load())),
	        g_level.load(), g_output_h.load(), g_sharpness.load(),
	        FrameGenName(static_cast<FrameGenMode>(g_auto.load() ? g_auto_framegen.load() : g_framegen.load())));
}
// Writes the title's own fixed-level override every frame (game thread, at prepare_inputs). A level below the
// title's table (16+: 1792x1008 .. 768x432, same 128x72 grid) replaces level 15's entry while selected, and
// 1920x1080 is put back after. Only for an executable whose profile maps the controller.
void ApplyLevel() {
	if (!Prof().drs) return;
	static int  patched = 15;
	auto*       entry   = reinterpret_cast<volatile uint32_t*>(Prof().drs_table + 15 * 8);
	auto*       over    = reinterpret_cast<volatile int32_t*>(Prof().drs_override);
	const auto* rsize   = reinterpret_cast<const volatile uint32_t*>(Prof().drs_render_size);
	const auto* index   = reinterpret_cast<const volatile int32_t*>(Prof().drs_index);
	int         level   = g_level.load(std::memory_order_relaxed);
	// The table is the 4K output's; another output (1080p through resolution detection) keeps the game's choice
	// until its own table is mapped.
	const uint32_t out = g_last_output.load(std::memory_order_relaxed);
	const bool     uhd = out == ((3840u << 16u) | 2160u);
	if (!uhd) {
		static bool told = false;
		if (out != 0 && level >= 0 && !told) {
			told = true;
			LogJson("{\"event\":\"drs_level\",\"skipped\":\"output %ux%u: presets are mapped for 3840x2160 output\"}", out >> 16u, out & 0xffffu);
		}
		level = -1;
	}
	// Render resolution, Scale: the current graphics mode's best level. Override 0 asks for 3840x2160; the game clamps
	// the override to the best level its mode allows and copies that level's size from its table, which is read back
	// here once it has held for three frames (at most 40). Its frames meanwhile render at the mode's best size.
	static int      probe      = -1;
	static uint32_t probe_h    = 0;
	static int      probe_same = 0;
	if (g_rr_probe.exchange(false, std::memory_order_acq_rel)) {
		if (uhd) {
			probe = probe_same = 0;
			probe_h            = 0;
			g_rr_probing       = true;
		} else {
			LogJson("{\"event\":\"render_resolution\",\"probe_skipped\":\"output %ux%u: the table is mapped for 3840x2160 output\"}",
			        out >> 16u, out & 0xffffu);
		}
	}
	if (probe >= 0) {
		if (!uhd) {
			probe        = -1;
			g_rr_probing = false;
		} else {
			level           = 0;
			const uint32_t h = rsize[1];
			probe_same       = ++probe > 3 && h == probe_h ? probe_same + 1 : 0;
			probe_h          = h;
			if (probe_same >= 3 || probe >= 40) {
				RrResolve(h, *index, probe_same >= 3);
				probe        = -1;
				g_rr_probing = false;
				level        = g_level.load(std::memory_order_relaxed);
			}
		}
	}
	// What the game renders: now, and the heights it chose itself (no override) over the last two windows of 900
	// frames. With an override on, a height below it for 30 frames is the game's mode clamping it: its best level now.
	{
		const uint32_t  h = rsize[1];
		static int      win = 0, below = 0;
		static uint32_t lo[2] {}, hi[2] {};
		if (h >= 360 && h <= 2160) g_rr_now = static_cast<int>(h);
		if (probe < 0 && level < 0 && h >= 360 && h <= 2160) {
			lo[0] = lo[0] == 0 ? h : std::min(lo[0], h);
			hi[0] = std::max(hi[0], h);
			if (++win >= 900) {
				lo[1] = lo[0];
				hi[1] = hi[0];
				lo[0] = hi[0] = 0;
				win           = 0;
			}
			g_rr_lo = static_cast<int>(lo[1] == 0 ? lo[0] : lo[0] == 0 ? lo[1] : std::min(lo[0], lo[1]));
			g_rr_hi = static_cast<int>(std::max(hi[0], hi[1]));
		} else if (level >= 0) {
			lo[0] = lo[1] = hi[0] = hi[1] = 0;
			win                           = 0;
			g_rr_lo = g_rr_hi = 0;
		}
		if (probe < 0 && level >= 0 && level <= 15 && h >= 1080 && h < LevelSize(level).second &&
		    static_cast<int>((2160 - h) / 72) != g_rr_best.load(std::memory_order_relaxed)) {
			if (++below == 30) RrResolve(h, *index, true);
		} else {
			below = 0;
		}
	}
	const int entry15 = level > 15 ? level : 15;
	if (entry15 != patched) {
		const auto size = LevelSize(entry15);
		entry[0]        = size.first;
		entry[1]        = size.second;
		patched         = entry15;
	}
	const int want = level < 0 ? -1 : std::min(level, 15);
	if (*over != want) {
		const auto size = LevelSize(level);
		LogJson("{\"event\":\"drs_level\",\"was\":%d,\"now\":%d,\"level\":%d,\"size\":[%u,%u]}", *over, want, level, size.first,
		        size.second);
		*over = want;
	}
}
} // namespace

const char* PresetName(Preset p) {
	switch (p) {
		case Preset::Dynamic: return "Dynamic (game)";
		case Preset::Dlaa: return "DLAA (native)";
		case Preset::UltraQuality: return "Ultra Quality";
		case Preset::Quality: return "Quality";
		case Preset::Balanced: return "Balanced";
		case Preset::Performance: return "Performance";
		case Preset::UltraPerformance: return "Ultra Performance";
		case Preset::Custom: return "Custom";
		default: return "?";
	}
}
const char* UpscalerName(UpscalerKind u) {
	// The title's own upscaler, whatever it is. What it is shows only where a usable profile says so: its TAA for a
	// taa_paths_v1 profile, else the FSR3 passes the profile matched. Without a profile Kyty does not know.
	if (u == UpscalerKind::Hlx) return "HLX FSR 4.1.2 Lite";
	if (u == UpscalerKind::HlxDlss) return "HLX DLSS (Model E)";
	if (u == UpscalerKind::Fsr3) return "FSR 3.1.4 (Kyty)";
	if (u == UpscalerKind::HlxFull) return "HLX FSR 4.1.2 Full";
	return !Prof().usable ? "Game default" : Prof().taa ? "Game default (TAA)" : "Game default (FSR3)";
}
bool UpscalerAvailable(UpscalerKind u) {
	return u != UpscalerKind::HlxFull || !HlxFullMissing();
}
bool HlxDlssBuilt() {
	return !HlxDlssMissing(); // (checked at each call: the Decky plugin may build it before a game)
}
namespace {
// The output height presets are relative to: HLX's chosen output resolution, else the title's (4K) output.
// The title's FSR3 always outputs at the title's resolution.
int TargetHeight(UpscalerKind u, int output_h) {
	return u != UpscalerKind::Game && (output_h == 1800 || output_h == 1440) ? output_h : 2160;
}
// The grid level (128x72 steps from 3840x2160: the title's own table, then the same steps below it) nearest to
// each preset's ratio at `target_h` (nearest in log scale), never above the target. At 4K: DLAA 0 (3840x2160),
// Ultra Quality 7 (2944x1656, 1.30x), Quality 10 (2560x1440, 1.5x), Balanced 12 (2304x1296, 1.67x), Performance
// 15 (1920x1080, 2.0x), Ultra Performance 20 (1280x720, 3.0x). At 1440p: 10, 15, 17 (1664x936), 18, 20, 23.
int PresetLevelFor(Preset p, int target_h) {
	if (!Prof().drs && !StartupSized()) return -1;
	// A startup render patch fixes the render size against the title's 4K output (the profile's levels: quality 10,
	// balanced 12, performance 15), whatever HLX's output: measured from KYTY_UPSCALE_OUTPUT's height instead, the
	// level is not the patched render size and the composite route never runs (performance at 1440 = 1280x720).
	// KYTY_RENDER_PRESET_SCALED=1: a plan made for HLX's output height (ppsa38500-render-preset.py) says which output its render
	// size is relative to (taa_preset_reference_height, StartupPresetReferenceHeight; 2160 for the shipped plans), and the
	// level is measured against that: the same grid the generator picked the render size from (dmorazasanchez, 7cd7f8f1e).
	if (StartupSized()) target_h = Prof().taa_preset_reference_height; // (2160 without a scaled plan)
	double ratio = 0;
	switch (p) {
		case Preset::Dlaa: ratio = 1.0; break;
		case Preset::UltraQuality: ratio = 1.3; break;
		case Preset::Quality: ratio = 1.5; break;
		case Preset::Balanced: ratio = 1.7; break;
		case Preset::Performance: ratio = 2.0; break;
		case Preset::UltraPerformance: ratio = 3.0; break;
		case Preset::Custom: return g_level.load();
		default: return -1;
	}
	const int top  = (2160 - target_h) / 72; // the target itself
	int       best = top;
	double    err  = 1e9;
	for (int l = top; l <= kLevelLowest; l++) {
		const double e = std::fabs(std::log(static_cast<double>(target_h) / LevelSize(l).second / ratio));
		if (e < err - 1e-9) {
			err  = e;
			best = l;
		}
	}
	return best;
}
} // namespace
int PresetLevel(Preset p) {
	return PresetLevelFor(p, TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load()));
}
std::pair<uint32_t, uint32_t> LevelSize(int level) {
	if (level < 0 || level > kLevelLowest) return {0, 0};
	return {3840u - 128u * static_cast<uint32_t>(level), 2160u - 72u * static_cast<uint32_t>(level)};
}
std::pair<uint32_t, uint32_t> TargetSize() {
	const auto out = OutputSize();
	const int  h   = TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load());
	if (h >= 2160 || g_level.load() < 0 || out.first != 3840 || out.second != 2160) {
		return out; // the title's output (a dynamic resolution, or another output, keeps it)
	}
	return {static_cast<uint32_t>(h) * 16u / 9u, static_cast<uint32_t>(h)};
}
std::pair<uint32_t, uint32_t> OutputSize() {
	const uint32_t o = g_last_output.load();
	return o != 0 ? std::pair<uint32_t, uint32_t> {o >> 16u, o & 0xffffu} : std::pair<uint32_t, uint32_t> {3840, 2160};
}

namespace {
// The level a Render resolution choice asks for now: on the mode's best level as the probe saw it, never above the
// upscaler's target (HLX at a 1440 or 1800 output). -1 for Game and Default.
int RrLevel(const RR::Choice& c) {
	const int target = TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load());
	return RR::LevelFor(c, g_rr_best.load(), (2160 - target) / 72);
}
// The preset whose level this is at the current target (the Upscaling page's ratio line names it), else Custom.
int PresetOfLevel(int level) {
	for (int p = static_cast<int>(Preset::Dlaa); p < static_cast<int>(Preset::Custom); p++) {
		if (PresetLevel(static_cast<Preset>(p)) == level) return p;
	}
	return static_cast<int>(Preset::Custom);
}
// Game thread (ApplyLevel): the render height `h` the game copied from its table with override 0 asked for (a probe,
// `steady`: it held for three frames) or below the override (the mode clamped it). A height of the table's grid is the
// mode's best level; Scale then takes its level from it, unless HLX's helper runs (sized for the render size: a change
// would restart it; the choice applies at the next start then).
void RrResolve(uint32_t h, int32_t index, bool steady) {
	const int  best = h >= 1080 && h <= 2160 && (2160 - h) % 72 == 0 ? static_cast<int>((2160 - h) / 72) : -1;
	const auto c    = RrChoice();
	if (best >= 0) g_rr_best = best;
	int  level   = g_level.load();
	bool applied = false;
	if (c.kind == RR::Kind::Scale && best >= 0) {
		const int l      = RrLevel(c);
		const bool hlx_on = g_upscaler.load() != static_cast<int>(UpscalerKind::Game) && g_dev.state.load(std::memory_order_acquire) == 2;
		if (l != level && !hlx_on) {
			g_level   = l;
			g_preset  = PresetOfLevel(l);
			g_hlx_reset = true;
			level     = l;
			applied   = true;
		}
	}
	const auto size = LevelSize(level);
	LogJson("{\"event\":\"render_resolution\",\"mode_best\":{\"height\":%u,\"index\":%d,\"level\":%d,\"steady\":%d},\"choice\":\"%s\","
	        "\"level\":%d,\"size\":[%u,%u],\"applied\":%d}",
	        h, index, best, steady ? 1 : 0, RR::Key(c).c_str(), level, size.first, size.second, applied ? 1 : 0);
}
} // namespace

namespace {
std::atomic<int> g_title_state {0}; // 1 this build, -1 another executable, 0 not checked yet
// On the game thread, at an AgcCbDispatch from the verified executor return address (CaptureHost): guest memory is
// mapped through DRM, so process_vm_readv cannot read it (EFAULT) and the translator must not take GemBacking's
// lock. Data only: PS5 code pages are execute-only. The first FSR3 shader record (relocated pointer to its header),
// that header's magic, and the DRS table.
void CheckTitle() {
	const TitleProfile& P = Prof();
	if (!P.usable) {
		g_title_state = -1;
		LogJson("{\"event\":\"fingerprint\",\"ok\":0,\"why\":\"%s\"}", P.why.c_str());
		return;
	}
	bool     ok    = true;
	uint64_t first = 0;
	for (const auto& c: P.fingerprint) {
		uint64_t v = 0;
		if (!Read(c.va, &v, c.bytes)) {
			g_title_state = -1;
			LogJson("{\"event\":\"fingerprint\",\"ok\":0,\"why\":\"unreadable\",\"va\":\"0x%llx\"}", static_cast<unsigned long long>(c.va));
			return;
		}
		ok    = ok && v == c.value;
		first = first == 0 ? v : first;
	}
	if (P.drs) { // the resolution controller's table must be the 128x72 grid the presets are computed for
		uint32_t table[32] {};
		if (!Read(P.drs_table, table, sizeof(table))) {
			g_title_state = -1;
			LogJson("{\"event\":\"fingerprint\",\"ok\":0,\"why\":\"resolution table unreadable\"}");
			return;
		}
		for (unsigned l = 0; l < 15 && ok; l++) {
			ok = table[l * 2] == 3840u - 128u * l && table[l * 2 + 1] == 2160u - 72u * l;
		}
		bool grid15 = false;
		for (int l = 15; l <= kLevelLowest; l++) {
			grid15 = grid15 || (table[30] == LevelSize(l).first && table[31] == LevelSize(l).second);
		}
		ok = ok && grid15;
	}
	LogJson("{\"event\":\"fingerprint\",\"ok\":%d,\"profile\":\"%s\",\"record\":\"0x%llx\",\"checks\":%zu}", ok ? 1 : 0, P.title.c_str(),
	        static_cast<unsigned long long>(first), P.fingerprint.size());
	if (ok) {
		LoadSettings();
		// KYTY_NATIVE_UPSCALER_EXPOSURE_PROBE=<guest address> (diagnostic): the two floats there, once a second, from
		// a thread of its own (the game thread must not take GemBacking's lock): which exposure the title's FSR3 reads.
		if (const char* e = std::getenv("KYTY_NATIVE_UPSCALER_EXPOSURE_PROBE")) {
			const uint64_t addr = std::strtoull(e, nullptr, 0);
			std::thread([addr] {
				for (int i = 0; i < 600; i++) {
					float v[2] {};
					const bool r = Read(addr, v, sizeof(v));
					LogJson("{\"event\":\"exposure_probe\",\"t\":%d,\"read\":%d,\"value\":[%.6g,%.6g]}", i, r ? 1 : 0, v[0], v[1]);
					std::this_thread::sleep_for(std::chrono::seconds(1));
				}
			}).detach();
		}
	}
	g_title_state = ok ? 1 : -1;
}
} // namespace

// A TAA profile names the exact executable (by hash, chosen by the launcher) and its pass is only seen once the game
// renders 3D: its menu entries and settings are there from the start; nothing is replaced before the pass is found
// and the runtime self-check has passed.
void EnsureTaaSettings() {
	static std::once_flag once;
	std::call_once(once, [] { LoadSettings(); });
}
bool TitleSupported() {
	if (Prof().taa) {
		EnsureTaaSettings();
		return true;
	}
	return g_title_state.load(std::memory_order_acquire) == 1;
}
bool RenderTableMapped() {
	return TitleSupported() && Prof().drs;
}
RenderResolutionInfo RenderResolutionState() {
	RenderResolutionInfo i;
	i.kind        = g_rr_kind.load();
	i.value       = g_rr_value.load();
	const int b   = g_rr_best.load();
	i.mode_best_h = b >= 0 ? RR::LevelHeight(b) : 0;
	i.game_lo_h   = g_rr_lo.load();
	i.game_hi_h   = g_rr_hi.load();
	i.now_h       = g_rr_now.load();
	i.probing     = g_rr_probing.load() || g_rr_probe.load();
	return i;
}
void RenderResolutionSet(int kind, int value, bool now) {
	if (!RenderTableMapped()) return;
	const RR::Choice c {static_cast<RR::Kind>(kind), value};
	if (!now) { // the choice in effect stays the start's
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"next start\"}", RR::Key(c).c_str());
		return;
	}
	g_rr_kind  = kind;
	g_rr_value = value;
	if (c.kind == RR::Kind::Scale) { // the probe finds the mode's best level and applies it (ApplyLevel)
		g_rr_probe = true;
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now, after a probe\"}", RR::Key(c).c_str());
		return;
	}
	auto s = CurrentSettings();
	if (c.kind == RR::Kind::Fixed) {
		s.level  = RrLevel(c);
		s.preset = static_cast<Preset>(PresetOfLevel(s.level));
	} else { // Game (the menu offers no way back to the title default: that is the menu file without the line)
		s.level  = -1;
		s.preset = Preset::Dynamic;
	}
	LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now\",\"level\":%d}", RR::Key(c).c_str(), s.level);
	ApplySettings(s);
}
void RenderResolutionReprobe() {
	if (RenderTableMapped() && g_rr_kind.load() == static_cast<int>(RR::Kind::Scale)) g_rr_probe = true;
}

Settings CurrentSettings() {
	return {static_cast<UpscalerKind>(g_upscaler.load()), static_cast<Preset>(g_preset.load()), g_level.load(), g_output_h.load(),
	        g_sharpness.load()};
}
int Sharpen() {
	return Libs::Graphics::PostFx::SharpenStep();
}
void SetSharpen(int step) {
	Libs::Graphics::PostFx::SetSharpenStep(step, false);
	ApplySharpen(); // (to the upscaler in use; the game's own on a title without a profile)
}
int Despeckle() {
	return DespeckleMode();
}
void SetDespeckle(int mode) {
	DespeckleStore(std::clamp(mode, 0, 2));
}
// The composite route matches the profile's SDR composite only: in HDR the title runs its HDR pass, which the profile
// does not have, and the route never takes it (TakeComposite: variant -1), so the game's own picture shows (G47 A2).
bool CompositeSdrOnly() {
	return Prof().taa_composite_hash != 0 && Prof().taa_composite_hash_hdr == 0;
}
bool FullAskedMissing() {
	return g_full_missing.load();
}
bool FgDynamicOnly() {
	return Prof().taa_dynamic_framegen_only;
}
bool DespeckleApplies(UpscalerKind u) {
	return u != UpscalerKind::Game && Prof().taa_composite_table; // (every upscaler but the title's own, on the composite route)
}

// Starting HLX (a Wine/vkd3d helper with the network loaded) takes RAM, which on this machine is the GPU's too.
// Measured helper footprints: HLX FSR 4 ~520 MB and HLX DLSS ~585 MB at 4K output, HLX FSR 4 ~460 MB at 1440p.
// FSR3's histories (~224 MB, released anyway once HLX runs) go first at every switch to HLX (the stand-in output
// covers the start: a few seconds, as some PC games pause to change upscaler), and the start goes ahead: the kernel swaps other programs out for the rest, and should memory really
// run out it stops the helper first (SpawnHlxServer), and the title's FSR3 takes over.
// KYTY_HLX_MEMORY_GUARD=1: refuse instead when even FSR3's histories would not make enough room.
long HlxNeedMiB(int output_h) {
	return output_h == 1440 ? 500 : 620;
}

void ApplySettings(const Settings& in) {
	if (!TitleSupported()) return;
	g_auto.store(false); // an explicit choice (the menu, or auto mode itself) replaces the automatic one
	static const bool refuse = [] { // KYTY_HLX_MEMORY_GUARD=1: refuse a start that would not fit
		const char* v = std::getenv("KYTY_HLX_MEMORY_GUARD");
		return v != nullptr && v[0] == '1';
	}();
	if (!UpscalerAvailable(in.upscaler)) { // (the menu does not offer it then)
		{
			std::lock_guard lock(g_up_note_mutex);
			g_up_note = std::string(UpscalerName(in.upscaler)) + " is not in this HelixSR release (no dlls/hlx-full).";
		}
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		ImagePipeline::ReportFallback("upscaler", UpscalerName(in.upscaler), UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())),
		                              "not in this Kyty or HelixSR release");
		return;
	}
	if (in.upscaler != UpscalerKind::Game && static_cast<int>(in.upscaler) != g_upscaler.load() &&
	    g_dev.state.load(std::memory_order_acquire) != 2) {
		const MemState ms       = ReadMemState(true);
		const long     free_mib = ms.headroom; // (free, plus what Linux can swap out of other programs)
		const long     need     = HlxNeedMiB(in.output_h);
		const long fg_gtt = FgWanted() ? FgGpuMiB() : 0; // (it steps aside while the helper starts)
		if (!GpuRoomFor(ms, need - (PoolBlocksFsr3() ? 0 : 224) - fg_gtt)) { // (FSR3's histories go first: 224 MB)
			char why[256];
			std::snprintf(why, sizeof(why), "%s would take GPU buffers past the kernel's limit (%ld of %ld MB in use, about %ld MB more needed).",
			              UpscalerName(in.upscaler), ms.gpu, ms.gpu_limit, need - 224);
			{
				std::lock_guard lock(g_up_note_mutex);
				g_up_note = why;
			}
			LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"gpu_limit\",\"gpu_mib\":%ld,\"gpu_limit_mib\":%ld}", UpscalerName(in.upscaler),
			        ms.gpu, ms.gpu_limit);
			ImagePipeline::ReportFallback("upscaler", UpscalerName(in.upscaler), UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())),
			                              "the GPU memory limit (" + std::to_string(ms.gpu) + " of " + std::to_string(ms.gpu_limit) + " MiB in use)");
			return;
		}
		if (free_mib >= 0) { // (every start: a few seconds of the stand-in output are fine, the lower peak is not optional)
			long reclaim = 0; // FSR3's histories, when still resident
			if (ReclaimWanted() && g_pool_state.load() == 0) {
				std::lock_guard lock(g_pool_mutex);
				for (const auto& r: g_pool.ranges) reclaim += static_cast<long>((r.second - r.first) >> 20u);
			}
			if (refuse && free_mib + reclaim < need) {
				char why[256];
				std::snprintf(why, sizeof(why), "Not enough free memory to start %s: %ld MB free (%ld MB more from FSR3), about %ld MB needed.",
				              UpscalerName(in.upscaler), free_mib, reclaim, need);
				{
					std::lock_guard lock(g_up_note_mutex);
					g_up_note = why;
				}
				LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"memory\",\"available_mib\":%ld,\"reclaimable_mib\":%ld}",
				        UpscalerName(in.upscaler), free_mib, reclaim);
				ImagePipeline::ReportFallback("upscaler", UpscalerName(in.upscaler), UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())),
				                              "not enough free memory (" + std::to_string(free_mib) + " MiB)");
				return;
			}
			PoolDemoteAsync(); // room first (FSR3 is skipped from now on; it comes back if HLX fails or is switched off)
			// (still short: the kernel swaps other programs out, or stops the helper)
			LogJson("{\"event\":\"settings\",\"make_room\":\"%s\",\"available_mib\":%ld,\"reclaimable_mib\":%ld,\"need_mib\":%ld}",
			        UpscalerName(in.upscaler), free_mib, reclaim, need);
		}
	}
	{
		std::lock_guard lock(g_up_note_mutex);
		g_up_note.clear();
	}
	if (static_cast<int>(in.upscaler) != g_upscaler.load()) g_full_missing = false; // (another choice: Full is no longer the one asked)
	const int output_h = in.output_h == 1800 || in.output_h == 1440 ? in.output_h : 0;
	int       level    = in.preset == Preset::Custom ? in.level : PresetLevelFor(in.preset, TargetHeight(in.upscaler, output_h));
	if (const int l = RrCompositeLevel(); l > 0) level = l; // (the render mode table's size holds until the next start)
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes. Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (a stop that ended in between has
	// cleared the first request, and a start may have read the old choice). At worst one restart too many.
	const bool other   = static_cast<int>(in.upscaler) != g_upscaler.load();
	const bool changed = other || (in.upscaler != UpscalerKind::Game && (level != g_level.load() || output_h != g_output_h.load()));
	const auto stop_old = [&] {
		if (HelperPolicy::StopNeeded(changed, g_dev.state.load(std::memory_order_acquire))) RequestHlxStop();
	};
	stop_old();
	if (level != g_level.load()) g_hlx_reset = true;
	g_upscaler  = static_cast<int>(in.upscaler);
	g_preset    = static_cast<int>(in.preset);
	g_level     = level;
	g_output_h  = output_h;
	if (in.upscaler != UpscalerKind::Game && other) { // (after the choice is stored: a start from here on is the new one's)
		g_hlx_healthy.store(true); // a new attempt after a failure
		int failed = -1;
		if (g_dev.state.compare_exchange_strong(failed, 0)) g_server_state.store(0); // (the status and the notice read both)
		g_hlx_reset = true; // the other network starts its own history
	}
	stop_old();
	// (live: the next frame's) A sharpness other than the one in use is the former menu's FSR 3.1 row (KYTY_MENU_LEGACY).
	if (in.sharpness != g_sharpness.load()) Libs::Graphics::PostFx::SetSharpenStep(in.sharpness >= 0 && in.sharpness <= 10 ? in.sharpness : -1, false);
	ApplySharpen();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), level, output_h, g_sharpness.load());
}

namespace {
// ---- Runtime self-check: the live bindings agree with the profile before anything replaces the game's work ----
// Every captured invocation has already matched its jobs' named bindings (r_input_color_jittered, ...) against the
// dispatch description's descriptors (CaptureHost). On top, each is checked for what the HLX path needs: all inputs
// and the output present as plain 2D images in formats the copy shaders handle, the render size inside the colour
// input, the output size equal to the output image. After kVerifyNeeded such invocations (about two seconds) the
// route counts as verified for this run: HLX and frame generation may start (automatically in auto mode), and the
// result is written next to the profile (<profile>.runtime.json) for the launcher. A route that keeps failing is
// recorded with the reason and the game's own upscaler stays.
constexpr int         kVerifyNeeded = 60;
constexpr int         kFailRecord   = 600;
std::atomic<bool>     g_runtime_verified {false};
std::atomic<int>      g_verified_n {0}, g_rejected_n {0}, g_mismatch_n {0};
std::atomic<bool>     g_fail_written {false};
std::mutex            g_check_mutex;
std::string           g_check_reason; // the last rejection or mismatch
std::array<uint32_t, kResCount> g_check_formats {};
uint32_t              g_check_render = 0, g_check_output = 0;
// (gaps.md G109, Temporal::JitterPlausible) TAA frames in a row refused for their jitter; kJitterRefusedShown of them are said on
// screen. One text for a run of refusals, its first value: a text that changes with every frame is news to the notice each time.
constexpr unsigned    kJitterRefusedShown = 120;
std::atomic<unsigned> g_jitter_refused {0};
std::string           g_jitter_why; // under g_check_mutex
std::string JitterWhy() {
	if (g_jitter_refused.load(std::memory_order_relaxed) < kJitterRefusedShown) return {};
	std::lock_guard lock(g_check_mutex);
	return g_jitter_why;
}

bool RuntimeVerified() {
	return g_runtime_verified.load(std::memory_order_acquire);
}

std::string Implausible(const Snapshot& s) {
	static constexpr unsigned kNeed[] = {kColor, kDepth, kMotion, kReactive, kComposition, kOutput};
	for (unsigned i: kNeed) {
		if (Prof().taa && (i == kReactive || i == kComposition)) continue; // (a TAA title has none: HLX gets cleared masks)
		if (!s.res[i].present) return std::string(kNames[i]) + " not supplied";
		if (!(Prof().taa_mv_reconstruct && i == kMotion ? Plain2DShape(s.res[i].t) : Plain2D(s.res[i].t))) {
			char b[160];
			std::snprintf(b, sizeof(b), "%s is not a plain 2D image in a handled format (format %u)", kNames[i],
			              static_cast<unsigned>(s.res[i].t.Format()));
			return b;
		}
	}
	const uint32_t rw = s.Field<uint32_t>(0x6f8), rh = s.Field<uint32_t>(0x6fc), ow = s.Field<uint32_t>(0x700), oh = s.Field<uint32_t>(0x704);
	const auto&    c = s.res[kColor].t;
	const auto&    o = s.res[kOutput].t;
	if (Prof().taa && c.Base40() == o.Base40()) return "output is its colour input (a pass in place, not a temporal resolve)";
	if (rw == 0 || rh == 0 || rw > c.Width5() + 1u || rh > c.Height5() + 1u) return "render size outside the colour input";
	if (ow != o.Width5() + 1u || oh != o.Height5() + 1u) return "output size differs from the output image";
	if (ow < rw || oh < rh || ow > 8192 || oh > 8192) return "implausible output size";
	return {};
}

void SetCheckReason(std::string why) {
	std::lock_guard lock(g_check_mutex);
	g_check_reason = std::move(why);
}

void WriteRuntimeResults(bool verified) {
	const TitleProfile& P = Prof();
	std::string         out;
	if (const char* e = std::getenv("KYTY_UPSCALER_RUNTIME_RESULTS")) {
		out = e;
	} else if (!P.path.empty()) {
		out = P.path;
		if (out.size() > 5 && out.compare(out.size() - 5, 5, ".json") == 0) out.resize(out.size() - 5);
		out += ".runtime.json";
	}
	if (out.empty()) return;
	nlohmann::json j;
	{
		std::lock_guard lock(g_check_mutex);
		j["reason"] = verified ? "" : g_check_reason;
		auto& f     = j["formats"];
		for (unsigned i = 0; i < kSourceCount; i++) f[kNames[i]] = g_check_formats[i];
		j["render_size"] = {g_check_render >> 16u, g_check_render & 0xffffu};
		j["output_size"] = {g_check_output >> 16u, g_check_output & 0xffffu};
	}
	j["schema"]                    = "kyty-upscaler-runtime";
	j["schema_version"]            = 1;
	j["sha256"]                    = P.sha256;
	j["title"]                     = P.title;
	j["adapter"]                   = "ffx_agc_fsr3upscaler_v1";
	j["runtime_bindings_verified"] = verified;
	j["verified_invocations"]      = g_verified_n.load();
	j["rejected_invocations"]      = g_rejected_n.load();
	j["binding_mismatches"]        = g_mismatch_n.load();
	char      when[32];
	time_t    now = time(nullptr);
	struct tm tm {};
	gmtime_r(&now, &tm);
	std::strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tm);
	j["at"] = when;
	// Keep an earlier success: a later run whose check failed (another scene, a changed setting) does not erase it.
	if (std::ifstream old(out); old && !verified) {
		const std::string text((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
		const Json        prev = Json::parse(text, nullptr, false);
		const Json*       was  = JGet(&prev, "runtime_bindings_verified");
		if (was != nullptr && was->is_boolean() && was->get<bool>()) {
			j["runtime_bindings_verified"] = true;
			j["last_failure"]              = j["reason"];
			j["reason"]                    = "";
			j["at"]                        = JStr(JGet(&prev, "at"));
		}
	}
	const std::string tmp = out + ".tmp" + std::to_string(getpid());
	if (FILE* f = std::fopen(tmp.c_str(), "w")) {
		const std::string text = j.dump(1, ' ', false, Json::error_handler_t::replace) + "\n";
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
		std::rename(tmp.c_str(), out.c_str());
	}
}

// KYTY_FRAMEGEN=auto: frame generation `fg` starts once the title runs slow. `frames` counts completed real frames
// (TAA route: verified upscaler invocations; PSSR route: packets handed to the upscaler). Blocks: run on its own thread.
void FgWhenSlow(int fg, const std::atomic<int>& frames) {
	// Real frames a second = completed upscaler invocations a second (one per frame). Measured once the
	// upscaler has settled (an HLX start takes ~10 s), then every 10 s until the title is slow or the menu
	// changes frame generation; once on, it stays on.
	const int changes = g_fg_changes.load();
	std::this_thread::sleep_for(std::chrono::seconds(15));
	for (int window = 0; g_fg_changes.load() == changes; window++) {
		const int    n0 = frames.load();
		const double t0 = MonoSec();
		std::this_thread::sleep_for(std::chrono::seconds(10));
		const double fps = (frames.load() - n0) / (MonoSec() - t0);
		if (window < 3 || window % 30 == 0) LogJson("{\"event\":\"auto_framegen\",\"real_fps\":%.1f}", fps);
		if (fps > 1.0 && fps < kFgAutoBelowFps && g_fg_changes.load() == changes) {
			SetFrameGen(static_cast<FrameGenMode>(fg));
			LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(static_cast<FrameGenMode>(fg)), fps);
			break;
		}
	}
}

void OnVerified() {
	LogJson("{\"event\":\"runtime_check\",\"verified\":1,\"invocations\":%d,\"rejected\":%d,\"mismatches\":%d}", g_verified_n.load(),
	        g_rejected_n.load(), g_mismatch_n.load());
	// Off the game thread: the settings change starts the helper, the result is a file write.
	std::thread([] {
		WriteRuntimeResults(true);
		// (A choice made in the menu meanwhile cancels the automatic one: ApplySettings / SetFrameGen clear it.)
		const int fg = g_auto_framegen.exchange(0);
		if (g_auto.exchange(false)) {
			Settings s = CurrentSettings();
			s.upscaler = static_cast<UpscalerKind>(g_auto_upscaler.load());
			ApplySettings(s);
			LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(s.upscaler));
		}
		if (fg != 0 && !g_fg_when_slow.load()) {
			SetFrameGen(static_cast<FrameGenMode>(fg));
			LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(static_cast<FrameGenMode>(fg)));
		} else if (fg != 0) {
			FgWhenSlow(fg, g_verified_n);
		}
	}).detach();
}

void NoteFailure(bool mismatch, std::string why) {
	(mismatch ? g_mismatch_n : g_rejected_n).fetch_add(1);
	static std::atomic<int> logged {0};
	if (logged.fetch_add(1) < 8) {
		LogJson("{\"event\":\"runtime_check\",\"%s\":\"%s\"}", mismatch ? "mismatch" : "rejected", why.c_str());
	}
	SetCheckReason(std::move(why));
	if (!RuntimeVerified() && g_rejected_n.load() + g_mismatch_n.load() >= kFailRecord && !g_fail_written.exchange(true)) {
		LogJson("{\"event\":\"runtime_check\",\"verified\":0,\"verified_invocations\":%d}", g_verified_n.load());
		std::thread([] { WriteRuntimeResults(false); }).detach();
	}
}

// Caller holds g_mutex. A complete invocation (all four jobs' bindings matched).
void NoteInvocation(const Snapshot& s) {
	const std::string why = Implausible(s);
	if (!why.empty()) {
		NoteFailure(false, why);
		return;
	}
	{
		std::lock_guard lock(g_check_mutex);
		for (unsigned i = 0; i < kSourceCount; i++) g_check_formats[i] = static_cast<uint32_t>(s.res[i].t.Format());
		g_check_render = (s.Field<uint32_t>(0x6f8) << 16u) | (s.Field<uint32_t>(0x6fc) & 0xffffu);
		g_check_output = (s.Field<uint32_t>(0x700) << 16u) | (s.Field<uint32_t>(0x704) & 0xffffu);
	}
	if (g_verified_n.fetch_add(1) + 1 == kVerifyNeeded && !RuntimeVerified()) {
		g_runtime_verified.store(true, std::memory_order_release);
		OnVerified();
	}
}
} // namespace

std::string Status() {
	if (!TitleSupported()) {
		if (!Prof().why.empty()) return "Not available for this game: " + Prof().why;
		return "Not available for this game: no verified upscaler contract for this executable.";
	}
	if (!RuntimeVerified()) {
		char line[256];
		const std::string why = [] {
			std::lock_guard lock(g_check_mutex);
			return g_check_reason;
		}();
		if (g_fail_written.load()) {
			std::snprintf(line, sizeof(line), "%s kept: the live inputs did not match the profile (%s).", UpscalerName(UpscalerKind::Game), why.c_str());
		} else {
			std::snprintf(line, sizeof(line), "%sChecking the game's upscaler inputs (%d/%d)...", g_auto.load() ? "Automatic: " : "",
			              std::min(g_verified_n.load(), kVerifyNeeded), kVerifyNeeded);
		}
		return line;
	}
	{
		std::lock_guard lock(g_up_note_mutex);
		if (!g_up_note.empty()) {
			return g_up_note;
		}
	}
	const uint32_t r = g_last_render.load(), o = g_last_output.load();
	const char*    hlx = UpscalerName(static_cast<UpscalerKind>(g_upscaler.load()));
	const auto     target = TargetSize();
	char           size[96];
	if (GetMode() == Mode::Hlx && target.first != 0 && target.first != (o >> 16u)) {
		std::snprintf(size, sizeof(size), "%ux%u -> %ux%u -> %ux%u", r >> 16u, r & 0xffffu, target.first, target.second, o >> 16u, o & 0xffffu);
	} else {
		std::snprintf(size, sizeof(size), "%ux%u -> %ux%u", r >> 16u, r & 0xffffu, o >> 16u, o & 0xffffu);
	}
	char line[256];
	if (o != 0 && o != ((3840u << 16u) | 2160u) && g_level.load() >= 0) {
		std::snprintf(line, sizeof(line), "%s, %s. Render presets need 3840x2160 output: the game chooses the resolution.",
		              GetMode() == Mode::Hlx ? hlx : UpscalerName(UpscalerKind::Game), size);
	} else if (GetMode() != Mode::Hlx) {
		std::snprintf(line, sizeof(line), "%s, %s", UpscalerName(UpscalerKind::Game), size);
	} else if (static_cast<UpscalerKind>(g_upscaler.load()) == UpscalerKind::HlxDlss && HlxDlssMissing()) {
		std::snprintf(line, sizeof(line), "%s is not set up on this PC yet: the next game start sets it up (a few "
		              "minutes, needs internet). %s is running", hlx, UpscalerName(UpscalerKind::Game));
	} else if (!g_hlx_healthy.load()) {
		std::snprintf(line, sizeof(line), "%s stopped after an error; %s is running (%s)", hlx, UpscalerName(UpscalerKind::Game), size);
	} else if ((g_server_state.load() == -1 || g_dev.state.load() == -1) && static_cast<UpscalerKind>(g_upscaler.load()) != UpscalerKind::Fsr3 && HlxNotSetUp()) {
		std::snprintf(line, sizeof(line), "%s: the HLX helper is not set up; %s is running", hlx, UpscalerName(UpscalerKind::Game));
	} else if (g_server_state.load() == -1 || g_dev.state.load() == -1) {
		std::snprintf(line, sizeof(line), "%s could not start (see %s); %s is running", hlx,
		              static_cast<UpscalerKind>(g_upscaler.load()) == UpscalerKind::Fsr3 ? "the emulator log, fsr3_error" : "logs/hlx_server-*.log",
		              UpscalerName(UpscalerKind::Game));
	} else if (const std::string jitter = JitterWhy(); !jitter.empty()) {
		std::snprintf(line, sizeof(line), "%s is not used: %s. %s is running", hlx, jitter.c_str(), UpscalerName(UpscalerKind::Game));
	} else if (Calibrating()) {
		std::snprintf(line, sizeof(line), "%s: measuring this game's TAA (first run only, about a minute of play): game TAA meanwhile", hlx);
	} else if (g_dev.state.load() != 2) {
		std::snprintf(line, sizeof(line), "Starting %s (first start compiles shaders)...", hlx);
	} else if (const std::string tier = static_cast<UpscalerKind>(g_upscaler.load()) == UpscalerKind::Hlx ? HlxTierNote() : std::string();
	           !tier.empty()) { // "HLX FSR 4 on tier 1 (skip list), ...": HelixSR left out a faster set (HLX_FSR_skip.txt)
		std::snprintf(line, sizeof(line), "%s on %s, %s, %.1f ms", hlx, tier.c_str(), size, static_cast<double>(g_last_hlx_ms.load()));
	} else {
		std::snprintf(line, sizeof(line), "%s, %s, %.1f ms", hlx, size, static_cast<double>(g_last_hlx_ms.load()));
	}
	return line;
}

// The PSSR route and no HLX frame for a while, whichever upscaler is chosen: why its spatial path (scale4_a0) writes the
// frames instead, else nullptr. 5 s of them in a row (30 s while the helper starts: its first start compiles shaders).
const char* PssrSpatialWhy() {
	const int64_t since = g_pssr_spatial_since_ms.load();
	const char*   r     = g_pssr_spatial_reason.load();
	if (since == 0 || r == nullptr) return nullptr;
	const double  held     = MonoSec() - static_cast<double>(since) / 1e3;
	const bool    starting = std::strcmp(r, "starting") == 0;
	if (held < (starting ? 30.0 : 5.0)) return nullptr;
	if (starting) return "the HLX helper is still starting";
	if (std::strcmp(r, "memory") == 0) return "not enough free memory for the HLX helper";
	if (std::strcmp(r, "contract") == 0) return "the game's PSSR inputs are outside what HLX takes";
	if (std::strcmp(r, "own") == 0) return "with PSSR as the image source the game has no upscaler of its own";
	if (std::strcmp(r, "settings") == 0) return "the frame generation chosen does not run on the PSSR route";
	if (std::strcmp(r, "layout") == 0) return "the HLX helper is set up again and again for the game's sizes";
	if (std::strcmp(r, "unavailable") == 0) return "the HLX helper stopped or is being replaced";
	return "the frames could not be handed to the HLX helper"; // (busy, pack)
}

// The upscaler row's fallback (gaps.md G47): what runs when it is not the upscaler asked for, from the same state
// Status() reads, into ImagePipeline's store (the menu's status line, notice and plan file); cleared when it runs as
// asked. The Sharpening row follows what runs (inventory F1): with the title's own upscaler running in place of Kyty's,
// PostFX CAS takes the step; back on Kyty's, its own sharpening again. Window thread, every half second at most.
void FallbackTick() {
	using Clock = std::chrono::steady_clock;
	static Clock::time_point last {};
	static bool              cas_stand_in = false;
	const auto               now = Clock::now();
	const bool pssr_route = Loader::PssrUnlock::Enabled(); // (a title with the route and no upscaler profile: its notice only)
	if (now - last < std::chrono::milliseconds(500) || (!TitleSupported() && !pssr_route)) return;
	last                 = now;
	const auto  up       = static_cast<UpscalerKind>(g_upscaler.load());
	// (taa.upsampling_shader_hashes) the engine's TAA upsampling follows the upscaler asked for: on with Kyty's, so it
	// writes at the output size; the game's own value with the game's.
	if (!Prof().taa_upsampling_hashes.empty()) Loader::RenderDrsBounds::WantUpsampling(up != UpscalerKind::Game);
	const char* asked    = g_full_missing.load() ? UpscalerName(UpscalerKind::HlxFull) : UpscalerName(up);
	const char* game     = UpscalerName(UpscalerKind::Game);
	std::string running, why;
	if (const char* w = pssr_route ? PssrSpatialWhy() : nullptr; w != nullptr) {
		running = "Kyty's spatial upscale (bicubic)", why = w; // (as PssrPacket says it: the same words, or the two undo each other)
	} else if (up != UpscalerKind::Game) {
		if (!TitleSupported()) {
			// (the PSSR route alone: none of the profile's checks below)
		} else if (!RuntimeVerified() && g_fail_written.load()) {
			std::lock_guard lock(g_check_mutex);
			running = game, why = "the live inputs did not match the profile (" + g_check_reason + ")";
		} else if (!RuntimeVerified()) {
			// (the self-check runs: the title's own meanwhile, as designed; not a fallback yet)
		} else if (up == UpscalerKind::HlxDlss && HlxDlssMissing()) {
			running = game, why = "HLX DLSS is not set up yet (the next start sets it up)";
		} else if (!g_hlx_healthy.load()) {
			running = game, why = "it stopped after an error";
		} else if (g_server_state.load() == -1 || g_dev.state.load() == -1) {
			running = game, why = up != UpscalerKind::Fsr3 && HlxNotSetUp() ? "the HLX helper is not set up" : "it could not start";
		} else if (const std::string jitter = JitterWhy(); !jitter.empty()) {
			running = game, why = jitter;
		} else if (Calibrating()) {
			running = game, why = "measuring this game's TAA (first run only, about a minute)";
		} else if (const std::string tier = up == UpscalerKind::Hlx ? HlxTierNote() : std::string(); !tier.empty()) {
			running = std::string(asked) + " on " + tier, why = "HelixSR's skip list (HLX_FSR_skip.txt)";
		} else if (CompositeSdrOnly() && g_title_hdr.load() && GetMode() == Mode::Hlx) {
			// (an explicit choice in HDR; the run script turns the title-defaults' one to the game's own: A2)
			running = game, why = "HDR output, and the game's profile has no HDR composite";
		} else if (g_full_missing.load()) {
			running = UpscalerName(UpscalerKind::Hlx), why = "HLX FSR 4.1.2 Full is not in this HelixSR release";
		}
	}
	// A frame refused for its jitter has no frame generation guides either, whichever upscaler runs. ("paused": shown, and the row
	// is not set back.)
	if (const std::string jitter = JitterWhy(); !jitter.empty() && FgGuidesWanted() && !Calibrating()) {
		ImagePipeline::ReportFallback("framegen_inputs", FrameGenName(FrameGen()), "paused", jitter);
	} else {
		ImagePipeline::ClearFallback("framegen_inputs");
	}
	// The HLX DLSS backend row (G50): Vulkan asked, the helper says it serves on D3D12 (an older helper says nothing:
	// unknown, not reported). The helper reads KYTYPS5_HLX_BACKEND, else KYTY_HLX_BACKEND (hlx_vulkan.cpp).
	{
		const char* b = std::getenv("KYTYPS5_HLX_BACKEND");
		if (b == nullptr || b[0] == '\0') b = std::getenv("KYTY_HLX_BACKEND");
		const bool vulkan_asked = b != nullptr && std::strcmp(b, "vulkan") == 0;
		if (vulkan_asked && up == UpscalerKind::HlxDlss && g_hlx >= 0 && g_hlx_runs.load() == Wire::kRunsD3d12) {
			std::string w;
			{
				std::lock_guard lock(g_hlx_runs_mutex);
				w = g_hlx_runs_why;
			}
			ImagePipeline::ReportFallback("hlx_backend", "Vulkan", "D3D12", w.empty() ? "the helper did not take its Vulkan route" : w);
		} else {
			ImagePipeline::ClearFallback("hlx_backend");
		}
	}
	if (running.empty()) {
		ImagePipeline::ClearFallback("upscaler");
	} else {
		ImagePipeline::ReportFallback("upscaler", asked, running, why);
	}
	const bool stand_in = running == game;
	if (stand_in) Libs::Graphics::PostFx::SetSharpenStep(Libs::Graphics::PostFx::SharpenStep(), false); // (CAS at step * 10; also after a row change)
	if (stand_in != cas_stand_in) {
		cas_stand_in = stand_in;
		if (!stand_in) ApplySharpen();
		LogJson("{\"event\":\"sharpen\",\"follows\":\"%s\"}", stand_in ? "the title's own upscaler (CAS)" : "Kyty's upscaler");
	}
}

bool Enabled() {
	return TitleSupported();
}

namespace {
// KYTY_NATIVE_UPSCALER_AB=<seconds>: alternate windows, inserted (even) vs the title's untouched FSR3
// (odd), for same-scene comparisons in one run. Transitions are logged on CLOCK_MONOTONIC.
bool ActiveWindow() {
	static const double period = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_AB");
		return v != nullptr ? std::strtod(v, nullptr) : 0.0;
	}();
	if (period <= 0.0) {
		return true;
	}
	static double  t0   = MonoSec();
	static int64_t last = -1;
	const double   now  = MonoSec();
	const auto     w    = static_cast<int64_t>((now - t0) / period);
	if (w != last) {
		last = w;
		LogJson("{\"event\":\"window\",\"t\":%.6f,\"index\":%lld,\"active\":%s}", now, static_cast<long long>(w),
		        (w & 1) == 0 ? "true" : "false");
	}
	return (w & 1) == 0;
}
} // namespace

namespace {
// KYTY_NATIVE_UPSCALER_DRS_WATCH=1 (diagnostic): a hardware write breakpoint on the render-size global,
// perf_event_open on this process's own threads (no ptrace). Logs each distinct writing IP with its user
// call chain (frame pointers), to find the code that chooses the render resolution.
void DrsWatch() {
	static const uint64_t addr = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DRS_WATCH");
		const auto  a = v != nullptr ? std::strtoull(v, nullptr, 0) : 0ull;
		return a > 0x10000 ? a : Prof().drs_render_size;
	}();
	std::map<pid_t, std::pair<int, uint8_t*>> fds;
	std::map<uint64_t, unsigned>             seen;
	const size_t                             page = 4096, pages = 8;
	for (int iter = 0; iter < 900; iter++) {
		if (DIR* d = opendir("/proc/self/task")) {
			while (dirent* e = readdir(d)) {
				const pid_t tid = static_cast<pid_t>(std::atoi(e->d_name));
				if (tid <= 0 || fds.count(tid) != 0) continue;
				perf_event_attr a {};
				a.type          = PERF_TYPE_BREAKPOINT;
				a.size          = sizeof(a);
				a.bp_type       = HW_BREAKPOINT_W;
				a.bp_addr       = addr & ~3ull;
				a.bp_len        = HW_BREAKPOINT_LEN_4;
				a.sample_period = 1;
				a.sample_type   = PERF_SAMPLE_IP | PERF_SAMPLE_TID | PERF_SAMPLE_CALLCHAIN;
				a.exclude_kernel = 1;
				a.exclude_hv     = 1;
				a.exclude_callchain_kernel = 1;
				a.wakeup_events  = 1;
				const int fd     = static_cast<int>(syscall(SYS_perf_event_open, &a, tid, -1, -1, PERF_FLAG_FD_CLOEXEC));
				void*     ring   = fd >= 0 ? mmap(nullptr, page * (1 + pages), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
				fds[tid]         = {fd, ring == MAP_FAILED ? nullptr : static_cast<uint8_t*>(ring)};
				if (iter == 0 && fd < 0 && fds.size() == 1) LogJson("{\"event\":\"drs_watch_error\",\"errno\":%d}", errno);
			}
			closedir(d);
		}
		for (auto& [tid, fr]: fds) {
			uint8_t* ring = fr.second;
			if (ring == nullptr) continue;
			auto*          meta = reinterpret_cast<perf_event_mmap_page*>(ring);
			const uint64_t head = __atomic_load_n(&meta->data_head, __ATOMIC_ACQUIRE);
			uint64_t       tail = meta->data_tail;
			uint8_t*       data = ring + page;
			const size_t   size = page * pages;
			while (tail < head) {
				uint8_t rec[2048];
				perf_event_header h;
				for (size_t i = 0; i < sizeof(h); i++) reinterpret_cast<uint8_t*>(&h)[i] = data[(tail + i) % size];
				if (h.size < sizeof(h) || h.size > sizeof(rec)) break;
				for (size_t i = 0; i < h.size; i++) rec[i] = data[(tail + i) % size];
				tail += h.size;
				if (h.type != PERF_RECORD_SAMPLE) continue;
				uint64_t ip, nr;
				uint32_t pidtid[2];
				std::memcpy(&ip, rec + 8, 8);
				std::memcpy(pidtid, rec + 16, 8);
				std::memcpy(&nr, rec + 24, 8);
				if (seen[ip]++ < 2 && seen.size() <= 24) {
					std::string chain;
					for (uint64_t k = 0; k < nr && k < 24 && 32 + k * 8 + 8 <= h.size; k++) {
						uint64_t c;
						std::memcpy(&c, rec + 32 + k * 8, 8);
						char b[24];
						std::snprintf(b, sizeof(b), "%s\"0x%llx\"", k ? "," : "", static_cast<unsigned long long>(c));
						chain += b;
					}
					uint32_t rs[2] {};
					Read(addr & ~3ull, rs, sizeof(rs));
					LogJson("{\"event\":\"drs_write\",\"ip\":\"0x%llx\",\"tid\":%u,\"render_now\":[%u,%u],\"count\":%u,\"chain\":[%s]}",
					        static_cast<unsigned long long>(ip), pidtid[1], rs[0], rs[1], seen[ip], chain.c_str());
				}
			}
			__atomic_store_n(&meta->data_tail, tail, __ATOMIC_RELEASE);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	std::string summary;
	for (auto& [ip, c]: seen) {
		char b[48];
		std::snprintf(b, sizeof(b), "%s\"0x%llx\":%u", summary.empty() ? "" : ",", static_cast<unsigned long long>(ip), c);
		summary += b;
	}
	LogJson("{\"event\":\"drs_watch_done\",\"threads\":%zu,\"writers\":{%s}}", fds.size(), summary.c_str());
	for (auto& [tid, fr]: fds) {
		if (fr.first >= 0) close(fr.first);
	}
}

// Experimental dynamic-resolution pin for this build (PPSA26344 02.002.000 only; tools/verify_contract.py checks the
// hash). The renderer's per-frame render size is the global at 0x9053c20f0 (read by the FSR3 integration at
// 0x900bbd4b8 into the description's renderSize); its static initializer 0x900de6e94.. stores (0.5, 1.0) at
// 0x9053c20b4, read here as the scaler's (min, max) scale. KYTY_NATIVE_UPSCALER_DRS="min,max" rewrites the pair
// before each FSR3 invocation; KYTY_NATIVE_UPSCALER_DRS_DUMP=n logs the region for the first n invocations.
// Runtime memory only, like the title patch file; the executable is not modified.
void DrsHook() {
	if (!Prof().drs) { // diagnostics and the level override exist only for a mapped resolution controller
		if (std::getenv("KYTY_NATIVE_UPSCALER_DRS_WATCH") != nullptr) {
			static std::once_flag watch;
			std::call_once(watch, [] { std::thread(DrsWatch).detach(); });
		}
		return;
	}
	const TitleProfile& P = Prof();
	static const char* spec = std::getenv("KYTY_NATIVE_UPSCALER_DRS");
	static const unsigned dump = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DRS_DUMP");
		return v != nullptr ? static_cast<unsigned>(std::strtoul(v, nullptr, 10)) : 0u;
	}();
	static float    lo = 0, hi = 0;
	static bool     parsed = spec != nullptr && std::sscanf(spec, "%f,%f", &lo, &hi) == 2 && lo > 0.2f && hi <= 1.0f && lo <= hi;
	static unsigned n      = 0;
	auto* region = reinterpret_cast<volatile uint32_t*>(P.drs_render_size - 0xb0);
	if (n < dump || (n % 600 == 0 && (dump || parsed))) {
		std::string words;
		for (unsigned i = 0; i < 48; i++) {
			const uint32_t w = region[i];
			float          f;
			std::memcpy(&f, &w, 4);
			char b[64];
			std::snprintf(b, sizeof(b), "%s\"%03x:%08x/%.6g\"", i ? "," : "", 0x40 + i * 4, w, f);
			words += b;
		}
		LogJson("{\"event\":\"drs_region\",\"n\":%u,\"render\":[%u,%u],\"words\":[%s]}", n, region[(0xf0 - 0x40) / 4],
		        region[(0xf4 - 0x40) / 4], words.c_str());
	}
	// The render size is renderer(0x905093580)+0x32eb70 = table[index] (writer 0x900ddf5b0: table pointer at
	// +0x32edc0, index at +0x32ee08), copied every frame. Log both for the dumped invocations.
	if (n < dump || (n % 600 == 0 && dump)) {
		const uint64_t table = *reinterpret_cast<volatile uint64_t*>(P.drs_table_ptr);
		const int32_t  index = *reinterpret_cast<volatile int32_t*>(P.drs_index);
		std::string    list;
		for (unsigned i = 0; table >= 0x10000 && i < 40; i++) {
			uint32_t wh[2] {};
			if (!Read(table + i * 8, wh, 8)) break;
			char b[32];
			std::snprintf(b, sizeof(b), "%s[%u,%u]", i ? "," : "", wh[0], wh[1]);
			list += b;
		}
		LogJson("{\"event\":\"drs_table\",\"n\":%u,\"table\":\"0x%llx\",\"index\":%d,\"entries\":[%s]}", n,
		        static_cast<unsigned long long>(table), index, list.c_str());
	}
	if (n == 0 && std::getenv("KYTY_NATIVE_UPSCALER_DRS_WATCH") != nullptr) {
		std::thread(DrsWatch).detach();
	}
	n++;
	// The level: the title's fixed-level override (see ApplyLevel and NATIVE_UPSCALING_FINDINGS.md section 6).
	ApplyLevel();
	// KYTY_NATIVE_UPSCALER_RENDER=WxH (experiment): write the render size the renderer reads at 0x9053c20f0.
	static uint32_t rw = 0, rh = 0;
	static const bool render = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_RENDER");
		return v != nullptr && std::sscanf(v, "%ux%u", &rw, &rh) == 2 && rw >= 640 && rh >= 360 && rw <= 3840 && rh <= 2160;
	}();
	if (render) {
		auto* r = reinterpret_cast<volatile uint32_t*>(P.drs_render_size);
		if (r[0] != rw || r[1] != rh) {
			if (n < 4 || n % 600 == 0) LogJson("{\"event\":\"render_forced\",\"n\":%u,\"was\":[%u,%u],\"now\":[%u,%u]}", n, r[0], r[1], rw, rh);
			r[0] = rw;
			r[1] = rh;
		}
	}
	if (parsed) {
		auto* f = reinterpret_cast<volatile float*>(P.drs_scale);
		f[0]    = lo;
		f[1]    = hi;
	}
}
} // namespace

void CaptureHost(uint64_t pc, uint64_t host_frame, uint64_t packet) {
	if (!Prof().IsExecutorReturn(pc)) {
		return;
	}
	if (g_title_state.load(std::memory_order_acquire) == 0) {
		static std::once_flag once;
		std::call_once(once, CheckTitle);
	}
	if (!Enabled()) {
		return;
	}
	const TitleProfile& P = Prof();
	// The executor's frame (its RBP): the job and backend in its stack slots, the FSR3 dispatcher's frame above it.
	const auto frame = At<uint64_t>(host_frame), job = At<uint64_t>(frame + P.job_slot), pipeline = At<uint64_t>(job + 0xa0);
	if (At<uint32_t>(job) == 2 && At<uint32_t>(pipeline) == 17 && At<uint32_t>(pipeline + 4) == 0) {
		DrsHook(); // once per invocation: the prepare_inputs job
	}
	if (At<uint32_t>(job) != 2 || At<uint32_t>(pipeline) != 17 || !P.DispatcherReturn(At<uint64_t>(frame + 8))) {
		return;
	}
	const auto cache = At<uint64_t>(pipeline + 8), shader = At<uint64_t>(cache + 8);
	if (shader < P.shader_lo || shader > P.shader_hi || At<uint32_t>(shader) != P.magic) {
		return;
	}
	const auto      params = At<uint64_t>(At<uint64_t>(frame) + P.desc_slot);
	const auto      pass   = At<uint32_t>(pipeline + 4);
	std::lock_guard guard(g_mutex);
	if (pass == 0) {
		if (g_building.size() >= 32) {
			g_building.clear();
		}
		Snapshot s {};
		s.params = params;
		if (!Read(params, s.p.data(), s.p.size())) {
			return;
		}
		for (unsigned i = 0; i < kSourceCount; i++) {
			auto& r   = s.res[i];
			r.handle  = At<uint64_t>(params + kOffsets[i]);
			r.present = r.handle != 0 && Read(r.handle, r.t.fields, 32);
		}
		g_building[params] = s;
	}
	auto it = g_building.find(params);
	if (it == g_building.end()) {
		return;
	}
	auto&              s          = it->second;
	constexpr unsigned kExpected[] = {0, 4, 5, 6}; // prepare_inputs, prepare_reactivity, luma_instability, accumulate
	if (s.stage >= 4 || pass != kExpected[s.stage]) {
		char why[96];
		std::snprintf(why, sizeof(why), "FSR3 pass %u where pass %u was expected (another FSR3 pass sequence)", pass,
		              s.stage < 4 ? kExpected[s.stage] : 99u);
		g_building.erase(it);
		NoteFailure(true, why);
		return;
	}
	// Recheck the job's named bindings against the dispatch description's descriptors.
	const auto backend = At<uint64_t>(frame + P.backend_slot), table = At<uint64_t>(backend + 0x30);
	for (unsigned kind = 0; kind < 2; kind++) {
		const auto n = At<uint32_t>(job + (kind ? 0xa8 : 0xac));
		if (n > 64) {
			g_building.erase(it);
			NoteFailure(true, "binding count out of range");
			return;
		}
		for (unsigned b = 0; b < n; b++) {
			const auto record = job + (kind ? 0xcc : 0x23cc) + b * 0x8c;
			char       name[65] {};
			Name(record + 12, name);
			if (!g_pool.ready && g_sequence >= 60 && g_sequence < 120) {
				const int ph = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				ShaderTextureResource pt {};
				if (ph >= 0 && ph < 65536 && Read(table + static_cast<uint64_t>(ph) * 0x54, pt.fields, 32)) {
					PoolNote(name, pt);
				}
			} else if (!g_pool.ready && g_sequence >= 120) {
				PoolPlanNow();
			}
			// KYTY_NATIVE_UPSCALER_FSR3_RESOURCES=1: every resource the title's FSR3 jobs bind, once per job (where FSR3's
			// working memory lives in guest memory, and how large it is).
			static const bool log_resources = std::getenv("KYTY_NATIVE_UPSCALER_FSR3_RESOURCES") != nullptr;
			static uint32_t   logged_passes = 0;
			if (log_resources && (logged_passes & (1u << (pass & 31u))) == 0 && g_sequence >= 120) {
				const int h = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				uint32_t  w8[8] {};
				uint8_t   raw[0x54] {};
				if (h >= 0 && h < 65536 && Read(table + static_cast<uint64_t>(h) * 0x54, raw, sizeof(raw))) {
					std::memcpy(w8, raw, 32);
					ShaderTextureResource t {};
					std::memcpy(t.fields, w8, 32);
					std::string tail;
					for (unsigned i = 32; i < 0x54; i += 4) {
						uint32_t x;
						std::memcpy(&x, raw + i, 4);
						char hex[16];
						std::snprintf(hex, sizeof(hex), "%s%u", i == 32 ? "" : ",", x);
						tail += hex;
					}
					LogJson("{\"event\":\"fsr3_resource\",\"pass\":%u,\"kind\":\"%s\",\"name\":\"%s\",\"handle\":%d,\"base\":\"0x%llx\","
					        "\"size\":[%u,%u],\"format\":%u,\"tile\":%u,\"type\":%u,\"last_level\":%u,\"words\":[%u,%u,%u,%u,%u,%u,%u,%u],\"rest\":[%s]}",
					        pass, kind ? "uav" : "srv", name, h, static_cast<unsigned long long>(t.Base40()), t.Width5() + 1u, t.Height5() + 1u,
					        static_cast<unsigned>(t.Format()), static_cast<unsigned>(t.TileMode()), (w8[3] >> 28u) & 0xfu, (w8[3] >> 16u) & 0xfu,
					        w8[0], w8[1], w8[2], w8[3], w8[4], w8[5], w8[6], w8[7], tail.c_str());
				}
				if (b + 1 == n && kind == 1) {
					logged_passes |= 1u << (pass & 31u);
				}
			}
			if (pass == 0 && kind == 1) {
				for (unsigned i: {kDilatedMotion, kDilatedDepth}) {
					const int h = At<int32_t>(job + 0x9408 + b * 8);
					if (std::strcmp(name, kNames[i]) == 0 && h >= 0 && h < 65536 &&
					    Read(table + static_cast<uint64_t>(h) * 0x54, s.res[i].t.fields, 32)) {
						s.res[i].present = true;
						s.res[i].handle  = static_cast<uint64_t>(h);
					}
				}
			}
			for (unsigned i = 0; i < kSourceCount; i++) {
				if (!s.res[i].present || std::strcmp(name, kNames[i]) != 0) {
					continue;
				}
				const int h = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				uint32_t  words[8] {};
				if (h < 0 || h >= 65536 || !Read(table + static_cast<uint64_t>(h) * 0x54, words, 32) ||
				    std::memcmp(words, s.res[i].t.fields, 32) != 0) {
					g_building.erase(it);
					NoteFailure(true, std::string("binding ") + name + " differs from the dispatch description");
					return;
				}
			}
		}
	}
	s.job_packets[s.stage] = packet;
	s.stage++;
	if (s.stage == 4) {
		g_last_render = (s.Field<uint32_t>(0x6f8) << 16u) | (s.Field<uint32_t>(0x6fc) & 0xffffu);
		g_last_output = (s.Field<uint32_t>(0x700) << 16u) | (s.Field<uint32_t>(0x704) & 0xffffu);
		s.id     = ++g_sequence;
		s.packet = packet;
		s.shader = At<uint64_t>(shader + 16);
		NoteInvocation(s);
		if (g_pending.size() >= 32) {
			g_pending.pop_front();
		}
		g_pending.push_back(std::make_shared<Snapshot>(s));
		g_building.erase(it);
	}
}

// ---- adapter taa_paths_v1: the title's own TAA pass ------------------------------------------------------------
// The translator calls TaaCapture at every DISPATCH_DIRECT while a TAA profile is loaded. The pass is recognised by
// its shader's code hash; its inputs are read where the shader's own instructions read them (the profile's paths),
// and a Snapshot carrying the same fields as an FSR3 description goes to the same boundary, HLX and frame
// generation code as Yotei's FSR3 (TakeBoundary picks it up at this very dispatch, which HLX then replaces).
namespace {
// Guest reads on the translator thread: never wait for GemBacking's lock (its holder may wait on GPU work the
// translator still owes). Busy lock: this frame keeps the title's TAA.
// A capture's prefetched guest blocks (TaaCapture / TakeComposite on the translator thread): every TryRead inside one
// is served from it, so a capture takes GemBacking's lock once or twice instead of once per descriptor.
struct ReadBlock {
	uint64_t va = 0;
	uint32_t n  = 0;
	uint8_t  data[1024];
};
struct ReadCache {
	ReadBlock b[3];
	unsigned  count = 0;
};
thread_local ReadCache* t_read_cache = nullptr;
size_t TryRead(uint64_t va, void* dst, size_t n);
struct ReadCacheScope {
	ReadCache c;
	ReadCache* prev = nullptr;
	ReadCacheScope() : prev(t_read_cache) { t_read_cache = &c; }
	~ReadCacheScope() { t_read_cache = prev; }
	ReadCacheScope(const ReadCacheScope&) = delete;
	ReadCacheScope& operator=(const ReadCacheScope&) = delete;
	bool Add(uint64_t va, uint32_t n) {
		if (n == 0 || n > sizeof(c.b[0].data) || c.count >= 3) return false;
		ReadBlock& b = c.b[c.count];
		if (TryRead(va, b.data, n) != n) return false;
		b.va = va;
		b.n  = n;
		c.count++;
		return true;
	}
};
size_t TryRead(uint64_t va, void* dst, size_t n) {
	if (va < 0x10000 || va > 0x7fffffffffffULL || n > 0x10000) return 0;
	if (const ReadCache* c = t_read_cache) {
		for (unsigned i = 0; i < c->count; i++) {
			const ReadBlock& b = c->b[i];
			if (va >= b.va && va + n <= b.va + b.n) {
				std::memcpy(dst, b.data + (va - b.va), n);
				return n;
			}
		}
	}
	if (t_blocking_reads) {
		// (the calibration's snapshot thread) /proc/self/mem first: TTM's vm access, no GemBacking lock; then the lock
		static const int memfd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
		if (memfd >= 0 && pread(memfd, dst, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n)) return n;
		return Read(va, dst, n) ? n : 0;
	}
	auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	if (gem != nullptr && gem->TryReadGuest(va, dst, n) == n) return n;
	iovec local {dst, n}, remote {reinterpret_cast<void*>(va), n};
	if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n)) return n;
	// (table_bicubic_v1) GPU memory while GemBacking's lock is busy: /proc/self/mem reads through the mapping's own vm
	// access (TTM: page by page, under the buffer's reservation only), without that lock; unmapped memory is an error.
	if (Prof().taa_composite_table && std::getenv("KYTY_UPSCALER_PROCMEM") != nullptr) { // (diagnostic: slow on the translator)
		static const int memfd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
		static std::atomic<uint64_t> served {0}, failed {0};
		if (memfd >= 0 && pread(memfd, dst, n, static_cast<off_t>(va)) == static_cast<ssize_t>(n)) {
			const uint64_t s = served.fetch_add(1, std::memory_order_relaxed) + 1;
			if (s == 1 || s % 50000 == 0) LogJson("{\"event\":\"guest_read_procmem\",\"served\":%llu,\"failed\":%llu}", static_cast<unsigned long long>(s),
			                                      static_cast<unsigned long long>(failed.load()));
			return n;
		}
		if (memfd >= 0 && failed.fetch_add(1, std::memory_order_relaxed) == 0) {
			LogJson("{\"event\":\"guest_read_procmem\",\"first_failure_errno\":%d,\"va\":\"0x%llx\",\"bytes\":%zu}", errno, static_cast<unsigned long long>(va), n);
		}
	}
	// GPU memory while GemBacking's lock is held (the open-world title's streaming holds it much of the time: 60 % of its TAA
	// captures lost a read, and the frame then kept the title's TAA): retry for a bounded while. Bounded, never a
	// wait: the holder may be waiting on GPU work this thread still owes.
	if (gem != nullptr && !t_no_retry) {
		static std::atomic<uint64_t> retried {0}, recovered {0};
		retried.fetch_add(1, std::memory_order_relaxed);
		const double deadline = MonoSec() + 1.5e-3;
		do {
			for (int i = 0; i < 64; ++i) __builtin_ia32_pause();
			if (gem->TryReadGuest(va, dst, n) == n) {
				const uint64_t r = recovered.fetch_add(1, std::memory_order_relaxed) + 1;
				if (r == 1 || r % 20000 == 0) {
					LogJson("{\"event\":\"guest_read_retry\",\"retried\":%llu,\"recovered\":%llu}",
					        static_cast<unsigned long long>(retried.load()), static_cast<unsigned long long>(r));
				}
				return n;
			}
		} while (MonoSec() < deadline);
	}
	return 0;
}
// Address of the value at the end of `path`: ud pair -> pointer loads -> final offset (48-bit addresses).
bool ResolvePath(const uint32_t* ud, uint32_t have, const TitleProfile::Path& path, uint64_t* out) {
	if (!path.Valid() || path.inline_ud || path.ud + 1 >= 32 || (have >> path.ud & 3u) != 3u) return false;
	uint64_t ptr = (static_cast<uint64_t>(ud[path.ud]) | (static_cast<uint64_t>(ud[path.ud + 1]) << 32u)) & 0xffffffffffffull;
	for (size_t i = 0; i + 1 < path.offs.size(); i++) {
		uint32_t two[2] {};
		if (ptr < 0x10000 || TryRead(ptr + path.offs[i], two, 8) != 8) return false;
		ptr = (static_cast<uint64_t>(two[0]) | (static_cast<uint64_t>(two[1]) << 32u)) & 0xffffffffffffull;
	}
	if (ptr < 0x10000) return false;
	*out = ptr + path.offs.back();
	return true;
}
// `n` bytes at the end of `path`: through its pointer loads, or (inline path) from the user data registers themselves.
bool ReadPath(const uint32_t* ud, uint32_t have, const TitleProfile::Path& path, void* dst, size_t n, uint64_t* where) {
	if (path.inline_ud) {
		const uint32_t words = static_cast<uint32_t>((n + 3) / 4);
		if (path.ud + words > 32 || words == 0) return false;
		const uint32_t need = ((words >= 32 ? 0xffffffffu : ((1u << words) - 1u)) << path.ud);
		if ((have & need) != need) return false;
		std::memcpy(dst, ud + path.ud, n);
		if (where != nullptr) *where = 0;
		return true;
	}
	uint64_t at = 0;
	if (!ResolvePath(ud, have, path, &at) || TryRead(at, dst, n) != n) return false;
	if (where != nullptr) *where = at;
	return true;
}
// The same hash as the pass capture (nativePassCapture.cpp CodeHash): FNV-1a 64 over the first 64 code dwords.
// A shader Kyty patched runs from its copy, which is not the title's memory: its hash is the title's own code's, kept
// when the copy was made, so a profile's hash still matches and no guest read is tried (one that fails retries for
// 1.5 ms, and at every dispatch of a patched shader that cost the open-world title ~150 ms a frame).
uint64_t CodeHash64(uint64_t code) {
	if (uint64_t h = 0; Libs::Graphics::NativeGpu::NativePatchedShaderHash(code, &h)) return h;
	uint32_t w[64] {};
	if (TryRead(code, w, sizeof(w)) != sizeof(w)) return 0;
	uint64_t h = 0xcbf29ce484222325ull;
	for (uint32_t x: w) h = (h ^ x) * 0x100000001b3ull;
	return h;
}
std::mutex                 g_taa_mutex;
std::map<uint64_t, bool>   g_taa_shaders; // shader address -> is the profile's TAA pass
double                     g_taa_last = 0;
std::atomic<uint64_t>      g_taa_busy {0}; // invocations left to the title (a guest read could not be made)
struct RasterInputs {
	std::array<uint32_t, 32> ud {};
	uint32_t have = 0;
	uint64_t output = 0;
	bool valid = false;
	ShaderTextureResource history {};
};
uint64_t g_raster_consumer = 0;
std::map<uint64_t, ShaderTextureResource> g_raster_output_views;
std::mutex g_raster_mutex;
RasterInputs g_raster_inputs;
std::shared_ptr<Snapshot>  g_composite_taa; // latest render-sized TAA inputs, under g_mutex
// taa.output_consumer: the latest TAA capture waiting for its consumer pass, and that pass's output image (under g_mutex)
std::shared_ptr<Snapshot>  g_consumer_taa;
ShaderTextureResource      g_consumer_out {};
uint64_t                   g_consumer_out_at = 0;
bool                       g_consumer_out_valid = false;
std::map<uint64_t, bool>   g_consumer_shaders; // under g_taa_mutex
double                    g_composite_time = 0;
uint64_t                  g_early_guides    = 0; // the TAA invocation whose depth/motion HLX's regions hold, under g_mutex
uint64_t                  g_early_mask      = 0; // (KYTY_PPSA38500_TEMPORAL) the TAA invocation whose mask HLX's reactive region holds, under g_mutex
Temporal::History         g_temporal_history;    // (KYTY_PPSA38500_TEMPORAL) the last frame handed to the upscaler, under g_mutex
uint64_t                  g_temporal_frames = 0, g_temporal_resets = 0; // (its log line), under g_mutex
// KYTY_HLX_EARLY_GUIDES=0: the composite copies depth and motion itself, as before (the title has reused them by then).
bool EarlyGuidesWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_HLX_EARLY_GUIDES");
		return e == nullptr || e[0] != '0';
	}();
	return v;
}
uint64_t                  g_composite_armed = 0; // the TAA invocation the composite route replaced (its composite takes it), under g_mutex
std::atomic<bool>         g_composite_kept_taa {false}; // true when the armed TAA invocation kept the title's TAA running
uint64_t                  g_deferred_taa_sequence = 0;
// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1 (table_bicubic_v1): the title's TAA keeps running and cleans its own noise (dithered
// transparency, screen-space effects); HLX upscales its resolved, post-processed image at the composite with no jitter.
// keep_taa_shader_hashes (title profile): a post pass seen only in a state whose chain needs a resolved scene (the
// open-world title's focus view) switches the route to "keep the title's TAA" for the frames that follow, until none has
// run for kKeepTaaHoldSec. The decision for a frame is taken at its TAA (before its post chain runs), so the first frame
// of the state is still reconstructed the usual way; every later one keeps the TAA. The hold covers short gaps.
constexpr double   kKeepTaaHoldSec = 0.12; // ~3-4 frames at 30 fps: the state persists while its passes keep coming
std::atomic<double> g_keep_taa_until {0};
// KYTY_UPSCALER_KEEP_TAA_HASHES=1: the profile's keep_taa_shader_hashes take effect. Off by default: the list is
// parsed, but no shader is looked up and CompositeKeepsTaa() depends on KYTY_UPSCALER_COMPOSITE_KEEP_TAA alone.
bool KeepTaaHashesWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_UPSCALER_KEEP_TAA_HASHES");
		return e != nullptr && e[0] == '1';
	}();
	return v;
}
// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1 alone: constant for the session.
bool CompositeKeepsTaaEveryFrame() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_UPSCALER_COMPOSITE_KEEP_TAA");
		return e != nullptr && e[0] == '1';
	}();
	return v && Prof().taa_composite_table;
}
// Whether the next TAA invocation keeps the title's TAA (decided there, latched in g_composite_kept_taa). Time
// dependent with keep_taa_shader_hashes: the later uses for the same frame (despeckle, HLX jitter) read the latch,
// not this, or a listed pass running after the TAA would flip them for a frame whose TAA was skipped.
bool CompositeKeepsTaa() {
	if (CompositeKeepsTaaEveryFrame()) return true;
	if (!Prof().taa_composite_table || !KeepTaaHashesWanted()) return false;
	const double until = g_keep_taa_until.load(std::memory_order_relaxed);
	return until != 0 && MonoSec() < until;
}
// Despeckle (NativeUpscaler::Despeckle; KYTY_HLX_DESPECKLE at start, the menu file's line or the env file's; the menu's
// Despeckle row live). 0: the composite route copies the title's scene into the upscaler's colour input as it is (keeps
// 1-pixel wires, foliage and highlights). 1 (default): the copy clamps each pixel to its 8 neighbours (despeckle4.s): the
// route skips the title's TAA, which would have averaged away the scene's single-pixel noise (the open-world title's
// stochastic water reflections: black specks the upscaler keeps as detail). 2: despeckle4g.s instead, which also caps
// bright pairs at the second brightest neighbour (the stochastic specular glints: 1-2 pixel clumps the 8-neighbour clamp
// leaves). Read per frame by the copy pass, so a change applies from the next frame.
std::atomic<int> g_despeckle {-1}; // -1: not read from the environment yet
int DespeckleMode() {
	int v = g_despeckle.load(std::memory_order_relaxed);
	if (v < 0) {
		const char* e = std::getenv("KYTY_HLX_DESPECKLE");
		const int   d = e == nullptr ? 1 : e[0] == '0' ? 0 : e[0] == '2' ? 2 : 1;
		int         expected = -1;
		g_despeckle.compare_exchange_strong(expected, d, std::memory_order_relaxed);
		v = g_despeckle.load(std::memory_order_relaxed);
	}
	return v;
}
void DespeckleStore(int mode) {
	g_despeckle.store(mode, std::memory_order_relaxed);
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", mode);
}
// KYTY_HLX_GLINT_RANK=1..4: the composite route's TAA stand-in clamps the jittered HDR colour, before the title's
// bloom spreads its fireflies, between the darkest of each pixel's 8 neighbours and the RANK-th brightest
// (despeckle4gs.s). Unset or 0: the plain copy.
uint32_t GlintRank() {
	static const uint32_t v = [] {
		const char* e = std::getenv("KYTY_HLX_GLINT_RANK");
		const unsigned long r = e != nullptr ? std::strtoul(e, nullptr, 10) : 0;
		return static_cast<uint32_t>(r > 4 ? 4 : r);
	}();
	return v;
}
bool DespeckleWanted() {
	return DespeckleMode() != 0;
}
bool CompositeRouteWanted() {
	return StartupSized() && Prof().taa_composite_hash != 0 && g_level.load() > 0 && GetMode() == Mode::Hlx && !PssrSession();
}
// The versions of PPSA38500 the TAA and PSSR routes below are for (01.003.001 added 2026-12-22). The profile's TAA shader
// hash is checked beside it, so a version that draws with other shaders still gets nothing.
bool Ppsa38500RouteVersion(const std::string& version) {
	return version == "01.002.001" || version == "01.003.001";
}
// PPSA38500's TAA-route inputs (on by default; PPSA38500 01.002.001 and 01.003.001, its TAA shader be611ec637b50b49 on the
// composite route; KYTY_PPSA38500_TEMPORAL=0 turns them off): from dmorazasanchez's fork (68c0ce0f5, a195117ee, db9e8a254). The
// title's R8 reactive mask at [2, 336] as the upscaler's reactive input; near/far/FOV from the title's live projection
// matrix; creation flags 0x158 for FSR 4 on the SDR composite (perceptual colour on the display-referred scene); stricter
// input checks (exact views, jitter and motion scale, same-frame guides, history restart on a gap). Off: the cleared
// reactive mask and the fixed camera values as before.
bool Ppsa38500TemporalWanted() {
	static const bool env = [] {
		const char* e = std::getenv("KYTY_PPSA38500_TEMPORAL");
		return e == nullptr || std::strcmp(e, "0") != 0;
	}();
	if (!env) return false;
	static const bool title = [] {
		std::string id, version;
		return Loader::SystemContentParamSfoGetString("TITLE_ID", &id) && // (its other regions' IDs too: G17)
		       std::strcmp(ImagePipeline::Catalog::CanonicalTitle(id.c_str()), "PPSA38500") == 0 &&
		       Loader::SystemContentParamSfoGetString("APP_VER", &version) && Ppsa38500RouteVersion(version);
	}();
	return title && Prof().taa_composite_table && Prof().taa_hash == 0xbe611ec637b50b49ull && !PssrSession();
}
template <class T>
void SetField(Snapshot& s, unsigned o, T v) {
	std::memcpy(s.p.data() + o, &v, sizeof(v));
}
} // namespace

namespace {
std::array<std::atomic<uint64_t>, 9> g_taa_diag {}; // [6] inputs reused, [7] jitter predicted, [8] composite reused
// table_bicubic_v1: the last TAA invocation whose four descriptors were read (under g_mutex), and the jitter history.
Resource        g_taa_good[4];
bool            g_taa_good_valid = false;
double          g_taa_good_time  = 0;
struct JitterSample {
	uint64_t index = ~0ull;
	float    x = 0, y = 0;
};
std::array<JitterSample, 128> g_jitter_ring {};
std::mutex                    g_jitter_mutex;
// Records this invocation's jitter, or (unread) predicts it: the title's sequence repeats with a period P (Halton-like,
// exact floats), found from the last 2P invocations. Returns whether `j` holds a value.
bool JitterRecordOrPredict(uint64_t index, bool have, float* j) {
	std::lock_guard lock(g_jitter_mutex);
	auto at = [&](uint64_t i) -> const JitterSample* {
		const JitterSample& e = g_jitter_ring[i % g_jitter_ring.size()];
		return e.index == i ? &e : nullptr;
	};
	if (have) {
		g_jitter_ring[index % g_jitter_ring.size()] = {index, j[0], j[1]};
		return true;
	}
	for (uint64_t period = 2; period <= 32 && index >= 2 * period + 1; period++) {
		bool ok = true;
		for (uint64_t k = 1; k <= period && ok; k++) {
			const JitterSample* a = at(index - k);
			const JitterSample* b = at(index - k - period);
			ok = a != nullptr && b != nullptr && a->x == b->x && a->y == b->y;
		}
		const JitterSample* p = ok ? at(index - period) : nullptr;
		if (p != nullptr) {
			j[0] = p->x;
			j[1] = p->y;
			g_jitter_ring[index % g_jitter_ring.size()] = {index, j[0], j[1]};
			g_taa_diag[7].fetch_add(1, std::memory_order_relaxed);
			return true;
		}
	}
	return false;
}
// A patched copy whose original could not be hashed: never a profile's shader, and nothing to read again.
bool PatchedUnhashed(uint64_t shader) {
	uint64_t h = 0;
	return Libs::Graphics::NativeGpu::NativePatchedShaderHash(shader, &h) && h == 0;
}
// Is the shader at `shader` the profile's TAA pass (its code hash, cached per address)?
std::atomic<uint32_t> g_taa_shaders_gen {1}; // bumped when g_taa_shaders is cleared
bool TaaShaderMatch(uint64_t shader) {
	// Asked for every dispatch: a per-thread cache of answers already in g_taa_shaders skips its mutex and lookup.
	struct Hit {
		uint64_t shader;
		uint32_t gen;
		bool     match;
	};
	thread_local std::array<Hit, 64> hits {};
	Hit&           hit = hits[(shader >> 8u) & 63u];
	const uint32_t gen = g_taa_shaders_gen.load(std::memory_order_acquire);
	if (hit.shader == shader && hit.gen == gen) return hit.match;
	const TitleProfile& P = Prof();
	std::lock_guard     lock(g_taa_mutex);
	auto                it = g_taa_shaders.find(shader);
	if (it == g_taa_shaders.end()) {
		const uint64_t h = CodeHash64(shader);
		if (h == 0 && !PatchedUnhashed(shader)) return false; // (unreadable now: asked again at its next dispatch)
		it = g_taa_shaders.emplace(shader, P.IsTaa(h)).first;
		// KYTY_NATIVE_UPSCALER_LOG_SHADERS=1: every distinct compute shader the TAA match sees, with its code hash (to
		// compare a profile's taa.shader_hash with what the title runs).
		if (static const bool log_shaders = std::getenv("KYTY_NATIVE_UPSCALER_LOG_SHADERS") != nullptr; log_shaders) {
			LogJson("{\"event\":\"taa_candidate\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}", static_cast<unsigned long long>(shader),
			        static_cast<unsigned long long>(h));
		}
		if (g_taa_shaders.size() > 65536) {
			const bool match = it->second;
			g_taa_shaders.clear();
			g_taa_shaders_gen.fetch_add(1, std::memory_order_acq_rel);
			return match;
		}
		if (it->second) {
			LogJson("{\"event\":\"taa_shader\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}", static_cast<unsigned long long>(shader),
			        static_cast<unsigned long long>(h));
		}
	}
	hit = {shader, gen, it->second};
	return it->second;
}
// Where the TAA pass runs and how often it is captured, every 5 s while it appears (diagnostic): direct dispatches on the
// graphics / compute rings, indirect ones, captures made, captures lost to an unreadable descriptor.
std::atomic<double>                  g_taa_diag_t {0.0};
void TaaDiagLog() {
	const double now = MonoSec(), last = g_taa_diag_t.load(std::memory_order_relaxed);
	if (now - last < 5.0) return;
	double expect = last;
	if (!g_taa_diag_t.compare_exchange_strong(expect, now)) return;
	LogJson("{\"event\":\"taa_dispatches\",\"direct_graphics\":%llu,\"direct_compute\":%llu,\"indirect_graphics\":%llu,"
	        "\"indirect_compute\":%llu,\"captured\":%llu,\"read_failed\":%llu,\"inputs_reused\":%llu,\"jitter_predicted\":%llu,\"composite_reused\":%llu}",
	        static_cast<unsigned long long>(g_taa_diag[0].load()), static_cast<unsigned long long>(g_taa_diag[1].load()),
	        static_cast<unsigned long long>(g_taa_diag[2].load()), static_cast<unsigned long long>(g_taa_diag[3].load()),
	        static_cast<unsigned long long>(g_taa_diag[4].load()), static_cast<unsigned long long>(g_taa_diag[5].load()),
	        static_cast<unsigned long long>(g_taa_diag[6].load()), static_cast<unsigned long long>(g_taa_diag[7].load()),
	        static_cast<unsigned long long>(g_taa_diag[8].load()));
}
} // namespace

bool TaaWanted() {
	return Prof().taa && !PssrSession(); // (KYTY_NATIVE_PSSR=hlx-hdr: the PSSR packets are the route; no TAA work is armed)
}
bool StartsUpscaleCall(uint64_t packet, uint64_t shader) {
	if (Prof().taa) return !Prof().taa_raster && TaaShaderMatch(shader); // (what the title data names, not what is armed: TaaWanted)
	if (packet == 0 || !Enabled()) return false;
	std::lock_guard guard(g_mutex);
	return std::any_of(g_pending.begin(), g_pending.end(), [&](const auto& s) { return s->job_packets[0] == packet; });
}
// The translator, at a DISPATCH_INDIRECT while a TAA profile is loaded: counted only (diagnostic).
void TaaNoteIndirect(uint64_t shader, bool compute_ring) {
	if (!Prof().taa || !TaaShaderMatch(shader)) return;
	g_taa_diag[compute_ring ? 3 : 2].fetch_add(1, std::memory_order_relaxed);
	TaaDiagLog();
}

// ---- frame generation's HUD-less frame (taa.hudless): the scene the title's final composite draws its UI over ----
namespace {
std::mutex               g_hl_mutex;
std::map<uint64_t, uint8_t> g_hl_shaders; // pixel shader address -> 0 none, 1 the profile's composite, 2 its HDR one
} // namespace
// The profile's scene composite, or one of its further ones (taa.hudless.composite_shader_hashes: other output modes).
bool FgHudlessShaderMatch(uint64_t ps) {
 const TitleProfile& P = Prof();
 if (P.taa_hl_hash == 0 || ps == 0 || !FgHudlessWanted()) return false;
 std::lock_guard lock(g_hl_mutex);
 auto it = g_hl_shaders.find(ps);
 if (it == g_hl_shaders.end()) {
  const auto hash = CodeHash64(ps);
  if (hash == 0 && !PatchedUnhashed(ps)) return false;
  const bool composite = hash != 0 && HudlessDisplay::IsComposite(hash, P.taa_hl_hash, P.taa_hl_hashes.data(), P.taa_hl_hashes.size());
  const bool hdr = !composite && hash != 0 &&
                  std::find(P.taa_hl_hashes_hdr.begin(), P.taa_hl_hashes_hdr.end(), hash) != P.taa_hl_hashes_hdr.end();
  it = g_hl_shaders.emplace(ps, static_cast<uint8_t>(composite ? 1 : hdr ? 2 : 0)).first;
  if (composite || hdr) {
   LogJson("{\"event\":\"hudless_composite\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\",\"main\":%u,\"hdr\":%u}",
           static_cast<unsigned long long>(ps), static_cast<unsigned long long>(hash), hash == P.taa_hl_hash ? 1u : 0u, hdr ? 1u : 0u);
  }
 }
 // An HDR composite counts only while the title's HDR final pass is in use: in SDR the profile's 8_8_8_8 composites do.
 return it->second == 1 || (it->second == 2 && CompositeHdr());
}
bool FgHudlessWanted() {
	return g_fg.hl_bytes != 0 && g_fg.state.load(std::memory_order_relaxed) == 2 && FgWanted();
}
// keep_taa_shader_hashes: a full-screen draw or a compute dispatch with one of the profile's post shaders (the open-world
// title's focus-view depth of field, its pause/loading blur pyramid) extends the keep-TAA state (CompositeKeepsTaa) by
// kKeepTaaHoldSec from now. Per call: a per-thread direct-mapped cache (64 entries) in front of one code hash per shader
// address. The shared map is cleared at 4096 entries; its generation counter then invalidates every thread's cache.
// HDR: upscale_composite.hdr.keep_taa_shader_hashes (taa_keep_taa_hashes_hdr) are matched as well, but only while the
// HDR final pass is in use (CompositeHdr(), asked at every call, so a change of variant takes effect at once); the plain
// list is matched in both modes.
namespace {
enum : uint8_t { kKtNotListed = 0, kKtListed = 1, kKtListedHdr = 2 }; // kKtListedHdr: only in the HDR list
struct KeepTaaShader {
	uint64_t hash = 0; // the code hash when listed, else 0
	uint8_t  list = kKtNotListed;
};
std::mutex                        g_kt_mutex;
std::map<uint64_t, KeepTaaShader> g_kt_shaders; // shader address -> its listing (under g_kt_mutex)
std::atomic<uint32_t>             g_kt_cache_gen {0};
struct KeepTaaCacheEntry {
	uint64_t      shader = 0;
	KeepTaaShader kt {};
	uint32_t      gen = 0;
};
KeepTaaShader KeepTaaListing(const TitleProfile& P, uint64_t hash) {
	auto on = [hash](const std::vector<uint64_t>& l) { return std::find(l.begin(), l.end(), hash) != l.end(); };
	if (hash == 0) return {}; // (patched, original unhashable: not listed)
	if (on(P.taa_keep_taa_hashes)) return {hash, kKtListed};
	if (on(P.taa_keep_taa_hashes_hdr)) return {hash, kKtListedHdr};
	return {};
}
// KYTY_UPSCALER_KEEP_TAA_LOG=1 (read once; off by default): a capture log of what the keep-TAA hooks see, to collect a
// title state's post shaders for keep_taa_shader_hashes (the HDR permutations of the open-world title's focus-view and
// pause-blur passes). Each distinct code hash is logged once, at the first use of the first address it is seen at:
//   {"event":"keep_taa_candidate","hash":"..","shader":"0x..","kind":"draw"|"dispatch","hdr":0|1,
//    "hdr_by":"final_pass"|"video_out","listed":"no"|"both"|"hdr","taa_frame":N,"t":S}
// kind: a full-screen (3-4 vertex) draw's pixel shader or a compute dispatch's shader; hdr: CompositeHdr() then, decided
// by the final pass last matched, or by what videoOut told the title before any matched (hdr_by); listed: on the plain
// list (both modes), only on the HDR list, or neither; taa_frame: TAA dispatches translated so far (about one per title
// frame); t: CLOCK_MONOTONIC seconds, the kernel log's clock. Bounded: kKeepTaaLogMax distinct hashes, then one
// keep_taa_candidate_log_full line and nothing more. Independent of KYTY_UPSCALER_KEEP_TAA_HASHES: alone it only logs,
// no shader keeps the TAA. Unset, the hooks do what they did without it.
bool KeepTaaLogWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_UPSCALER_KEEP_TAA_LOG");
		return e != nullptr && e[0] == '1';
	}();
	return v;
}
constexpr size_t   kKeepTaaLogMax = 1024; // distinct hashes (the open-world title drew ~190 distinct full-screen pixel shaders in one session)
std::set<uint64_t> g_kt_logged;           // hashes already logged (under g_kt_mutex)
bool               g_kt_log_full = false; // (under g_kt_mutex)
void KeepTaaLogCandidate(uint64_t shader, uint64_t hash, const KeepTaaShader& kt, bool dispatch) { // (under g_kt_mutex)
	if (hash == 0 || g_kt_log_full || g_kt_logged.count(hash) != 0) return;
	if (g_kt_logged.size() >= kKeepTaaLogMax) {
		g_kt_log_full = true;
		LogJson("{\"event\":\"keep_taa_candidate_log_full\",\"hashes\":%zu}", g_kt_logged.size());
		return;
	}
	g_kt_logged.insert(hash);
	const uint64_t frame = g_taa_diag[0].load(std::memory_order_relaxed) + g_taa_diag[1].load(std::memory_order_relaxed);
	LogJson("{\"event\":\"keep_taa_candidate\",\"hash\":\"%016llx\",\"shader\":\"0x%llx\",\"kind\":\"%s\",\"hdr\":%d,\"hdr_by\":\"%s\","
	        "\"listed\":\"%s\",\"taa_frame\":%llu,\"t\":%.3f}",
	        static_cast<unsigned long long>(hash), static_cast<unsigned long long>(shader), dispatch ? "dispatch" : "draw",
	        CompositeHdr() ? 1 : 0, g_composite_seen.load(std::memory_order_relaxed) >= 0 ? "final_pass" : "video_out",
	        kt.list == kKtListed ? "both" : kt.list == kKtListedHdr ? "hdr" : "no", static_cast<unsigned long long>(frame), MonoSec());
}
} // namespace
void NoteKeepTaaShader(uint64_t shader, bool dispatch) {
	const bool act = KeepTaaHashesWanted(), log = KeepTaaLogWanted();
	if (!act && !log) return;
	const TitleProfile& P = Prof();
	if (shader == 0 || !P.taa_composite_table) return;
	if (!log && P.taa_keep_taa_hashes.empty() && P.taa_keep_taa_hashes_hdr.empty()) return;
	thread_local std::array<KeepTaaCacheEntry, 64> tl_cache {};
	KeepTaaCacheEntry& c = tl_cache[((shader >> 8u) ^ (shader >> 14u)) & 63u];
	if (c.shader != shader || c.gen != g_kt_cache_gen.load(std::memory_order_acquire)) {
		std::lock_guard lock(g_kt_mutex);
		auto it = g_kt_shaders.find(shader);
		if (it == g_kt_shaders.end()) {
			const uint64_t hash = CodeHash64(shader);
			if (hash == 0 && !PatchedUnhashed(shader)) return; // (not readable now: tried again at its next use)
			if (g_kt_shaders.size() >= 4096) {
				g_kt_shaders.clear();
				g_kt_cache_gen.fetch_add(1, std::memory_order_release);
			}
			it = g_kt_shaders.emplace(shader, KeepTaaListing(P, hash)).first;
			if (log) KeepTaaLogCandidate(shader, hash, it->second, dispatch);
		}
		c = {shader, it->second, g_kt_cache_gen.load(std::memory_order_acquire)};
	}
	if (!act || c.kt.list == kKtNotListed || (c.kt.list == kKtListedHdr && !CompositeHdr())) return;
	const double now = MonoSec(), until = now + kKeepTaaHoldSec;
	const double before = g_keep_taa_until.exchange(until, std::memory_order_relaxed);
	if (before == 0 || now > before) { // a new activation (the state ended at least kKeepTaaHoldSec ago)
		static std::atomic<unsigned> noted {0};
		if (noted.fetch_add(1) < 64) {
			LogJson("{\"event\":\"keep_taa\",\"why\":\"post shader\",\"shader\":\"0x%llx\",\"hash\":\"%016llx\",\"list\":\"%s\"}",
			        static_cast<unsigned long long>(shader), static_cast<unsigned long long>(c.kt.hash),
			        c.kt.list == kKtListedHdr ? "hdr" : "both");
		}
	}
}
// The display-copy route: the title composites its own scene into the video-out buffer (an 8_8_8_8 surface, its
// pixels already encoded) and blends its UI on afterwards, and HLX's composite route is not the one drawing it (then
// TakeComposite saves the HUD-less frame itself, from HLX's output).
namespace {
bool HudlessDisplayEnv() {
	static const bool on = [] { // KYTY_FRAMEGEN_HUDLESS=0 (A/B runs): the display copy off, the frames as without it
		const char* v = std::getenv("KYTY_FRAMEGEN_HUDLESS");
		return v == nullptr || v[0] != '0';
	}();
	return on;
}
} // namespace
bool FgHudlessDisplayWanted() {
	return HudlessDisplayEnv() && Prof().taa_hl_rgba8 && !CompositeRouteWanted() && FgHudlessWanted();
}
namespace {
// rgba8: pack as an 8_8_8_8 display (1), as 2_10_10_10 (0), or as the profile says (-1, taa.hudless rgba8_composite).
bool EmitHudless(const ShaderTextureResource& t, uint64_t id, std::vector<uint32_t>& ib, bool mirror_x, bool encoded = false,
                 int rgba8 = -1);
}
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t ud_have, std::vector<uint32_t>& ib) {
	const TitleProfile& P = Prof();
	if (P.taa_hl_replay || P.taa_hl_rgba8 || P.taa_hl_hash == 0 || ps == 0 || !FgHudlessWanted()) return false; // (rgba8: the display copy after the composite, FgHudlessDisplayCopy)
	{
		std::lock_guard lock(g_hl_mutex);
		auto it = g_hl_shaders.find(ps);
		if (it == g_hl_shaders.end()) {
			const uint64_t h = CodeHash64(ps);
			if (h == 0 && !PatchedUnhashed(ps)) return false; // (unreadable now: asked again at its next draw)
			it = g_hl_shaders.emplace(ps, h != 0 && h == P.taa_hl_hash).first;
			if (g_hl_shaders.size() > 4096) g_hl_shaders.clear();
			if (it->second) {
				LogJson("{\"event\":\"hudless_composite\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}",
				        static_cast<unsigned long long>(ps), static_cast<unsigned long long>(h));
			}
		}
		if (!it->second) return false;
	}
	// One HUD-less frame per boundary: the frame whose guides were emitted last (FgEmit) is the one composited now.
	const uint64_t id = g_fg_translated.load(std::memory_order_acquire);
	if (id == 0 || g_fg.hl_last.load(std::memory_order_relaxed) == id) return false;
	ShaderTextureResource t {};
	uint64_t              at = 0;
	if (!ResolvePath(ud, ud_have, P.taa_hl_scene, &at) || TryRead(at, t.fields, 32) != 32 || !Plain2D(t) ||
	    static_cast<uint32_t>(t.Format()) != 71u) { // (16_16_16_16_FLOAT, as the composite's ISA reads it)
		static std::atomic<unsigned> bad {0};
		if (bad.fetch_add(1) < 3) {
			LogJson("{\"event\":\"hudless_skipped\",\"why\":\"scene T# not as the profile says\",\"format\":%u}",
			        static_cast<unsigned>(t.Format()));
		}
		return false;
	}
	return EmitHudless(t, id, ib, P.taa_display_mirror_x);
}
bool FgHudlessReplayDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	const auto& P = Prof();
	if (!P.taa_hl_replay || !FgHudlessShaderMatch(ps)) return false;
	static std::atomic<unsigned> seen {0};
	if (seen.fetch_add(1) < 3) LogJson("{\"event\":\"hudless_replay_inputs\",\"have\":%u,\"scene_format\":%u,\"ui_format\":%u}", have, (ud[1] >> 20u) & 511u, (ud[9] >> 20u) & 511u);
	if ((have & 0xffffu) != 0xffffu) return false;
	const uint64_t id = g_fg_translated.load(std::memory_order_acquire);
	if (id == 0 || g_fg.hl_last.load(std::memory_order_relaxed) == id) {
  static unsigned n=0; if(n++<3) LogJson("{\"event\":\"hudless_replay_wait\",\"boundary\":%llu,\"last\":%llu}",
   (unsigned long long)id, (unsigned long long)g_fg.hl_last.load()); return false;
 }
 ShaderTextureResource scene {}, ui {};
	std::memcpy(scene.fields, ud, 32);
	std::memcpy(ui.fields, ud + 8, 32);
	// During gameplay without UI the title binds a valid 1x1 black texture (type 8).
	// Its layout is irrelevant here: the entire UI descriptor is replaced with our transparent 2D texture.
	if (!Plain2D(scene) || ui.IsNull() || static_cast<uint32_t>(ui.Format()) != 71u ||
	    scene.Width5() + 1u > g_fg.hl_w || scene.Height5() + 1u > g_fg.hl_h) {
  static unsigned n=0; if(n++<3) LogJson("{\"event\":\"hudless_replay_texture_reject\",\"scene\":[%u,%u,%u,%u],\"ui\":[%u,%u,%u,%u],\"capacity\":[%u,%u]}",
   (unsigned)scene.Type(),scene.Depth(),scene.Width5()+1u,scene.Height5()+1u,
   (unsigned)ui.Type(),ui.Depth(),ui.Width5()+1u,ui.Height5()+1u,g_fg.hl_w,g_fg.hl_h); return false;
 }
	// A valid private linear texture, with transparent texels. Preserve the title's sampler and scene constants.
	const uint64_t zero = g_dev.control.va + kTransparentUi;
	ui.fields[0] = static_cast<uint32_t>(zero >> 8u);
	ui.fields[1] = static_cast<uint32_t>(zero >> 40u) | (71u << 20u) | (3u << 30u);
	ui.fields[2] = (31u >> 2u) | (31u << 14u);
	ui.fields[3] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | (9u << 28u);
	ui.fields[4] = ui.fields[5] = ui.fields[6] = ui.fields[7] = 0;
	ib.push_back(Pkt3(0x76, 9, false)); // SPI_SHADER_USER_DATA_PS_8..15
	ib.push_back(0x014u);
	ib.insert(ib.end(), ui.fields, ui.fields + 8);
	return true;
}

bool FgHudlessReplayCopy(uint64_t display, uint32_t w, uint32_t h, uint32_t tile, std::vector<uint32_t>& ib) {
	if (!Prof().taa_hl_replay || display == 0 || w != g_fg.hl_w || h != g_fg.hl_h || tile != 27u) {
  static unsigned n=0; if(n++<3) LogJson("{\"event\":\"hudless_replay_copy_reject\",\"size\":[%u,%u],\"tile\":%u,\"capacity\":[%u,%u]}",w,h,tile,g_fg.hl_w,g_fg.hl_h); return false;
 }
	// CB format 10_10_10_2 UNORM, standard component order, single-sample render-target tile (validated by caller).
	ShaderTextureResource t {};
	t.fields[0] = static_cast<uint32_t>(display >> 8u);
	t.fields[1] = static_cast<uint32_t>(display >> 40u) | (50u << 20u) | (((w - 1u) & 3u) << 30u);
	t.fields[2] = ((w - 1u) >> 2u) | ((h - 1u) << 14u);
	// Astro's display is A2R10G10B10: load R from bits 20..29, B from 0..9. The linear HUD-less image
	// is A2B10G10R10, matching the presenter's channel conversion.
	t.fields[3] = 6u | (5u << 3u) | (4u << 6u) | (7u << 9u) | (tile << 20u) | (9u << 28u);
	return EmitHudless(t, g_fg_translated.load(std::memory_order_acquire), ib, false, true);
}

bool FgHudlessDisplayCopy(const HudlessDisplay::DisplayTarget& target, std::vector<uint32_t>& ib) {
	if (!FgHudlessDisplayWanted() && !FgHdrReplayWanted()) return false;
	if (const char* why = HudlessDisplay::Refuse(target, g_fg.hl_w, g_fg.hl_h, !Prof().taa_hl_hashes_hdr.empty()); why != nullptr) {
		static std::atomic<unsigned> refused {0};
		if (refused.fetch_add(1) < 3) {
			LogJson("{\"event\":\"hudless_skipped\",\"why\":\"%s\",\"size\":[%u,%u],\"tile\":%u,\"format\":%u,\"order\":%u,"
			        "\"samples\":%u,\"dcc\":%u,\"view\":%u,\"capacity\":[%u,%u]}",
			        why, target.width, target.height, target.tile, target.format, target.order, target.samples, target.dcc ? 1u : 0u,
			        target.view ? 1u : 0u, g_fg.hl_w, g_fg.hl_h);
		}
		return false;
	}
	// The display target's own descriptor: the texture unit undoes the tiling, and the shader only repacks the values
	// it loads (fg_hudless.s, an 8_8_8_8 or a 2_10_10_10 display: the pixels are already what the screen shows, sRGB or
	// PQ as the title encoded them, so no encoding here).
	ShaderTextureResource t {};
	uint32_t              words[8] {};
	HudlessDisplay::Descriptor(target, words);
	for (unsigned i = 0; i < 8; i++) t.fields[i] = words[i];
	const bool emitted = EmitHudless(t, g_fg_translated.load(std::memory_order_acquire), ib, false, true,
	                                 HudlessDisplay::IsTenBit(target) ? 0 : 1);
	static std::atomic<unsigned> logged {0};
	if (emitted && logged.fetch_add(1) < 2) {
		LogJson("{\"event\":\"hudless_display\",\"target\":\"0x%llx\",\"size\":[%u,%u],\"tile\":%u,\"format\":%u,\"order\":%u}",
		        static_cast<unsigned long long>(target.base), target.width, target.height, target.tile, target.format, target.order);
	}
	return emitted;
}

// ---- HDR HUD-less frame: the composite replayed over a snapshot taken before the UI blend (nativeUpscaler.h) ----
namespace {
constexpr uint64_t kHdrSnapTables       = 0xD000; // the snapshot's copy4 tables, one 64-byte table per guide set
constexpr uint64_t kHdrReplayTables     = 0xD200; // the replayed composite's descriptor table copies, 256 bytes per guide set
constexpr uint32_t kHdrReplayTableBytes = 0x60;   // what the HDR composite reads from its table: V# +0, T#s +0x10 and +0x30, pointers +0x50/+0x58
constexpr uint64_t kHdrEmptyUi          = 0xD800; // linear 32x32 RGBA16F of zeros (8 KiB): the UI blend's empty UI
constexpr uint64_t kHdrBlendTables      = 0xF800; // the UI blend's descriptor table copies, 128 bytes per guide set
constexpr uint32_t kHdrBlendTableBytes  = 0x60;   // what the UI blend reads from its table: T#s +0 and +0x20, pointers +0x40/+0x48
static_assert(kEarlyTables + kSlots * 2u * 64u <= kHdrSnapTables && kHdrSnapTables + kFgSets * 64u <= kHdrReplayTables &&
              kHdrReplayTables + kFgSets * 256u <= kHdrEmptyUi && kHdrEmptyUi + 0x2000u <= kHdrBlendTables &&
              kHdrBlendTables + kFgSets * 128u <= kFlags && kHdrReplayTableBytes <= 256u && kHdrBlendTableBytes <= 128u);
struct HdrUi {
	std::mutex                  mutex;
	std::map<uint64_t, uint8_t> shaders; // pixel shader address -> 1 a listed UI blend, 0 not (cleared at 4096 entries)
	std::atomic<int>            state {0}; // the snapshot buffer: 0 none, 1 allocating (own thread), 2 ready, -1 failed
	KfdBuffer                   buf;
	uint64_t                    base = 0, bytes = 0; // its 64 KiB-aligned start and the bytes usable from there
	uint64_t                    cb_id = 0, cb_base = 0; // the frame of the last first UI blend, and that blend's colour target
	uint32_t                    cb_w = 0, cb_h = 0;
	ShaderTextureResource       learned {}; // the composite's T# that reads that target (from an earlier frame's composite)
	bool                        have_learned = false;
	uint64_t                    snap_id = 0; // the frame whose snapshot was emitted, and the T# it copied
	ShaderTextureResource       snap_src {};
	unsigned                    next_snap = 0, next_replay = 0, next_blend = 0, learned_count = 0;
	bool                        empty_ui = false; // kHdrEmptyUi written
} g_hdr_ui;
bool HdrUiConfigured() {
	return !Prof().taa_hl_hashes_hdr_ui.empty() && !Prof().taa_hl_hashes_hdr.empty();
}
} // namespace

// Not FgHudlessDisplayWanted: HLX's composite route (CompositeRouteWanted) needs the replay too. There TakeComposite
// replaces only the scene of the HDR upscale composite (upscale_composite.hdr); the UI blend and the HDR composite run
// after it as on the title's own path, and TakeComposite saves no HUD-less frame from HLX's scene-referred HDR output.
bool FgHdrReplayWanted() {
	return HudlessDisplayEnv() && Prof().taa_hl_rgba8 && FgHudlessWanted() && HdrUiConfigured() && CompositeHdr();
}

namespace {
// (g_hdr_ui.mutex held)
bool HdrUiBlendShader(uint64_t ps) {
	auto it = g_hdr_ui.shaders.find(ps);
	if (it == g_hdr_ui.shaders.end()) {
		const uint64_t hash = CodeHash64(ps);
		if (hash == 0) return false; // (unreadable now: asked again at its next draw)
		const auto& v = Prof().taa_hl_hashes_hdr_ui;
		if (g_hdr_ui.shaders.size() >= 4096) g_hdr_ui.shaders.clear();
		it = g_hdr_ui.shaders.emplace(ps, std::find(v.begin(), v.end(), hash) != v.end() ? 1 : 0).first;
		if (it->second != 0) {
			LogJson("{\"event\":\"hdr_ui_blend\",\"address\":\"0x%llx\",\"hash\":\"0x%016llx\"}", static_cast<unsigned long long>(ps),
			        static_cast<unsigned long long>(hash));
		}
	}
	return it->second != 0;
}
// `t` onto the snapshot: same layout, the title's tile swizzle bits (address bits 8-15) kept, so the copy writing it and
// the replay reading it address it alike.
ShaderTextureResource HdrUiRebased(const ShaderTextureResource& t) {
	ShaderTextureResource r  = t;
	const uint64_t        va = g_hdr_ui.base | (t.Base40() & 0xff00u);
	r.fields[0]              = static_cast<uint32_t>(va >> 8u);
	r.fields[1]              = (t.fields[1] & ~0xffu) | (static_cast<uint32_t>(va >> 40u) & 0xffu);
	return r;
}
// A 32-bit target in any tile mode with blocks of up to 64 KiB (128x128 texels at 4 bytes), mip 0 only.
uint64_t HdrUiBytes(uint32_t w, uint32_t h) {
	return ((static_cast<uint64_t>(w) + 255u) & ~255ull) * ((static_cast<uint64_t>(h) + 255u) & ~255ull) * 4u;
}
// The copy's own view of `t`: DST_SEL X,Y,Z,W = R,G,B,A, so the bits move as they are whatever the title's swizzle.
ShaderTextureResource HdrUiIdentity(const ShaderTextureResource& t) {
	ShaderTextureResource r = t;
	r.fields[3]             = (t.fields[3] & ~0xfffu) | 4u | (5u << 3u) | (6u << 6u) | (7u << 9u);
	return r;
}
} // namespace

bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib) {
	if (ps == 0 || target == 0 || !FgHdrReplayWanted()) return false;
	const uint64_t id = g_fg_translated.load(std::memory_order_acquire);
	if (id == 0) return false;
	std::lock_guard lock(g_hdr_ui.mutex);
	if (!HdrUiBlendShader(ps) || g_hdr_ui.cb_id == id) return false; // (the frame's first UI blend only)
	g_hdr_ui.cb_id   = id;
	g_hdr_ui.cb_base = target;
	g_hdr_ui.cb_w    = w;
	g_hdr_ui.cb_h    = h;
	// CB formats 4-10 hold 32 bits a texel (32, 16_16, 10_11_11, 11_11_10, 10_10_10_2, 2_10_10_10, 8_8_8_8): HdrUiBytes' bound.
	if (dcc || format < 4u || format > 10u) {
		static std::atomic<unsigned> told {0};
		if (told.fetch_add(1) < 2) {
			LogJson("{\"event\":\"hdr_ui_skipped\",\"why\":\"UI blend target not a 32-bit target without DCC\",\"format\":%u,\"dcc\":%u}",
			        format, dcc ? 1u : 0u);
		}
		return false;
	}
	const ShaderTextureResource& t = g_hdr_ui.learned;
	if (!g_hdr_ui.have_learned || t.Base40() != target || t.Width5() + 1u != w || t.Height5() + 1u != h) return false;
	const uint64_t need = HdrUiBytes(w, h);
	const int      st   = g_hdr_ui.state.load(std::memory_order_acquire);
	if (st == 0) {
		// One buffer for the process, sized for the first target: a larger target later is refused, not reallocated.
		g_hdr_ui.state.store(1, std::memory_order_release);
		std::thread([need] {
			const bool ok = g_hdr_ui.buf.Create(need + 0x10000u, false);
			if (ok) {
				g_hdr_ui.base  = (g_hdr_ui.buf.va + 0xffffu) & ~0xffffull;
				g_hdr_ui.bytes = need;
			}
			LogJson("{\"event\":\"hdr_ui_snapshot_buffer\",\"bytes\":%llu,\"ok\":%u}", static_cast<unsigned long long>(need + 0x10000u),
			        ok ? 1u : 0u);
			g_hdr_ui.state.store(ok ? 2 : -1, std::memory_order_release);
		}).detach();
		return false;
	}
	if (st != 2 || need > g_hdr_ui.bytes) return false;
	const uint64_t tab = kHdrSnapTables + (g_hdr_ui.next_snap++ % kFgSets) * 64u;
	WriteCopyTable(tab, HdrUiIdentity(t), HdrUiIdentity(HdrUiRebased(t)));
	Region r {};
	r.pitch = w;
	EmitDispatch(ib, kCodeCopy4, tab, r, w, h, false);
	g_hdr_ui.snap_id  = id;
	g_hdr_ui.snap_src = t;
	static std::atomic<unsigned> logged {0};
	if (logged.fetch_add(1) < 2) {
		LogJson("{\"event\":\"hdr_ui_snapshot\",\"boundary\":%llu,\"target\":\"0x%llx\",\"size\":[%u,%u],\"format\":%u,\"snapshot\":\"0x%llx\"}",
		        static_cast<unsigned long long>(id), static_cast<unsigned long long>(target), w, h, format,
		        static_cast<unsigned long long>(g_hdr_ui.base));
	}
	return true;
}

bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base) {
	if ((have & 3u) != 3u || cb_base == nullptr || !HdrUiConfigured()) return false;
	const uint64_t id    = g_fg_translated.load(std::memory_order_acquire);
	const uint64_t table = (static_cast<uint64_t>(ud[0]) | (static_cast<uint64_t>(ud[1]) << 32u)) & 0xffffffffffffull;
	uint32_t       words[kHdrBlendTableBytes / 4u] {};
	if (id == 0 || table < 0x10000 || TryRead(table, words, sizeof(words)) != sizeof(words)) return false;
	std::lock_guard lock(g_hdr_ui.mutex);
	if (g_hdr_ui.snap_id != id || g_hdr_ui.state.load(std::memory_order_acquire) != 2) return false;
	ShaderTextureResource ui {};
	std::memcpy(ui.fields, words + 8, 32);
	if (ui.IsNull()) {
		static std::atomic<unsigned> told {0};
		if (told.fetch_add(1) < 2) LogJson("{\"event\":\"hdr_ui_skipped\",\"why\":\"UI blend has no UI texture at +0x20\"}");
		return false;
	}
	if (!g_hdr_ui.empty_ui) {
		std::memset(g_dev.control.cpu + kHdrEmptyUi, 0, 0x2000);
		g_hdr_ui.empty_ui = true;
	}
	// The empty UI: a private linear 32x32 16_16_16_16_FLOAT texture of zeros (colour 0, alpha 0: nothing blended but the
	// pass's own dither); the title's sampler, noise texture and constants stay.
	const uint64_t zero = g_dev.control.va + kHdrEmptyUi;
	uint32_t       t[8] {};
	t[0] = static_cast<uint32_t>(zero >> 8u);
	t[1] = static_cast<uint32_t>(zero >> 40u) | (71u << 20u) | (3u << 30u);
	t[2] = (31u >> 2u) | (31u << 14u);
	t[3] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | (9u << 28u);
	const uint64_t tab = kHdrBlendTables + (g_hdr_ui.next_blend++ % kFgSets) * 128u;
	auto*          p   = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + tab);
	for (unsigned i = 0; i < kHdrBlendTableBytes / 4u; i++) p[i] = words[i];
	for (unsigned i = 0; i < 8; i++) p[8 + i] = t[i];
	const uint64_t va = g_dev.control.va + tab;
	ib.push_back(Pkt3(0x76, 3, false)); // SET_SH_REG SPI_SHADER_USER_DATA_PS_0..1
	ib.push_back(0x00Cu);
	ib.push_back(static_cast<uint32_t>(va));
	ib.push_back(static_cast<uint32_t>(va >> 32u));
	*cb_base = HdrUiRebased(g_hdr_ui.snap_src).Base40();
	static std::atomic<unsigned> logged {0};
	if (logged.fetch_add(1) < 2) {
		LogJson("{\"event\":\"hdr_ui_blend_replay\",\"boundary\":%llu,\"table\":\"0x%llx\",\"ui_format\":%u,\"target\":\"0x%llx\"}",
		        static_cast<unsigned long long>(id), static_cast<unsigned long long>(table), static_cast<unsigned>(ui.Format()),
		        static_cast<unsigned long long>(*cb_base));
	}
	return true;
}

bool FgHdrReplayDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	if (ps == 0 || (have & 3u) != 3u || !FgHdrReplayWanted()) return false;
	const uint64_t id = g_fg_translated.load(std::memory_order_acquire);
	if (id == 0 || g_fg.hl_last.load(std::memory_order_relaxed) == id) return false;
	const uint64_t table = (static_cast<uint64_t>(ud[0]) | (static_cast<uint64_t>(ud[1]) << 32u)) & 0xffffffffffffull;
	uint32_t       words[kHdrReplayTableBytes / 4u] {};
	if (table < 0x10000 || TryRead(table, words, sizeof(words)) != sizeof(words)) return false;
	std::lock_guard lock(g_hdr_ui.mutex);
	if (g_hdr_ui.cb_id != id || g_hdr_ui.cb_base == 0) return false; // (no UI blend before it this frame)
	int                   at = -1;
	ShaderTextureResource t {};
	for (uint32_t off = 0; off + 32u <= sizeof(words); off += 16u) {
		ShaderTextureResource c {};
		std::memcpy(c.fields, reinterpret_cast<const uint8_t*>(words) + off, 32);
		if (c.Base40() == g_hdr_ui.cb_base && Plain2D(c) && c.LastLevel() == 0 && c.Width5() + 1u == g_hdr_ui.cb_w &&
		    c.Height5() + 1u == g_hdr_ui.cb_h) {
			at = static_cast<int>(off);
			t  = c;
			break;
		}
	}
	if (at < 0) {
		static std::atomic<unsigned> told {0};
		if (told.fetch_add(1) < 2) {
			LogJson("{\"event\":\"hdr_ui_skipped\",\"why\":\"no plain 2D T# in the composite's table reads the UI blend's target\","
			        "\"target\":\"0x%llx\",\"table\":\"0x%llx\"}",
			        static_cast<unsigned long long>(g_hdr_ui.cb_base), static_cast<unsigned long long>(table));
		}
		return false;
	}
	if (!g_hdr_ui.have_learned || std::memcmp(g_hdr_ui.learned.fields, t.fields, 32) != 0) {
		g_hdr_ui.learned      = t;
		g_hdr_ui.have_learned = true;
		if (g_hdr_ui.learned_count++ < 4) {
			LogJson("{\"event\":\"hdr_ui_learned\",\"offset\":%d,\"base\":\"0x%llx\",\"format\":%u,\"size\":[%u,%u]}", at,
			        static_cast<unsigned long long>(t.Base40()), static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u);
		}
	}
	if (g_hdr_ui.snap_id != id || std::memcmp(g_hdr_ui.snap_src.fields, t.fields, 32) != 0) return false;
	const uint64_t tab = kHdrReplayTables + (g_hdr_ui.next_replay++ % kFgSets) * 256u;
	auto*          p   = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + tab);
	for (unsigned i = 0; i < kHdrReplayTableBytes / 4u; i++) p[i] = words[i];
	const ShaderTextureResource r = HdrUiRebased(t);
	for (unsigned i = 0; i < 8; i++) p[at / 4 + i] = r.fields[i];
	const uint64_t va = g_dev.control.va + tab;
	ib.push_back(Pkt3(0x76, 3, false)); // SET_SH_REG SPI_SHADER_USER_DATA_PS_0..1
	ib.push_back(0x00Cu);
	ib.push_back(static_cast<uint32_t>(va));
	ib.push_back(static_cast<uint32_t>(va >> 32u));
	static std::atomic<unsigned> logged {0};
	if (logged.fetch_add(1) < 2) {
		LogJson("{\"event\":\"hdr_ui_replay\",\"boundary\":%llu,\"table\":\"0x%llx\",\"offset\":%d}", static_cast<unsigned long long>(id),
		        static_cast<unsigned long long>(table), at);
	}
	return true;
}

namespace {
bool EmitHudless(const ShaderTextureResource& t, uint64_t id, std::vector<uint32_t>& ib, bool mirror_x, bool encoded, int rgba8) {
	if (!FgHudlessWanted() || id == 0 || g_fg.hl_last.load(std::memory_order_relaxed) == id) return false;
	const uint32_t w = t.Width5() + 1u, h = t.Height5() + 1u;
	if (w > g_fg.hl_w || h > g_fg.hl_h) return false;
	const unsigned k   = g_fg.hl_next.fetch_add(1) % g_fg.hl_id.size();
	g_fg.hl_id[k].store(0, std::memory_order_release); // (being rewritten: no frame until the new id)
	const uint64_t off = g_fg.hl_base + k * g_fg.hl_bytes;
	const uint64_t tab = kHudlessTables + k * 64u;
	{
		auto* p = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + tab);
		for (unsigned i = 0; i < 8; i++) p[i] = t.fields[i];
		const uint64_t base = g_fg.buf.va + off;
		p[8]  = static_cast<uint32_t>(base);
		p[9]  = (static_cast<uint32_t>(base >> 32u) & 0xffffu) | (4u << 16u); // STRIDE 4
		p[10] = w * h;                                                          // NUM_RECORDS (pitch = width)
		p[11] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | (20u << 12u) | (1u << 24u); // 32_UINT
		p[12] = mirror_x ? 1u : 0u;
		p[13] = encoded ? 1u : 0u;
		p[14] = (rgba8 < 0 ? Prof().taa_hl_rgba8 : rgba8 != 0) ? 1u : 0u; // (fg_hudless.s: an 8_8_8_8 display, else 2_10_10_10)
	}
	const uint64_t code = g_dev.control.va + kCodeFgHudless, tva = g_dev.control.va + tab;
	const uint32_t rsrc1 = ((16u / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // 16 VGPRs wave64, denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (5u << 1u) | (1u << 7u) | (1u << 8u);                          // 5 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u});
	SetSh(ib, 0x240u, {static_cast<uint32_t>(tva), static_cast<uint32_t>(tva >> 32u), w, h, w});
	ib.push_back(Pkt3(0x15, 4, false)); // DISPATCH_DIRECT (graphics ring)
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u));
	g_fg.hl_fw[k] = w;
	g_fg.hl_fh[k] = h;
	g_fg.hl_id[k].store(id, std::memory_order_release);
	g_fg.hl_last.store(id, std::memory_order_relaxed);
	static std::atomic<unsigned> logged {0};
	if (logged.fetch_add(1) < 2) {
		LogJson("{\"event\":\"hudless\",\"boundary\":%llu,\"slot\":%u,\"size\":[%u,%u],\"scene\":\"0x%llx\"}",
		        static_cast<unsigned long long>(id), k, w, h, static_cast<unsigned long long>(t.Base40()));
	}
	return true;
}
} // namespace

// ---- a resolve with two outputs (taa.outputs): which one is displayed ---------------------------------------------
// One of them is read back by the next invocation as its history; the other is the displayed image, the one HLX
// writes. Until consecutive invocations have shown which, the title's resolve is not replaced.
namespace {
std::atomic<int> g_out_pick {-1}; // index into taa_outputs of the displayed image; -1 undecided
std::mutex       g_out_mutex;
uint64_t         g_out_prev[2] {};
int              g_out_votes[2] {};

bool OutputsDecided() {
	return Prof().taa_outputs.size() != 2 || g_out_pick.load(std::memory_order_acquire) >= 0;
}
const TitleProfile::Path& OutputPath(const TitleProfile& P) {
	if (P.taa_outputs.size() != 2) return P.taa_output;
	const int k = g_out_pick.load(std::memory_order_acquire);
	return P.taa_outputs[k < 0 ? 0 : k];
}
void ObserveOutputs(const TitleProfile& P, const uint32_t* ud, uint32_t have) {
	if (P.taa_outputs.size() != 2 || P.taa_history.empty() || g_out_pick.load(std::memory_order_acquire) >= 0) return;
	ShaderTextureResource o[2], h;
	if (!ReadPath(ud, have, P.taa_outputs[0], o[0].fields, 32) || !ReadPath(ud, have, P.taa_outputs[1], o[1].fields, 32) ||
	    !ReadPath(ud, have, P.taa_history[0], h.fields, 32)) {
		return;
	}
	std::lock_guard lock(g_out_mutex);
	for (int i = 0; i < 2; i++) {
		if (g_out_prev[i] != 0 && h.Base40() == g_out_prev[i]) g_out_votes[i]++;
	}
	g_out_prev[0] = o[0].Base40();
	g_out_prev[1] = o[1].Base40();
	for (int i = 0; i < 2; i++) {
		if (g_out_votes[i] >= 8 && g_out_votes[1 - i] == 0) {
			g_out_pick.store(1 - i, std::memory_order_release);
			LogJson("{\"event\":\"taa_outputs\",\"history\":%d,\"displayed\":%d,\"votes\":%d,\"displayed_va\":\"0x%llx\",\"history_va\":\"0x%llx\"}", i,
			        1 - i, g_out_votes[i], static_cast<unsigned long long>(o[1 - i].Base40()), static_cast<unsigned long long>(o[i].Base40()));
		}
	}
	static bool told = false;
	if (!told && g_out_votes[0] >= 8 && g_out_votes[1] >= 8) {
		told = true;
		LogJson("{\"event\":\"taa_outputs\",\"ambiguous\":[%d,%d]}", g_out_votes[0], g_out_votes[1]);
	}
}
} // namespace

// ---- a TAA that reads no depth (taa.depth null): the frame's depth target ----------------------------------------
// The translator reports the depth buffer of every draw that writes depth (NoteDepthTarget). A plain read of that
// memory is only right when it is not HTILE-compressed, so the descriptor comes from the title: any dispatch whose
// user data holds a 2D 32_FLOAT T# of exactly such a buffer (ASTRO BOT: its depth-of-field composite) gives the
// descriptor, kept per buffer (double-buffered depth: one each). The TAA then takes the newest target of its colour
// image's size and that target's descriptor.
namespace {
struct DepthTarget {
	uint64_t base = 0;
	uint32_t w = 0, h = 0, zinfo = 0;
	uint64_t seq = 0, draws = 0;
};
std::mutex                                  g_dt_mutex;
std::array<DepthTarget, 16>                 g_dt {};
uint64_t                                    g_dt_seq = 0;
std::map<uint64_t, ShaderTextureResource>   g_dt_tsharp; // depth buffer -> a descriptor the title samples it with
std::atomic<uint64_t>                       g_dt_found {0}, g_dt_missing {0};

// Caller holds g_dt_mutex.
const DepthTarget* FindTarget(uint64_t base) {
	for (const auto& t: g_dt) {
		if (t.base == base) return &t;
	}
	return nullptr;
}

// Every dispatch while a depth target is wanted: a 32_FLOAT 2D descriptor in the user data that names a depth buffer.
void DepthDonorScan(uint64_t shader, const uint32_t* ud, uint32_t have) {
	for (uint32_t k = 0; k + 8 <= 16; k++) {
		const uint32_t need = 0xffu << k;
		if ((have & need) != need) continue;
		ShaderTextureResource t;
		std::memcpy(t.fields, ud + k, 32);
		if (t.IsNull() || static_cast<uint32_t>(t.Format()) != 22 || t.Type() != Prospero::ImageType::kColor2D || t.BaseLevel() != 0 ||
		    t.Depth() != 0 || t.BaseArray5() != 0) {
			continue;
		}
		std::lock_guard lock(g_dt_mutex);
		const DepthTarget* dt = FindTarget(t.Base40());
		if (dt == nullptr || dt->w != t.Width5() + 1u || dt->h != t.Height5() + 1u) continue;
		const bool known = g_dt_tsharp.count(t.Base40()) != 0;
		if (!known && g_dt_tsharp.size() >= 16) g_dt_tsharp.erase(g_dt_tsharp.begin());
		g_dt_tsharp[t.Base40()] = t;
		if (!known) {
			LogJson("{\"event\":\"taa_depth\",\"donor\":\"0x%016llx\",\"ud\":%u,\"base\":\"0x%llx\",\"size\":[%u,%u],\"meta_compress\":%d,"
			        "\"z_info\":\"0x%08x\"}",
			        static_cast<unsigned long long>(CodeHash64(shader)), k, static_cast<unsigned long long>(t.Base40()), dt->w, dt->h,
			        t.MetaCompress() ? 1 : 0, dt->zinfo);
		}
	}
}

// The depth for a TAA whose colour image is `colour`: the newest depth target of that size with a title descriptor.
bool DepthForTaa(const ShaderTextureResource& colour, ShaderTextureResource* out, uint64_t* where) {
	const uint32_t w = colour.Width5() + 1u, h = colour.Height5() + 1u;
	std::lock_guard lock(g_dt_mutex);
	const DepthTarget* best = nullptr;
	for (const auto& t: g_dt) {
		if (t.base != 0 && t.w == w && t.h == h && (best == nullptr || t.seq > best->seq)) best = &t;
	}
	const auto it = best != nullptr ? g_dt_tsharp.find(best->base) : g_dt_tsharp.end();
	const bool ok = it != g_dt_tsharp.end();
	const uint64_t n = (ok ? g_dt_found : g_dt_missing).fetch_add(1) + 1;
	if ((ok && (n <= 2 || n % 1800 == 0)) || (!ok && (n <= 3 || n % 600 == 0))) {
		std::string list;
		for (const auto& t: g_dt) {
			if (t.base == 0) continue;
			char e[160];
			std::snprintf(e, sizeof(e), "%s{\"base\":\"0x%llx\",\"size\":[%u,%u],\"z_info\":\"0x%08x\",\"age\":%llu,\"draws\":%llu,\"descriptor\":%d}",
			              list.empty() ? "" : ",", static_cast<unsigned long long>(t.base), t.w, t.h, t.zinfo,
			              static_cast<unsigned long long>(g_dt_seq - t.seq), static_cast<unsigned long long>(t.draws),
			              g_dt_tsharp.count(t.base) != 0 ? 1 : 0);
			list += e;
		}
		LogJson("{\"event\":\"taa_depth\",\"%s\":%llu,\"colour\":[%u,%u],\"chosen\":\"0x%llx\",\"targets\":[%s]}", ok ? "found" : "missing",
		        static_cast<unsigned long long>(n), w, h, static_cast<unsigned long long>(best != nullptr ? best->base : 0), list.c_str());
	}
	if (!ok) return false;
	*out = it->second;
	if (where != nullptr) *where = 0;
	return true;
}
} // namespace

bool DepthTargetWanted() {
	return Prof().taa && Prof().taa_depth_target;
}
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t zinfo) {
	thread_local uint64_t last = 0;
	thread_local uint64_t pending = 0; // draws on `last` since the lock was last taken
	if (base == last && ++pending < 64) return;
	std::lock_guard lock(g_dt_mutex);
	if (base == last) {
		for (auto& t: g_dt) {
			if (t.base == base) t.draws += pending;
		}
		pending = 0;
		return;
	}
	last = base;
	pending = 0;
	const uint64_t seq = ++g_dt_seq;
	DepthTarget* slot = nullptr;
	for (auto& t: g_dt) {
		if (t.base == base) {
			slot = &t;
			break;
		}
	}
	if (slot == nullptr) {
		slot = &g_dt[0];
		for (auto& t: g_dt) {
			if (t.seq < slot->seq) slot = &t;
		}
		*slot = DepthTarget {};
		slot->base = base;
	}
	slot->w     = w;
	slot->h     = h;
	slot->zinfo = zinfo;
	slot->seq   = seq;
	slot->draws++;
}

bool TaaBoundaryBeforeDispatch() { return Prof().taa_raster; }
bool TaaRasterShaderMatch(uint64_t shader) { return Prof().taa_raster && TaaShaderMatch(shader); }

bool TaaRasterConsumerMatch(uint64_t shader) {
 if (!Prof().taa_raster || shader == 0) return false;
 static std::mutex mutex;
 static std::map<uint64_t, bool> shaders;
 std::lock_guard lock(mutex);
 auto it = shaders.find(shader);
 if (it == shaders.end()) {
  const auto h=CodeHash64(shader); if (h == 0 && !PatchedUnhashed(shader)) return false;
  const auto& alternatives=Prof().taa_consumer_hashes;
  it=shaders.emplace(shader,h != 0 && (h == Prof().taa_consumer_hash || std::find(alternatives.begin(),alternatives.end(),h)!=alternatives.end())).first;
 }
 return it->second;
}
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output) {
	if (!Prof().taa_raster || output == 0 || !TaaShaderMatch(shader)) return;
	RasterInputs inputs;
	std::copy(ud, ud + 32, inputs.ud.begin());
	inputs.have = have;
	inputs.output = output;
	inputs.valid = true;
	std::lock_guard lock(g_raster_mutex);
	g_raster_inputs = inputs;
}

void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t* ud, uint32_t ud_have, bool compute_ring) {
	if (PssrSession()) return;
	const TitleProfile& P = Prof();
	if (P.taa && P.taa_depth_target) DepthDonorScan(shader, ud, ud_have);
	RasterInputs raster;
	ShaderTextureResource raster_output {};
	if (P.taa_raster) {
		if (compute_ring || !TaaRasterConsumerMatch(shader) || (ud_have & 0xffu) != 0xffu) return;
		std::memcpy(raster_output.fields, ud, 32); // consumer's actual source T#, not a fabricated render-target view
		{
			std::lock_guard lock(g_raster_mutex);
			g_raster_consumer = shader;
			if (Plain2D(raster_output)) {
				if (g_raster_output_views.size() > 16) g_raster_output_views.clear();
				g_raster_output_views[raster_output.Base40()] = raster_output;
			}
			raster = g_raster_inputs;
			g_raster_inputs.valid = false; // never reuse another frame's raster inputs
		}
		if (!raster.valid || raster.output != raster_output.Base40() || !Plain2D(raster_output)) return;
		ud = raster.ud.data();
		ud_have = raster.have;
	} else if (!P.taa || !TaaShaderMatch(shader)) {
		if (P.taa && P.taa_out_consumer_hash != 0 && shader != 0) {
			bool is_consumer = false;
			{
				std::lock_guard lock(g_taa_mutex);
				auto it = g_consumer_shaders.find(shader);
				if (it == g_consumer_shaders.end()) {
					const uint64_t h = CodeHash64(shader);
					if (h != 0 || PatchedUnhashed(shader)) {
						it = g_consumer_shaders.emplace(shader, h != 0 && h == P.taa_out_consumer_hash).first;
						if (it->second) LogJson("{\"event\":\"taa_output_consumer\",\"address\":\"0x%llx\"}", static_cast<unsigned long long>(shader));
					}
				}
				is_consumer = it != g_consumer_shaders.end() && it->second;
			}
			if (is_consumer) {
				ShaderTextureResource out {};
				uint64_t              at = 0;
				if (ReadPath(ud, ud_have, P.taa_out_consumer_output, out.fields, 32, &at) && Plain2D(out)) {
					std::lock_guard lock(g_mutex);
					g_consumer_out       = out;
					g_consumer_out_at    = at;
					g_consumer_out_valid = true;
					if (g_consumer_taa != nullptr && g_consumer_taa->res[kOutput].t.Base40() == out.Base40()) {
						auto s = g_consumer_taa;
						g_consumer_taa.reset();
						s->packet = packet;
						s->shader = shader;
						if (g_pending.size() >= 32) g_pending.pop_front();
						g_pending.push_back(s);
					}
				}
				return;
			}
		}
		// KYTY_NATIVE_UPSCALER_FIND_IMAGE=0xBASE (diagnostic): every compute shader that reaches an image at that base
		// address (user data 0..7 inline, or the table at user data 12, slots 0..352), once per shader and slot, to find
		// the pass that writes a title's scene image (Marvel's Wolverine's temporal upscaler, 2026-11-15).
		// KYTY_NATIVE_UPSCALER_LOG_TABLE=0xADDR (diagnostic): the images a shader at that address reaches, as the
		// KYTY_NATIVE_UPSCALER_LOG_SHADERS table of a profile's TAA pass (first 3 dispatches, then every 2000th).
		static const uint64_t table_at = [] {
			const char* v = std::getenv("KYTY_NATIVE_UPSCALER_LOG_TABLE");
			return v != nullptr ? std::strtoull(v, nullptr, 0) : 0ull;
		}();
		if (static std::atomic<int> at_logs {0}; table_at != 0 && shader == table_at && [&] { const int n = at_logs.fetch_add(1); return n < 3 || (n % 2000 == 0 && n <= 20000); }()) {
			std::string list;
			for (int off = -1; off <= 352; off += off < 0 ? 1 : 32) {
				TitleProfile::Path    q;
				ShaderTextureResource t {};
				q.ud = off < 0 ? 0u : 12u;
				if (off < 0) q.inline_ud = true; else q.offs = {static_cast<uint32_t>(off)};
				if (!ReadPath(ud, ud_have, q, t.fields, 32, nullptr)) continue;
				char one[160];
				std::snprintf(one, sizeof(one), "%s{\"slot\":%d,\"format\":%u,\"w\":%u,\"h\":%u,\"type\":%u,\"base\":\"0x%llx\"}",
				              list.empty() ? "" : ",", off, static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u,
				              static_cast<unsigned>(t.Type()), static_cast<unsigned long long>(t.Base40()));
				list += one;
			}
			LogJson("{\"event\":\"taa_table\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"images\":[%s]}", static_cast<unsigned long long>(shader),
			        static_cast<unsigned long long>(CodeHash64(shader)), list.c_str());
		}
		static const uint64_t find = [] {
			const char* v = std::getenv("KYTY_NATIVE_UPSCALER_FIND_IMAGE");
			return v != nullptr ? std::strtoull(v, nullptr, 0) : 0ull;
		}();
		if (find != 0) {
			static std::mutex                         find_mutex;
			static std::set<std::pair<uint64_t, int>> found_pairs;
			static std::map<uint64_t, int>            looked; // each shader's first 4 dispatches only
			{
				std::lock_guard lock(find_mutex);
				if (looked.size() > 4096 || ++looked[shader] > 4) return;
			}
			// slot = table user-data pair * 1000 + byte offset, or -1 - n for an image held inline from user data n
			auto check = [&](const TitleProfile::Path& q, int slot) {
				ShaderTextureResource t {};
				if (!ReadPath(ud, ud_have, q, t.fields, 32, nullptr) || t.Base40() != find) return;
				std::lock_guard lock(find_mutex);
				if (!found_pairs.emplace(shader, slot).second || found_pairs.size() > 512) return;
				LogJson("{\"event\":\"image_user\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"slot\":%d,\"format\":%u,\"w\":%u,\"h\":%u,\"compute_ring\":%d}",
				        static_cast<unsigned long long>(shader), static_cast<unsigned long long>(CodeHash64(shader)), slot,
				        static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u, compute_ring ? 1 : 0);
			};
			for (uint32_t u = 0; u + 8 <= 16; u += 4) {
				TitleProfile::Path q;
				q.ud = u;
				q.inline_ud = true;
				check(q, -1 - static_cast<int>(u));
			}
			for (uint32_t u = 0; u + 1 < 16; u += 2) {
				for (uint32_t off = 0; off <= 512; off += 32) {
					TitleProfile::Path q;
					q.ud   = u;
					q.offs = {off};
					check(q, static_cast<int>(u * 1000u + off));
				}
			}
		}
		return;
	}
	g_taa_diag[compute_ring ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
	TaaDiagLog();
	static std::once_flag found;
	std::call_once(found, [&] {
		LogJson("{\"event\":\"fingerprint\",\"ok\":1,\"profile\":\"%s\",\"taa_shader\":\"0x%016llx\"}", P.title.c_str(),
		        static_cast<unsigned long long>(P.taa_hash));
		EnsureTaaSettings();
		g_title_state = 1;
	});
	// (table_bicubic_v1 titles) The TAA's descriptor table, and the calibrated jitter's block, read once each: every
	// descriptor read below is then served from them (TryRead), not one GemBacking lock attempt per field.
	const uint64_t taa_index = g_taa_diag[0].load(std::memory_order_relaxed) + g_taa_diag[1].load(std::memory_order_relaxed);
	ReadCacheScope prefetch;
	bool           prefetched = !P.taa_composite_table;
	if (P.taa_composite_table && P.taa_color.Valid() && !P.taa_color.inline_ud && P.taa_color.ud + 1u < 32u &&
	    ((ud_have >> P.taa_color.ud) & 3u) == 3u) {
		const uint32_t u   = P.taa_color.ud;
		const bool     cal = P.taa_calibrate && g_cal_state.load(std::memory_order_acquire) == 2;
		uint32_t       need = 0;
		auto first = [&](const TitleProfile::Path& q, uint32_t tail) {
			if (q.Valid() && !q.inline_ud && q.ud == u && !q.offs.empty()) need = std::max(need, q.offs[0] + (q.offs.size() == 1 ? tail : 8u));
		};
		first(P.taa_color, 32);
		first(P.taa_depth, 32);
		first(P.taa_motion, 32);
		first(OutputPath(P), 32);
		if (cal && !g_cal.jitter_buffer) first(g_cal.jitter_path, 8);
		const uint64_t table = (static_cast<uint64_t>(ud[u]) | (static_cast<uint64_t>(ud[u + 1u]) << 32u)) & 0xffffffffffffull;
		prefetched = need != 0 && need <= sizeof(ReadBlock::data) && prefetch.Add(table, (need + 15u) & ~15u);
		const uint32_t jlo = std::min(g_cal.jitter_dword, g_cal.jitter_dword_y), jhi = std::max(g_cal.jitter_dword, g_cal.jitter_dword_y);
		if (prefetched && cal && !g_cal.jitter_buffer && g_cal.jitter_path.ud == u && g_cal.jitter_path.offs.size() == 2) {
			uint32_t two[2] {};
			if (TryRead(table + g_cal.jitter_path.offs[0], two, 8) == 8) {
				const uint64_t block = ((static_cast<uint64_t>(two[0]) | (static_cast<uint64_t>(two[1]) << 32u)) & 0xffffffffffffull) + g_cal.jitter_path.offs[1];
				// (KYTY_PPSA38500_TEMPORAL: the whole projection matrix the jitter sits in, dwords 16..31, for the live camera planes)
				const bool     proj = Ppsa38500TemporalWanted() && jlo >= 16u && jhi <= 31u;
				const uint32_t blo  = proj ? 16u : jlo, bhi = proj ? 31u : jhi;
				prefetch.Add(block + blo * 4u, (bhi - blo + 1u) * 4u);
			}
		} else if (prefetched && cal && g_cal.jitter_buffer) {
			// a buffer descriptor (V#) at the path, the floats at its base: both into the cache
			uint64_t vat = 0;
			uint32_t vsharp[4] {};
			if (ResolvePath(ud, ud_have, g_cal.jitter_path, &vat) && prefetch.Add(vat, 16) && TryRead(vat, vsharp, 16) == 16) {
				const uint64_t base = static_cast<uint64_t>(vsharp[0]) | (static_cast<uint64_t>(vsharp[1] & 0xffffu) << 32u);
				if (base >= 0x10000) prefetch.Add(base + jlo * 4u, (jhi - jlo + 1u) * 4u);
			}
		}
	}
	// KYTY_NATIVE_UPSCALER_LOG_SHADERS=1: the first captures list every image the pass reaches (its user data 0..7 inline,
	// and the table at user data 12, slots 0..352), to assign a static route's roles (colour, depth, motion) from the data.
	if (static std::atomic<int> table_logs {0}; std::getenv("KYTY_NATIVE_UPSCALER_LOG_SHADERS") != nullptr && [&] { const int n = table_logs.fetch_add(1); return n < 3 || (n % 2000 == 0 && n <= 20000); }()) {
		std::string list;
		for (int off = -1; off <= 352; off += off < 0 ? 1 : 32) {
			TitleProfile::Path    q;
			ShaderTextureResource t {};
			q.ud = off < 0 ? 0u : 12u;
			if (off < 0) q.inline_ud = true; else q.offs = {static_cast<uint32_t>(off)};
			uint64_t at = 0;
			if (!ReadPath(ud, ud_have, q, t.fields, 32, &at)) continue;
			char one[160];
			std::snprintf(one, sizeof(one), "%s{\"slot\":%d,\"format\":%u,\"w\":%u,\"h\":%u,\"type\":%u,\"base\":\"0x%llx\"}",
			              list.empty() ? "" : ",", off, static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u,
			              static_cast<unsigned>(t.Type()), static_cast<unsigned long long>(t.Base40()));
			list += one;
		}
		LogJson("{\"event\":\"taa_table\",\"shader\":\"0x%llx\",\"images\":[%s]}", static_cast<unsigned long long>(shader), list.c_str());
	}
	Snapshot                   s {};
	if (P.taa_raster && !raster.history.IsNull()) {
		s.raster_history.t = raster.history;
		s.raster_history.present = true;
	}
	ObserveOutputs(P, ud, ud_have);
	if (uint32_t flag = 0; ReadPath(ud, ud_have, P.taa_keep_flag, &flag, sizeof(flag)) && flag != 0) {
		s.keep_taa = true;
	}
	const TitleProfile::Path*  paths[4] = {&P.taa_color, &P.taa_depth, &P.taa_motion, &OutputPath(P)};
	const unsigned             slot[4]  = {kColor, kDepth, kMotion, kOutput};
	// KYTY_PPSA38500_TEMPORAL (David's 68c0ce0f5): the stricter input checks below, only on the composite route's PPSA38500 TAA.
	const bool strict = P.taa_composite_table && Ppsa38500TemporalWanted() && GetMode() == Mode::Hlx && !Calibrating();
	bool       reused_inputs = false;
	s.source_id = taa_index;
	for (unsigned k = 0; k < 4; k++) {
		uint64_t at = 0;
		auto&    r  = s.res[slot[k]];
		const bool read = P.taa_raster && slot[k] == kOutput ? (r.t = raster_output, true)
		                  : slot[k] == kDepth && P.taa_depth_target ? DepthForTaa(s.res[kColor].t, &r.t, &at)
		                                                          : ReadPath(ud, ud_have, *paths[k], r.t.fields, 32, &at);
		if (!read) {
			// (table_bicubic_v1) A frame whose descriptors could not be read takes the last frame's: the open-world title's TAA reads
			// the same render targets every frame; otherwise that frame would keep the title's TAA and the picture would
			// alternate between it and HLX (seen 11-27: 25 % of frames, flicker). Only while they are recent.
			bool reused = false;
			if (P.taa_composite_table) {
				std::lock_guard lock(g_mutex);
				if (g_taa_good_valid && MonoSec() - g_taa_good_time < 0.5) {
					for (unsigned q = 0; q < 4; q++) s.res[slot[q]] = g_taa_good[q];
					reused = true;
				}
			}
			if (!reused) {
				g_taa_busy.fetch_add(1);
				g_taa_diag[5].fetch_add(1, std::memory_order_relaxed);
				return;
			}
			reused_inputs = true;
			g_taa_diag[6].fetch_add(1, std::memory_order_relaxed);
			break;
		}
		r.handle  = at;
		r.present = true;
		if (P.taa_format[k] != 0 && static_cast<uint32_t>(r.t.Format()) != P.taa_format[k]) {
			char why[128];
			std::snprintf(why, sizeof(why), "TAA %s format %u, profile says %u", kNames[slot[k]], static_cast<unsigned>(r.t.Format()), P.taa_format[k]);
			std::lock_guard guard(g_mutex);
			NoteFailure(false, why);
			return;
		}
	}
	// (strict: only a real read renews the reuse window, so a run of failed reads expires after 0.5 s)
	if (P.taa_composite_table && (!strict || !reused_inputs) && s.res[kColor].present && s.res[kDepth].present && s.res[kMotion].present &&
	    s.res[kOutput].present) {
		std::lock_guard lock(g_mutex);
		for (unsigned q = 0; q < 4; q++) g_taa_good[q] = s.res[slot[q]];
		g_taa_good_valid = true;
		g_taa_good_time  = MonoSec();
	}
	if (P.taa_out_consumer_hash != 0) {
		// The scene image the consumer pass writes is this TAA's output (known once that pass ran once).
		std::lock_guard lock(g_mutex);
		if (!g_consumer_out_valid) return;
		s.res[kOutput].t      = g_consumer_out;
		s.res[kOutput].handle = g_consumer_out_at;
	}
	if (strict) {
		// (KYTY_PPSA38500_TEMPORAL, David's 08b86013e/a195117ee) PPSA38500's per-frame R8 reactive/particle mask at [2, 336] as the
		// upscaler's reactive input, this frame's only (a previous frame's mask is never reused): the early-guide copy
		// below moves it into HLX's reactive region. Without a valid one the region is cleared, as without the switch.
		TitleProfile::Path path;
		path.ud   = 2;
		path.offs = {336};
		auto&          mask = s.res[kReactive];
		uint64_t       at   = 0;
		const uint32_t mw = s.res[kColor].t.Width5() + 1u, mh = s.res[kColor].t.Height5() + 1u;
		if (ReadPath(ud, ud_have, path, mask.t.fields, 32, &at) &&
		    Temporal::Ppsa38500MaskView(mask.t, s.res[kColor].t, s.res[kDepth].t, s.res[kMotion].t, s.res[kOutput].t, mw, mh)) {
			mask.handle  = at;
			mask.present = true;
		} else {
			mask = {};
		}
	}
	// (taa.motion_reconstruction) The view buffer's V#, for mv_ue4.s at this boundary: without it the velocity image is
	// not a motion field, so the title's own TAA runs this frame.
	if (P.taa_mv_reconstruct && !ReadPath(ud, ud_have, P.taa_mv_view, s.mv_view.data(), 16)) {
		NoteFailure(false, "TAA motion reconstruction: the view constant buffer could not be read");
		return;
	}
	float    jitter[2] {};
	uint64_t ja = 0;
	if (!ResolvePath(ud, ud_have, P.taa_jitter, &ja) || TryRead(ja, jitter, 8) != 8 || !std::isfinite(jitter[0]) || !std::isfinite(jitter[1])) {
		jitter[0] = jitter[1] = 0.0f;
	}
	uint32_t rw = s.res[kColor].t.Width5() + 1u, rh = s.res[kColor].t.Height5() + 1u;
	uint32_t ow = s.res[kOutput].t.Width5() + 1u, oh = s.res[kOutput].t.Height5() + 1u;
	// The TAA's own sizes (dynamic resolution renders into part of the colour image), when the profile names them.
	auto size_at = [&](const TitleProfile::Path& path, uint32_t* w, uint32_t* h) {
		float    v[2] {};
		uint64_t a = 0;
		if (P.taa_sizes_integer && path.Valid() && ResolvePath(ud, ud_have, path, &a)) {
			uint32_t size[2] {};
			if (TryRead(a, size, sizeof(size)) == sizeof(size) && size[0] >= 64 && size[1] >= 64 && size[0] <= *w && size[1] <= *h) {
				*w = size[0]; *h = size[1];
			}
			return;
		}
		if (path.Valid() && ResolvePath(ud, ud_have, path, &a) && TryRead(a, v, 8) == 8 && std::isfinite(v[0]) && std::isfinite(v[1]) &&
		    v[0] >= 64.0f && v[1] >= 64.0f && v[0] <= static_cast<float>(*w) && v[1] <= static_cast<float>(*h)) {
			*w = static_cast<uint32_t>(v[0] + 0.5f);
			*h = static_cast<uint32_t>(v[1] + 0.5f);
		}
	};
	// KYTY_NATIVE_UPSCALER_FIND_SIZE=1 (diagnostic, default off): the start of the TAA's own constant buffer (the table
	// at user data 12, slot 224: 96 floats) and the part of the view buffer that holds its sizes (slot 240, bytes
	// 2048..2175), to find a profile's taa.render_size / taa.output_size. Logged for the 3rd TAA invocation and then
	// every 2000th, six times at most.
	if (static const bool find_size = std::getenv("KYTY_NATIVE_UPSCALER_FIND_SIZE") != nullptr; find_size) {
		static std::atomic<uint32_t> calls {0};
		const uint32_t               n = calls.fetch_add(1);
		if (n == 3 || (n % 2000 == 0 && n != 0 && n <= 10000)) {
			const struct { uint32_t slot, from, count; } parts[] = {{224u, 0u, 96u}, {240u, 2048u, 32u}};
			for (const auto& part : parts) {
				TitleProfile::Path q;
				uint64_t           a = 0;
				float              buf[96] {};
				q.ud   = 12u;
				q.offs = {part.slot, part.from};
				if (!ResolvePath(ud, ud_have, q, &a) || TryRead(a, buf, part.count * 4u) != part.count * 4u) continue;
				std::string list;
				for (uint32_t i = 0; i < part.count; i++) {
					char one[32];
					std::snprintf(one, sizeof(one), "%s%.6g", i == 0 ? "" : ",", std::isfinite(buf[i]) ? static_cast<double>(buf[i]) : -1.0);
					list += one;
				}
				LogJson("{\"event\":\"find_size\",\"call\":%u,\"slot\":%u,\"from\":%u,\"image\":[%u,%u],\"floats\":[%s]}", n, part.slot, part.from, rw, rh,
				        list.c_str());
			}
		}
	}
	size_at(P.taa_render_size, &rw, &rh);
	size_at(P.taa_output_size, &ow, &oh);
	// The factor between HLX's output (the input's space) and what the title's TAA writes (exposure): a float in a
	// constant buffer the TAA reads, at the profile's V# path.
	float scale = 1.0f;
	if (P.taa_scale.Valid()) {
		uint64_t a = 0;
		uint32_t v[4] {};
		float    f = 0;
		if (ResolvePath(ud, ud_have, P.taa_scale, &a) && TryRead(a, v, 16) == 16) {
			const uint64_t base = static_cast<uint64_t>(v[0]) | (static_cast<uint64_t>(v[1] & 0xffffu) << 32u);
			if (TryRead(base + P.taa_scale_off, &f, 4) == 4 && std::isfinite(f) && f > 0.0f && f < 1e6f) scale = f;
		}
	}
	const double   now = MonoSec();
	double         dt  = 0;
	{
		std::lock_guard lock(g_taa_mutex);
		dt         = g_taa_last == 0 ? 0 : now - g_taa_last;
		g_taa_last = now;
	}
	float jx = jitter[0] * (P.taa_jitter_uv ? static_cast<float>(rw) : 1.0f) * P.taa_jitter_sign[0];
	float jy = jitter[1] * (P.taa_jitter_uv ? static_cast<float>(rh) : 1.0f) * P.taa_jitter_sign[1];
	float mvx = P.taa_mv_sign * static_cast<float>(rw), mvy = P.taa_mv_sign * static_cast<float>(rh);
	// A statically discovered TAA: what its calibration found (until then the title's TAA is not replaced, and
	// these stay neutral: no jitter, no exposure).
	const bool calibrated = P.taa_calibrate && g_cal_state.load(std::memory_order_acquire) == 2;
	if (P.taa_calibrate) {
		jx = jy = 0.0f;
		scale   = 1.0f;
	}
	if (calibrated) {
		float j[2] {};
		bool  have_j = ReadCalFloat(ud, ud_have, g_cal.jitter_buffer, g_cal.jitter_path, g_cal.jitter_dword, &j[0]) &&
		              ReadCalFloat(ud, ud_have, g_cal.jitter_buffer, g_cal.jitter_path, g_cal.jitter_dword_y, &j[1]);
		if (P.taa_composite_table) have_j = JitterRecordOrPredict(taa_index, have_j, j);
		if (strict && !have_j) return; // (KYTY_PPSA38500_TEMPORAL) the title's TAA runs; never a zero jitter phase
		if (have_j) {
			const float ux = g_cal.jitter_units == Cal::JitterUnits::Uv ? static_cast<float>(rw)
			                 : g_cal.jitter_units == Cal::JitterUnits::Ndc ? 0.5f * static_cast<float>(rw) : 1.0f;
			const float uy = g_cal.jitter_units == Cal::JitterUnits::Uv ? static_cast<float>(rh)
			                 : g_cal.jitter_units == Cal::JitterUnits::Ndc ? 0.5f * static_cast<float>(rh) : 1.0f;
			jx = j[0] * ux;
			jy = j[1] * uy;
			if (g_cal.jitter_kx != 0 && g_cal.jitter_ky != 0) { // image-measured: FidelityFX jitter in render pixels
				// (2026-11-28) The scale was measured at one render size (KYTY_HLX_JITTER_CAL_SIZE, default 1920x1080: the open-world title's
				// calibration) and the constant is in NDC, so it grows with the render size: 2304x1296 needs 1.2x, 2560x1440 1.33x.
				static const std::pair<double, double> cal = [] {
					unsigned    w = 1920, hh = 1080;
					const char* e = std::getenv("KYTY_HLX_JITTER_CAL_SIZE");
					if (e != nullptr) std::sscanf(e, "%ux%u", &w, &hh);
					return std::pair<double, double> {w ? static_cast<double>(w) : 1920.0, hh ? static_cast<double>(hh) : 1080.0};
				}();
				jx = static_cast<float>(j[0] * g_cal.jitter_kx * static_cast<double>(rw) / cal.first);
				jy = static_cast<float>(j[1] * g_cal.jitter_ky * static_cast<double>(rh) / cal.second);
			}
		}
		mvx = static_cast<float>(g_cal.mv.sx * g_cal.mv.Ux(rw));
		mvy = static_cast<float>(g_cal.mv.sy * g_cal.mv.Uy(rh));
		float e = 0;
		if (!g_cal.exposure_none && ReadCalFloat(ud, ud_have, g_cal.exposure_buffer, g_cal.exposure_path, g_cal.exposure_dword, &e) &&
		    e > 0.0f && e < 1e6f) {
			scale = e;
		}
	}
	if (!Temporal::JitterPlausible(jx, jy)) {
		std::string why;
		{
			std::lock_guard lock(g_check_mutex);
			if (g_jitter_refused.load(std::memory_order_relaxed) == 0) {
				char b[128];
				std::snprintf(b, sizeof(b), "the jitter read is %.4g, %.4g pixels, more than %.0f", static_cast<double>(jx), static_cast<double>(jy),
				              static_cast<double>(Temporal::kJitterMaxPixels));
				g_jitter_why = b;
			}
			why = g_jitter_why;
			g_jitter_refused.fetch_add(1, std::memory_order_relaxed);
		}
		{
			std::lock_guard lock(g_mutex);
			g_composite_armed = 0; // (every pass of this frame reads this jitter: an earlier frame's arm must not lend it its inputs)
		}
		NoteFailure(false, std::move(why)); // (takes g_check_mutex itself)
		return;                             // the title's own TAA runs this frame
	}
	g_jitter_refused.store(0, std::memory_order_relaxed);
	if (strict) {
		// (KYTY_PPSA38500_TEMPORAL, David's 68c0ce0f5) Exactly the four images the route expects and a usable jitter / motion scale,
		// or the title's TAA runs this frame.
		if (!calibrated || !Temporal::ValidOffsets(jx, jy, mvx, mvy) ||
		    !Temporal::Ppsa38500Views(s.res[kColor].t, s.res[kDepth].t, s.res[kMotion].t, s.res[kOutput].t, rw, rh)) {
			static std::atomic<unsigned> told {0};
			if (told.fetch_add(1) < 3) LogJson("{\"event\":\"temporal_reject\",\"source\":%llu,\"why\":\"inputs\"}", static_cast<unsigned long long>(taa_index));
			return;
		}
		// (a195117ee) The live projection the jitter is read from: near/far planes and vertical FOV, instead of the
		// profile's placeholders. A table-held jitter in a 4x4 matrix (dwords 16..31) only.
		if (!g_cal.jitter_buffer && g_cal.jitter_path.offs.size() == 2 && g_cal.jitter_dword >= 16u && g_cal.jitter_dword <= 31u &&
		    g_cal.jitter_dword_y >= 16u && g_cal.jitter_dword_y <= 31u) {
			uint64_t proj_base = 0;
			float    proj[16] {};
			if (ResolvePath(ud, ud_have, g_cal.jitter_path, &proj_base) && TryRead(proj_base + 16u * 4u, proj, sizeof(proj)) == sizeof(proj) &&
			    Temporal::ExtractReversedZCamera(proj, rw, rh, &s.camera)) {
				s.live_camera = true;
			}
		}
	}
	SetField<float>(s, 0x6e8, jx);
	SetField<float>(s, 0x6ec, jy);
	SetField<float>(s, 0x6f0, mvx);
	SetField<float>(s, 0x6f4, mvy);
	SetField<uint32_t>(s, 0x6f8, rw);
	SetField<uint32_t>(s, 0x6fc, rh);
	SetField<uint32_t>(s, 0x700, ow);
	SetField<uint32_t>(s, 0x704, oh);
	SetField<uint8_t>(s, 0x708, 0);    // sharpening off
	SetField<float>(s, 0x70c, 0.0f);
	SetField<float>(s, 0x710, dt > 0.001 && dt < 0.1 ? static_cast<float>(dt * 1e3) : 16.6667f);
	SetField<float>(s, 0x714, 1.0f);   // pre-exposure
	SetField<uint8_t>(s, 0x718, dt == 0 || dt > 0.5 ? 1 : 0); // a first frame or a pause: new history
	float cam_near = P.taa_near, cam_far = P.taa_far, cam_fov = P.taa_fov;
	if (s.live_camera) { // (KYTY_PPSA38500_TEMPORAL) in the convention of the flags the helper got (or will get: the calibrated ones)
		uint32_t cam_flags = g_layout_flags.load(std::memory_order_acquire);
		if (cam_flags == 0) CalibratedHlxFlags(&cam_flags);
		Temporal::ApplyCameraPlanes(s.camera, cam_flags, &cam_near, &cam_far, &cam_fov);
	}
	SetField<float>(s, 0x71c, cam_near);
	SetField<float>(s, 0x720, cam_far);
	SetField<float>(s, 0x724, cam_fov);
	SetField<float>(s, 0x728, 1.0f);
	SetField<float>(s, 0x72c, scale);  // (HLX output -> the title's output; copy4_scale.s)
	std::lock_guard guard(g_mutex);
	// This shader can also run for an intermediate TAA image. With HLX, report
	// only the boundary actually accepted for replacement in TakeBoundary below.
	if (GetMode() != Mode::Hlx) {
		g_last_render = (rw << 16u) | (rh & 0xffffu);
		g_last_output = (ow << 16u) | (oh & 0xffffu);
	}
	s.stage       = 4;
	// Intermediate TAA work is not another displayed frame. Only the final
	// composite advances the sequence consumed by FG's temporal history.
	s.id          = CompositeRouteWanted() ? ++g_deferred_taa_sequence : ++g_sequence;
	s.packet      = packet;
	s.shader      = shader;
	g_taa_diag[4].fetch_add(1, std::memory_order_relaxed);
	if (Calibrating()) {
		if (P.taa_composite_table) {
			CalSnapshotAsync(s.id, ud, ud_have, rw, rh); // (its own thread: /proc/self/mem, then the lock; never the translator)
		} else {
			CalSnapshot(s.id, ud, ud_have, rw, rh); // (the same id its guide set gets: FgEmit's seq)
		}
	}
	NoteInvocation(s);
	if (CompositeRouteWanted() && rw == s.res[kOutput].t.Width5() + 1u && rh == s.res[kOutput].t.Height5() + 1u) {
		g_composite_taa = std::make_shared<Snapshot>(s);
	}
	// (diagnostic) The depth input's values at two moments of play: device depth lies in [0, 1], linear depth does not.
	if ((s.id == 2000 || s.id == 3000) && s.res[kDepth].present && static_cast<uint32_t>(s.res[kDepth].t.Format()) == 13u) {
		const auto*  p = reinterpret_cast<const volatile uint16_t*>(s.res[kDepth].t.Base40());
		const uint32_t n = std::min<uint32_t>(1u << 20u, (s.res[kDepth].t.Width5() + 1u) * (s.res[kDepth].t.Height5() + 1u));
		uint32_t     hist[8] {}, nan = 0;
		float        lo = 1e30f, hi = -1e30f;
		for (uint32_t i = 0; p != nullptr && i < n; i += 3) {
			const uint16_t hbits = p[i];
			const uint32_t e = (hbits >> 10u) & 31u, m = hbits & 1023u;
			const float    v = (hbits & 0x8000u ? -1.0f : 1.0f) *
			                (e == 0 ? std::ldexp(static_cast<float>(m), -24) : e == 31 ? INFINITY : std::ldexp(1.0f + m / 1024.0f, static_cast<int>(e) - 15));
			if (!std::isfinite(v)) { nan++; continue; }
			lo = std::min(lo, v);
			hi = std::max(hi, v);
			hist[v < 0 ? 0 : v < 0.01f ? 1 : v < 0.1f ? 2 : v < 0.5f ? 3 : v <= 1.0f ? 4 : v < 10.0f ? 5 : v < 1000.0f ? 6 : 7]++;
		}
		LogJson("{\"event\":\"depth_values\",\"invocation\":%llu,\"min\":%g,\"max\":%g,\"nonfinite\":%u,"
		        "\"hist\":{\"<0\":%u,\"<0.01\":%u,\"<0.1\":%u,\"<0.5\":%u,\"<=1\":%u,\"<10\":%u,\"<1000\":%u,\">=1000\":%u}}",
		        static_cast<unsigned long long>(s.id), lo, hi, nan, hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7]);
	}
	// KYTY_NATIVE_UPSCALER_LOG_RENDER=1 (diagnostic): every TAA invocation's render size with CLOCK_MONOTONIC ms (the
	// flip trace's clock), to see how the title's dynamic resolution follows the frame time.
	if (static const bool log_render = std::getenv("KYTY_NATIVE_UPSCALER_LOG_RENDER") != nullptr; log_render) {
		struct timespec now {};
		clock_gettime(CLOCK_MONOTONIC, &now);
		LogJson("{\"event\":\"rs\",\"id\":%llu,\"t\":%.2f,\"w\":%u,\"h\":%u}", static_cast<unsigned long long>(s.id),
		        static_cast<double>(now.tv_sec) * 1e3 + static_cast<double>(now.tv_nsec) / 1e6, rw, rh);
	}
	if (s.id <= 3 || s.id % 600 == 0) {
		LogJson("{\"event\":\"taa_capture\",\"ring\":\"%s\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"color_capacity\":[%u,%u],\"output_capacity\":[%u,%u],\"jitter_px\":[%.4f,%.4f],\"scale\":%.5g,"
		        "\"color\":\"0x%llx\",\"depth\":\"0x%llx\",\"motion\":\"0x%llx\",\"output_va\":\"0x%llx\",\"busy\":%llu}",
		        compute_ring ? "compute" : "graphics", static_cast<unsigned long long>(s.id), rw, rh, ow, oh, s.res[kColor].t.Width5() + 1u,
		        s.res[kColor].t.Height5() + 1u,
		        s.res[kOutput].t.Width5() + 1u, s.res[kOutput].t.Height5() + 1u, s.Field<float>(0x6e8), s.Field<float>(0x6ec), scale,
		        static_cast<unsigned long long>(s.res[kColor].t.Base40()), static_cast<unsigned long long>(s.res[kDepth].t.Base40()),
		        static_cast<unsigned long long>(s.res[kMotion].t.Base40()), static_cast<unsigned long long>(s.res[kOutput].t.Base40()),
		        static_cast<unsigned long long>(g_taa_busy.load()));
	}
	// KYTY_UPSCALER_RES_SCAN=rva_lo:rva_hi (diagnostic, once at invocations 600 and 3000, its own thread): the main module's
	// data between those RVAs, searched for the render size (u32 and float pairs) and 2/3, logged as RVAs with context.
	if (static const char* scan = std::getenv("KYTY_UPSCALER_RES_SCAN"); scan != nullptr && (s.id == 600 || s.id == 3000)) {
		const uint64_t lo = std::strtoull(scan, nullptr, 16), hi = std::strchr(scan, ':') ? std::strtoull(std::strchr(scan, ':') + 1, nullptr, 16) : 0;
		const uint32_t sw = rw, sh = rh, id = static_cast<uint32_t>(s.id);
		const uint64_t base = P.base;
		std::thread([lo, hi, sw, sh, id, base] {
			std::vector<uint8_t> buf(1u << 20);
			const float fw = static_cast<float>(sw), fh = static_cast<float>(sh), third = 0.6666667f;
			unsigned hits[3] {};
			uint8_t tab[16] {};
			const bool tab_ok = Read(base + 0x9ab8c20, tab, 16);
			char tabhex[40] {};
			for (int i = 0; i < 16; i++) std::snprintf(tabhex + i * 2, 3, "%02x", tab[i]);
			LogJson("{\"event\":\"res_scan\",\"at\":%u,\"range\":[\"0x%llx\",\"0x%llx\"],\"render\":[%u,%u],\"table_0x9ab8c20\":\"%s\",\"read\":%d}", id,
			        static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), sw, sh, tabhex, tab_ok ? 1 : 0);
			for (uint64_t at = lo; at < hi; at += buf.size()) {
				const size_t n = static_cast<size_t>(std::min<uint64_t>(buf.size(), hi - at));
				iovec local {buf.data(), n}, remote {reinterpret_cast<void*>(base + at), n};
				if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != static_cast<ssize_t>(n)) continue;
				for (size_t o = 0; o + 8 <= n; o += 4) {
					uint32_t a, b;
					float    x, y;
					std::memcpy(&a, &buf[o], 4); std::memcpy(&b, &buf[o + 4], 4);
					std::memcpy(&x, &buf[o], 4); std::memcpy(&y, &buf[o + 4], 4);
					int kind = (a == sw && b == sh) ? 0 : (x == fw && y == fh) ? 1 : (x == third) ? 2 : -1;
					if (kind < 0 || hits[kind]++ >= 48) continue;
					char ctx[136] {};
					const size_t c0 = o >= 16 ? o - 16 : 0;
					for (size_t k = 0; k < 48 && c0 + k < n; k++) std::snprintf(ctx + k * 2, 3, "%02x", buf[c0 + k]);
					LogJson("{\"event\":\"res_scan_hit\",\"at\":%u,\"kind\":\"%s\",\"rva\":\"0x%llx\",\"context_from\":\"0x%llx\",\"bytes\":\"%s\"}", id,
					        kind == 0 ? "u32_pair" : kind == 1 ? "f32_pair" : "f32_two_thirds", static_cast<unsigned long long>(at + o),
					        static_cast<unsigned long long>(at + c0), ctx);
				}
			}
			LogJson("{\"event\":\"res_scan_done\",\"at\":%u,\"u32_pairs\":%u,\"f32_pairs\":%u,\"two_thirds\":%u}", id, hits[0], hits[1], hits[2]);
		}).detach();
	}
	if (P.taa_out_consumer_hash != 0) {
		g_consumer_taa = std::make_shared<Snapshot>(s); // taken at the consumer pass (TaaCapture's consumer branch)
		return;
	}
	if (g_pending.size() >= 32) g_pending.pop_front();
	g_pending.push_back(std::make_shared<Snapshot>(s));
}

bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have,
                        uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary) {
	if (!Prof().taa_raster || !TaaShaderMatch(ps) || GetMode() != Mode::Hlx || !RuntimeVerified() ||
	    g_dev.state.load(std::memory_order_acquire) != 2 || !g_hlx_healthy.load() || (have & 0xffffu) != 0xffffu) return false;
	ShaderTextureResource view {}, history_view {};
	uint64_t consumer = 0;
	std::memcpy(history_view.fields, ud + 8, 32);
	if (!Plain2D(history_view) || static_cast<uint32_t>(history_view.Format()) != 71u || history_view.MetaCompress() ||
	    history_view.WriteCompress() || history == 0 || history_view.Width5() + 1u != w || history_view.Height5() + 1u != h) return false;
	{
		std::lock_guard lock(g_raster_mutex);
		const auto it = g_raster_output_views.find(output);
		if (it == g_raster_output_views.end() || it->second.Width5() + 1u != w || it->second.Height5() + 1u != h ||
		    !g_raster_inputs.valid || g_raster_inputs.output != output) return false;
		view = it->second;
		consumer = g_raster_consumer;
		// The same uncompressed history allocation/layout, at this draw's actual alternating MRT address.
		history_view.fields[0] = static_cast<uint32_t>(history >> 8u);
		history_view.fields[1] = (history_view.fields[1] & ~0xffu) | static_cast<uint32_t>((history >> 40u) & 0xffu);
		g_raster_inputs.history = history_view;
	}
	uint32_t consumer_ud[16] {};
	std::memcpy(consumer_ud, view.fields, 32);
	TaaCapture(packet, consumer, consumer_ud, 0xffu, false);
	if (!TakeBoundary(packet, consumer, false, boundary)) return false;
	boundary->skip_dispatch = boundary->gate != 0; // guides-only boundaries still run the title's draw
	if (!boundary->skip_dispatch) return true;
	static std::atomic<unsigned> replacements {0};
	if (replacements.fetch_add(1) % 600 == 0) LogJson("{\"event\":\"raster_taa_replaced\",\"invocation\":%llu}",
	    static_cast<unsigned long long>(boundary->id));
	return true;
}

namespace {
// While FSR3's memory is released (or moving) and HLX is not producing frames (starting, restarting after a switch),
// nothing would write the title's output: what it draws over it afterwards (rain, particles) would pile up for
// seconds. The title's own colour is scaled into it instead (scale4_a0), every frame, until FSR3 or HLX is back.
// Caller holds g_mutex.
void StandIn(const Snapshot& s, uint32_t slot, unsigned& table, bool compute_ring, std::vector<uint32_t>& ib) {
	const auto&    c = s.res[kColor];
	const auto&    o = s.res[kOutput];
	const uint32_t rw = s.Field<uint32_t>(0x6f8), rh = s.Field<uint32_t>(0x6fc);
	if (g_dev.control.cpu == nullptr || table + 2 > kTablesPerSlot || !c.present || !o.present || !Plain2D(c.t) || !Plain2D(o.t) ||
	    static_cast<uint32_t>(c.t.Format()) != 71 || static_cast<uint32_t>(o.t.Format()) != 71 || rw == 0 || rh == 0 ||
	    rw > c.t.Width5() + 1u || rh > c.t.Height5() + 1u) {
		return;
	}
	const uint32_t ow = o.t.Width5() + 1u, oh = o.t.Height5() + 1u;
	const uint64_t t  = kTables + (slot * kTablesPerSlot + table) * 64u;
	table += 2;
	WriteScaleTable(t, c.t, rw, rh, o.t, ow, oh);
	Region r {};
	EmitDispatch(ib, kCodeScale4A0, t, r, ow, oh, compute_ring, 64);
	static std::atomic<uint64_t> n {0};
	if (n.fetch_add(1) % 300 == 0) {
		LogJson("{\"event\":\"stand_in\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"count\":%llu}",
		        static_cast<unsigned long long>(s.id), rw, rh, ow, oh, static_cast<unsigned long long>(n.load()));
	}
}
bool SkipWanted() {
	static const bool v = [] { // on unless KYTY_NATIVE_UPSCALER_SKIP_FSR3=0 (FSR3 then runs underneath, for A/B tests)
		const char* e = std::getenv("KYTY_NATIVE_UPSCALER_SKIP_FSR3");
		return e == nullptr || e[0] != '0';
	}();
	return v && GetMode() == Mode::Hlx;
}
// Never allocate on the translation worker: a KFD allocation can wait on the GEM lock behind GPU work
// that waits for the stream chunks this very thread owes (watchdog reset, run Ya86gt). Until the buffers
// exist, invocations keep the title's own FSR3 untouched.
bool DeviceReady(const Snapshot& s) {
	const int st = g_dev.state.load(std::memory_order_acquire);
	// A profile with an SDR and an HDR final pass: HLX starts once the title has drawn one (its colour flags follow it).
	if (st == 0 && Prof().taa_composite_hash_hdr != 0 && CompositeRouteWanted() && g_composite_seen.load() < 0) return false;
	if (st == 0) {
		g_dev.state.store(1, std::memory_order_release);
		std::thread([copy = s] { g_dev.state.store(InitDevice(copy) ? 2 : -1, std::memory_order_release); }).detach();
	}
	return st == 2;
}
// Whether HLX handles this invocation; once per invocation, so the four jobs agree. Caller holds g_mutex.
bool Decide(Snapshot& s) {
	if (s.use_hlx < 0) {
		// (Only once the runtime self-check has passed: until then the title's FSR3 runs untouched.)
		// A running helper given the other FSR 4 DLL (HLX FSR 4 vs Full, which it loads once) goes; the next one gets
		// the chosen DLL. (ApplySettings asks for this at the switch already; this covers a helper spawned in between.)
		if (const int up = g_upscaler.load(), full = g_hlx_spawned_full.load();
		    full >= 0 && (up == static_cast<int>(UpscalerKind::Hlx) || up == static_cast<int>(UpscalerKind::HlxFull)) &&
		    full != (up == static_cast<int>(UpscalerKind::HlxFull) ? 1 : 0)) {
			RequestHlxStop();
		}
		const bool hlx_wanted = GetMode() == Mode::Hlx && g_hlx_healthy.load() && !g_hlx_retire.load() && RuntimeVerified();
		if (!hlx_wanted || !DeviceReady(s)) { // (no helper is started while HLX is not wanted: after a failure, a stop)
			s.use_hlx = 0;
		} else {
			const bool active = ActiveWindow(); // always evaluated, so the window log stays complete
			// (A frame larger than the textures, e.g. before the preset's level applies, keeps the whole FSR3.)
			const bool fits = s.Field<uint32_t>(0x6f8) <= g_dev.region[kColor].w && s.Field<uint32_t>(0x6fc) <= g_dev.region[kColor].h;
			s.use_hlx       = (g_dev.state.load(std::memory_order_acquire) == 2 && active && fits) ? 1 : 0;
			if (!fits && active && g_dev.state.load(std::memory_order_acquire) == 2) { // (KYTY_UPSCALER_FIT: a grow, after a few)
				// (the colour target's whole extent, so a dynamic resolution climbing inside it needs one grow, not several)
				const auto& t  = s.res[kColor].t;
				const bool  tx = s.res[kColor].present && Plain2D(t);
				FitMisfit(false, std::max(s.Field<uint32_t>(0x6f8), tx ? t.Width5() + 1u : 0u), std::max(s.Field<uint32_t>(0x6fc), tx ? t.Height5() + 1u : 0u),
				          g_dev.region[kColor].w, g_dev.region[kColor].h);
			}
		}
		// FSR3's released memory comes back when FSR3 is really wanted (not while a helper restarts for the
		// other network: the picture holds meanwhile).
		if (s.use_hlx == 0 && PoolBlocksFsr3() && (GetMode() != Mode::Hlx || !g_hlx_healthy.load() || g_dev.state.load() == -1)) { // (-1: its start failed)
			PoolPromoteAsync();
		}
	}
	// (under g_mutex) The title's own passes are dropped from here on: a stop waits its second again, for this frame's boundary.
	if (s.use_hlx == 1) g_hlx_last_release.store(MonoSec());
	return s.use_hlx == 1;
}
} // namespace

uint64_t RefDoneAddr(uint64_t id, bool compute) {
	if (!DeferFreeOn() || g_dev.control.cpu == nullptr || id == 0) return 0;
	auto&    last = g_ref_last[compute ? 1 : 0];
	uint32_t cur  = last.load();
	while (static_cast<int32_t>(static_cast<uint32_t>(id) - cur) > 0 && !last.compare_exchange_weak(cur, static_cast<uint32_t>(id))) {}
	return g_dev.control.va + kRefDone + (compute ? 4u : 0u);
}
uint64_t EarlyCopiesDoneAddr(uint64_t id, bool compute) {
	if (!DeferFreeOn() || g_dev.control.cpu == nullptr || id == 0) return 0;
	const unsigned slot = compute ? 3u : 2u;
	auto&          last = g_ref_last[slot];
	uint32_t       cur  = last.load();
	while (static_cast<int32_t>(static_cast<uint32_t>(id) - cur) > 0 && !last.compare_exchange_weak(cur, static_cast<uint32_t>(id))) {}
	return g_dev.control.va + kRefDone + slot * 4u;
}
uint64_t StallStampAddr(uint64_t id, unsigned which) {
	if (!StallWanted() || g_dev.control.cpu == nullptr) return 0;
	return g_dev.control.va + kStamps + (id % kSlots) * 16u + which * 8u;
}

bool SkipFsr3Dispatch(uint64_t packet) {
	if (!SkipWanted() && !PoolBlocksFsr3()) {
		return false;
	}
	std::lock_guard guard(g_mutex);
	// taa.output_consumer: the title's TAA, just captured, whose result HLX replaces at the consumer pass: when HLX takes
	// this frame, the resolve's own work is not needed (its output and history go unread until HLX stops).
	if (Prof().taa_out_consumer_hash != 0 && g_consumer_taa != nullptr && g_consumer_taa->packet == packet) {
		return SkipWanted() && !Calibrating() && Decide(*g_consumer_taa);
	}
	for (auto& s: g_pending) {
		for (unsigned j = 0; j < 3; j++) {
			if (s->job_packets[j] == packet) {
				const bool hlx = SkipWanted() && Decide(*s);
				if (!hlx && PoolBlocksFsr3()) {
					if (s->use_hlx < 0) Decide(*s); // (starts the promotion when FSR3 is wanted)
					return true;                    // FSR3's memory is released or moving: no FSR3 pass may run
				}
				return hlx;
			}
		}
	}
	return false;
}

bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out) {
	// (a PSSR route's packet also on a title without an upscaler profile, PPSA07631: its boundary needs no profile; run
	// ip-sp-f4-195828 had every frame dropped here, reason "pack")
	const bool profiled = Enabled();
	if (!profiled && !Loader::PssrUnlock::Enabled()) {
		return false;
	}
	std::lock_guard guard(g_mutex);
	auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](auto& s) { return s->packet == packet && s->shader == shader; });
	if (it == g_pending.end() || (!profiled && (*it)->stage != kPssrStage)) {
		return false;
	}
	auto s = *it;
	g_pending.erase(it);
	const Mode mode = GetMode();
	if (CompositeRouteWanted() && s->stage != 5 && !Calibrating()) {
		// The game post-processes at render size. Leave an exposed, jittered scene
		// there and do temporal reconstruction once, at the final scene/UI composite.
		// This avoids reconstructing 4K and then shrinking it through the game's TAA target.
		const auto& c = s->res[kColor].t;
		const auto& o = s->res[kOutput].t;
		const uint32_t w = s->Field<uint32_t>(0x6f8), h = s->Field<uint32_t>(0x6fc);
		// (Only while HLX can take the frame at the composite: a stopped or failed helper gives the title its TAA back, and so
		// does a render size other than the preset's, which the composite would refuse: a startup patch that did not apply.)
		// Two written levels (Scale with the Cinematic switch): follow the one the title renders at now. A mode switch flips
		// the route once; the helper restarts at the new size (its textures and network are sized for it), meanwhile the
		// title keeps its TAA.
		if (const auto& rr = RrCompositeLevels(); rr.first > 0 && rr.second > 0 && rr.first != rr.second) {
			const int seen = LevelOfSize(static_cast<int>(w), static_cast<int>(h));
			int       cur  = g_rr_level.load(std::memory_order_acquire);
			if ((seen == rr.first || seen == rr.second) && seen != cur && g_rr_level.compare_exchange_strong(cur, seen)) {
				g_level  = seen;
				g_preset = PresetOfLevel(seen);
				if (g_dev.state.load(std::memory_order_acquire) == 2 && g_hlx >= 0) RequestHlxStop();
				LogJson("{\"event\":\"rr_composite_follow\",\"from\":%d,\"to\":%d,\"render\":[%u,%u]}", cur, seen, w, h);
			}
		}
		// A live render size (the Render resolution row changed with the title running, a startup render preset plan):
		// followed too, once the title has rendered 30 frames in a row at a size of the grid that is not above the
		// upscaler's target. The helper restarts at that size, meanwhile the title keeps its TAA. Before 2026-12-20 the
		// route waited for the preset's size without end and without a word (gaps.md G80).
		// KYTY_UPSCALER_LIVE_FOLLOW=0 turns it off. Bounded: one restart per change that held for 30 frames.
		else if (static const bool follow = [] {
			         const char* v = std::getenv("KYTY_UPSCALER_LIVE_FOLLOW");
			         return v == nullptr || !(v[0] == '0' && v[1] == '\0');
		         }();
		         follow && Prof().taa_startup_presets && RuntimeVerified()) {
			static int      cand = -1;
			static unsigned held = 0;
			const int       seen = LevelOfSize(static_cast<int>(w), static_cast<int>(h));
			const int       cur  = g_level.load();
			const int       top  = (2160 - TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load())) / 72;
			if (seen > 0 && seen >= top && seen != cur && w == o.Width5() + 1u && h == o.Height5() + 1u) {
				held = seen == cand ? held + 1u : 1u;
				cand = seen;
				if (held >= 30u) {
					g_level  = seen;
					g_preset = PresetOfLevel(seen);
					if (g_dev.state.load(std::memory_order_acquire) == 2 && g_hlx >= 0) RequestHlxStop();
					LogJson("{\"event\":\"composite_follow_live\",\"from\":%d,\"to\":%d,\"render\":[%u,%u]}", cur, seen, w, h);
					cand = -1;
					held = 0;
				}
			} else {
				cand = -1;
				held = 0;
			}
		}
		const auto level = LevelSize(g_level.load());
		if (w != o.Width5() + 1u || h != o.Height5() + 1u || w != level.first || h != level.second || !RuntimeVerified() ||
		    !g_hlx_healthy.load() || g_hlx_retire.load() || !DeviceReady(*s)) {
			static std::atomic<unsigned> told {0};
			if (RuntimeVerified() && (w != level.first || h != level.second) && told.fetch_add(1) < 3) {
				LogJson("{\"event\":\"composite_route_waits\",\"why\":\"render size is not the preset's\",\"render\":[%u,%u],\"preset\":[%u,%u]}", w, h,
				        level.first, level.second);
			}
			// Said on screen once it has lasted two seconds' worth of frames (a followed change restarts within one).
			static unsigned waited = 0;
			if (RuntimeVerified() && (w != level.first || h != level.second)) {
				if (++waited == 120u) {
					ImagePipeline::ReportFallback("upscaler", UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())), "the game's TAA",
					                              "the game renders " + std::to_string(w) + "x" + std::to_string(h) + ", a size the upscaler cannot take");
				}
			} else {
				waited = 0;
			}
			return false;
		}
		if (Ppsa38500TemporalWanted()) {
			// (KYTY_PPSA38500_TEMPORAL, David's 68c0ce0f5) Only with same-frame guide copies on the graphics ring, into regions whose
			// formats are this frame's: otherwise the title's TAA runs.
			if (compute_ring || !EarlyGuidesWanted() || !s->res[kDepth].present || !s->res[kMotion].present) return false;
			for (unsigned i: {kColor, kDepth, kMotion}) {
				const auto& r = g_dev.region[i];
				if (!r.bytes || r.w < w || r.h < h || r.format != static_cast<uint32_t>(s->res[i].t.Format())) return false;
			}
		}
		const uint32_t slot = static_cast<uint32_t>(s->id % kSlots);
		const uint64_t tab = kPassthroughTables + slot * 128u;
		static_assert(kPassthroughTables + kSlots * 128u <= kControlSize);
		WriteCopyTable(tab, c, o);
		const float exposure = s->Field<float>(0x72c);
		uint32_t bits = 0;
		std::memcpy(&bits, &exposure, sizeof(bits));
		*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + tab + 64) = bits;
		g_composite_armed = s->id; // (this frame's composite reconstructs with exactly these inputs)
		// Early guides: depth and motion vectors are copied here, where the title's TAA reads them. By the final composite
		// The open-world title has reused their memory for other targets; the composite points HLX and frame generation at these copies.
		std::vector<uint32_t> early;
		g_early_guides = 0;
		g_early_mask   = 0;
		if (EarlyGuidesWanted() && s->res[kDepth].present && s->res[kMotion].present && g_dev.region[kDepth].bytes != 0 &&
		    g_dev.region[kMotion].bytes != 0) {
			unsigned k = 0;
			for (unsigned i: {kDepth, kMotion}) {
				const uint64_t et   = kEarlyTables + (slot * 2u + k++) * 64u;
				if (i == kMotion) {
					EmitMotionInput(early, *s, slot, et, std::min(w, g_dev.region[i].w), std::min(h, g_dev.region[i].h), compute_ring);
					continue;
				}
				const uint64_t code = i == kDepth && Prof().taa_depth_linear ? kCodeCopy1Rz : CopyCode(g_dev.region[i].format);
				WriteCopyTable(et, s->res[i].t, g_dev.hlx[i]);
				EmitDispatch(early, code, et, g_dev.region[i], std::min(w, g_dev.region[i].w), std::min(h, g_dev.region[i].h), compute_ring);
			}
			g_early_guides = s->id;
			// These copies write the helper's images without a gate: its stop counts them (its second starts again; with
			// KYTY_HLX_DEFER_FREE the translator marks their end).
			out->early_copies = s->id;
			g_hlx_last_release.store(MonoSec());
			// (KYTY_PPSA38500_TEMPORAL) The title's reactive mask, read and checked in TaaCapture, into HLX's reactive region now:
			// by the composite the title has reused its memory too. Its own table per slot (kEarlyMaskTables).
			const auto& mr = g_dev.region[kReactive];
			if (Ppsa38500TemporalWanted() && s->res[kReactive].present && mr.bytes != 0 && mr.format == 1u && w <= mr.w && h <= mr.h) {
				const uint64_t et = kEarlyMaskTables + slot * 64u;
				WriteCopyTable(et, s->res[kReactive].t, g_dev.hlx[kReactive]);
				EmitDispatch(early, kCodeCopy1, et, mr, w, h, compute_ring);
				g_early_mask = s->id;
			}
			static std::atomic<unsigned> told {0};
			if (told.fetch_add(1) < 2) {
				LogJson("{\"event\":\"early_guides\",\"invocation\":%llu,\"render\":[%u,%u]}", static_cast<unsigned long long>(s->id), w, h);
			}
		}
		const bool keep_taa = CompositeKeepsTaa() || s->keep_taa;
		g_composite_kept_taa.store(keep_taa, std::memory_order_relaxed);
		if (keep_taa) { // the title's TAA runs; the composite upscales its result
			if (early.empty()) return false;
			out->id            = 0;
			out->gate          = 0;
			out->skip_dispatch = false;
			out->before        = std::move(early);
			return true;
		}
		out->id = 0; // a GPU-only replacement, no helper or FG boundary here
		out->gate = 0;
		out->skip_dispatch = true;
		out->before = std::move(early);
		Region region {};
		if (const uint32_t rank = GlintRank(); rank != 0) {
			*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + tab + 68) = rank;
			static std::atomic<bool> noted {false};
			if (!noted.exchange(true)) LogJson("{\"event\":\"glint_filter\",\"rank\":%u,\"render\":[%u,%u]}", rank, w, h);
			EmitDispatch(out->before, kCodeGlintTaa, tab, region, w, h, compute_ring, 52);
		} else {
			EmitDispatch(out->before, kCodeCopy4Scale, tab, region, w, h, compute_ring);
		}
		return true;
	}
	// The title's own FSR3 (Mode::Off) inserts nothing unless frame generation wants this frame's guides.
	// (a statically discovered TAA still calibrating: guide and luminance planes only; the title's TAA stays)
	// (KYTY_NATIVE_PSSR=hlx-hdr) A PSSR packet's boundary has no title TAA for RuntimeVerified/Decide: PssrPacket has checked
	// the packet's contract and the helper's layout. No calibration or FSR3 pool on it; frame generation guides only for
	// MAKO FG or fixed FSR 3 FG (PssrFrameGen), from the packet's own depth and motion.
	const bool pssr        = s->stage == kPssrStage;
	const bool calibrating = !pssr && Calibrating();
	const bool fg      = (pssr ? PssrFrameGen() : RuntimeVerified()) && FgGuidesWanted() && FgReady(*s) && g_dev.control.cpu != nullptr;
	// (and, for a resolve with two outputs, until the displayed one is known)
	// (a PSSR packet was let in under an earlier lock, QueuePssrHlx: a stop asked for since then has the images)
	const bool pssr_ok = mode == Mode::Hlx && !g_hlx_retire.load() && g_hlx_healthy.load() && g_dev.state.load(std::memory_order_acquire) == 2;
	const bool upscale = pssr ? pssr_ok
	                     : calibrating || !OutputsDecided() || mode == Mode::Off ? false
	                     : mode == Mode::Hlx                                    ? Decide(*s)
	                                                                            : (DeviceReady(*s) && ActiveWindow());
	if (!upscale && !pssr && PoolBlocksFsr3()) {
		// FSR3's working memory is released (or moving back): its accumulate pass must not run. Nothing is inserted
		// but the pass's removal (and the guide copies when frame generation wants them).
		Decide(*s);
		out->id            = s->id;
		out->gate          = 0;
		out->gate_ref      = 0;
		out->before.clear();
		out->after.clear();
		out->skip_dispatch = true;
		unsigned table = 0;
		if (fg) {
			FgEmit(*s, static_cast<uint32_t>(s->id % kSlots), table, compute_ring, out->before);
		}
		StandIn(*s, static_cast<uint32_t>(s->id % kSlots), table, compute_ring, out->before);
		if (fg) {
			if (s->fg_set >= 0) {
				s->gated          = false;
				g_inflight[s->id] = s;
				StartWorker();
			}
		}
		return true;
	}
	if (!upscale && !fg) {
		return false;
	}
	// Every resource the mode needs must match the staging layout chosen at init (sizes and formats).
	// This frame's extent: the descriptor's own, clipped to the dispatch's render size for render-size inputs.
	const uint32_t rw = s->Field<uint32_t>(0x6f8), rh = s->Field<uint32_t>(0x6fc);
	for (unsigned i = 0; i < kResCount; i++) {
		const auto& t = s->res[i].t;
		uint32_t    w = t.Width5() + 1u, h = t.Height5() + 1u;
		if (i != kOutput && rw != 0 && rh != 0) {
			w = std::min(w, rw);
			h = std::min(h, rh);
		}
		s->dims[i] = {w, h};
	}
	auto fits = [&](unsigned i, bool ignore_extent = false) {
		const auto& r = g_dev.region[i];
		const auto& t = s->res[i].t;
		if (pssr) { // the helper's fixed formats (InitDevice), any 2D view of the title's (HlxContract)
			const uint32_t format = i == kDepth ? 22u : i == kMotion ? 29u : 71u;
			return s->res[i].present && r.bytes != 0 && r.format == format && s->dims[i][0] <= r.w && s->dims[i][1] <= r.h;
		}
		return s->res[i].present && (Prof().taa_mv_reconstruct && i == kMotion ? Plain2DShape(t) : Plain2D(t)) && r.bytes != 0 && (ignore_extent || (s->dims[i][0] <= r.w && s->dims[i][1] <= r.h)) &&
		       (static_cast<uint32_t>(t.Format()) == r.format ||
		        (Prof().taa_raster && i == kMotion && static_cast<uint32_t>(t.Format()) == 71u && r.format == 29u) ||
		        (Prof().taa_mv_reconstruct && i == kMotion && r.format == 29u) || // (EmitMotionInput reconstructs it)
		        // (a table_bicubic_v1 composite's scene, the open-world title's 2_10_10_10: copy4 converts it into the RGBA16F colour region)
		        (s->stage == 5 && i == kColor && Prof().taa_composite_table && r.format == 71u &&
		         static_cast<uint32_t>(t.Format()) == CompositeSceneFormat()));
	};
	static constexpr unsigned kPack[] = {kColor, kDepth, kMotion, kReactive, kComposition, kOutput, kDilatedMotion, kDilatedDepth};
	const uint32_t        slot    = static_cast<uint32_t>(s->id % kSlots);
	out->id                       = s->id;
	out->gate                     = reinterpret_cast<uint64_t>(&g_gates[slot]);
	out->gate_ref                 = static_cast<uint32_t>(s->id);
	out->before.clear();
	out->after.clear();
	out->skip_dispatch = false;
	unsigned table = 0;
	if (fg) {
		FgEmit(*s, slot, table, compute_ring, out->before);
	}
	// Frame generation's guide copies alone: no gate (the title's FSR3 output stays as it is), only the EOP.
	auto guides_only = [&]() {
		if (s->fg_set < 0) {
			return false;
		}
		if (pssr) {
			// (8b5f492d9) No title pass to keep: PssrPacket drops this boundary (its guide copies too) and writes the
			// spatial fallback. The reserved set never completes, so no flip pairs with it.
			int expect = 1;
			g_fg.set[s->fg_set].compare_exchange_strong(expect, 0);
			s->fg_set = -1;
			return false;
		}
		out->gate     = 0;
		out->gate_ref = 0;
		out->after.clear();
		out->skip_dispatch = false;
		s->gated           = false;
		if (s->early_guides) g_hlx_last_release.store(MonoSec()); // (these copies read the helper's images: a stop waits its second again)
		g_inflight[s->id]  = s;
		StartWorker();
		return true;
	};
	if (!upscale) {
		return guides_only();
	}
	if (mode == Mode::Hlx) {
		// The title's inputs straight into HLX's textures, HLX's output straight into the title's output.
		auto synthetic_mask = [&](unsigned i) {
			return (i == kReactive || i == kComposition) && !s->res[i].present && (Prof().taa || pssr) && g_dev.region[i].bytes != 0;
		};
		// KYTY_UPSCALER_FIT: a region that fails on its extent alone asks for a grow (after a few such invocations).
		auto extent_misfit = [&](unsigned i, bool output) {
			if (!pssr && FitOn() && fits(i, true)) {
				const auto& t = s->res[i].t;
				FitMisfit(output, std::max(s->dims[i][0], t.Width5() + 1u), std::max(s->dims[i][1], t.Height5() + 1u), g_dev.region[i].w,
				          g_dev.region[i].h);
			}
		};
		for (unsigned i: {kColor, kDepth, kMotion, kReactive, kComposition}) {
			if (!synthetic_mask(i) && !fits(i)) {
				extent_misfit(i, false);
				return guides_only(); // all or nothing: the title's FSR3 output stays
			}
		}
		// HLX's output at another size than the title's (the output resolution setting): scaled into it.
		const auto& out_r  = g_dev.region[kOutput];
		// A larger allocation is capacity, not an upscale request. HLX dispatches only the active output
		// rectangle when a raster title changes it between scenes.
		const bool  scaled = out_r.w < s->dims[kOutput][0] || out_r.h < s->dims[kOutput][1];
		if (g_fit_out_extent.load() && !fits(kOutput)) { // (KYTY_UPSCALER_FIT: a larger output target is a misfit, not a scale)
			extent_misfit(kOutput, true);
			return guides_only();
		}
		FitFitted();
		// (the PSSR route: the title's output in any 2D view and colour format, PssrBridge::Assess; scale4_a0 stores through
		// its own descriptor, PPSA07631's 11_11_10 among them)
		if (scaled ? !(s->res[kOutput].present && (pssr || Plain2D(s->res[kOutput].t)) && out_r.bytes != 0 && out_r.format == 71 &&
		               (pssr || static_cast<uint32_t>(s->res[kOutput].t.Format()) == 71) && out_r.w < s->dims[kOutput][0] &&
		               out_r.h < s->dims[kOutput][1] && table + 7 <= kTablesPerSlot)
		           : !fits(kOutput)) {
			return guides_only();
		}
		// (KYTY_PSSR_TONEMAP_BRIDGE) Only the 1:1 unpack inverts the compression (QueuePssrHlx takes no output size).
		const bool pssr_tm = pssr && (s->pssr_pack & PssrBridge::kPackTonemap) != 0;
		if (pssr_tm && scaled) {
			return guides_only();
		}
		g_last_render = (s->dims[kColor][0] << 16u) | (s->dims[kColor][1] & 0xffffu);
		g_last_output = (s->dims[kOutput][0] << 16u) | (s->dims[kOutput][1] & 0xffffu);
		for (unsigned i: {kColor, kDepth, kMotion, kReactive, kComposition}) {
			const uint64_t t = kTables + (slot * kTablesPerSlot + table++) * 64u;
			if (!pssr && (i == kDepth || i == kMotion || (i == kReactive && Ppsa38500TemporalWanted() && s->res[i].present)) &&
			    s->res[i].t.Base40() == g_dev.hlx[i].Base40())
				continue; // (early guides; KYTY_PPSA38500_TEMPORAL: and the early mask copy)
			if (synthetic_mask(i)) { // cleared at the colour's extent
				WriteCopyTable(t, g_dev.hlx[i], g_dev.hlx[i]);
				EmitDispatch(out->before, kCodeClear1, t, g_dev.region[i], s->dims[kColor][0], s->dims[kColor][1], compute_ring);
				continue;
			}
			if (pssr && i == kColor && s->pssr_pack != 0 && CopyCode(g_dev.region[i].format) == kCodeCopy4) {
				// (KYTY_PSSR_CB_SIL, KYTY_PSSR_TONEMAP_BRIDGE) pssr_pack.s instead of copy4: the same copy, its mode bits
				// in s4 (the region's pitch, which copy4 does not read). Its own 128-byte table per slot; the slot's
				// table above stays unused.
				const uint64_t pt = kPssrPackTables + slot * 128u;
				WritePssrPackTable(pt, s->res[kColor].t, g_dev.hlx[kColor], s->res[kDepth].t, s->pssr_exposure);
				Region pr = g_dev.region[i];
				pr.pitch  = s->pssr_pack;
				EmitDispatch(out->before, kCodePssrPack, pt, pr, s->dims[i][0], s->dims[i][1], compute_ring, 28);
				if ((s->pssr_pack & PssrBridge::kPackTonemap) != 0) {
					// The exposure this frame is compressed with, for OutputComplete's history reset: pack.s copies the
					// 1x1 image's four components into the slot's 16 bytes (RGBA32F; X is the exposure).
					const uint64_t et = kPssrTmTables + slot * kPssrTmTableBytes + 128u, ev = kPssrExposureSamples + slot * 16u;
					*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + ev) = 0u; // (0 is no exposure: no reset)
					Region er {};
					er.w = er.h = er.pitch = 1;
					er.bpp    = 16;
					er.format = 77;
					WriteTableAt(et, s->pssr_exposure, er, g_dev.control.va + ev);
					EmitDispatch(out->before, kCodePack, et, er, 1, 1, compute_ring);
				}
				continue;
			}
			if (i == kMotion && !pssr) {
				EmitMotionInput(out->before, *s, slot, t, s->dims[i][0], s->dims[i][1], compute_ring);
				continue;
			}
			WriteCopyTable(t, s->res[i].t, g_dev.hlx[i]);
			if (i == kColor && s->stage == 5 && Prof().taa_composite_table && !CompositeKeepsTaaEveryFrame() && !g_composite_kept_taa.load(std::memory_order_relaxed) && DespeckleWanted() &&
			    CopyCode(g_dev.region[i].format) == kCodeCopy4) { // despeckle4 stores four channels, as copy4
				static std::atomic<bool> noted {false};
				const bool glint = DespeckleMode() == 2;
				if (!noted.exchange(true))
					LogJson("{\"event\":\"despeckle\",\"size\":[%u,%u],\"mode\":\"%s\"}", s->dims[i][0], s->dims[i][1], glint ? "glint" : "speck");
				EmitDispatch(out->before, glint ? kCodeDespeckle4G : kCodeDespeckle4, t, g_dev.region[i], s->dims[i][0], s->dims[i][1],
				             compute_ring, glint ? 44 : 40);
				continue;
			}
			const uint64_t code = !pssr && i == kDepth && Prof().taa_depth_linear ? kCodeCopy1Rz : CopyCode(g_dev.region[i].format);
			EmitDispatch(out->before, code, t, g_dev.region[i], s->dims[i][0], s->dims[i][1], compute_ring);
		}
		if (s->stage == 5) {
			// The final composite samples HLX's 4K image directly. No copy back
			// into the render-sized TAA image, and no second spatial upscale.
			out->skip_dispatch = true;
			s->compute_ring   = compute_ring;
			g_inflight[s->id] = s;
			StartWorker();
			PrerecordHint(s->id);
			return true;
		}
		const uint64_t t          = kTables + (slot * kTablesPerSlot + table) * 64u;
		const bool     taa_scaled = !pssr && !scaled && Prof().taa && (Prof().taa_raster || Prof().taa_scale.Valid() || CalibratedExposure());
		table += scaled || taa_scaled ? 2 : 1;
		std::vector<uint32_t> d;
		if (taa_scaled) { // HLX's output x the TAA's exposure (the colour HLX saw is before it), alpha 1
			WriteCopyTable(t, g_dev.hlx[kOutput], s->res[kOutput].t);
			const float f = s->Field<float>(0x72c);
			uint32_t    u = 0;
			std::memcpy(&u, &f, 4);
			*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + t + 64) = u;
			EmitDispatch(d, kCodeCopy4Scale, t, out_r, s->dims[kOutput][0], s->dims[kOutput][1], compute_ring);
		} else if (scaled) {
			WriteScaleTable(t, g_dev.hlx[kOutput], out_r.w, out_r.h, s->res[kOutput].t, s->dims[kOutput][0], s->dims[kOutput][1]);
			EmitDispatch(d, kCodeScale4A0, t, out_r, s->dims[kOutput][0], s->dims[kOutput][1], compute_ring, 64);
		} else if (pssr_tm) { // the inverse of pssr_pack.s's compression, alpha 0 as copy4_a0 (its own table per slot)
			const uint64_t ut = kPssrTmTables + slot * kPssrTmTableBytes;
			WritePssrTmUnpackTable(ut, g_dev.hlx[kOutput], s->res[kOutput].t, s->pssr_exposure);
			EmitDispatch(d, kCodePssrTmUnpackA0, ut, out_r, s->dims[kOutput][0], s->dims[kOutput][1], compute_ring, 16);
		} else {
			WriteCopyTable(t, g_dev.hlx[kOutput], s->res[kOutput].t);
			EmitDispatch(d, kCodeCopy4A0, t, out_r, s->dims[kOutput][0], s->dims[kOutput][1], compute_ring);
		}
		bool history_copied = false;
		if (s->raster_history.present && table < kTablesPerSlot) {
			const uint64_t ht = kTables + (slot * kTablesPerSlot + table++) * 64u;
			WriteCopyTable(ht, g_dev.hlx[kOutput], s->raster_history.t);
			EmitDispatch(d, kCodeCopy4A1, ht, out_r, s->dims[kOutput][0], s->dims[kOutput][1], compute_ring);
			history_copied = true;
		}
		if (history_copied || pssr) {
			// If the helper fails after the draw was replaced, provide a current spatial frame. The next frame
			// resumes the original TAA; its history was kept current by the successful HLX writes above. (A PSSR
			// packet has no title pass underneath at all: a failed frame writes the current colour, never stale output.)
			const uint64_t fallback = kPassthroughTables + slot * 128u;
			WriteScaleTable(fallback, s->res[kColor].t, rw, rh, s->res[kOutput].t, s->dims[kOutput][0], s->dims[kOutput][1]);
			std::vector<uint32_t> spatial;
			EmitDispatch(spatial, kCodeScale4A0, fallback, out_r, s->dims[kOutput][0], s->dims[kOutput][1], compute_ring, 64);
			const uint64_t failed = g_dev.control.va + kFailFlags + slot * 4u;
			*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kFailFlags + slot * 4u) = 1u;
			out->after.insert(out->after.end(), {Pkt3(0x22, 4, compute_ring), static_cast<uint32_t>(failed),
			    static_cast<uint32_t>(failed >> 32u), 0u, static_cast<uint32_t>(spatial.size())});
			out->after.insert(out->after.end(), spatial.begin(), spatial.end());
		}
		const uint64_t flag = g_dev.control.va + kFlags + slot * 4u;
		*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kFlags + slot * 4u) = 0u;
		out->after.push_back(Pkt3(0x22, 4, compute_ring)); // COND_EXEC: skip the unpack unless HLX finished
		out->after.push_back(static_cast<uint32_t>(flag));
		out->after.push_back(static_cast<uint32_t>(flag >> 32u));
		out->after.push_back(0u);
		out->after.push_back(static_cast<uint32_t>(d.size()));
		out->after.insert(out->after.end(), d.begin(), d.end());
		out->skip_dispatch = !pssr && !Prof().taa_raster && SkipWanted();
		if (pssr) { // (its tables and the helper's output stay until the unpack has run: OutputComplete)
			g_pssr_readers[slot] = s->id;
			g_pssr_slot_tm[slot] = pssr_tm;
			out->retire_id       = s->id;
		}
		s->compute_ring   = compute_ring;
		g_inflight[s->id] = s;
		StartWorker();
		if (!pssr) PrerecordHint(s->id);
		return true;
	}
	for (unsigned i: kPack) {
		if ((i == kOutput && mode != Mode::Roundtrip && mode != Mode::Probe) || (i >= kDilatedMotion && mode != Mode::Probe)) {
			continue;
		}
		if (!fits(i)) {
			if (s->id <= 4) {
				LogJson("{\"event\":\"skip_resource\",\"invocation\":%llu,\"name\":\"%s\"}", static_cast<unsigned long long>(s->id), kNames[i]);
			}
			continue;
		}
		const uint64_t t = kTables + (slot * kTablesPerSlot + table++) * 64u;
		WriteTable(t, s->res[i].t, g_dev.region[i]);
		EmitDispatch(out->before, g_dev.region[i].format == 29 ? kCodePackRg : kCodePack, t, g_dev.region[i], s->dims[i][0], s->dims[i][1],
		             compute_ring);
	}
	// Unpack into the game's own output, through its own T#: roundtrip writes back what pack read
	// from it (identity), passthrough writes the jittered colour (same size and format only).
	const unsigned src = (mode == Mode::Roundtrip || mode == Mode::Hlx) ? kOutput : mode == Mode::Passthrough ? kColor : kResCount;
	if (src != kResCount && fits(kOutput) && fits(src) && s->dims[src] == s->dims[kOutput] &&
	    g_dev.region[src].format == g_dev.region[kOutput].format) {
		const uint64_t t = kTables + (slot * kTablesPerSlot + table++) * 64u;
		WriteTable(t, s->res[kOutput].t, g_dev.region[src]);
		std::vector<uint32_t> d;
		EmitDispatch(d, mode == Mode::Hlx ? kCodeUnpackA0 : kCodeUnpack, t, g_dev.region[src], s->dims[kOutput][0], s->dims[kOutput][1],
		             compute_ring);
		const uint64_t flag = g_dev.control.va + kFlags + slot * 4u;
		*reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kFlags + slot * 4u) = 0u;
		(void)0;
		out->after.push_back(Pkt3(0x22, 4, compute_ring)); // COND_EXEC: skip the unpack unless the CPU set the flag
		out->after.push_back(static_cast<uint32_t>(flag));
		out->after.push_back(static_cast<uint32_t>(flag >> 32u));
		out->after.push_back(0u);
		out->after.push_back(static_cast<uint32_t>(d.size()));
		out->after.insert(out->after.end(), d.begin(), d.end());
	}
	g_inflight[s->id] = s;
	StartWorker();
	return true;
}

// ---- PSSR packets on the native path (upscaler/pssrBridge.h, KYTY_NATIVE_PSSR) ------------------------------------
// From dmorazasanchez's KytyPS5-Native-beta: 30ebf8c8f (the note, probe and linear modes) and 68c0ce0f5 (hlx-hdr). His
// image-probe jitter sequence in the log line is not ported (it needs his live-resize guard). The base-console path
// (KYTY_PSSR_BASE=1, loader/pssrUnlock.h) is his d1deec7bd..856cb568a route with the changes described there.
namespace {
PssrBridge::Mode PssrMode() {
	// KYTY_PSSR_BASE=1 without KYTY_NATIVE_PSSR: hlx-hdr (the base-console path exists for it; probe or linear when set).
	static const PssrBridge::Mode m = [] {
		const char* v    = std::getenv("KYTY_NATIVE_PSSR");
		const char* base = std::getenv("KYTY_PSSR_BASE");
		if ((v == nullptr || *v == '\0') && base != nullptr && std::strcmp(base, "1") == 0) return PssrBridge::Mode::HlxHdr;
		return PssrBridge::ParseMode(v);
	}();
	return m;
}
// PPSA38500 01.002.001 or 01.003.001 with its verified TAA profile (the title HlxContract and the helper layout were
// checked on 01.002.001).
bool PssrTitle() {
	static const bool matches = [] {
		std::string id, version;
		return Prof().taa_composite_table && Prof().taa_hash == 0xbe611ec637b50b49ull &&
		       Loader::SystemContentParamSfoGetString("TITLE_ID", &id) && // (its other regions' IDs too: G17)
		       std::strcmp(ImagePipeline::Catalog::CanonicalTitle(id.c_str()), "PPSA38500") == 0 &&
		       Loader::SystemContentParamSfoGetString("APP_VER", &version) && Ppsa38500RouteVersion(version);
	}();
	return matches;
}
// KYTY_NATIVE_PSSR=hlx-hdr on PPSA38500, in Pro mode or on the base-console PSSR path (KYTY_PSSR_BASE, installed by the
// loader before guest entry): the PSSR packets are the upscaler route; the TAA and composite routes stay off for the
// session (decided before any TAA work can be armed). This switch never turns Pro mode on (--trinity does).
// (2026-12-20: a base-console session is the loader's own approval of the executable, PPSA07631 included, which has no
// TAA profile; Pro mode stays PPSA38500 with its verified profile.)
bool PssrSession() {
	return PssrMode() == PssrBridge::Mode::HlxHdr &&
	       (Loader::PssrUnlock::Enabled() || (Loader::SystemContentIsTrinityMode() && PssrTitle()));
}
// MAKO FG on the PSSR route: KYTY_FRAMEGEN=mako with Kyty's own runtime (KYTY_MAKO_FG_RUNTIME=kyty), the only frame
// generation this route takes (the loader refuses the others, pssrUnlockInstall.h). Its guides are the PSSR packet's
// same-frame depth and motion (TakeBoundaryLocked), its HUD-less frame the display after the title's final pass (the
// profile's composite hashes, FgHudlessShaderMatch, as on the TAA route). After David's 8b5f492d9, which does this for FSR 3 2x; MAKO needs no camera (makoFlow.comp
// uses depth only to order surfaces), so the projection match his guides wait for is not needed here.
bool PssrMakoFg() {
	return IsMako(static_cast<FrameGenMode>(g_framegen.load(std::memory_order_relaxed))) &&
	       Libs::Graphics::MakoFrameGen::LocalSelected() && PssrSession();
}
// FSR 3 FG on the PSSR route (KYTY_FRAMEGEN=fsr3, fsr3_dynamic, or auto once it starts): the same guides and
// HUD-less frame as PssrMakoFg, its camera planes from the packet's depth_range (FgEmit). After David's 8b5f492d9
// (KYTY_PSSR_FRAMEGEN on his PSSR install route, fixed 2x only).
bool PssrFrameGen() {
	const int m = g_framegen.load(std::memory_order_relaxed);
	return PssrMakoFg() || ((m == static_cast<int>(FrameGenMode::Fsr3) || m == static_cast<int>(FrameGenMode::Fsr3Dynamic)) && PssrSession());
}
// (KYTY_FRAMEGEN=auto on the PSSR route) Packets handed to the upscaler: the real frames FgWhenSlow counts there (the
// TAA self-check that starts it on the TAA route never runs on this route).
std::atomic<int> g_pssr_frames {0};
// KYTY_PSSR_CB_SIL=1 (default off; David's c4afec49e has it on for PPSA38500): the route's colour copy repairs PPSA38500's
// 960x1080 checkerboard direct-sun shadows where a horizontal {2k, 2k+1} pair straddles a depth silhouette (pssr_pack.s
// bit 0). Where the pair's partner lies on a much farther surface (reversed Z: under half the centre's depth), the
// three same-surface neighbours (above, below, the other side) agree on depth within 5 % and the centre is more than
// 30 % darker than each of them, the centre takes the mean of the pixels above and below. Every other pixel is copied
// as copy4 does. Only on this route (PssrSession: Pro mode or KYTY_PSSR_BASE), whichever upscaler the settings choose.
bool PssrCbSilWanted() {
	static const bool on = PssrBridge::SwitchOn(std::getenv("KYTY_PSSR_CB_SIL"));
	return on;
}
// KYTY_PSSR_TONEMAP_BRIDGE=1 (default off; David's c4afec49e has it on): with HLX DLSS (KYTY_UPSCALER=hlx_dlss_e) only,
// the route's colour copy compresses the exposed linear HDR colour with y = sqrt(u / (1 + u)), u = colour x the
// packet's 1x1 exposure image (pssr_pack.s bit 1), DLSS runs in SDR mode (PssrBridge::HlxFlags without kHdr), and the
// unpack inverts it exactly (pssr_tm_unpack_a0.s). Against white speckles on thin bright edges (wires against the sky)
// that DLSS leaves with unexposed linear HDR input. An exposure jump of more than 6x either way between two bridged
// frames restarts the history (OutputComplete). With HLX FSR 4 or FSR 3.1 (Kyty), or a packet without a usable exposure
// image (PssrBridge::BridgeExposure), nothing changes.
bool PssrTonemapBridgeWanted() {
	static const bool on = PssrBridge::SwitchOn(std::getenv("KYTY_PSSR_TONEMAP_BRIDGE"));
	return on;
}
std::atomic<bool> g_pssr_reverse_depth {true}; // the last queued packet's kReverseDepth (FgDepthFlags)
struct PssrState {
	std::mutex          m;
	PssrBridge::LogGate gate;
	bool                ready = false; // the control buffer exists (PreparePssr)
	Temporal::History   history;       // the last packet handed to the helper
	uint32_t            context_generation = 0;
	uint64_t            seen = 0, linear = 0, refused = 0, hlx = 0, table = 0;
	float               projection[16] {}; // (KYTY_PSSR_FG_LIVE_FOV) the scene pass's projection, until the next packet
	bool                projection_valid = false;
	uint64_t            projection_matched = 0, projection_missed = 0;
};
PssrState g_pssr;
// KYTY_PSSR_FG_LIVE_FOV (on by default since 2026-12-18; unset, empty or 1: on; any other value, 0 included: off, and
// the log says so once): FSR 3 FG on the PSSR route takes its vertical FOV from the scene's live projection instead of
// the profile's placeholder (PPSA38500 has none: 1.0 rad), when that projection matches the packet
// (PssrBridge::MatchProjection: depth_range = its near/far, the packet's jitter = its offsets); a frame without a match
// keeps the placeholder. After David's 1c53e545a / 8b5f492d9 (ObservePssrPass). Read once.
bool PssrLiveFovWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_PSSR_FG_LIVE_FOV");
		const bool on = e == nullptr || *e == '\0' || std::strcmp(e, "1") == 0;
		if (!on) {
			LogJson("{\"event\":\"pssr_live_fov\",\"on\":0,\"why\":\"KYTY_PSSR_FG_LIVE_FOV set: off, FSR 3.1.4 FG takes the "
			        "profile's field of view\"}");
		}
		return on;
	}();
	const int m = g_framegen.load(std::memory_order_relaxed);
	return v && (m == static_cast<int>(FrameGenMode::Fsr3) || m == static_cast<int>(FrameGenMode::Fsr3Dynamic)) && PssrSession();
}
// PPSA38500 01.002.001, PSSR route: the scene compute pass whose descriptor table (user data 2-3) holds at +0xd0 a pointer
// to a constant block with this frame's projection at dwords 16..31 (David's capture, 1c53e545a).
constexpr uint64_t kPssrSceneCsHash = 0x9de67a7435960e6aull;
// A descriptor's shape for the log: no address (only whether it is present), nothing read from guest memory.
std::string PssrDescribe(const uint32_t (&words)[8]) {
	const auto t = PssrBridge::Tex(words);
	if (t.IsNull()) return "null";
	char b[192];
	std::snprintf(b, sizeof(b), "{\"fmt\":%u,\"size\":[%u,%u],\"tile\":%u,\"type\":%u,\"levels\":[%u,%u],\"meta\":%u,\"dst\":%u}",
	              static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u, static_cast<unsigned>(t.TileMode()),
	              static_cast<unsigned>(t.Type()), static_cast<unsigned>(t.BaseLevel()), static_cast<unsigned>(t.LastLevel()),
	              t.MetaCompress() ? 1u : 0u, t.DstSelXYZW());
	return b;
}
// The shader key of a PSSR boundary in g_pending (TakeBoundary looks a snapshot up by packet and shader).
constexpr uint64_t kPssrShaderKey = ~0ull;
// (hlx-hdr) The packet as a helper frame, queued for TakeBoundary. Called with g_pssr.m and g_mutex held. nullptr: queued;
// else why not (the caller writes the spatial output instead).
const char* QueuePssrHlx(uint64_t seq, uint64_t packet, uint64_t id, const Libs::Graphics::Pssr::Request& r,
                         const Libs::Graphics::Pssr::Extension& e, bool* reset_out, Temporal::History* next_out) {
	if (GetMode() != Mode::Hlx) return "own"; // (the game's own upscaler chosen)
	if (g_framegen.load() != static_cast<int>(FrameGenMode::Off) && !PssrFrameGen())
		return "settings"; // (an output height: InitDevice lays HLX's output out at it, scale4_a0 stretches it)
	g_pssr_reverse_depth.store((r.flags & Libs::Graphics::Pssr::kReverseDepth) != 0, std::memory_order_relaxed);
	if (!g_hlx_healthy.load() || g_hlx_retire.load() || g_dev.state.load() < 0) return "unavailable";
	if (g_dev.state.load() == 0) { // (the helper starts only with room for it)
		const auto mem  = ReadMemState(true);
		const long need = HlxNeedMiB(0) + 256;
		if (mem.gpu < 0 || mem.gpu_limit <= 0 || mem.available < need || !GpuRoomFor(mem, need)) return "memory";
	}
	auto s        = std::make_shared<Snapshot>();
	s->id         = id;
	s->source_id  = e.dispatch_id != 0 ? e.dispatch_id : seq; // (libPsml's dispatch serial on the base-console path)
	s->packet     = packet;
	s->shader     = kPssrShaderKey;
	s->stage      = kPssrStage;
	const bool dlss    = g_upscaler.load() == static_cast<int>(UpscalerKind::HlxDlss);
	const bool tonemap = PssrTonemapBridgeWanted() && dlss && PssrBridge::BridgeExposure(r);
	if (PssrTonemapBridgeWanted() && !tonemap) { // (asked for but not taken: once a run, with why)
		static std::atomic<bool> told_off {false};
		if (!told_off.exchange(true)) {
			LogJson("{\"event\":\"pssr_tonemap_bridge\",\"active\":0,\"reason\":\"%s\",\"exposure\":%s}", dlss ? "exposure" : "upscaler",
			        PssrDescribe(r.exposure).c_str());
		}
	}
	s->pssr_flags = PssrBridge::HlxFlags(r, false, tonemap) | (PssrBridge::InfiniteFar(e) ? Temporal::kInfinite : 0u);
	s->pssr_pack  = PssrBridge::PackMode(PssrCbSilWanted(), tonemap);
	if (tonemap) s->pssr_exposure = PssrBridge::Tex(r.exposure);
	static std::atomic<int> told_pack {-1}; // (the mode in the log: at the first packet and when it changes)
	if (told_pack.exchange(static_cast<int>(s->pssr_pack)) != static_cast<int>(s->pssr_pack)) {
		LogJson("{\"event\":\"pssr_pack\",\"cb_sil\":%d,\"tonemap_bridge\":%d,\"flags\":%u}", (s->pssr_pack & PssrBridge::kPackCbSil) ? 1 : 0,
		        (s->pssr_pack & PssrBridge::kPackTonemap) ? 1 : 0, s->pssr_flags);
	}
	s->res[kColor]  = {0, PssrBridge::Tex(r.input), true};
	s->res[kDepth]  = {0, PssrBridge::Tex(r.depth), true};
	s->res[kMotion] = {0, PssrBridge::Tex(r.motion), true};
	s->res[kOutput] = {0, PssrBridge::Tex(r.output), true};
	const Temporal::History next {seq, r.context, r.width, r.height, MonoSec()};
	const bool reset = g_pssr.history.Reset(next, (r.flags & Libs::Graphics::Pssr::kReset) != 0 ||
	                                                  e.context_generation != g_pssr.context_generation);
	SetField<float>(*s, 0x6e8, r.jitter[0]);
	SetField<float>(*s, 0x6ec, r.jitter[1]);
	SetField<float>(*s, 0x6f0, r.motion_scale[0]);
	SetField<float>(*s, 0x6f4, r.motion_scale[1]);
	SetField<uint32_t>(*s, 0x6f8, r.width);
	SetField<uint32_t>(*s, 0x6fc, r.height);
	SetField<uint32_t>(*s, 0x700, e.context_width);
	SetField<uint32_t>(*s, 0x704, e.context_height);
	SetField<float>(*s, 0x710, g_pssr.history.FrameMs(next.time));
	SetField<float>(*s, 0x714, r.pre_exposure);
	SetField<uint8_t>(*s, 0x718, reset ? 1 : 0);
	// The Request carries no projection planes, and depth_range is not known to be metres: the profile's values, in the
	// reversed order of the inverted-depth flag.
	SetField<float>(*s, 0x71c, Prof().taa_far);
	SetField<float>(*s, 0x720, Prof().taa_near);
	if (PssrBridge::InfiniteFar(e) && (r.flags & Libs::Graphics::Pssr::kReverseDepth) != 0) {
		// (FidelityFX's inverted infinite depth: camera near FLT_MAX, far the near plane; the title's own units)
		SetField<float>(*s, 0x71c, std::numeric_limits<float>::max());
		SetField<float>(*s, 0x720, e.depth_range[0]);
	}
	if ((e.present & Libs::Graphics::Pssr::kHasDepthRange) != 0 && (r.flags & Libs::Graphics::Pssr::kReverseDepth) != 0 &&
	    Libs::Graphics::Pssr::Finite2(e.depth_range)) {
		s->pssr_range[0] = e.depth_range[0]; // (frame generation only; the upscaler keeps the profile's planes)
		s->pssr_range[1] = e.depth_range[1];
	}
	if (g_pssr.projection_valid && PssrLiveFovWanted()) {
		Temporal::CameraPlanes camera;
		const bool matched = PssrBridge::MatchProjection(r, e, g_pssr.projection, &camera);
		if (matched) s->pssr_fov = camera.fov_y;
		const uint64_t n = matched ? ++g_pssr.projection_matched : ++g_pssr.projection_missed;
		if (n <= 2 || (g_pssr.projection_matched + g_pssr.projection_missed) % 1800 == 0) {
			LogJson("{\"event\":\"pssr_live_fov\",\"matched\":%d,\"fov\":%.6g,\"near\":%.6g,\"far\":%.6g,\"matches\":%llu,\"misses\":%llu}",
			        matched ? 1 : 0, camera.fov_y, camera.near_plane, camera.far_plane,
			        static_cast<unsigned long long>(g_pssr.projection_matched), static_cast<unsigned long long>(g_pssr.projection_missed));
		}
	}
	g_pssr.projection_valid = false; // (one packet per scene pass)
	SetField<float>(*s, 0x724, Prof().taa_fov);
	SetField<float>(*s, 0x728, 1.0f);
	SetField<float>(*s, 0x72c, 1.0f);
	if (!DeviceReady(*s)) return "starting";
	// A helper laid out for another size or other flags goes; the next one is laid out for these packets.
	// (DynamicInputs: the regions hold any size up to theirs; a larger one lays out again, at the new largest size)
	const bool dyn       = Loader::PssrUnlock::DynamicInputs();
	const bool size_fits = dyn ? r.width <= g_dev.region[kColor].w && r.height <= g_dev.region[kColor].h
	                           : g_dev.region[kColor].w == r.width && g_dev.region[kColor].h == r.height;
	if (g_hlx < 0 || g_layout_flags.load() != s->pssr_flags || !size_fits ||
	    g_pssr_layout_out_w.load() != e.context_width || g_pssr_layout_out_h.load() != e.context_height) {
		RequestHlxStop();
		g_hlx_reset.store(true);
		return "layout";
	}
	g_pending.push_back(std::move(s));
	*reset_out = reset;
	*next_out  = next;
	return nullptr;
}
} // namespace

// (KYTY_PSSR_FG_LIVE_FOV) A compute dispatch on the gfx ring: the scene pass's projection, kept for the next packet.
// Shader hashes are cached per thread (bounded: cleared past 4096 addresses).
void PssrObserveDispatch(uint64_t shader, uint64_t table) {
	if (shader == 0 || table < 0x10000 || !PssrLiveFovWanted()) return;
	thread_local std::unordered_map<uint64_t, bool> scene;
	auto it = scene.find(shader);
	if (it == scene.end()) {
		const uint64_t hash = CodeHash64(shader);
		if (hash == 0) return;
		if (scene.size() >= 4096) scene.clear();
		it = scene.emplace(shader, hash == kPssrSceneCsHash).first;
	}
	if (!it->second) return;
	uint64_t base = 0;
	float    projection[16] {};
	if (TryRead(table + 0xd0, &base, 8) != 8 || base < 0x10000 || base > 0x7fffffffff80ull ||
	    TryRead(base + 64, projection, sizeof(projection)) != sizeof(projection))
		return;
	std::lock_guard lock(g_pssr.m);
	std::memcpy(g_pssr.projection, projection, sizeof(projection));
	g_pssr.projection_valid = true;
}

void PreparePssr() {
	// The control buffer, here and not on the translation thread (a KFD allocation there can wait behind its own GPU work).
	const auto mode = PssrMode();
	if (mode == PssrBridge::Mode::Linear || mode == PssrBridge::Mode::HlxHdr) {
		std::lock_guard lock(g_pssr.m);
		g_pssr.ready = EnsureControl();
	}
}

bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier,
                Boundary* out) {
	namespace Pssr = Libs::Graphics::Pssr;
	const PssrBridge::Mode mode = PssrMode();
	Pssr::Request          r {};
	Pssr::Extension        e {};
	bool                   has_ext = false;
	const bool             parsed  = Pssr::ParsePacket(body, count, &r, &e, &has_ext);
	PssrBridge::Limits lim;
	if (Loader::PssrUnlock::DynamicInputs()) { // (the title's own dynamic resolution: up to the output, PssrRegionSize)
		lim.max_render_w = lim.max_output_w;
		lim.max_render_h = lim.max_output_h;
	}
	const PssrBridge::Verdict v    = PssrBridge::Assess(parsed, r, has_ext ? &e : nullptr, compute_ring, cond_exec, barrier, lim,
	                                                         Loader::PssrUnlock::Enabled());
	const bool                temporal = mode == PssrBridge::Mode::HlxHdr;
	std::lock_guard lock(g_pssr.m);
	const uint64_t  seq = ++g_pssr.seen;
	if (mode == PssrBridge::Mode::Off) {
		if (seq == 1) {
			LogJson("{\"event\":\"pssr_packet\",\"mode\":\"off\",\"seq\":1,\"action\":\"none\",\"note\":\"output not written natively\"}");
		}
		return false;
	}
	const char* reason = v.LinearReady() ? "probe" : "unsafe";
	bool        hlx = false, linear = false;
	if (v.LinearReady() && (mode == PssrBridge::Mode::Linear || temporal)) {
		uint64_t t = 0;
		if (!g_pssr.ready) {
			reason = "no_control";
		} else if (temporal && PssrSession()) {
			EnsureTaaSettings(); // (the upscaler the settings choose)
			uint64_t          id    = 0;
			bool              reset = false, queued = false;
			Temporal::History next {};
			{
				std::lock_guard g(g_mutex);
				const uint32_t slot = static_cast<uint32_t>((g_sequence + 1) % kSlots);
				if (g_pssr_readers[slot] != 0 || g_pssr_spatial[slot] != 0) {
					reason = "busy";
				} else {
					id     = ++g_sequence;
					reason = PssrBridge::HlxContract(r, e, v) ? QueuePssrHlx(seq, packet, id, r, e, &reset, &next) : "contract";
					queued = reason == nullptr;
				}
			}
			if (queued) {
				hlx = TakeBoundary(packet, kPssrShaderKey, compute_ring, out);
				if (hlx) {
					g_pssr.history            = next;
					g_pssr.context_generation = e.context_generation;
					g_pssr.hlx++;
					if (g_pssr_frames.fetch_add(1) == 0 && g_fg_when_slow.load()) {
						if (const int fg = g_auto_framegen.exchange(0); fg != 0) {
							std::thread([fg] { FgWhenSlow(fg, g_pssr_frames); }).detach();
						}
					}
				} else {
					reason = g_hlx_retire.load() || !g_hlx_healthy.load() || g_dev.state.load() != 2 ? "unavailable" : "pack"; // (a stop asked for since it was let in)
				}
			}
			if (id != 0 && !hlx) { // the spatial write in this boundary's slot, held until its retire point
				std::lock_guard g(g_mutex);
				const uint32_t slot = static_cast<uint32_t>(id % kSlots);
				t                   = kTables + slot * kTablesPerSlot * 64u;
				*out                = Boundary {};
				g_pssr_spatial[slot] = out->retire_id = id;
			}
		} else if (!temporal) {
			*out   = Boundary {};
			t      = kPssrTables + (g_pssr.table++ % kPssrTableCount) * 128u;
			reason = "requested";
		} else {
			reason = "session"; // (hlx-hdr outside a PPSA38500 Pro-mode session: nothing is written)
		}
		if (t != 0) {
			const auto     color = PssrBridge::Tex(r.input), output = PssrBridge::Tex(r.output);
			const uint32_t ow = output.Width5() + 1u, oh = output.Height5() + 1u;
			WriteScaleTable(t, color, r.width, r.height, output, ow, oh);
			EmitDispatch(out->before, kCodeScale4A0, t, Region {}, ow, oh, compute_ring, 64);
			g_pssr.linear++;
			linear = true;
		}
		// (FallbackTick: HLX asked and the spatial path writing frame after frame is said, with the reason)
		// Reported from here, the frame thread (as frame generation reports its own): FallbackTick runs from the
		// overlay's frame only, so not during direct flips with no overlay showing (gaps.md G95).
		static bool told = false; // (this thread only)
		if (hlx) {
			g_pssr_spatial_since_ms.store(0);
			if (told) ImagePipeline::ClearFallback("upscaler");
			told = false;
		} else if (linear && std::strcmp(reason, "requested") != 0) {
			g_pssr_spatial_reason.store(reason);
			int64_t none = 0;
			g_pssr_spatial_since_ms.compare_exchange_strong(none, std::max<int64_t>(1, static_cast<int64_t>(MonoSec() * 1e3)));
			if (const char* w = PssrSpatialWhy(); w != nullptr) { // (the same text again: no line, ReportFallback)
				ImagePipeline::ReportFallback("upscaler", UpscalerName(static_cast<UpscalerKind>(g_upscaler.load())),
				                              "Kyty's spatial upscale (bicubic)", w);
				told = true;
			}
		}
	}
	if (!hlx && !linear) {
		g_pssr.refused++;
	} else if (Picture::LedgerRecords()) {
		const uint64_t output = PssrBridge::Tex(r.output).Base40(); // (it may be a display buffer itself; any other address is ignored)
		Picture::LedgerShadow().Write(output, output + 1);
	}
	const uint64_t action = hlx ? 2 : linear ? 1 : 0;
	if (g_pssr.gate.Take(PssrBridge::Kind(r, has_ext ? &e : nullptr, v) ^ (action << 62u))) {
		LogJson("{\"event\":\"pssr_packet\",\"mode\":\"%s\",\"seq\":%llu,\"version\":%d,\"source\":%u,\"ring\":\"%s\",\"render\":[%u,%u],"
		        "\"rect\":[%u,%u],\"flags\":%u,\"title_flags\":%u,\"present\":%u,\"issues\":%u,\"jitter\":[%.5f,%.5f],"
		        "\"motion_scale\":[%.5g,%.5g],\"pre_exposure\":%.6g,\"depth_range\":[%.6g,%.6g],\"motion_offset\":[%.5g,%.5g],"
		        "\"motion_gamma\":%.5g,\"sharpness\":%.5g,\"particle_bits\":%u,\"encoding\":%u,\"color_space\":%u,\"context\":[%u,%u],"
		        "\"context_generation\":%u,\"output\":%s,\"color\":%s,\"depth\":%s,\"motion\":%s,\"exposure\":%s,\"previous_depth\":%s,"
		        "\"particle_mask\":%s,\"linear_refusals\":%u,\"temporal_refusals\":%u,\"hlx_contract\":%d,\"action\":\"%s\",\"reason\":\"%s\","
		        "\"counts\":{\"hlx\":%llu,\"linear\":%llu,\"refused\":%llu}}",
		        PssrBridge::ModeName(mode), static_cast<unsigned long long>(seq), has_ext ? 2 : 1, e.source, compute_ring ? "compute" : "gfx",
		        r.width, r.height, r.x, r.y, r.flags, e.title_flags, e.present, e.issues, r.jitter[0], r.jitter[1], r.motion_scale[0],
		        r.motion_scale[1], r.pre_exposure, e.depth_range[0], e.depth_range[1], e.motion_offset[0], e.motion_offset[1],
		        e.motion_gamma, e.sharpness, e.particle_bits, e.encoding, e.color_space, e.context_width, e.context_height,
		        e.context_generation, PssrDescribe(r.output).c_str(), PssrDescribe(r.input).c_str(), PssrDescribe(r.depth).c_str(),
		        PssrDescribe(r.motion).c_str(), PssrDescribe(r.exposure).c_str(), PssrDescribe(e.previous_depth).c_str(),
		        PssrDescribe(e.particle_mask).c_str(), v.linear, v.temporal, has_ext && PssrBridge::HlxContract(r, e, v) ? 1 : 0,
		        hlx ? "hlx" : linear ? "linear" : "none", hlx ? "gated" : reason, static_cast<unsigned long long>(g_pssr.hlx),
		        static_cast<unsigned long long>(g_pssr.linear), static_cast<unsigned long long>(g_pssr.refused));
	}
	return hlx || linear;
}

void OutputComplete(uint64_t id, bool reached) {
	std::lock_guard lock(g_mutex);
	auto&           reader  = g_pssr_readers[id % kSlots];
	auto&           spatial = g_pssr_spatial[id % kSlots];
	if (reached && reader == id && g_pssr_slot_tm[id % kSlots] && g_dev.control.cpu != nullptr) {
		// (KYTY_PSSR_TONEMAP_BRIDGE) The exposure this frame was compressed with (TakeBoundary's copy, uncached memory):
		// a jump of more than 6x from the last bridged frame restarts the history at the next helper frame.
		const uint32_t bits = *reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + kPssrExposureSamples + (id % kSlots) * 16u);
		float          now  = 0.0f;
		std::memcpy(&now, &bits, sizeof(now));
		if (PssrBridge::ValidExposure(now)) {
			const float prev     = g_pssr_last_exposure;
			g_pssr_last_exposure = now;
			if (PssrBridge::ExposureJump(prev, now)) {
				g_hlx_reset.store(true);
				if (++g_pssr_exposure_resets <= 16 || g_pssr_exposure_resets % 100 == 0) {
					LogJson("{\"event\":\"pssr_tonemap_bridge_reset\",\"id\":%llu,\"exposure\":[%.6g,%.6g],\"count\":%llu}",
					        static_cast<unsigned long long>(id), prev, now, static_cast<unsigned long long>(g_pssr_exposure_resets));
				}
			}
		}
	}
	if (reached) {
		if (reader == id) reader = 0;
		if (spatial == id) spatial = 0;
	} else {
		// An abandoned tracker (drain, stop): the slot stays taken until the process ends (its tables may still be read),
		// and the next helper frame starts a new history.
		g_hlx_reset.store(true);
	}
}

bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have,
                   Boundary* out, uint64_t* replacement_ud) {
	const TitleProfile& P  = Prof();
	const uint32_t      cu = P.taa_composite_table ? P.taa_composite_ud : 0u; // the user data pair the composite reads through
	if (!CompositeRouteWanted()) return false;
	// Each full-screen pixel shader seen here (key: its shader address word, as CodeHash64 takes it) -> -1 not a
	// composite, 0 the SDR pass, 1 the HDR pass. Bounded: shader addresses change as a title loads and unloads code, so
	// past kMaxShaders entries the map is cleared and each shader is classified again at its next draw (one CodeHash64).
	// A title draws far fewer distinct full-screen shaders (about 200 on PPSA38500).
	constexpr size_t               kMaxShaders = 4096;
	static std::map<uint64_t, int> shaders;
	int variant = -1;
	{
		std::lock_guard lock(g_hl_mutex);
		auto it = shaders.find(ps);
		if (it == shaders.end()) {
			const uint64_t hash = CodeHash64(ps);
			if (hash == 0) return false;
			if (shaders.size() >= kMaxShaders) {
				static bool told = false; // under g_hl_mutex
				if (!told) {
					told = true;
					LogJson("{\"event\":\"composite_shader_cache_cleared\",\"entries\":%zu,\"cap\":%zu}", shaders.size(), kMaxShaders);
				}
				shaders.clear();
			}
			it = shaders.emplace(ps, hash == P.taa_composite_hash ? 0 : P.taa_composite_hash_hdr != 0 && hash == P.taa_composite_hash_hdr ? 1 : -1).first;
		}
		variant = it->second;
	}
	if (variant < 0) return false;
	if (g_composite_seen.exchange(variant) != variant) {
		LogJson("{\"event\":\"composite_variant\",\"pass\":\"%s\",\"scene_format\":%u,\"hlx_flags_for\":%d}", variant == 1 ? "hdr" : "sdr",
		        CompositeSceneFormat(), g_layout_hdr.load());
	}
	// (Matched before HLX runs: its start waits for the first one, DeviceReady, so its colour flags fit the pass.)
	// Only while the helper is up: after a failed frame (g_hlx_healthy), a retire, or the teardown that unmaps its
	// textures, the composite keeps the title's scene. Demon's Souls 2026-12-12 13:46 (FSR 3.1.4 (Kyty) failed for memory
	// at fixed:1080): the composite kept sampling HLX's unmapped output (GPU page faults at its address), then the gfx
	// ring timed out. (After the variant is recorded above: PPSA38500's helper start waits for it.)
	if (!RuntimeVerified() || Calibrating() || g_dev.state.load() != 2 || !g_hlx_healthy.load() || g_hlx_retire.load() || cu + 1u >= 16u ||
	    ((ud_have >> cu) & 3u) != 3u)
		return false;
	if (g_layout_hdr.load() >= 0 && g_layout_hdr.load() != variant) {
		static std::atomic<unsigned> noted {0};
		if (noted.fetch_add(1) < 2) LogJson("{\"event\":\"composite_variant_changed\",\"pass\":\"%s\"}", variant == 1 ? "hdr" : "sdr");
	}
	auto reject = [](const char* why, float a, float b, uint32_t w, uint32_t h) {
		static std::atomic<unsigned> noted {0};
		if (noted.fetch_add(1) < 4) LogJson("{\"event\":\"composite_rejected\",\"why\":\"%s\",\"value\":[%.6g,%.6g],\"scene\":[%u,%u]}", why, a, b, w, h);
		return false;
	};
	ShaderTextureResource scene {};
	uint64_t scene_at = 0;
	const uint64_t root = (static_cast<uint64_t>(ud[cu]) | (static_cast<uint64_t>(ud[cu + 1u]) << 32u)) & 0xffffffffffffull;
	// DeS (scene_ui_bicubic_v1): root -> {globals pointer, UI pointer}, globals[0..3] = source w, h, 1/w, 1/h.
	// The open-world title (table_bicubic_v1): root = a table {scene T#, ..., constants pointer}, constants[0..1] = source w, h.
	uint64_t pointers[2] {};
	uint32_t globals[64] {}, table_words[16] {};
	uint64_t consts_va = 0;
	if (P.taa_composite_table) {
		// One locked read for the table (the scene T# is in it), one for the constants. A frame whose TAA the route already
		// replaced must not lose its HLX frame to a busy lock (it would show the jittered scene): the last good reads
		// stand in, while recent (the scene image and the constants' layout stay; only the dither's slice moves).
		static std::mutex cache_mutex;
		static bool       cache_valid = false;
		static double     cache_time  = 0;
		static ShaderTextureResource cache_scene {};
		static uint64_t   cache_scene_at = 0;
		static uint32_t   cache_table[16] {}, cache_consts[64] {};
		ReadCacheScope    prefetch;
		const uint32_t    tb = P.taa_composite_table_bytes, cb = P.taa_composite_consts_bytes;
		bool ok = prefetch.Add(root, tb) && ResolvePath(ud, ud_have, P.taa_composite_scene, &scene_at) &&
		          TryRead(scene_at, scene.fields, 32) == 32 && TryRead(root, table_words, tb) == tb;
		if (ok) {
			consts_va = (static_cast<uint64_t>(table_words[P.taa_composite_consts_ptr / 4u]) |
			             (static_cast<uint64_t>(table_words[P.taa_composite_consts_ptr / 4u + 1u]) << 32u)) & 0xffffffffffffull;
			ok = consts_va >= 0x10000 && TryRead(consts_va, globals, cb) == cb;
		}
		std::lock_guard lock(cache_mutex);
		if (ok) {
			cache_valid    = true;
			cache_time     = MonoSec();
			cache_scene    = scene;
			cache_scene_at = scene_at;
			std::memcpy(cache_table, table_words, sizeof(cache_table));
			std::memcpy(cache_consts, globals, sizeof(cache_consts));
		} else {
			bool armed = false;
			{
				std::lock_guard g(g_mutex);
				armed = g_composite_armed != 0;
			}
			if (!armed || !cache_valid || MonoSec() - cache_time > 0.5) return false;
			scene    = cache_scene;
			scene_at = cache_scene_at;
			std::memcpy(table_words, cache_table, sizeof(table_words));
			std::memcpy(globals, cache_consts, sizeof(globals));
			g_taa_diag[8].fetch_add(1, std::memory_order_relaxed);
		}
		if (!Plain2D(scene)) return false;
	} else if (!ResolvePath(ud, ud_have, P.taa_composite_scene, &scene_at) || TryRead(scene_at, scene.fields, 32) != 32 || !Plain2D(scene)) {
		return false;
	}
	const uint32_t width = scene.Width5() + 1u, height = scene.Height5() + 1u;
	if (static_cast<uint32_t>(scene.Format()) != CompositeSceneFormat()) {
		return reject("scene format", static_cast<float>(scene.Format()), static_cast<float>(CompositeSceneFormat()), width, height);
	}
	const auto render = LevelSize(g_level.load());
	if (width != render.first || height != render.second) return reject("scene size", static_cast<float>(render.first), static_cast<float>(render.second), width, height);
	if (P.taa_composite_table) {
		// The table's scene T# must be the image this draw samples (the path read above).
		if (std::memcmp(table_words + P.taa_composite_scene_off / 4u, scene.fields, 32) != 0) return reject("scene T# moved", 0, 0, width, height);
	} else if (TryRead(root, pointers, sizeof(pointers)) != sizeof(pointers) ||
	           TryRead(pointers[0] & 0xffffffffffffull, globals, 24 * 4) != 24 * 4) {
		return false;
	}
	float dimensions[2] {};
	std::memcpy(dimensions, globals, sizeof(dimensions));
	if (std::fabs(dimensions[0] - width) > 0.1f || std::fabs(dimensions[1] - height) > 0.1f) return reject("source dimensions", dimensions[0], dimensions[1], width, height);
	Snapshot          frame {};
	Temporal::History temporal_next {};
	{
		std::lock_guard lock(g_mutex);
		if (!g_composite_taa) return false;
		// Only the composite of a frame whose TAA the route replaced: a frame that kept the title's TAA (its capture
		// failed, or the route was not ready) shows the title's own image, never HLX over another frame's inputs.
		// (Every composite kind: scene_ui_bicubic_v1 (Demon's Souls) took this check's way too only for table titles before.)
		if (g_composite_armed == 0 || g_composite_taa->id != g_composite_armed) return false;
		g_composite_armed = 0;
		frame = *g_composite_taa;
		if (g_early_guides != 0 && g_early_guides == g_composite_taa->id) { // the TAA pass's copies, not the reused memory
			frame.res[kDepth].t       = g_dev.hlx[kDepth];
			frame.res[kDepth].handle  = 0;
			frame.res[kMotion].t      = g_dev.hlx[kMotion];
			frame.res[kMotion].handle = 0;
			frame.early_guides        = true;
		}
		if (Ppsa38500TemporalWanted()) {
			// (KYTY_PPSA38500_TEMPORAL) This frame's mask copy, or none (the reactive region is cleared); and no frame whose depth
			// and motion are not this frame's copies.
			if (g_early_mask != 0 && g_early_mask == g_composite_taa->id && frame.res[kReactive].present) {
				frame.res[kReactive].t      = g_dev.hlx[kReactive];
				frame.res[kReactive].handle = 0;
			} else {
				frame.res[kReactive] = {};
			}
			if (!frame.early_guides) return false;
		}
		if (frame.Field<uint32_t>(0x6f8) != width || frame.Field<uint32_t>(0x6fc) != height) return false;
		frame.id = ++g_sequence;
		frame.stage = 5;
		frame.packet = packet;
		frame.shader = ps;
		frame.res[kColor].t = scene;
		frame.res[kColor].handle = scene_at;
		frame.res[kOutput].t = g_dev.hlx[kOutput];
		frame.res[kOutput].handle = 0;
		SetField<uint32_t>(frame, 0x700, g_dev.region[kOutput].w);
		SetField<uint32_t>(frame, 0x704, g_dev.region[kOutput].h);
		SetField<float>(frame, 0x72c, 1.0f); // scene has already passed through exposure/post-processing
		// (the latch, not CompositeKeepsTaa(): with keep_taa_shader_hashes that can turn true after this frame's TAA ran)
		if (CompositeKeepsTaaEveryFrame() || g_composite_kept_taa.load(std::memory_order_relaxed)) { // the title's TAA resolved the jitter already
			SetField<float>(frame, 0x6e8, 0.0f);
			SetField<float>(frame, 0x6ec, 0.0f);
		}
		const double now = MonoSec(), elapsed = g_composite_time == 0 ? 0 : now - g_composite_time;
		SetField<float>(frame, 0x710, elapsed > 0.001 && elapsed < 0.1 ? static_cast<float>(elapsed * 1000) : 16.6667f);
		SetField<uint8_t>(frame, 0x718, elapsed == 0 || elapsed > 0.1 ? 1 : 0);
		if (Ppsa38500TemporalWanted()) {
			// (KYTY_PPSA38500_TEMPORAL, David's 68c0ce0f5) History also restarts when the TAA invocation is not the one after the last
			// frame handed over, or the render level or size changed.
			temporal_next = {frame.source_id, static_cast<uint64_t>(g_level.load() + 1), width, height, now};
			const bool reset = g_temporal_history.Reset(temporal_next, elapsed == 0 || elapsed > 0.1);
			SetField<uint8_t>(frame, 0x718, reset ? 1 : 0);
			g_temporal_resets += reset ? 1 : 0;
			if (CompositeLdr()) {
				// The calibrated guides are reversed device Z. The live camera planes in the helper's flag convention, else
				// the helper's reversed-infinite defaults instead of the profile's forward-Z placeholders. (a195117ee)
				SetField<float>(frame, 0x714, 1.0f);
				const uint32_t flags = g_layout_flags.load(std::memory_order_acquire);
				if (frame.live_camera) {
					float cam_near = 0, cam_far = 0, cam_fov = 0;
					Temporal::ApplyCameraPlanes(frame.camera, flags, &cam_near, &cam_far, &cam_fov);
					SetField<float>(frame, 0x71c, cam_near);
					SetField<float>(frame, 0x720, cam_far);
					SetField<float>(frame, 0x724, cam_fov);
				} else if ((flags & 0x18u) == 0x18u) {
					SetField<float>(frame, 0x71c, 1e30f);
					SetField<float>(frame, 0x720, 0.1f);
				}
			}
			if (++g_temporal_frames == 1 || g_temporal_frames % 1800 == 0) {
				LogJson("{\"event\":\"ppsa38500_temporal\",\"frames\":%llu,\"resets\":%llu,\"mask\":%d,\"live_camera\":%d,\"near\":%.6g,\"far\":%.6g,"
				        "\"fov\":%.6g,\"flags\":\"0x%x\"}",
				        static_cast<unsigned long long>(g_temporal_frames), static_cast<unsigned long long>(g_temporal_resets),
				        frame.res[kReactive].present ? 1 : 0, frame.live_camera ? 1 : 0, frame.Field<float>(0x71c), frame.Field<float>(0x720),
				        frame.Field<float>(0x724), g_layout_flags.load());
			}
		}
		g_composite_time = now;
		g_pending.push_back(std::make_shared<Snapshot>(frame));
	}
	if (!TakeBoundary(packet, ps, false, out)) return false;
	if (out->gate == 0) {
		// Frame generation's guide copies alone (TakeBoundary's guides_only): the helper does not take this frame, so its
		// output is an earlier one's. The draw keeps the title's own table (*replacement_ud stays 0): this frame's scene,
		// without the reconstruction.
		out->reads_images = frame.early_guides;
		static std::atomic<unsigned> noted {0};
		if (const unsigned n = noted.fetch_add(1); n < 3 || n % 600 == 0) {
			LogJson("{\"event\":\"composite_without_job\",\"invocation\":%llu,\"count\":%u}", static_cast<unsigned long long>(frame.id), n + 1);
		}
		return true;
	}
	if (Ppsa38500TemporalWanted()) {
		std::lock_guard lock(g_mutex);
		g_temporal_history = temporal_next; // (handed over: the next frame's reset compares with this one)
	}
	out->reads_later = true;
	const float output_dimensions[4] = {static_cast<float>(g_dev.region[kOutput].w), static_cast<float>(g_dev.region[kOutput].h),
	                                    1.0f / g_dev.region[kOutput].w, 1.0f / g_dev.region[kOutput].h};
	uint32_t bits[4];
	std::memcpy(bits, output_dimensions, sizeof(bits));
	if (P.taa_composite_table) {
		// A private copy of the table (HLX's output as its scene) pointing at a private copy of the constants (the
		// source size = HLX's output size; the output's inverse size, the dither and the rest stay the title's).
		const uint64_t slot_off = kCompositeWideTables + (frame.id % kSlots) * kCompositeWideBytes;
		static_assert(kCompositeWideTables + kSlots * kCompositeWideBytes <= kControlSize);
		auto*          tcopy    = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + slot_off);
		auto*          ccopy    = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + slot_off + 64u);
		const uint64_t cva      = g_dev.control.va + slot_off + 64u;
		for (unsigned i = 0; i < P.taa_composite_consts_bytes / 4u; ++i) ccopy[i] = globals[i];
		ccopy[0] = bits[0];
		ccopy[1] = bits[1];
		for (unsigned i = 0; i < P.taa_composite_table_bytes / 4u; ++i) tcopy[i] = table_words[i];
		for (unsigned i = 0; i < 8; ++i) tcopy[P.taa_composite_scene_off / 4u + i] = g_dev.hlx[kOutput].fields[i];
		tcopy[P.taa_composite_consts_ptr / 4u]      = static_cast<uint32_t>(cva);
		tcopy[P.taa_composite_consts_ptr / 4u + 1u] = static_cast<uint32_t>(cva >> 32u);
		*replacement_ud = g_dev.control.va + slot_off;
	} else {
		// Clone this verified composite's globals. Its cubic source dimensions become
		// 4K, so its normalized scene lookup is 1:1; UI and mirror/crop constants stay.
		const uint64_t table = kCompositeTables + (frame.id % kSlots) * 128u;
		static_assert(kCompositeTables + kSlots * 128u <= kControlSize);
		auto* copy = reinterpret_cast<volatile uint32_t*>(g_dev.control.cpu + table);
		const uint64_t global_address = g_dev.control.va + table + 32u;
		copy[0] = static_cast<uint32_t>(global_address);
		copy[1] = static_cast<uint32_t>(global_address >> 32u);
		copy[2] = static_cast<uint32_t>(pointers[1]);
		copy[3] = static_cast<uint32_t>(pointers[1] >> 32u);
		for (unsigned i = 0; i < 24; ++i) copy[8 + i] = globals[i];
		for (unsigned i = 0; i < 4; ++i) copy[8 + i] = bits[i];
		for (unsigned i = 0; i < 8; ++i) copy[8 + 16 + i] = g_dev.hlx[kOutput].fields[i];
		*replacement_ud = g_dev.control.va + table;
	}
	// This composite's explicit U transform cancels the vertex shader's X
	// reversal. Its displayed scene and guides use the native render orientation.
	// (A display-referred scene, the open-world title's, is already encoded: the HUD-less copy takes it as it is. The HDR
	// scene is scene-referred: there the HUD-less frame comes from the composite replay, FgHdrReplayWanted.)
	if (!CompositeHdr()) EmitHudless(g_dev.hlx[kOutput], frame.id, out->after, false, CompositeLdr());
	static std::atomic<unsigned> logged {0};
	if (logged.fetch_add(1) < 3 || frame.id % 600 == 0) {
		LogJson("{\"event\":\"hlx_composite\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"scene_va\":\"0x%llx\",\"sampled_va\":\"0x%llx\",\"user_data\":%u}",
		        static_cast<unsigned long long>(frame.id), width, height, g_dev.region[kOutput].w, g_dev.region[kOutput].h,
		        static_cast<unsigned long long>(scene.Base40()), static_cast<unsigned long long>(g_dev.hlx[kOutput].Base40()), cu);
	}
	return true;
}
uint32_t CompositeUserData() {
	return Prof().taa_composite_table ? Prof().taa_composite_ud : 0u;
}
bool CompositeDrawCount(uint32_t count) {
	const auto& c = Prof().taa_composite_counts;
	return std::find(c.begin(), c.end(), count) != c.end();
}

FrameGenMode FrameGen() {
	return static_cast<FrameGenMode>(g_framegen.load());
}
// (The same test FgInit uses for the HUD-less slots: hl_bytes is non-zero only for such a profile.)
bool FgHasHudless() {
	return Prof().taa_hl_hash != 0;
}
uint32_t FgDepthFlags() {
	if (PssrFrameGen()) return g_pssr_reverse_depth.load(std::memory_order_relaxed) ? 1u : 0u; // (the packet's: finite)
	const TitleProfile& P = Prof();
	if (P.taa && P.taa_depth_linear) return 3u; // converted to reversed Z, infinite far (copy1_rz.s, fg_guides.s)
	if (uint32_t f = 0; CalibratedHlxFlags(&f)) {
		return ((f & 0x8u) != 0 ? 1u : 0u) | ((f & 0x10u) != 0 ? 2u : 0u);
	}
	if (P.taa && P.taa_hlx_flags != 0) { // FSR upscale flags: 0x8 depth inverted, 0x10 depth infinite
		return ((P.taa_hlx_flags & 0x8u) != 0 ? 1u : 0u) | ((P.taa_hlx_flags & 0x10u) != 0 ? 2u : 0u);
	}
	return 1u; // Yotei's FSR3 context flags 0x49: inverted, finite (YOTEI_FSR3_HOST_INTERFACE_FINDINGS.md)
}
void SetFrameGen(FrameGenMode m) {
	// FSR 3 needs the title's profile. MAKO FG: chosen at start (its own program then has its device semaphore; no
	// profile needed), or Kyty's MAKO runtime with the title's profile, which reads its depth and motion (gaps.md G67:
	// FSR 3 <-> MAKO during play; the presenter frees one before it builds the other).
	namespace MF = Libs::Graphics::MakoFrameGen;
	if (m != FrameGenMode::Off && (IsMako(m) ? !(MF::Selected() || (MF::LocalSelected() && TitleSupported())) : !TitleSupported())) return;
	if (!(Prof().taa_dynamic_framegen_only && m == FrameGenMode::Fsr3)) ImagePipeline::ClearFallback("framegen_cadence"); // (runs as asked)
	if (Prof().taa_dynamic_framegen_only && m == FrameGenMode::Fsr3) {
		m = FrameGenMode::Fsr3Dynamic;
		ImagePipeline::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
		                              "this game's profile takes FSR 3.1.4 FG in the dynamic mode only"); // (G47 C9)
	}
	g_auto_framegen.store(0); // (the menu's choice replaces a pending automatic start)
	g_fg_changes.fetch_add(1);
	const MemState ms     = ReadMemState(m != FrameGenMode::Off);
	const bool     memory = ms.headroom >= 0 && ms.headroom < kFgResumeMiB;
	const bool     paused = m != FrameGenMode::Off && memory;
	g_fg_paused           = paused;
	g_framegen            = static_cast<int>(m);
	if (paused) {
		char why[256];
		std::snprintf(why, sizeof(why), "Frame generation waits for memory: %ld MB free or swappable, %ld MB needed.", ms.headroom, kFgResumeMiB);
		SetFgStatus(why);
	} else {
		SetFgStatus("");
	}
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\",\"paused\":%d,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gpu_mib\":%ld,"
	        "\"gpu_limit_mib\":%ld}",
	        FrameGenName(m), paused ? 1 : 0, ms.available, ms.swappable, ms.stall, ms.gpu, ms.gpu_limit);
}
bool FgMemoryTick() {
	static int        low = 0, high = 0;
	static FrameGenGuard::Wait last_wait = FrameGenGuard::Wait::None;
	static const bool guard = [] {
		const char* v = std::getenv("KYTY_FRAMEGEN_MEMORY_GUARD");
		return v == nullptr || v[0] != '0';
	}();
	if (!guard || FrameGen() == FrameGenMode::Off) {
		low = high = 0;
		last_wait = FrameGenGuard::Wait::None;
		return FgWanted();
	}
	const MemState ms = ReadMemState(true);
	if (ms.headroom < 0) return FgWanted();
	// While HLX starts or changes network (a new helper), frame generation steps aside: its GPU buffers go to the
	// helper, and it comes back once the helper runs and there is room (the user accepts a pause on a switch).
	// (A start that failed, -1, is over: nothing to step aside for until another is chosen.)
	const int  dev_state    = g_dev.state.load();
	const bool hlx_starting = HelperPolicy::Starting(GetMode() == Mode::Hlx, g_hlx_healthy.load(), dev_state, g_hlx_retire.load(), g_hlx_backend.load());
	if (hlx_starting) g_fg_paused = true;
	if (!g_fg_paused.load()) {
		// (Running, its own GPU buffers are already in the total.)
		static int stalled = 0;
		stalled           = ms.stall > kFgStallPause ? stalled + 1 : 0;
		const bool memory = ms.headroom < kFgPauseMiB || stalled >= kFgStallChecks;
		if (memory) { // at once: its buffers stand between a load spike and the OOM killer
			low = high = 0;
			g_fg_paused = true;
			char why[256];
			if (stalled >= kFgStallChecks) {
				std::snprintf(why, sizeof(why), "Frame generation paused: the system is short of memory (%.0f%% of the time waiting). It resumes by itself.",
				              ms.stall);
			} else {
				std::snprintf(why, sizeof(why), "Frame generation paused: %ld MB free or swappable (it resumes by itself above %ld MB).", ms.headroom,
				              kFgResumeMiB);
			}
			SetFgStatus(why);
			LogJson("{\"event\":\"framegen\",\"paused\":1,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gtt_mib\":%ld}", ms.available,
			        ms.swappable, ms.stall, ms.gpu);
		}
	} else {
		const auto wait = FrameGenGuard::ResumeWait(hlx_starting, ms.headroom, ms.stall,
		                                               kFgResumeMiB, kFgStallResume, kFgResumeChecks, high);
		if (wait == FrameGenGuard::Wait::None) {
			low = high = 0;
			g_fg_paused = false;
			SetFgStatus("");
			LogJson("{\"event\":\"framegen\",\"paused\":0,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gtt_mib\":%ld}",
			        ms.available, ms.swappable, ms.stall, ms.gpu);
		} else {
			char why[256];
			const char* code = "stabilizing";
			switch (wait) {
				case FrameGenGuard::Wait::Upscaler:
					code = "hlx_starting";
					std::snprintf(why, sizeof(why), "Frame generation waits for the upscaler's first completed frame.");
					break;
				case FrameGenGuard::Wait::Memory:
					code = "memory";
					std::snprintf(why, sizeof(why), "Frame generation waits for memory: %ld MB free or swappable, %ld MB needed.", ms.headroom, kFgResumeMiB);
					break;
				case FrameGenGuard::Wait::Pressure:
					code = "memory_pressure";
					std::snprintf(why, sizeof(why), "Frame generation waits for memory pressure to settle (%.1f%% waiting). It resumes automatically.", ms.stall);
					break;
				default:
					std::snprintf(why, sizeof(why), "Frame generation resumes after memory has stayed available for five seconds.");
					break;
			}
			SetFgStatus(why);
			if (wait != last_wait) {
				LogJson("{\"event\":\"framegen\",\"paused\":1,\"why\":\"%s\",\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gtt_mib\":%ld,\"gpu_limit_mib\":%ld,\"need_mib\":%ld}",
				        code, ms.available, ms.swappable, ms.stall, ms.gpu, ms.gpu_limit, FgGpuMiB());
			}
		}
		last_wait = wait;
	}
	(void)low;
	return FgWanted();
}
bool FrameGenActive() {
	return (TitleSupported() || IsMako(FrameGen())) && FgWanted();
}
std::string FrameGenStatus() {
	std::lock_guard lock(g_fg_status_mutex);
	return g_fg_status;
}
const char* FrameGenName(FrameGenMode m) {
	switch (m) {
		case FrameGenMode::Off: return "Off";
		case FrameGenMode::Fsr3: return "FSR 3.1.4 FG (2x)";
		case FrameGenMode::Fsr3Dynamic: return "FSR 3.1.4 FG (dynamic 60)";
		case FrameGenMode::Mako: return "MAKO FG (2x)"; // (MAKO FG's terms: the setting names it)
		case FrameGenMode::MakoDynamic: return "MAKO FG (dynamic 60)";
		default: return "?";
	}
}
int FgBufferFd(uint64_t* size, uint64_t* generation) {
	if (g_fg.state.load(std::memory_order_acquire) != 2) {
		return -1;
	}
	*size       = g_fg.buf.size;
	*generation = g_fg.generation.load();
	return ::fcntl(g_fg.buf.fd, F_DUPFD_CLOEXEC, 0);
}
namespace {
std::atomic<uint64_t>                 g_last_boundary {0}; // the newest boundary the GPU has passed (tracker order)
std::array<std::atomic<uint64_t>, 16> g_flip_boundary {};  // by display buffer index
} // namespace
void FgNoteFlip(int index) {
	g_flip_boundary[static_cast<unsigned>(index) & 15u].store(g_last_boundary.load(std::memory_order_acquire), std::memory_order_release);
}
uint64_t FgFlipBoundary(int index) {
	return index >= 0 ? g_flip_boundary[static_cast<unsigned>(index) & 15u].load(std::memory_order_acquire) : 0;
}
namespace {
// Per display buffer, the boundaries of the last frames drawn into it (translation order, newest last).
struct FgDisplayRecord {
	uint64_t addr = 0;
	uint64_t ids[4] {};
	unsigned n = 0;
};
std::mutex                       g_fg_display_mutex;
std::array<FgDisplayRecord, 16> g_fg_display {};
// The title's video-out buffers (registration order; written before `addr` is published).
std::array<std::atomic<uint64_t>, 16> g_disp_addr {}, g_disp_size {};
std::atomic<bool>                     g_disp_any {false};
struct FgPairing {
	uint64_t flips = 0, same = 0, earlier = 0, later = 0, no_image = 0, no_tag = 0, stale = 0;
} g_fg_pairing; // (g_fg_display_mutex)
} // namespace
int RenderSizeRestart() {
	if (!Prof().taa_has_startup_presets) return 0;
	// The run script's KYTY_RENDER_PRESET_PLAYER=1: the patched render size is the player's preset, applied at every
	// start whichever upscaler runs, so switching the upscaler leaves the render size as the next start makes it.
	static const bool player_preset = [] {
		const char* v = std::getenv("KYTY_RENDER_PRESET_PLAYER");
		return v != nullptr && std::strcmp(v, "1") == 0;
	}();
	if (player_preset && Prof().taa_startup_presets) return 0;
	const bool hlx = CurrentSettings().upscaler != UpscalerKind::Game;
	return Prof().taa_startup_presets && !hlx ? 1 : !Prof().taa_startup_presets && hlx ? 2 : 0;
}
void NoteTitleHdr(bool hdr) {
	g_title_hdr.store(hdr, std::memory_order_relaxed);
}
void FgAddDisplayBuffer(uint64_t addr, uint64_t size) {
	if (addr == 0 || size == 0) {
		return;
	}
	for (unsigned i = 0; i < g_disp_addr.size(); i++) {
		if (g_disp_addr[i].load(std::memory_order_acquire) == addr) {
			g_disp_size[i].store(size, std::memory_order_release);
			return;
		}
	}
	for (unsigned i = 0; i < g_disp_addr.size(); i++) {
		if (g_disp_addr[i].load(std::memory_order_acquire) == 0) {
			g_disp_size[i].store(size, std::memory_order_release);
			g_disp_addr[i].store(addr, std::memory_order_release);
			g_disp_any.store(true, std::memory_order_release);
			return;
		}
	}
}
bool FgWatchDisplay() {
	return g_disp_any.load(std::memory_order_relaxed) && g_fg.state.load(std::memory_order_relaxed) == 2;
}
// ---- KYTY_NATIVE_GPU_PASSTHROUGH: the draws and dispatches the hooks above act on (nativeUpscaler.h) ----
uint32_t PassthroughHookMask() {
	const TitleProfile& P = Prof();
	uint32_t            m = 0;
	if (P.taa_hash != 0 || P.taa_consumer_hash != 0 || P.taa_out_consumer_hash != 0 || !P.taa_consumer_hashes.empty() ||
	    P.taa_composite_hash != 0 || P.taa_composite_hash_hdr != 0 || !P.taa_keep_taa_hashes.empty() || !P.taa_keep_taa_hashes_hdr.empty() ||
	    P.taa_hl_hash != 0 || !P.taa_hl_hashes.empty() || !P.taa_hl_hashes_hdr.empty() || !P.taa_hl_hashes_hdr_ui.empty() || PssrLiveFovWanted()) {
		m |= kPtHookShader;
	}
	if (FgWatchDisplay()) {
		m |= kPtHookDisplay; // (FgPssrDisplayDraw is diagnostic: eight log lines, no cuts for it)
	}
	if (Enabled()) {
		m |= kPtHookPacket;
	}
	if (DepthTargetWanted()) {
		m |= kPtHookDepth; // (was kPtHookNoCut, the buffer whole: the scan observes it now)
	}
	return m;
}
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh) {
	if (!DepthTargetWanted()) {
		return;
	}
	if (dispatch) {
		// TaaCapture's depth donor: a dispatch's user data (COMPUTE_USER_DATA_0..15; all taken as set).
		if (sh != nullptr && !PssrSession()) {
			DepthDonorScan(shader, sh + 0x240u, 0xffffu);
		}
		return;
	}
	if (ctx == nullptr) {
		return;
	}
	// As the translator's draw note (nativePm4.cpp): Z enabled and written, a format, a base.
	const uint32_t zinfo = ctx[0x010u], dctl = ctx[0x200u], size = ctx[0x007u];
	if ((zinfo & 3u) != 0 && (dctl & 6u) == 6u) {
		const uint64_t zb = (static_cast<uint64_t>(ctx[0x014u]) << 8u) | (static_cast<uint64_t>(ctx[0x01Cu] & 0xffu) << 40u);
		if (zb != 0) {
			NoteDepthTarget(zb, (size & 0x3fffu) + 1u, ((size >> 16u) & 0x3fffu) + 1u, zinfo);
		}
	}
}
namespace {
std::atomic<uint32_t> g_pt_shader_gen {1}; // PassthroughHookShader: bumped when its shared map is cleared
} // namespace
uint32_t PassthroughHookShader(uint64_t addr) {
	if (addr == 0) {
		return kPtShaderNone;
	}
	// A per-thread cache in front of the shared map (direct-mapped, 64 entries; invalid once the map is cleared).
	struct Entry {
		uint64_t addr = 0;
		uint32_t cls  = 0;
		uint32_t gen  = 0;
	};
	thread_local std::array<Entry, 64> cache {};
	Entry&                             e   = cache[(addr >> 8u) & 63u];
	const uint32_t                     gen = g_pt_shader_gen.load(std::memory_order_acquire);
	if (e.addr == addr && e.gen == gen) {
		return e.cls;
	}
	static std::mutex                             m;
	static std::unordered_map<uint64_t, uint32_t> seen; // address -> kPtShader* (cleared at 4096)
	std::lock_guard                               lock(m);
	if (auto it = seen.find(addr); it != seen.end()) {
		e = {addr, it->second, gen};
		return it->second;
	}
	const uint64_t h = CodeHash64(addr);
	if (h == 0) {
		return kPtShaderNone; // (unreadable now, as for the hooks: asked again at its next draw)
	}
	const TitleProfile& P  = Prof();
	auto                in = [h](const std::vector<uint64_t>& v) { return std::find(v.begin(), v.end(), h) != v.end(); };
	// Boundaries, TAA routes and composites: every draw. The HDR UI blend (FgHdrUiSnapshot: the frame's first UI blend
	// only) and keep-TAA notes (a hold renewed by any use): the first draw per boundary.
	const bool cut = P.IsTaa(h) || h == P.taa_consumer_hash || h == P.taa_out_consumer_hash || h == P.taa_composite_hash ||
	                 h == P.taa_composite_hash_hdr || h == kPssrSceneCsHash || in(P.taa_consumer_hashes);
	// The HUD-less composite (FgHudlessShaderMatch's lists): its hooks act once per boundary.
	const bool     hl = h == P.taa_hl_hash || in(P.taa_hl_hashes) || in(P.taa_hl_hashes_hdr);
	const uint32_t c = cut                           ? kPtShaderCut
	                   : hl                          ? kPtShaderHl
	                   : in(P.taa_hl_hashes_hdr_ui) ? kPtShaderOnce
	                   : (in(P.taa_keep_taa_hashes) || in(P.taa_keep_taa_hashes_hdr)) ? kPtShaderOnceB
	                                                                                  : kPtShaderNone;
	if (seen.size() >= 4096) {
		seen.clear();
		g_pt_shader_gen.fetch_add(1, std::memory_order_acq_rel);
	}
	seen.emplace(addr, c);
	e = {addr, c, g_pt_shader_gen.load(std::memory_order_acquire)};
	// The first 32 shaders the passthrough cuts for, with the profile entry that named them (a cut too many costs a
	// stream item at every draw of the shader: this says which entry to look at).
	if (static unsigned told = 0; c != kPtShaderNone && told < 32) {
		told++;
		const char* why = h == P.taa_hash                 ? "taa_hash"
		                  : P.IsTaaUpsampling(h)          ? "taa_upsampling_hashes"
		                  : h == P.taa_consumer_hash      ? "taa_consumer_hash"
		                  : h == P.taa_out_consumer_hash  ? "taa_out_consumer_hash"
		                  : h == P.taa_composite_hash     ? "taa_composite_hash"
		                  : h == P.taa_composite_hash_hdr ? "taa_composite_hash_hdr"
		                  : h == P.taa_hl_hash            ? "taa_hl_hash"
		                  : h == kPssrSceneCsHash         ? "pssr_scene_cs"
		                  : in(P.taa_consumer_hashes)     ? "taa_consumer_hashes"
		                  : in(P.taa_hl_hashes)           ? "taa_hl_hashes"
		                  : in(P.taa_hl_hashes_hdr)       ? "taa_hl_hashes_hdr"
		                  : in(P.taa_hl_hashes_hdr_ui)    ? "taa_hl_hashes_hdr_ui"
		                                                  : "keep_taa";
		LogJson("{\"event\":\"passthrough_hook_shader\",\"shader\":\"0x%llx\",\"hash\":\"0x%016llx\",\"entry\":\"%s\",\"cut\":\"%s\"}",
		        static_cast<unsigned long long>(addr), static_cast<unsigned long long>(h), why,
		        c == kPtShaderCut ? "every" : (c == kPtShaderHl ? "first, and first into each display" : "first"));
	}
	return c;
}
bool PassthroughHookDisplay(uint64_t base) {
	if (base == 0) {
		return false;
	}
	for (unsigned i = 0; i < g_disp_addr.size(); i++) {
		const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire);
		if (a != 0 && base >= a && base < a + g_disp_size[i].load(std::memory_order_acquire)) {
			return true;
		}
	}
	return false;
}
uint32_t PassthroughHookDisplayBits(const uint64_t* cb) {
	uint64_t lo[16], hi[16];
	unsigned n = 0;
	for (unsigned i = 0; i < g_disp_addr.size(); i++) {
		if (const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire); a != 0) {
			lo[n]   = a;
			hi[n++] = a + g_disp_size[i].load(std::memory_order_acquire);
		}
	}
	uint32_t bits = 0;
	for (uint32_t c = 0; c < 8 && n != 0; c++) {
		for (unsigned k = 0; k < n && cb[c] != 0; k++) {
			if (cb[c] >= lo[k] && cb[c] < hi[k]) {
				bits |= 1u << c;
				break;
			}
		}
	}
	return bits;
}
bool PassthroughHookPacket(uint64_t packet) {
	// As TakeBoundary and SkipFsr3Dispatch find them: a snapshot's packet, the invocation's other FSR3 jobs, the TAA
	// output consumer's packet.
	std::lock_guard guard(g_mutex);
	if (g_consumer_taa != nullptr && g_consumer_taa->packet == packet) {
		return true;
	}
	return std::any_of(g_pending.begin(), g_pending.end(), [&](const auto& s) {
		return s->packet == packet || s->job_packets[0] == packet || s->job_packets[1] == packet || s->job_packets[2] == packet;
	});
}
thread_local bool t_fg_display_recorded = false; // FgDisplayRecorded
bool FgDisplayRecorded() {
	const bool r          = t_fg_display_recorded;
	t_fg_display_recorded = false;
	return r;
}
bool FgNoteDisplayWrite(uint64_t target) {
	const uint64_t id = g_fg_translated.load(std::memory_order_acquire);
	if (target == 0 || g_fg.state.load(std::memory_order_relaxed) != 2) {
		return false;
	}
	uint64_t buffer = 0;
	for (unsigned i = 0; i < g_disp_addr.size() && buffer == 0; i++) {
		const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire);
		if (a != 0 && target >= a && target < a + g_disp_size[i].load(std::memory_order_acquire)) {
			buffer = a;
		}
	}
	if (buffer == 0) {
		return false;
	}
	if (id == 0) {
		return true;
	}
	std::lock_guard  lock(g_fg_display_mutex);
	FgDisplayRecord* r     = nullptr;
	FgDisplayRecord* empty = nullptr;
	for (auto& e: g_fg_display) {
		if (e.addr == buffer) {
			r = &e;
			break;
		}
		if (e.addr == 0 && empty == nullptr) {
			empty = &e;
		}
	}
	if (r == nullptr) {
		if (empty == nullptr) {
			return true;
		}
		r       = empty;
		r->addr = buffer;
	}
	if (r->n > 0 && r->ids[(r->n - 1) % 4] == id) {
		return true; // the same frame's further draws (its UI)
	}
	t_fg_display_recorded = true;
	r->ids[r->n % 4] = id;
	r->n++;
	return true;
}
// (frame generation on the PSSR route, diagnostic) The first 8 distinct shaders that draw a full-screen triangle into a registered
// video-out buffer, with the target's CB format: which final pass the HUD-less frame can come from (on PPSA38500 the
// profile's own composite hashes match it, FgHudlessShaderMatch: 0x8331313a188faafa in SDR, 0x7012ebb0c0343d64 in
// HDR). Ends after 8 lines; at most 64 shader addresses looked at.
void FgPssrDisplayDraw(uint64_t ps, uint64_t target, uint32_t format) {
	static std::atomic<bool> done {false};
	if (done.load(std::memory_order_relaxed) || ps == 0 || target == 0 || !PssrFrameGen()) return;
	bool registered = false;
	for (unsigned i = 0; i < g_disp_addr.size() && !registered; i++) registered = g_disp_addr[i].load(std::memory_order_acquire) == target;
	if (!registered) return;
	static std::mutex          m;
	static std::vector<uint64_t> seen;
	std::lock_guard            lock(m);
	if (std::find(seen.begin(), seen.end(), ps) != seen.end()) return;
	if (seen.size() >= 64) {
		done.store(true, std::memory_order_relaxed);
		return;
	}
	seen.push_back(ps);
	static unsigned logged = 0;
	const uint64_t  hash   = CodeHash64(ps);
	LogJson("{\"event\":\"pssr_display_draw\",\"hash\":\"0x%016llx\",\"format\":%u}", static_cast<unsigned long long>(hash), format);
	if (++logged >= 8) done.store(true, std::memory_order_relaxed);
}
// The image decides: the guides of the frame that drew the flipped buffer, the newest one no later than the flip
// itself (its GPU-order tag). Titles that flip the previous frame's buffer (the flip follows the next frame's TAA)
// get their own frame's guides, not the next one's; the tag alone is the fallback.
uint64_t FgFlipGuides(uint64_t buffer, int index) {
	const uint64_t tag   = FgFlipBoundary(index);
	const uint64_t limit = tag != 0 ? tag : g_last_boundary.load(std::memory_order_acquire);
	uint64_t       image = 0;
	std::lock_guard lock(g_fg_display_mutex);
	for (const auto& e: g_fg_display) {
		if (e.addr != buffer || buffer == 0) {
			continue;
		}
		for (unsigned i = 0; i < std::min(e.n, 4u); i++) {
			if (e.ids[i] <= limit && e.ids[i] > image) {
				image = e.ids[i];
			}
		}
		break;
	}
	auto& p = g_fg_pairing;
	p.flips++;
	// An image far behind the flip's own tag is stale: the title has stopped drawing this buffer in a way the watch
	// sees (Marvel's Wolverine's gameplay, after its menus), and its guides were recycled long ago. Asking for them
	// would stop frame generation for good; the tag stands in, as it does when there is no image.
	if (image != 0 && tag != 0 && image + 8 < tag) {
		image = 0;
		p.stale++;
	}
	p.no_tag += tag == 0 ? 1 : 0;
	p.no_image += image == 0 ? 1 : 0;
	if (image != 0 && tag != 0) {
		p.same += image == tag ? 1 : 0;
		p.earlier += image < tag ? 1 : 0;
		p.later += image > tag ? 1 : 0;
	}
	if (p.flips <= 6 || p.flips % 600 == 0) {
		LogJson("{\"event\":\"framegen_pairing\",\"flips\":%llu,\"buffer\":\"0x%llx\",\"index\":%d,\"tag\":%llu,\"image\":%llu,"
		        "\"same\":%llu,\"image_earlier\":%llu,\"image_later\":%llu,\"no_image\":%llu,\"no_tag\":%llu,\"stale\":%llu}",
		        static_cast<unsigned long long>(p.flips), static_cast<unsigned long long>(buffer), index,
		        static_cast<unsigned long long>(tag), static_cast<unsigned long long>(image), static_cast<unsigned long long>(p.same),
		        static_cast<unsigned long long>(p.earlier), static_cast<unsigned long long>(p.later),
		        static_cast<unsigned long long>(p.no_image), static_cast<unsigned long long>(p.no_tag), static_cast<unsigned long long>(p.stale));
	}
	return image != 0 ? image : tag;
}
bool FgTake(uint64_t after, FgFrame* out, uint64_t want) {
	std::lock_guard lock(g_fg.mutex);
	int best = -1;
	for (int i = 0; i < kFgSets; i++) {
		if (g_fg.set[i].load() != 2 || g_fg.frame[i].seq <= after) continue;
		if (want != 0 ? g_fg.frame[i].seq == want : (best < 0 || g_fg.frame[i].seq > g_fg.frame[best].seq)) {
			best = i;
		}
	}
	const uint64_t keep = want != 0 ? want : best >= 0 ? g_fg.frame[best].seq : after + 1;
	for (int i = 0; i < kFgSets; i++) { // older complete frames will never be shown
		int expect = 2;
		if (i != best && g_fg.frame[i].seq < keep) {
			g_fg.set[i].compare_exchange_strong(expect, 0);
		}
	}
	int expect = 2;
	if (best < 0 || !g_fg.set[best].compare_exchange_strong(expect, 3)) {
		static std::atomic<unsigned> misses {0};
		if (misses.fetch_add(1) < 12) { // (diagnostic: why a flip found no guides)
			std::string sets;
			for (int i = 0; i < kFgSets; i++) {
				char b[48];
				std::snprintf(b, sizeof(b), "%s[%d,%llu]", i ? "," : "", g_fg.set[i].load(), static_cast<unsigned long long>(g_fg.frame[i].seq));
				sets += b;
			}
			LogJson("{\"event\":\"framegen_miss\",\"want\":%llu,\"after\":%llu,\"last_boundary\":%llu,\"sets\":[%s]}",
			        static_cast<unsigned long long>(want), static_cast<unsigned long long>(after),
			        static_cast<unsigned long long>(g_last_boundary.load()), sets.c_str());
		}
		return false;
	}
	*out = g_fg.frame[best];
	out->hudless_ok = false;
	for (unsigned i = 0; i < g_fg.hl_id.size() && g_fg.hl_bytes != 0; i++) {
		if (g_fg.hl_id[i].load(std::memory_order_acquire) == out->seq) {
			out->hudless    = {g_fg.hl_base + i * g_fg.hl_bytes, g_fg.hl_fw[i], g_fg.hl_fh[i], g_fg.hl_fw[i]};
			out->hudless_ok = true;
		}
	}
	return true;
}
void FgRelease(int set) {
	if (set >= 0 && set < kFgSets) {
		int expect = 3;
		g_fg.set[set].compare_exchange_strong(expect, 0);
	}
}

void GpuComplete(uint64_t id, bool reached) {
	if (reached) { // (tracker thread, in GPU order with the flips: FgNoteFlip)
		uint64_t last = g_last_boundary.load(std::memory_order_relaxed);
		while (id > last && !g_last_boundary.compare_exchange_weak(last, id, std::memory_order_acq_rel)) {}
	}
	{
		std::lock_guard g(g_work_mutex);
		g_work.push_back({id, reached});
	}
	g_work_cv.notify_one();
}

bool EarlyStartWanted() {
	return EarlyStartOn() && HlxPrerecordWanted() && !PssrSession();
}

bool BoundaryGated(uint64_t id) {
	std::lock_guard g(g_mutex);
	const auto it = g_inflight.find(id);
	return it != g_inflight.end() && it->second->gated;
}

void BoundarySubmitted(uint64_t id, int fence_fd) {
	if (!EarlyStartWanted() || fence_fd < 0) {
		if (fence_fd >= 0) close(fence_fd);
		return;
	}
	{
		std::lock_guard g(g_work_mutex);
		g_work.push_back({id, false, false, true, fence_fd});
	}
	g_work_cv.notify_one();
}

} // namespace NativeUpscaler

#else
namespace NativeUpscaler {
bool Enabled() {
	return false;
}
void CaptureHost(uint64_t, uint64_t, uint64_t) {}
bool TaaWanted() {
	return false;
}
void TaaCapture(uint64_t, uint64_t, const uint32_t*, uint32_t, bool) {}
void TaaNoteIndirect(uint64_t, bool) {}
bool StartsUpscaleCall(uint64_t, uint64_t) {
	return false;
}
bool TaaRasterConsumerMatch(uint64_t) { return false; }
void TaaRasterCapture(uint64_t, const uint32_t*, uint32_t, uint64_t) {}
bool TaaBoundaryBeforeDispatch() { return false; }
bool TaaRasterShaderMatch(uint64_t) { return false; }
bool TakeRasterBoundary(uint64_t, uint64_t, const uint32_t*, uint32_t, uint64_t, uint64_t, uint32_t, uint32_t, Boundary*) { return false; }
bool DepthTargetWanted() {
	return false;
}
void NoteDepthTarget(uint64_t, uint32_t, uint32_t, uint32_t) {}
bool TakeBoundary(uint64_t, uint64_t, bool, Boundary*) {
	return false;
}
uint32_t CompositeUserData() {
	return 0;
}
bool CompositeDrawCount(uint32_t) {
	return false;
}
bool TakeComposite(uint64_t, uint64_t, const uint32_t*, uint32_t, Boundary*, uint64_t*) {
	return false;
}
uint64_t RefDoneAddr(uint64_t, bool) {
	return 0;
}
uint64_t EarlyCopiesDoneAddr(uint64_t, bool) {
	return 0;
}
bool SkipFsr3Dispatch(uint64_t) {
	return false;
}
bool TitleSupported() {
	return false;
}
RenderResolutionInfo RenderResolutionState() {
	return {};
}
void     RenderResolutionSet(int, int, bool) {}
void     RenderResolutionReprobe() {}
bool     RenderTableMapped() {
	return false;
}
Settings CurrentSettings() {
	return {};
}
void        ApplySettings(const Settings&) {}
int Sharpen() {
	return Libs::Graphics::PostFx::SharpenStep();
}
void SetSharpen(int step) {
	Libs::Graphics::PostFx::SetSharpenStep(step, false);
}
int Despeckle() {
	return 1;
}
void SetDespeckle(int) {}
bool DespeckleApplies(UpscalerKind) {
	return false;
}
bool CompositeSdrOnly() {
	return false;
}
bool FullAskedMissing() {
	return false;
}
bool FgDynamicOnly() {
	return false;
}
const char* PresetName(Preset) {
	return "";
}
const char* UpscalerName(UpscalerKind) {
	return "";
}
bool UpscalerAvailable(UpscalerKind u) {
	return u != UpscalerKind::HlxFull; // (Game always is: the menu's cycle ends)
}
bool HlxDlssBuilt() {
	return true;
}
int PresetLevel(Preset) {
	return -1;
}
std::pair<uint32_t, uint32_t> LevelSize(int) {
	return {0, 0};
}
std::pair<uint32_t, uint32_t> TargetSize() {
	return {0, 0};
}
std::pair<uint32_t, uint32_t> OutputSize() {
	return {0, 0};
}
std::string Status() {
	return "Not available in this build.";
}
void FallbackTick() {}
void GpuComplete(uint64_t, bool) {}
bool PssrPacket(uint64_t, const uint32_t*, uint32_t, bool, bool, bool, Boundary*) {
	return false;
}
void PreparePssr() {}
void OutputComplete(uint64_t, bool) {}
bool EarlyStartWanted() {
	return false;
}
bool BoundaryGated(uint64_t) {
	return false;
}
void BoundarySubmitted(uint64_t, int) {} // (never given a fence here: no boundary is noted without EarlyStartWanted)
FrameGenMode FrameGen() {
	return FrameGenMode::Off;
}
bool FgHasHudless() {
	return false;
}
uint32_t FgDepthFlags() {
	return 1u;
}
void        SetFrameGen(FrameGenMode) {}
bool        FgMemoryTick() {
	return false;
}
bool FrameGenActive() {
	return false;
}
std::string FrameGenStatus() {
	return {};
}
const char* FrameGenName(FrameGenMode) {
	return "Off";
}
int FgBufferFd(uint64_t*, uint64_t*) {
	return -1;
}
void FgNoteFlip(int) {}
uint64_t FgFlipBoundary(int) {
	return 0;
}
int  RenderSizeRestart() {
	return 0;
}
void NoteTitleHdr(bool) {}
void FgAddDisplayBuffer(uint64_t, uint64_t) {}
bool FgHudlessWanted() {
	return false;
}
bool FgHudlessShaderMatch(uint64_t) { return false; }
void FgPssrDisplayDraw(uint64_t, uint64_t, uint32_t) {}
void PssrObserveDispatch(uint64_t, uint64_t) {}
void NoteKeepTaaShader(uint64_t, bool) {}
bool FgHudlessReplayDraw(uint64_t, const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgHudlessReplayCopy(uint64_t, uint32_t, uint32_t, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgHdrUiSnapshot(uint64_t, uint64_t, uint32_t, uint32_t, uint32_t, bool, std::vector<uint32_t>&) { return false; }
bool FgHdrReplayDraw(uint64_t, const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgHdrUiBlendReplay(const uint32_t*, uint32_t, std::vector<uint32_t>&, uint64_t*) { return false; }
bool FgHdrReplayWanted() { return false; }
bool FgHudlessDisplayWanted() {
	return false;
}
bool FgHudlessDisplayCopy(const HudlessDisplay::DisplayTarget&, std::vector<uint32_t>&) {
	return false;
}
bool FgHudlessDraw(uint64_t, const uint32_t*, uint32_t, std::vector<uint32_t>&) {
	return false;
}
bool FgWatchDisplay() {
	return false;
}
bool FgNoteDisplayWrite(uint64_t) {
	return false;
}
uint64_t FgFlipGuides(uint64_t, int) {
	return 0;
}
bool FgTake(uint64_t, FgFrame*, uint64_t) {
	return false;
}
void FgRelease(int) {}
uint32_t PassthroughHookMask() {
	return 0;
}
void PassthroughDepthNote(bool, uint64_t, const uint32_t*, const uint32_t*) {}
uint32_t PassthroughHookShader(uint64_t) {
	return 0;
}
bool PassthroughHookDisplay(uint64_t) {
	return false;
}
uint32_t PassthroughHookDisplayBits(const uint64_t*) {
	return 0;
}
bool PassthroughHookPacket(uint64_t) {
	return false;
}
bool FgDisplayRecorded() {
	return false;
}
} // namespace NativeUpscaler
#endif
