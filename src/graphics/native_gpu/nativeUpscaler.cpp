#include "graphics/native_gpu/nativeUpscaler.h"
#include "common/childLauncher.h"
#include "graphics/native_gpu/imagePipeline.h"
#include "graphics/presentation/postFx.h" // (the Sharpening row in both branches)

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/nativeFsr3.h"
#include "graphics/native_gpu/nativeShaderPatches.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sharedImages.h"
#include "graphics/picture/upscale/wire.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/passFilter.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/pssr/scenePass.h"
#include "graphics/picture/adapters/taa/keepTaa.h"
#include "graphics/picture/adapters/testCopies.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/native_gpu/upscaler/temporalInputs.h"
#include "loader/systemContent.h"
#include "graphics/native_gpu/upscaler/titleProfile.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/calibration/luminance.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/motionInput.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/adapters/fsr3Description.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/framegen/guideLayout.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/memory/pauseRule.h"
#include "graphics/picture/memory/room.h"
#include "graphics/shader/shaderBindings.h"
#include "graphics/picture/control/makoSwitches.h"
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
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/uio.h>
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
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <nlohmann/json.hpp>

namespace NativeUpscaler {
namespace {
using Libs::Graphics::ShaderTextureResource;
using Picture::FirstFew;
using Picture::HalfToFloat;
using Picture::LogJson;
using Picture::MonoSec;
using Picture::Gpu::At;
using Picture::Gpu::CodeHash64;
using Picture::Gpu::Read;
using Picture::Gpu::ResolvePath;
namespace Prospero = Libs::Graphics::Prospero;
namespace Memory   = Picture::Memory;
namespace Calibration = Picture::Adapters::Calibration;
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
// (first of this file's statics: some of the others log while they are initialised)
[[maybe_unused]] const bool g_log_file_set = (Picture::LogSetFile(std::getenv("KYTY_NATIVE_UPSCALER_LOG")), true);
// What the guest reads (graphics/picture/gpu/guestRead.h) need from here. Set above every static that could read, and long before the
// first packet.
bool GuestCopy(uint64_t va, void* dst, size_t n) {
	auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	return gem != nullptr && gem->ReadGuest(va, dst, n) == n;
}
Picture::Gpu::GuestBacking::Try GuestTryCopy(uint64_t va, void* dst, size_t n) {
	using Try = Picture::Gpu::GuestBacking::Try;
	auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	return gem == nullptr ? Try::NoBacking : gem->TryReadGuest(va, dst, n) == n ? Try::Copied : Try::NotNow;
}
bool                        GuestProcMemWhenBusy(); // (KYTY_UPSCALER_PROCMEM; defined with the title profile)
[[maybe_unused]] const bool g_guest_backing_set =
    (Picture::Gpu::SetGuestBacking({GuestCopy, GuestTryCopy, Libs::Graphics::NativeGpu::NativePatchedShaderHash, GuestProcMemWhenBusy}), true);

void Name(uint64_t va, char (&out)[65]) {
	uint16_t s[64] {};
	Read(va, s, sizeof(s));
	for (unsigned i = 0; i < 64; i++) {
		out[i] = s[i] != 0 && s[i] < 128 ? static_cast<char>(s[i]) : 0;
	}
	out[64] = 0;
}

namespace Hud = Picture::Adapters::Hud;
using namespace Picture::Adapters; // (the images by role: kColor ... kDilatedDepth)
using Snapshot = CapturedFrame;
namespace Taa  = Picture::Adapters::Taa;
using Taa::TemporalInputs;

enum class Mode { Off, Probe, Roundtrip, Passthrough, Hlx };
std::atomic<int> g_upscaler {0};   // UpscalerKind, set by the settings (menu, file, KYTY_NATIVE_UPSCALER=hlx)
std::atomic<int> g_level {-1};     // -1 dynamic, else a level of the 128x72 grid (LevelSize; 16+ below the title's table)
std::atomic<int> g_preset {0};     // Preset
std::atomic<int> g_output_h {0};   // HLX output height (1440, 1800); 0 the title's own output
std::atomic<bool> g_output_kept_told {false}; // hlx_output_kept logged (once a run)
std::atomic<bool> g_full_missing {false};     // HLX FSR 4 Full asked for at start, its DLL missing: Lite runs (FallbackTick)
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
std::atomic<uint32_t> g_last_output {0}; // (w << 16) | h
std::atomic<float>    g_last_hlx_ms {0.0f};
// The upscaler ApplySettings did not take, and why: FallbackTick reports it until another one is taken or ClearRefusal.
std::mutex            g_up_refused_mutex;
std::string           g_up_refused, g_up_refused_why;
void RefuseUpscaler(UpscalerKind u, const char* why) {
	std::lock_guard lock(g_up_refused_mutex);
	g_up_refused     = UpscalerName(u);
	g_up_refused_why = why;
}
void ForgetRefusal() {
	std::lock_guard lock(g_up_refused_mutex);
	g_up_refused.clear();
	g_up_refused_why.clear();
}
// Texts more than one place shows.
constexpr const char* kPlainScaling = "Plain scaling (softer)"; // the PSSR route's spatial pass: the game has no upscaler there
constexpr const char* kFullNotHere  = "it is not part of the upscaler files on this PC";
constexpr const char* kWaitsMemory  = "the game needs the memory. It starts by itself when there is enough";
constexpr const char* kUnusable     = "it can't use the picture of this scene";
const char* ModeName(Mode m) {
	switch (m) {
		case Mode::Probe: return "probe";
		case Mode::Roundtrip: return "roundtrip";
		case Mode::Passthrough: return "passthrough";
		case Mode::Hlx: return "hlx";
		default: return "off";
	}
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
// KYTY_UPSCALER_PROCMEM (any value; a diagnostic, slow on the translator), on titles whose final composite reads a table. Asked at a
// failed read, not before: the profile needs the title id.
bool GuestProcMemWhenBusy() {
	static const bool on = Prof().taa_composite_table && std::getenv("KYTY_UPSCALER_PROCMEM") != nullptr;
	return on;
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
// 1800p / 1440p, so the packets are compared with this (Pssr::MadeFor), not with the helper's output region.
std::atomic<uint32_t> g_pssr_layout_out_w {0}, g_pssr_layout_out_h {0};
Pssr::PacketRoute             g_pssr; // the PSSR packets' way
// The way to the game's last pass. g_handover and g_render_size: under g_mutex.
Composite::RenderSizeFollower g_render_size;
Composite::Handover           g_handover;
Composite::LastPassShaders    g_last_pass_shaders;
Composite::LastPassReader     g_last_pass_reader;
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
namespace Gpu = Picture::Gpu;
using Gpu::kSlots;
using Gpu::kTablesPerSlot;
using Gpu::Pkt3;
using Gpu::Plain2D;
using Gpu::Plain2DShape;
using Gpu::ProgramId;
using Gpu::SetId;
using Region = Gpu::LinearPlane;
// Set while this file is initialised, before a thread that makes a buffer exists; kfd.cpp's copy is constant-initialised, so the order in
// which the files are initialised does not matter.
[[maybe_unused]] const bool g_kfd_ops_set = [] {
	using Libs::LibKernel::Memory::GetGemBacking;
	Gpu::SetKfdOps({
	    .create = [](uint64_t bytes, bool uncached, uint32_t* handle, int* fd, uint64_t* va, uint64_t* kfd) {
		    auto* gem = GetGemBacking();
		    return gem != nullptr && gem->CreateKfdBuffer(bytes, uncached, handle, fd, va, kfd);
	    },
	    .free = [](uint32_t handle, int fd, uint64_t kfd) { GetGemBacking()->FreeKfdBuffer(handle, fd, kfd); }, // (what `create` made)
	    .drm_fd = [] { auto* gem = GetGemBacking(); return gem != nullptr ? gem->DrmFd() : -1; },
	    .gpu_id = [] { auto* gem = GetGemBacking(); return gem != nullptr ? gem->KfdGpuId() : 0u; },
	});
	return true;
}();

// A buffer that stays until the process ends: nothing here knows when the GPU or the presenter has read it for the last time.
struct KfdBuffer: Gpu::OwnedBuffer {
	uint64_t va = 0, size = 0;
	uint8_t* cpu = nullptr;
	bool     Create(uint64_t bytes, bool uncached) {
		Keep();
		const bool ok = OwnedBuffer::Create(bytes, uncached);
		va            = Va();
		size          = Size();
		cpu           = Cpu();
		return ok;
	}
};

constexpr uint64_t kStamps         = Gpu::Get(SetId::Stamps).at;
constexpr uint32_t kPssrTableCount = Gpu::Get(SetId::Pssr).count;

bool StallWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_NATIVE_UPSCALER_STALL");
		return e != nullptr && e[0] == '1';
	}();
	return v;
}

Gpu::ControlPage g_control; // opened by EnsureControl
KfdBuffer        g_staging; // the diagnostic modes' linear images
// The images the running upscaler was laid out for, by Res; kExposure unused.
struct Layout {
	std::array<Region, kResCount>                region {};
	std::array<ShaderTextureResource, kResCount> hlx {}; // the server's shared textures
	uint64_t                                     bytes = 0;
} g_layout;
// The control buffer once it exists: tables are written through Cpu, the GPU reads them at Va.
bool     CtlReady() { return g_control.Ready(); }
uint8_t* CtlCpu() { return g_control.Cpu(); }
uint64_t CtlVa() { return g_control.Va(); }

std::mutex                            g_mutex;
std::map<uint64_t, Snapshot>          g_building;
std::deque<std::shared_ptr<Snapshot>> g_pending;
Pssr::OutputSlots g_pssr_outputs; // under g_mutex
uint64_t                              g_sequence = 0;

// ---- The running upscaler (graphics/picture/upscale) --------------------------------------------------------------
namespace Upscale = Picture::Upscale;
namespace Wire    = Picture::Upscale::Wire;
constexpr unsigned kHlxOrder[6] = {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}; // (Wire::Region order)
static_assert(Wire::kRegions == 6);
bool HlxEnvOn(const char* name) { // a switch that is off unless set to 1
	const char* v = std::getenv(name);
	return v != nullptr && v[0] == '1';
}
// dmorazasanchez's (picture/upscale/wire.h).
const Upscale::Pipelining g_pipelining {.prerecord     = HlxEnvOn("KYTY_HLX_PRERECORD"),
                                        .early_start   = HlxEnvOn("KYTY_HLX_EARLY_START"), // (what it starts early is a prerecorded job)
                                        .early_release = HlxEnvOn("KYTY_HLX_EARLY_RELEASE")};
// What the run script says about the helper; it does not change while Kyty runs. Read at the first use, and never freed: this file's
// threads run until the process has gone.
const Upscale::HelperPaths& HlxPaths() {
	static const auto& paths = *[] {
		const auto value = [](const char* name) {
			const char* v = std::getenv(name);
			return v != nullptr ? std::optional<std::string>(v) : std::nullopt;
		};
		return new Upscale::HelperPaths {
		    .home = value("KYTY_HLX_HOME"), .proton = value("KYTY_HLX_PROTON"), .runtime_dir = value("XDG_RUNTIME_DIR"), .external_socket = value("KYTY_HLX_SOCKET")};
	}();
	return paths;
}
// Which shader set FSR 4 took, for the menu's status line. (Never freed, as HlxPaths.)
Upscale::TierNote& HlxTier() {
	static auto& tier = *new Upscale::TierNote(HlxPaths());
	return tier;
}
std::string HlxTierNote() { // from Status() and FallbackTick(), never per frame
	return HlxTier().Note(MonoSec());
}

// One of each for the process, never freed: their threads run until it has gone.
void         StartWorker();
void         ImagesGone();
void         BetweenFrames();
Upscale::Way WayOfFrame();
void         CompleteNumbers(Upscale::FrameNumbers& n);
void         FrameInputsDone(const Upscale::OwedFrame& f, bool reached);
void         FrameServed(const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a);
// KYTY_HLX_DEFER_FREE: a stopped helper's images stay until the GPU has passed their last reader (RefDoneAddr).
Upscale::SharedImages& g_images  = *new Upscale::SharedImages(g_control, {Gpu::ImportImage, Gpu::FreeImported}, HlxEnvOn("KYTY_HLX_DEFER_FREE"));
Upscale::Session&      g_session = *new Upscale::Session({.paths       = HlxPaths(),
                                                          .tier        = HlxTier(),
                                                          .images      = g_images,
                                                          .fsr31_start = [] { return Fsr3::Start([](const char* line) { LogJson("%s", line); }); },
                                                          .fsr31_join  = Fsr3::Join,
                                                          .images_gone = ImagesGone,
                                                          .wake_worker = StartWorker},
                                                         g_pipelining);
// KYTY_HLX_RT: a real-time thread (the helper's Vulkan route reads the same variable).
Upscale::FrameWorker& g_worker = *new Upscale::FrameWorker(g_session, g_control,
                                                           {.between_frames     = BetweenFrames,
                                                            .way                = WayOfFrame,
                                                            .complete           = CompleteNumbers,
                                                            .inputs_done        = FrameInputsDone,
                                                            .served             = FrameServed,
                                                            .wake_held          = Libs::Graphics::NativeGpu::ShadowWakeHeld,
                                                            .writer_fence       = Gpu::WriterFence,
                                                            .graphics_waits_for = Libs::Graphics::NativeGpu::ShadowSetGfxInFence},
                                                           g_pipelining, HlxEnvOn("KYTY_HLX_RT"));
const Upscale::FrameWorker::Gates& g_gates = g_worker.GateWords();

void StartWorker() {
	g_worker.Start();
}
// The running upscaler goes once no frame of it is owed, and with it its memory.
void RequestHlxStop() {
	g_session.AskStop();
}

// KYTY_UPSCALER_FIT=1: the shared images, and with them every server's context, take the job's size instead of the largest a title of its kind
// reaches. Measured without a game (native_fsr3_bench, 2026-12-12), a 2560x1440 job: FSR 3.1.4 (Kyty) 706 -> 334 MiB, HLX FSR 4 677 -> 477.
Picture::Upscale::FitPolicy g_fit {HlxEnvOn("KYTY_UPSCALER_FIT")};
std::atomic<bool>           g_fit_out_extent {false}; // the running layout's output has the size of the title's target (ImageLayout::output_as_target)
// A frame the layout is too small for: `w`x`h` is what the region would need (`output`: the output region).
void FitMisfit(bool output, uint32_t w, uint32_t h, uint32_t have_w, uint32_t have_h) {
	if (Upscale::StopAhead(g_session.Now())) return;
	if (g_fit.Missed(output, {w, h}, {have_w, have_h})) RequestHlxStop(); // (between frames; the next invocation sets it up with the new needs)
}

bool HlxDlssMissing() {
	return Upscale::NetworkMissing(HlxPaths(), Upscale::Network::Dlss);
}
// Checked once a run (the run script unpacks before the game).
bool HlxFullMissing() {
	static const bool missing = Upscale::NetworkMissing(HlxPaths(), Upscale::Network::Fsr4Full);
	return missing;
}
bool HlxNotSetUp() {
	return !Upscale::HelperSetUp(HlxPaths());
}
Upscale::Network NetworkOf(UpscalerKind up) {
	switch (up) {
		case UpscalerKind::Hlx: return Upscale::Network::Fsr4;
		case UpscalerKind::HlxFull: return Upscale::Network::Fsr4Full;
		case UpscalerKind::HlxDlss: return Upscale::Network::Dlss;
		case UpscalerKind::Fsr3: return Upscale::Network::Fsr31;
		default: return Upscale::Network::None;
	}
}
// The network the present choice starts. None: the game's own upscaler, or a diagnostic mode.
Upscale::Network ChosenNetwork() {
	return GetMode() == Mode::Hlx ? NetworkOf(static_cast<UpscalerKind>(g_upscaler.load())) : Upscale::Network::None;
}

// What the network is told of the frames it will get. `pssr_flags`: a PSSR packet's own conventions (Pssr::UpscalerFlags); 0 on the other routes.
uint32_t CreateFlags(uint32_t pssr_flags) {
	// HDR, depth inverted, infinite far, dynamic resolution. No auto exposure: the title's FSR3 reads its default exposure
	// (FidelityFX's 1x1 R32G32 "DefaultExposure", 0 = exposure 1) with the title's own pre-exposure.
	// (HDR, inverted and infinite depth are not verified from the title's context flags.)
	uint32_t flags = 0x1u | 0x8u | 0x10u | 0x40u;
	if (Prof().taa && Prof().taa_hlx_flags != 0) flags = Prof().taa_hlx_flags; // (the TAA title's depth / HDR conventions)
	CalibratedHlxFlags(&flags); // (a calibrated static TAA: its measured depth convention)
	g_layout_hdr.store(CompositeHdr() ? 1 : 0);
	if (Ppsa38500TemporalWanted() && CompositeLdr() && CompositeRouteWanted()) {
		// (KYTY_PPSA38500_TEMPORAL) The display-referred scene is gamma-encoded; FidelityFX's LDR default is linear. FSR 4 (HLX FSR 4
		// and Full) gets the perceptual-colour flag: PPSA38500's calibrated 0x79 becomes 0x158. DLSS (its LDR mode expects
		// encoded colour already) and FSR 3.1.4 (Kyty) get 0x58, as without the switch. (David's 68c0ce0f5.)
		const auto network = g_session.Now().network;
		flags              = Temporal::DisplayFlags(flags, network == Upscale::Network::Fsr4 || network == Upscale::Network::Fsr4Full);
	} else if (CompositeLdr() && CompositeRouteWanted()) {
		flags &= ~(0x1u | 0x20u); // (display-referred scene: no HDR, no auto exposure)
	}
	if (const char* f = std::getenv("KYTY_NATIVE_UPSCALER_HLX_FLAGS")) flags = static_cast<uint32_t>(std::strtoul(f, nullptr, 0));
	if (pssr_flags != 0) flags = pssr_flags;
	g_layout_flags.store(flags, std::memory_order_release);
	return flags;
}

// The control buffer (shader code, descriptor tables, flags): once, for the upscaler and frame generation.
bool EnsureControl() {
	return CtlReady() || g_control.Open({.transparent_ui_alpha_one = Prof().taa_hl_replay});
}

// A PSSR packet's render-size regions: the packet's size; on a base-console entry whose title sets its own render size
// frame by frame (loader/pssrUnlock.h DynamicInputs, PPSA07631), at least the largest size its dynamic resolution allows
// now, so the size can change without a new layout (as the TAA route lays out for dynamic resolution).
void PssrRegionSize(const Snapshot& s, uint32_t* w, uint32_t* h) {
	*w = s.n.render.w;
	*h = s.n.render.h;
	if (Loader::PssrUnlock::DynamicInputs()) {
		uint32_t mw = 0, mh = 0;
		Loader::PssrUnlock::MaxRender(&mw, &mh);
		*w = std::max(*w, mw);
		*h = std::max(*h, mh);
	}
}

Picture::Upscale::Role RoleOf(unsigned res) { // (kExposure has none: no image of it is made)
	return static_cast<Picture::Upscale::Role>(res < kExposure ? res : res - 1u);
}
static_assert(kDepth == 1 && kMotion == 2 && kExposure == 3 && kReactive == 4 && kOutput == 6 && kDilatedDepth == 8);

// What the layout of the shared images depends on, for the invocation that starts the upscaler.
Picture::Upscale::LayoutFacts LayoutFactsOf(const Snapshot& s) {
	Picture::Upscale::LayoutFacts f;
	for (unsigned i = 0; i < kResCount; i++) {
		if (i == kExposure) continue;
		const auto& r  = s.res[i];
		auto&       to = f.source[static_cast<size_t>(RoleOf(i))];
		to.extent      = {r.t.Width5() + 1u, r.t.Height5() + 1u};
		to.format      = static_cast<uint32_t>(r.t.Format());
		to.present     = r.present;
		// (a velocity that mv_ue4.s converts is read through its own T#: its format was checked at the capture)
		to.usable      = r.present && (Prof().taa_mv_reconstruct && i == kMotion ? Plain2DShape(r.t) : Plain2D(r.t));
	}
	f.output       = {s.n.output.w, s.n.output.h};
	f.upscales     = GetMode() == Mode::Hlx;
	f.output_lines = static_cast<uint32_t>(TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load()));
	if (const auto level = LevelSize(g_level.load()); level.first != 0 && (f.output == Picture::Size {3840, 2160} || StartupSized())) {
		f.fixed_render = {level.first, level.second};
	}
	const auto target = TargetSize();
	f.target          = {target.first, target.second};
	f.packet          = s.stage == kPssrStage;
	if (f.packet) {
		PssrRegionSize(s, &f.packet_render.w, &f.packet_render.h);
		f.packet_keeps_output = PssrTonemapBridgeWanted();
	}
	f.taa              = Prof().taa;
	f.own_reactive     = Ppsa38500TemporalWanted();
	f.motion_two       = Prof().taa_raster;
	f.motion_rebuilt   = Prof().taa_mv_reconstruct;
	f.before_last_pass = CompositeRouteWanted();
	return f;
}
void LogLayout(const Picture::Upscale::LayoutFacts& facts, const Picture::Upscale::Fit& fit, const Picture::Upscale::ImageLayout& layout) {
	using Note         = Picture::Upscale::OutputNote;
	const auto &colour = g_layout.region[kColor], &output = g_layout.region[kOutput];
	if (facts.packet && layout.note == Note::Scaled) {
		LogJson("{\"event\":\"pssr_upscale_to\",\"size\":[%u,%u],\"render_max\":[%u,%u]}", output.w, output.h, colour.w, colour.h);
	} else if (facts.packet && layout.note != Note::None) {
		LogJson("{\"event\":\"hlx_output_kept\",\"route\":\"pssr\",\"why\":\"%s\",\"render_max_h\":%u,\"output_h\":%u}",
		        layout.note == Note::KeptForBridge ? "tonemap bridge" : "render above output", colour.h, facts.output_lines);
	} else if (layout.note == Note::KeptForRender && !g_output_kept_told.exchange(true)) {
		LogJson("{\"event\":\"hlx_output_kept\",\"why\":\"render above output\",\"render\":[%u,%u],\"output_h\":%u}", facts.fixed_render.w,
		        facts.fixed_render.h, facts.output_lines);
	}
	if (fit.on) {
		LogJson("{\"event\":\"upscaler_fit\",\"bytes\":%llu,\"bytes_without\":%llu,\"saved_mib\":%.1f,\"color\":[%u,%u],\"output\":[%u,%u],"
		        "\"output_from_extent\":%d,\"grows\":%d}",
		        static_cast<unsigned long long>(layout.bytes), static_cast<unsigned long long>(layout.bytes_unfitted),
		        (static_cast<double>(layout.bytes_unfitted) - static_cast<double>(layout.bytes)) / 1048576.0, colour.w, colour.h, output.w, output.h,
		        layout.output_as_target ? 1 : 0, g_fit.Grows());
	}
}

// On the start's own thread, once there is room: the shared images laid out for this frame's kind, and the server that makes them.
bool InitDevice(const Snapshot& s) {
	if (!EnsureControl()) {
		return false;
	}
	const auto facts  = LayoutFactsOf(s);
	const auto fit    = GetMode() == Mode::Hlx ? g_fit.Need() : Picture::Upscale::Fit {};
	const auto layout = Picture::Upscale::Plan(facts, fit);
	for (unsigned i = 0; i < kResCount; i++) g_layout.region[i] = i == kExposure ? Region {} : layout.At(RoleOf(i));
	g_fit_out_extent.store(layout.output_as_target);
	if (facts.packet) {
		g_pssr_layout_out_w.store(facts.output.w);
		g_pssr_layout_out_h.store(facts.output.h);
	}
	LogLayout(facts, fit, layout);
	uint64_t at = layout.bytes;
	if (GetMode() == Mode::Off) {
		at = 0; // (the choice went back to the title's own upscaler during the start: a stop follows)
	} else if (GetMode() == Mode::Hlx) {
		const auto images = at == 0 ? std::nullopt
		                            : g_session.Connect({.layout       = layout,
		                                                 .create_flags = [flags = facts.packet ? s.pssr_flags : 0u] { return CreateFlags(flags); },
		                                                 .pipelining   = !facts.packet});
		if (!images) {
			LogJson("{\"event\":\"error\",\"what\":\"hlx server\",\"bytes\":%llu}", static_cast<unsigned long long>(at));
			return false;
		}
		for (unsigned k = 0; k < Wire::kRegions; k++) g_layout.hlx[kHlxOrder[k]] = (*images)[k];
	} else if (at == 0 || !g_staging.Create(at, false)) {
		LogJson("{\"event\":\"error\",\"what\":\"staging buffer\",\"bytes\":%llu}", static_cast<unsigned long long>(at));
		return false;
	} else if (std::getenv("KYTY_NATIVE_UPSCALER_STAGING_FILL") != nullptr) {
		// (diagnostic) a recognisable pattern: a dump still showing it means no pack dispatch wrote there
		g_staging.Sync(true, false);
		std::memset(g_staging.cpu, 0xAB, at);
		g_staging.Sync(false, false);
	}
	g_layout.bytes = at;
	LogJson("{\"event\":\"device\",\"mode\":\"%s\",\"control_va\":\"0x%llx\",\"staging_va\":\"0x%llx\",\"staging_bytes\":%llu}",
	        ModeName(GetMode()), static_cast<unsigned long long>(CtlVa()), static_cast<unsigned long long>(g_staging.va),
	        static_cast<unsigned long long>(at));
	return true;
}
void ImagesGone() {
	g_layout.hlx = {};
	g_fit_out_extent.store(false);
}

// ---- Diagnostics: bounded CPU dumps of what pack produced -----------------------------------------
void Dump(const Snapshot& s, unsigned which) {
	const uint64_t id  = s.id;
	const char*    dir = std::getenv("KYTY_NATIVE_UPSCALER_DUMP_DIR");
	Region         r   = g_layout.region[which];
	r.w                = s.dims[which][0];
	r.h                = s.dims[which][1];
	if (r.bytes == 0 || r.w == 0 || r.h == 0) {
		return;
	}
	if (g_staging.cpu == nullptr) { // (a Kyty upscaler: the inputs go into images shared with the helper, no staging buffer)
		static std::atomic<bool> told {false};
		if (!told.exchange(true)) LogJson("{\"event\":\"dump_refused\",\"why\":\"no staging buffer with this upscaler\"}");
		return;
	}
	// Copied out first (tens of ms), then analysed on a thread of its own: the GPU waits on this boundary's gate
	// until the frame worker opens it, and statistics plus a PFM over 4K images take seconds (Demon's Souls stopped on
	// the watchdog while a dump held its gate).
	g_staging.Sync(true, true);
	auto copy = std::make_shared<std::vector<uint8_t>>(g_staging.cpu + r.offset,
	                                                   g_staging.cpu + r.offset + static_cast<uint64_t>(r.pitch) * r.h * r.bpp);
	g_staging.Sync(false, true);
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
			default: { uint16_t h; std::memcpy(&h, px + 2 * c, 2); return HalfToFloat(h); }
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

// ---- FSR3 working memory reclaim ----------------------------------------------------------------------
// While Kyty's upscaler replaces the title's FSR3, FSR3's own histories (253 MiB on PPSA26344) are unused: they give their memory back before the
// start, and take it again before FSR3 runs again; until then every FSR3 pass is skipped. Where they are is read from the four verified jobs' own
// bindings; inputs, output and exposure are never touched. KYTY_NATIVE_UPSCALER_RECLAIM=0: off.
// (Given back without a copy: the images are its history, which nobody writes while it does not run and which is out of date when it runs
// again. A copy needed as much memory again before the first byte was free: PPSA26344, 2026-12-23, ran out there.)
Memory::LentMemory g_pool {{[](uint64_t va, uint64_t bytes) {
	                            auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	                            return gem != nullptr ? gem->DemoteGuestRange(va, bytes, true) : 0;
                            },
                            [](uint64_t va, uint64_t bytes) {
	                            auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	                            return gem != nullptr ? gem->PromoteGuestRange(va, bytes) : 0;
                            }}};
std::map<std::string, std::pair<uint64_t, uint64_t>>         g_pool_res; // name -> (base, bytes), from the jobs' bindings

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
// From CaptureHost (game thread, g_mutex held): one binding of a verified FSR3 job.
void PoolNote(const char* name, const ShaderTextureResource& t) {
	if (g_pool.Located() || !ReclaimWanted()) return;
	const uint64_t base  = t.Base40();
	const uint64_t bytes = static_cast<uint64_t>(t.Width5() + 1u) * (t.Height5() + 1u) * FormatBytes(static_cast<uint32_t>(t.Format()));
	if (base != 0) g_pool_res[name] = {base, bytes};
}
// After a few dozen invocations: the pool's extent from the internal resources, minus every protected one.
void PoolPlanNow() {
	if (g_pool.Located() || !ReclaimWanted() || g_pool_res.empty()) return;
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
	std::vector<Memory::LentMemory::Range> ranges;
	if (hi > lo && covered * 100 >= (hi - lo) * 98) { // the persistent images are one contiguous run (nothing else between)
		ranges = {{lo, hi}};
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
	}
	std::string list;
	for (const auto& r: ranges) {
		char b[64];
		std::snprintf(b, sizeof(b), "%s[\"0x%llx\",\"0x%llx\"]", list.empty() ? "" : ",", static_cast<unsigned long long>(r.first),
		              static_cast<unsigned long long>(r.second));
		list += b;
	}
	LogJson("{\"event\":\"fsr3_pool\",\"span\":[\"0x%llx\",\"0x%llx\"],\"span_mib\":%.1f,\"covered_mib\":%.1f,\"ranges\":[%s]}",
	        static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi), (hi - lo) / 1048576.0, covered / 1048576.0, list.c_str());
	g_pool.SetRanges(std::move(ranges));
}
// FSR3's memory comes back, unless a Kyty upscaler was chosen again meanwhile: it would come back beside the helper that starts now. (Decide
// asks again should that start fail.)
void PoolTakeSoon() {
	g_pool.TakeSoon([] {
		// A helper being stopped goes first (5 s at most): its ~0.5 GB is free before FSR3's memory comes back.
		for (int i = 0; i < 100 && Upscale::StopAhead(g_session.Now()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
		if (!Upscale::GameUpscales(g_session.Now(), GetMode() == Mode::Hlx)) return true;
		g_session.ForgetServed();
		return false;
	});
}

// ---- Frame generation guides --------------------------------------------------------------------------
// (KYTY_FRAMEGEN=mako is set here: it needs no title profile, so LoadSettings may never run.)
std::atomic<int> g_framegen {Picture::Control::Mako::Selected()
                                 ? static_cast<int>(Picture::Control::Mako::DynamicSelected() ? FrameGenMode::MakoDynamic : FrameGenMode::Mako)
                                 : 0}; // FrameGenMode
// Memory guard. On the BC-250 the GPU's memory is the system's: Yotei holds ~12.7 GB of 15.2. Running out
// makes the kernel evict GPU buffers under the native rings (GPU page fault, reset) and kill processes.
// Frame generation takes 250 to 550 MiB of it (FgCost) and pauses only in an emergency (Memory::PauseRule). A last resort: in Gaming
// Mode (nothing but the emulator) it never acts; it keeps a cluttered session from the kernel's OOM killer.
// KYTY_FRAMEGEN_MEMORY_GUARD=0: off.
constinit Memory::PauseRule g_fg_pause;
namespace Guides = Picture::FrameGen;
std::mutex     g_fg_status_mutex;
std::string    g_fg_status;
std::atomic<int> g_fg_changes {0}; // SetFrameGen calls: a choice in the menu ends the automatic watch
void SetFgStatus(const std::string& s) {
	// The presenter's FgMemoryTick can come here with a wait it read before the menu switched frame generation off. SetFrameGen
	// stores the mode before its own call, so with the mode read under the lock no wait outlives the switch.
	std::lock_guard lock(g_fg_status_mutex);
	const auto      mode  = static_cast<FrameGenMode>(g_framegen.load());
	const bool      waits = !s.empty() && mode != FrameGenMode::Off;
	g_fg_status           = waits ? s : std::string();
	// A pause (memory, pressure, HLX starting: inventory C1) is a fallback while it lasts (G47). Each time: the same reason for
	// another frame generation is news (ReportFallback drops the rest). A failure has a row of its own, "framegen".
	if (!waits) {
		ImagePipeline::ClearFallback("framegen_pause");
	} else {
		ImagePipeline::ReportFallback("framegen_pause", FrameGenName(mode), "paused", s, true);
	}
}
Guides::RoleImages g_fg;        // the images frame generation reads
GuideCopy          g_guide_copy {g_control, g_fg};

bool Calibrating(); // (taa_static_v1: the title's TAA is still being calibrated; defined with the calibration below)
// KYTY_MAKO_FG_GUIDE_LINES=<360..2160> (off by default): with MAKO FG the guide planes hold at most this many lines instead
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
uint32_t GuideLines() {
	const bool mako = IsMako(static_cast<FrameGenMode>(g_framegen.load(std::memory_order_relaxed)));
	return Guides::GuideLines(Calibrating(), Prof().taa_guide_lines, mako ? MakoGuideLinesEnv() : 0u);
}
// Frame generation for the presenter: on, not paused, and (a statically discovered TAA) calibrated.
bool FgWanted() {
	const int m = g_framegen.load(std::memory_order_relaxed);
	return m != static_cast<int>(FrameGenMode::Off) && !g_fg_pause.Paused() &&
	       (IsMako(static_cast<FrameGenMode>(m)) || !Calibrating());
}
// The guide planes: for frame generation, or for the calibration (which reads them itself). MAKO FG's program reads
// none; Kyty's MAKO FG runtime (KYTY_MAKO_FG_VARIANT=flow or game: makoVariant.h) reads the depth and motion vectors.
bool FgUsesGuides() {
	return FgWanted() && (!IsMako(static_cast<FrameGenMode>(g_framegen.load(std::memory_order_relaxed))) ||
	                      Picture::Control::Mako::LocalSelected());
}
bool FgGuidesWanted() {
	return FgUsesGuides() || Calibrating();
}
// KYTY_FRAMEGEN_TRIM_CAL_PLANES=1 (dmorazasanchez, 4ef35f53): the calibration's two luminance planes per guide set only
// when the guide buffer is made while the calibration still collects (Calibrating()), not for every profile with a
// calibration block. A loaded or finished calibration never reads or writes them (the guide pack writes planes 2 and 3
// only under Calibrating() && planes >= 4), and the calibration state never returns to collecting (0 -> 1 -> 2). Saves
// 2 planes a set: about 45 MiB GTT at 720 guide lines and a 16:9 render. Unset: 4 planes for any profile with a
// calibration block, as before. Read once.
bool TrimCalPlanesWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_FRAMEGEN_TRIM_CAL_PLANES");
		return e != nullptr && e[0] == '1';
	}();
	return v;
}
// The guide buffer for a title that renders at most `render` and shows `output`.
Guides::GuideAsk FgGuideAsk(Picture::Size render, Picture::Size output) {
	return {.render      = render,
	        .lines       = GuideLines(),
	        .sets        = Guides::kSets,
	        .planes      = (TrimCalPlanesWanted() ? Calibrating() : Prof().taa_calibrate) ? 4u : 2u,
	        .without_hud = Prof().taa_hl_hash != 0 ? output : Picture::Size {}};
}
// The most the title renders at: what the chosen preset fixes, else the output (its own dynamic resolution goes up to it).
Picture::Size FgRenderSize(Picture::Size output) {
	const auto level = LevelSize(g_level.load()); // (presets apply to 4K output only: see ApplyLevel)
	return output == Picture::Size {3840, 2160} && level.first != 0 ? Picture::Size {level.first, level.second} : output;
}
// What frame generation holds here at 4K output, the most it can be.
Guides::Cost FgCost() {
	constexpr Picture::Size k4K {3840, 2160};
	return Guides::CostOf(Guides::LayOutGuides(FgGuideAsk(FgRenderSize(k4K), k4K)));
}
// What it takes when it starts or resumes.
long FgNeedMiB() {
	return FgCost().ToStart(g_fg.Ready());
}
// Whether the guide buffer is there for this frame. The first frame that asks starts to make it.
bool FgReady(const Snapshot& s) {
	using Phase = Gpu::LateBuffer::Phase;
	if (g_fg.State() == Phase::None && FgGuidesWanted()) {
		// A picture without HUD is as large as the display, which can be larger than the output of this first frame.
		Picture::Size output = s.n.output;
		if (Prof().taa_hl_hash != 0) output = {std::max(3840u, output.w), std::max(2160u, output.h)};
		g_fg.MakeSoon(FgGuideAsk(FgRenderSize(output), output), EnsureControl);
	}
	// Failed: off for the session, said once for each choice of frame generation. Not while the calibration alone wants the guides.
	if (g_fg.State() == Phase::Failed && FgUsesGuides()) {
		static std::atomic<int> told {-1};
		const int               m   = g_framegen.load();
		const int               key = g_fg_changes.load() * 16 + m; // (with the mode: SetFrameGen counts before it stores it)
		if (told.exchange(key) != key) {
			ImagePipeline::ReportFallback("framegen", FrameGenName(static_cast<FrameGenMode>(m)), "Off", "it could not start");
		}
	}
	return g_fg.Ready();
}
// This frame's depth and motion vectors for frame generation, and for a calibration. Caller holds g_mutex.
void FgEmit(Snapshot& s, uint32_t slot, unsigned& table, bool compute_ring, std::vector<uint32_t>& ib) {
	const GuideCopy::Needs needs {.title          = Prof(),
	                              .lines          = GuideLines(),
	                              .depth_inverted = (FgDepthFlags() & kDepthInverted) != 0,
	                              .luminance      = Calibrating()};
	g_guide_copy.Emit(s, needs, slot, table, compute_ring, ib);
}
// ---- A TAA found in the game's files but never studied (picture/adapters/calibration) --------------------------------
// While it is measured the game's own TAA runs, and nothing is upscaled or made between.
std::string CalibrationPath() { // beside the profile, unless KYTY_UPSCALER_CALIBRATION names it
	if (const char* e = std::getenv("KYTY_UPSCALER_CALIBRATION")) return e;
	std::string out = Prof().path;
	if (out.empty()) return {};
	if (out.ends_with(".json")) out.resize(out.size() - 5);
	return out + ".calibration.json";
}
Calibration::Calibrator& TheCalibration() {
	static auto& calibration = *[] { // (never freed: its thread runs until the process ends)
		const TitleProfile&              P = Prof();
		Calibration::Calibrator::Options o;
		o.wanted = P.taa_calibrate;
		for (const auto& path: P.taa_cal_buffers) o.rules.blocks.push_back({true, path});
		for (const auto& path: P.taa_cal_tables) o.rules.blocks.push_back({false, path});
		o.rules.jitter_from_image = P.taa_jitter_from_image;
		o.buffer_bytes            = P.taa_cal_buffer_bytes;
		o.file                    = {CalibrationPath(), P.sha256, P.taa_hash};
		o.own_thread              = P.taa_composite_table;
		return new Calibration::Calibrator(std::move(o));
	}();
	return calibration;
}
bool Calibrating() { return Prof().taa_calibrate && TheCalibration().Measuring(); }
bool CalibratedExposure() { // the TAA writes colour x exposure, so the upscaler's output is scaled likewise
	const auto* found = TheCalibration().Found();
	return found != nullptr && found->exposure.has_value();
}
bool CalibratedHlxFlags(uint32_t* flags) {
	const auto* found = TheCalibration().Found();
	if (found != nullptr) *flags = Calibration::CreationFlags(*found, Prof().taa_depth_linear);
	return found != nullptr;
}
// The worker, as guide set `k` completes while calibrating.
void CalFeed(int k) {
	const auto  set = g_fg.sets.At(k);
	const auto& f   = set.frame;
	const auto& cp  = set.luminance;
	if (!cp.valid || !g_fg.Ready()) return;
	const uint8_t* base = g_fg.Buffer().Cpu();
	const auto     at   = [base](uint64_t off) { return reinterpret_cast<const float*>(base + off); };
	g_fg.Buffer().Sync(true, true);
	auto sample = Calibration::SampleOf({.frame       = f.seq,
	                                     .input       = at(cp.in_off),
	                                     .output      = at(cp.out_off),
	                                     .depth       = at(f.depth.offset),
	                                     .motion      = reinterpret_cast<const uint32_t*>(at(f.motion.offset)),
	                                     .input_size  = {cp.in_w, cp.in_h},
	                                     .output_size = {cp.out_w, cp.out_h},
	                                     .depth_size  = {f.depth.width, f.depth.height},
	                                     .motion_size = {f.motion.width, f.motion.height},
	                                     .pitch       = g_fg.Layout().pitch,
	                                     .factor      = f.factor,
	                                     .render      = {f.render_w, f.render_h}});
	g_fg.Buffer().Sync(false, true);
	TheCalibration().AddPicture(std::move(sample));
}
} // namespace

namespace {
// From the worker: the boundary's EOP passed (the copies are in memory) or the boundary was abandoned.
void FgComplete(int k, bool reached) {
	const bool calibrating = Calibrating(); // (frame generation waits for it: the set is free again when it has been read)
	if (reached && calibrating) CalFeed(k);
	if (reached && !calibrating) {
		g_fg.sets.Complete(k);
	} else {
		g_fg.sets.Drop(k);
	}
}

// ---- The upscaler's frames ----------------------------------------------------------------------------------------
struct FrontFrame: Upscale::OwedFrame {
	std::shared_ptr<const Snapshot> captured;
};
const Snapshot& CapturedOf(const Upscale::OwedFrame& f) {
	return *static_cast<const FrontFrame&>(f).captured;
}
// The end of this frame's commands is to be waited for, and with a gate its picture. Caller holds g_mutex.
void OweFrame(const std::shared_ptr<Snapshot>& s) {
	auto f     = std::make_shared<FrontFrame>();
	f->id      = s->id;
	f->numbers = s->n;
	if (s->gated) { // (only then has the start ended, whose thread writes g_layout; and only then does anybody ask for these sizes)
		const auto& out   = g_layout.region[kOutput];
		f->numbers.render = {s->dims[kColor][0], s->dims[kColor][1]};
		f->numbers.output = {std::min(s->dims[kOutput][0], out.w), std::min(s->dims[kOutput][1], out.h)}; // (the output resolution setting)
	}
	f->gated        = s->gated;
	f->compute_ring = s->compute_ring;
	f->pipelining   = s->stage != kPssrStage;
	f->late_reader  = s->stage == kPssrStage;
	f->captured     = s;
	g_worker.Owe(std::move(f));
	StartWorker();
}

// The frame worker's hooks (picture/upscale/frameWorker.h).
void BetweenFrames() {
	g_session.StopWhenDrained([] {
		std::lock_guard lock(g_mutex); // (TakeBoundary holds it from letting a frame in until OweFrame)
		return g_worker.OwesNothing();
	});
}
Upscale::Way WayOfFrame() {
	const Mode mode = GetMode();
	return mode == Mode::Hlx ? Upscale::Way::Upscale : mode == Mode::Roundtrip || mode == Mode::Passthrough ? Upscale::Way::Copy : Upscale::Way::None;
}
void CompleteNumbers(Upscale::FrameNumbers& n) {
	if (g_hlx_reset.exchange(false)) n.reset = 1u; // (it stays with the frame, should that be sent a second time)
	// The Sharpening row's for this game; -1 (Game): what the title passes its own upscaler (a TAA title passes none).
	if (const int sharp = g_sharpness.load(); sharp >= 0) {
		n.sharpen   = sharp > 0 ? 1u : 0u;
		n.sharpness = static_cast<float>(sharp) / 10.0f;
	}
}

// For tools/verify_contract.py --log: decoded from the descriptors the named jobs were verified with.
void LogResources(const Snapshot& s) {
	std::string list;
	for (unsigned i = 0; i < kResCount; i++) {
		const auto& r = s.res[i];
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
	LogJson("{\"event\":\"resources\",\"invocation\":%llu,\"resources\":[%s]}", static_cast<unsigned long long>(s.id), list.c_str());
}
// KYTY_NATIVE_UPSCALER_DUMP_COUNT frames (8 at most): the first, then every KYTY_NATIVE_UPSCALER_DUMP_EVERY-th.
void DumpSome(const Snapshot& s) {
	static const unsigned count = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DUMP_COUNT");
		return v != nullptr ? std::min(8u, static_cast<unsigned>(std::strtoul(v, nullptr, 10))) : 0u;
	}();
	static const unsigned every = [] {
		const char* v = std::getenv("KYTY_NATIVE_UPSCALER_DUMP_EVERY");
		return v != nullptr ? std::max(1u, static_cast<unsigned>(std::strtoul(v, nullptr, 10))) : 60u;
	}();
	static unsigned dumped = 0;
	if (dumped >= count || (s.id != 1 && s.id % every != 0)) return;
	dumped++;
	for (unsigned i = 0; i < kResCount; i++) {
		if (i != kExposure) Dump(s, i);
	}
}
void LogGuides(const Snapshot& s, bool reached) {
	LogJson("{\"event\":\"framegen_boundary\",\"invocation\":%llu,\"reached\":%d,\"set\":%d,\"render\":[%u,%u],"
	        "\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"frame_ms\":%.4g,\"mv_scale\":[%.6g,%.6g],\"jitter\":[%.4g,%.4g]}",
	        static_cast<unsigned long long>(s.id), reached ? 1 : 0, s.fg_set, s.dims[kDepth][0], s.dims[kDepth][1],
	        s.n.near_plane, s.n.far_plane, s.n.fov_y, s.n.frame_ms, s.n.motion_scale[0], s.n.motion_scale[1], s.n.jitter[0], s.n.jitter[1]);
}
void LogFrame(const Snapshot& s, uint8_t reset) {
	LogJson("{\"event\":\"camera\",\"invocation\":%llu,\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"meters\":%.6g,\"sharpen\":%u,\"sharpness\":%.4g}",
	        static_cast<unsigned long long>(s.id), s.n.near_plane, s.n.far_plane, s.n.fov_y, s.n.metres_per_unit, s.n.sharpen, s.n.sharpness);
	LogJson("{\"event\":\"boundary\",\"invocation\":%llu,\"mode\":\"%s\",\"render\":[%u,%u],\"output\":[%u,%u],\"jitter\":[%.6g,%.6g],"
	        "\"mv_scale\":[%.6g,%.6g],\"pre_exposure\":%.6g,\"reset\":%d,\"frame_ms\":%.4g}",
	        static_cast<unsigned long long>(s.id), ModeName(GetMode()), s.n.render.w, s.n.render.h, s.n.output.w, s.n.output.h, s.n.jitter[0], s.n.jitter[1],
	        s.n.motion_scale[0], s.n.motion_scale[1], s.n.pre_exposure, reset, s.n.frame_ms);
}
void FrameInputsDone(const Upscale::OwedFrame& f, bool reached) {
	const Snapshot& s     = CapturedOf(f);
	const bool      noted = s.id <= 4 || s.id % 600 == 0;
	if (s.fg_set >= 0) FgComplete(s.fg_set, reached);
	if (!s.gated) {
		if (noted) LogGuides(s, reached);
		return;
	}
	if (!reached) {
		if (s.stage == kPssrStage) g_hlx_reset.store(true); // (a PSSR frame the helper never saw: its history restarts)
		return;
	}
	if (s.id <= 2) LogResources(s);
	DumpSome(s);
	if (noted) LogFrame(s, f.numbers.reset);
}

// KYTY_NATIVE_UPSCALER_STALL: from the GPU's two clock stamps, how long frames stood at their gates. The frame 8 back has long resumed.
void MeasureStall(uint64_t now, float upscaler_ms) {
	if (!StallWanted() || now <= 8) return;
	static double   sum = 0, longest = 0;
	static unsigned stalls = 0;
	auto*           p      = reinterpret_cast<volatile uint64_t*>(CtlCpu() + kStamps + ((now - 8) % kSlots) * 16u);
	const uint64_t  from = p[0], to = p[1];
	p[0] = 0;
	p[1] = 0;
	if (from == 0 || to <= from || to - from >= 100000000ull) return;
	const double ms = static_cast<double>(to - from) * 1e3 / 100e6; // 100 MHz GPU clock (BC-250)
	sum += ms;
	longest = std::max(longest, ms);
	if (++stalls % 300 != 0) return;
	LogJson("{\"event\":\"hlx_stall\",\"invocation\":%llu,\"stall_ms_mean\":%.3f,\"stall_ms_max\":%.3f,\"hlx_gpu_ms_last\":%.3f}",
	        static_cast<unsigned long long>(now), sum / 300, longest, static_cast<double>(upscaler_ms));
	sum = longest = 0;
}
void FrameServed(const Upscale::OwedFrame& f, const Upscale::FrameAnswer& a) {
	const Snapshot& s = CapturedOf(f);
	if (a.end == Upscale::FrameEnd::Ok) {
		g_last_hlx_ms = a.gpu_ms;
		if (g_session.ServedInARow() >= 180 && s.stage != kPssrStage) g_pool.GiveSoon(); // FSR3's working memory has been idle for ~3 s
	} else if (s.stage == kPssrStage) {
		std::fprintf(stderr, "[native PSSR] helper failed for boundary %llu (packet %llu): spatial output\n", static_cast<unsigned long long>(s.id),
		             static_cast<unsigned long long>(s.source_id));
	}
	MeasureStall(s.id, a.gpu_ms);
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
		                              "this game supports only the dynamic mode"); // (G47 C9)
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
	// The catalog's labels (beta/image-options.json). Which upscaler the game has is in the log's fingerprint line.
	if (u == UpscalerKind::Hlx) return "HLX FSR 4.1.2 Lite";
	if (u == UpscalerKind::HlxDlss) return "HLX DLSS (Model E)";
	if (u == UpscalerKind::Fsr3) return "FSR 3.1.4 (Kyty)";
	if (u == UpscalerKind::HlxFull) return "HLX FSR 4.1.2 Full";
	return "Game's own";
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
		const bool hlx_on = g_upscaler.load() != static_cast<int>(UpscalerKind::Game) && Upscale::IsUp(g_session.Now());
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
bool GameStretches() {
	return Prof().taa_composite_hash != 0;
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

// What an upscaler takes at these heights: the measured figure the menu shows (image-options.json, "memory"). -1: not measured.
long NeedMiB(UpscalerKind up, int render_h, int output_h) {
	using IP = ImagePipeline::Upscaler;
	constexpr IP kRow[] = {IP::Game, IP::Fsr4Lite, IP::Dlss, IP::Fsr31, IP::Fsr4Full}; // (UpscalerKind's order)
	static_assert(std::size(kRow) == static_cast<size_t>(UpscalerKind::Count));
	return ImagePipeline::UpscalerMiB(kRow[static_cast<size_t>(up)], render_h, output_h, g_fit.On());
}
// KYTY_HLX_MEMORY_GUARD=0: an upscaler starts even where it does not fit (a helper is then what the kernel ends first; FSR 3.1 runs in
// this process, and other programs go).
bool RoomGuardOn() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_HLX_MEMORY_GUARD");
		return v == nullptr || v[0] != '0';
	}();
	return on;
}
// Whether `up` fits beside the title. `given_back`: what goes back before it starts.
Memory::Room RoomFor(UpscalerKind up, int render_h, int output_h, long given_back, const char* where) {
	const auto ms   = Memory::ReadSystemMemory(true);
	const long need = NeedMiB(up, render_h, output_h);
	const auto room = RoomGuardOn() ? Memory::Judge(ms, need, given_back) : Memory::Room::Fits;
	LogJson("{\"event\":\"upscaler_room\",\"where\":\"%s\",\"upscaler\":\"%s\",\"render_h\":%d,\"output_h\":%d,\"answer\":\"%s\",\"need_mib\":%ld,"
	        "\"given_back_mib\":%ld,\"available_mib\":%ld,\"swappable_mib\":%ld,\"gpu_mib\":%ld,\"gpu_limit_mib\":%ld}",
	        where, UpscalerName(up), render_h, output_h, Memory::Name(room), need, given_back, ms.available, ms.swappable, ms.gpu, ms.gpu_limit);
	return room;
}
// On the start's own thread, before anything is allocated: the title's own FSR3 gives its memory back first, and a start that would not fit
// even then does not happen (the title's own upscaler goes on, untouched).
bool MakeRoom(const Snapshot& s) {
	if (GetMode() != Mode::Hlx) return true;
	const auto up       = static_cast<UpscalerKind>(g_upscaler.load());
	const bool own_fsr3 = !Prof().taa && s.stage != kPssrStage;
	if (own_fsr3 && ReclaimWanted()) { // (its images are located some 60 frames after the check that lets a start happen)
		const double until = MonoSec() + 5.0;
		while (!g_pool.Located() && MonoSec() < until) std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	const auto level    = LevelSize(g_level.load());
	const bool sized    = level.second != 0;
	const int  render_h = s.stage == kPssrStage || !sized ? static_cast<int>(s.res[kColor].t.Height5() + 1u) : static_cast<int>(level.second);
	const int  output_h = s.stage == kPssrStage || sized ? TargetHeight(up, g_output_h.load()) : 2160;
	if (RoomFor(up, render_h, output_h, g_pool.MiB(), "start") != Memory::Room::Fits) {
		g_session.RefuseForMemory();
		return false;
	}
	g_pool.Give();
	return true;
}

void ApplySettings(const Settings& in) {
	if (!TitleSupported()) return;
	g_auto.store(false); // an explicit choice (the menu, or auto mode itself) replaces the automatic one
	if (!UpscalerAvailable(in.upscaler)) { // (the menu does not offer it then)
		RefuseUpscaler(in.upscaler, kFullNotHere);
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		return;
	}
	if (in.upscaler != UpscalerKind::Game && static_cast<int>(in.upscaler) != g_upscaler.load() && !Upscale::IsUp(g_session.Now())) {
		// (Frame generation steps aside while it starts, but keeps its guide buffer.
		// Its start gives FSR3's memory back first, and looks again: MakeRoom.)
		const auto level    = LevelSize(in.level);
		const int  render_h = level.second != 0 ? static_cast<int>(level.second) : 2160;
		const long back     = g_pool.MiB() + (FgWanted() ? FgCost().given_back : 0);
		if (RoomFor(in.upscaler, render_h, TargetHeight(in.upscaler, in.output_h), back, "choice") != Memory::Room::Fits) {
			RefuseUpscaler(in.upscaler, "there is not enough memory for it right now");
			return;
		}
	}
	if (static_cast<int>(in.upscaler) != g_upscaler.load()) { // (not at a render size's change: that comes here too)
		g_full_missing = false; // (another choice: Full is no longer the one asked)
		ForgetRefusal();
		g_render_size.ForgetRefused();
	}
	const int output_h = in.output_h == 1800 || in.output_h == 1440 ? in.output_h : 0;
	const int target_h = TargetHeight(in.upscaler, output_h);
	int       level    = in.preset == Preset::Custom ? in.level : PresetLevelFor(in.preset, target_h);
	// The Render resolution row names a size. It stays that size when this call changes something else: the preset is only the name of
	// the ratio it has at the present target, another size at the next one (1080p is Performance at 4K; that is 720p at 1440p).
	const auto rr       = RrChoice();
	const bool row_size = Prof().drs && in.level == g_level.load() && static_cast<int>(in.preset) == g_preset.load() &&
	                      (rr.kind == RR::Kind::Fixed || (rr.kind == RR::Kind::Scale && g_rr_best.load() >= 0));
	if (row_size) level = RR::LevelFor(rr, g_rr_best.load(), (2160 - target_h) / 72);
	if (const int l = RrCompositeLevel(); l > 0) level = l; // (the render mode table's size holds until the next start)
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes. Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (for a start in between that has read the
	// old one). At worst one restart too many.
	const bool other   = static_cast<int>(in.upscaler) != g_upscaler.load();
	const bool changed = other || (in.upscaler != UpscalerKind::Game && (level != g_level.load() || output_h != g_output_h.load()));
	const auto stop_old = [&] {
		if (Upscale::StopNeeded(g_session.Now(), changed)) RequestHlxStop();
	};
	stop_old();
	if (level != g_level.load()) g_hlx_reset = true;
	g_upscaler  = static_cast<int>(in.upscaler);
	g_level     = level;
	g_output_h  = output_h;
	g_preset    = row_size ? PresetOfLevel(level) : static_cast<int>(in.preset);
	if (in.upscaler != UpscalerKind::Game && other) { // (after the choice is stored: a start from here on is the new one's)
		g_session.NewAttempt();
		g_hlx_reset = true; // the other network starts its own history
	}
	stop_old();
	// (live: the next frame's) A sharpness other than the one in use is the former menu's FSR 3.1 row (KYTY_MENU_LEGACY).
	if (in.sharpness != g_sharpness.load()) Libs::Graphics::PostFx::SetSharpenStep(in.sharpness >= 0 && in.sharpness <= 10 ? in.sharpness : -1, false);
	ApplySharpen();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), level, output_h, g_sharpness.load());
}

void ClearRefusal() {
	ForgetRefusal();
	g_full_missing = false;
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
bool JitterRefused(); // (the TAA's, for so long that the player is told; defined with TheTaa)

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
	const uint32_t rw = s.n.render.w, rh = s.n.render.h, ow = s.n.output.w, oh = s.n.output.h;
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
		std::string reason;
		{
			std::lock_guard lock(g_check_mutex);
			reason = g_check_reason;
		}
		LogJson("{\"event\":\"runtime_check\",\"verified\":0,\"verified_invocations\":%d,\"reason\":\"%s\"}", g_verified_n.load(), reason.c_str());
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
		g_check_render = (s.n.render.w << 16u) | (s.n.render.h & 0xffffu);
		g_check_output = (s.n.output.w << 16u) | (s.n.output.h & 0xffffu);
	}
	if (g_verified_n.fetch_add(1) + 1 == kVerifyNeeded && !RuntimeVerified()) {
		g_runtime_verified.store(true, std::memory_order_release);
		OnVerified();
	}
}

// What runs instead of the upscaler asked for (FallbackTick, Status). `running` "": it runs as asked; `waits`: ends by itself
// or at the next start; `first`: the upscaler has not started yet. The texts are the player's: the causes are in the log
// (runtime_check, pssr_packet, composite_route_waits, hlx_failed, hlx_start_failed).
struct UpState {
	std::string asked, running, why;
	bool        waits = false, first = false;
};
UpState UpscalerState() {
	const auto        up           = static_cast<UpscalerKind>(g_upscaler.load());
	const bool        pssr         = Loader::PssrUnlock::Enabled();
	const bool        full_missing = g_full_missing.load();
	const std::string instead      = pssr ? kPlainScaling : UpscalerName(UpscalerKind::Game);
	UpState           st;
	st.asked = UpscalerName(full_missing ? UpscalerKind::HlxFull : up);
	const auto runs = [&st](std::string running, std::string why, bool waits = false, bool first = false) {
		st.running = std::move(running);
		st.why     = std::move(why);
		st.waits   = waits;
		st.first   = first;
		return st;
	};
	// Both routes: the upscaler's program is not there (nullptr: it is, or it starts)
	bool        set_up_later = false;
	const char* gone         = nullptr;
	if (up == UpscalerKind::HlxDlss && HlxDlssMissing()) {
		set_up_later = true;
		gone         = "Kyty sets it up at the next game start (about 5 minutes, needs internet)";
	} else if (const auto failed = g_session.Now().failed; failed == Upscale::FailedAt::Frame) {
		gone = g_session.NoRoom() ? "there was not enough memory for it" : "it stopped by itself";
	} else if (failed == Upscale::FailedAt::Start) {
		gone = up != UpscalerKind::Fsr3 && HlxNotSetUp() ? "its files are missing" : g_session.NoRoom() ? "there was not enough memory for it" : "it could not start";
	}
	if (pssr) {
		if (!PssrSession()) return st; // (KYTY_NATIVE_PSSR=linear or probe, a diagnostic: no upscaler is meant to run)
		// The spatial pass writes a frame the upscaler does not take: for more than 5 s it is said, a start at once.
		const auto        packets = g_pssr.Now();
		const int64_t     since   = packets.plain_since_ms;
		const char* const r       = packets.plain_reason;
		const bool        spatial = since != 0 && r != nullptr;
		const bool        lasts   = spatial && MonoSec() - static_cast<double>(since) / 1e3 >= 5.0;
		const auto        is      = [r](const char* code) { return std::strcmp(r, code) == 0; };
		if (up == UpscalerKind::Game) {
			return lasts ? runs(instead, "with PSSR the game has no upscaler of its own. Choose another Upscaler") : st;
		}
		if (gone != nullptr) return runs(instead, gone, set_up_later);
		const int64_t unwritten = packets.unwritten_ms;
		if (unwritten < 0) return runs("no upscaler yet", "it starts with the game's first 3D scene", true, true);
		if (unwritten >= 5000) return runs("Off", "it can't use this game's PSSR picture"); // (nothing stands in: the pssr_packet line has why)
		if (!spatial && g_pssr.Upscaled().load() == 0) return runs("no upscaler yet", "", true, true); // (packets, none written so far)
		if (spatial && is("starting")) return runs(instead, "", true, true);
		if (lasts) {
			if (is("memory")) return runs(instead, kWaitsMemory, true);
			if (is("contract")) return runs(instead, "it can't use this game's PSSR picture");
			if (is("settings")) return runs(instead, "the chosen Frame generation does not work with PSSR");
			if (is("layout") || is("unavailable")) return runs(instead, "it is restarting", true);
			return runs(instead, "it can't keep up with the game right now", true); // (busy, pack)
		}
	} else {
		if (up == UpscalerKind::Game || !TitleSupported()) return st;
		if (!RuntimeVerified()) { // (a check that failed can still pass later: both are asked)
			if (g_fail_written.load()) return runs(instead, "Kyty's upscalers can't read this game's picture");
			return runs(instead, "it starts with the game's first 3D scene", true, true);
		}
		if (gone != nullptr) return runs(instead, gone, set_up_later);
		// (before the start's state: the composite route asks for the device only with a size it takes)
		if (CompositeSdrOnly() && g_title_hdr.load() && GetMode() == Mode::Hlx) {
			return runs(instead, "Kyty's upscalers work only without HDR in this game");
		}
		if (const Picture::Size size = g_render_size.RefusedSize(); size.w != 0 && CompositeRouteWanted()) {
			return runs(instead, "this scene is " + std::to_string(size.w) + "x" + std::to_string(size.h) + ", a size it can't take", true);
		}
		if (JitterRefused()) return runs(instead, kUnusable, true);
		if (Calibrating()) return runs(instead, "Kyty is learning this game's picture, about a minute of play", true);
		if (!Upscale::IsUp(g_session.Now())) return runs(instead, "", true, true);
	}
	return full_missing ? runs(UpscalerName(UpscalerKind::Hlx), kFullNotHere) : st;
}
} // namespace

std::string Status() {
	if (!Loader::PssrUnlock::Enabled() && !TitleSupported()) return "";
	const auto     up    = static_cast<UpscalerKind>(g_upscaler.load());
	const bool     runs  = up != UpscalerKind::Game && UpscalerState().running.empty(); // (a Kyty upscaler, as asked)
	const uint32_t o     = g_last_output.load();
	std::string    out;
	const auto     add = [&out](const std::string& text) { out += (out.empty() ? "" : " ") + text; };
	if (const float ms = g_last_hlx_ms.load(); runs && ms > 0.0f) {
		char line[64];
		std::snprintf(line, sizeof(line), "The upscaler takes %.1f ms a frame.", static_cast<double>(ms));
		add(line);
	}
	if (Prof().drs && g_level.load() >= 0 && o != 0 && o != ((3840u << 16u) | 2160u)) { // (as ApplyLevel)
		add("Render resolution has no effect here: the game's output is not 4K.");
	}
	if (runs && up == UpscalerKind::Hlx && !HlxTierNote().empty()) { // (HelixSR's skip list; the hlx_tier line has the set)
		add("A slower version runs: a game once ended while the fast one was being prepared. To try it again: Decky, Flags, Upscaler.");
	}
	return out;
}

// The upscaler row's fallback (gaps.md G47): UpscalerState or a refusal of ApplySettings into ImagePipeline's store (the
// menu's header, notice and plan file); cleared when it runs as asked. The only place that reports or clears the row. The
// Sharpening row follows what runs (inventory F1): with the title's own upscaler running in place of Kyty's, PostFX CAS
// takes the step; back on Kyty's, its own sharpening again. From the menu's tick (presents and direct flips), every half
// second at most.
void FallbackTick() {
	using Clock = std::chrono::steady_clock;
	static Clock::time_point last {};
	static bool              cas_stand_in = false;
	const auto               now = Clock::now();
	const bool pssr_route = Loader::PssrUnlock::Enabled(); // (a title with the route and no upscaler profile: its notice only)
	if (now - last < std::chrono::milliseconds(500) || (!TitleSupported() && !pssr_route)) return;
	last                 = now;
	if (pssr_route) EnsureTaaSettings(); // (the upscaler the settings choose, before the first packet)
	const auto  up       = static_cast<UpscalerKind>(g_upscaler.load());
	// (taa.upsampling_shader_hashes) the engine's TAA upsampling follows the upscaler asked for: on with Kyty's, so it
	// writes at the output size; the game's own value with the game's.
	if (!Prof().taa_upsampling_hashes.empty()) Loader::RenderDrsBounds::WantUpsampling(up != UpscalerKind::Game);
	if (up == UpscalerKind::Hlx) (void)HlxTierNote(); // (its log line, hlx_tier, comes also when no menu is opened)
	// A frame refused for its jitter has no frame generation guides either, whichever upscaler runs.
	if (JitterRefused() && FgGuidesWanted() && !Calibrating()) {
		ImagePipeline::ReportFallback("framegen_inputs", FrameGenName(FrameGen()), "paused", kUnusable, true);
	} else {
		ImagePipeline::ClearFallback("framegen_inputs");
	}
	// The HLX DLSS backend row (G50): Vulkan asked, the helper says it serves on D3D12 (an older helper says nothing:
	// unknown, not reported). The helper reads KYTYPS5_HLX_BACKEND, else KYTY_HLX_BACKEND (hlx_vulkan.cpp).
	{
		const char* b = std::getenv("KYTYPS5_HLX_BACKEND");
		if (b == nullptr || b[0] == '\0') b = std::getenv("KYTY_HLX_BACKEND");
		const bool vulkan_asked = b != nullptr && std::strcmp(b, "vulkan") == 0;
		const auto runs         = g_session.RunsOn();
		if (vulkan_asked && up == UpscalerKind::HlxDlss && Upscale::IsUp(g_session.Now()) && runs.on == Wire::kRunsD3d12) {
			std::string w = runs.why;
			if (w.empty()) w = "the helper did not take its Vulkan route";
			static std::string logged; // (GameMenuTick: one thread at a time)
			if (w != logged) {
				logged = w;
				LogJson("{\"event\":\"hlx_backend\",\"asked\":\"vulkan\",\"runs\":\"d3d12\",\"why\":%s}",
				        nlohmann::json(w).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).c_str());
			}
			ImagePipeline::ReportFallback("hlx_backend", "Vulkan", "D3D12", "it did not start on this PC");
		} else {
			ImagePipeline::ClearFallback("hlx_backend");
		}
	}
	// (a helper that ended is being cleared away, 5 s at most: how it ended, the reason to give, is known after that)
	if (const auto run = g_session.Now(); run.failed == Upscale::FailedAt::Frame && Upscale::StopAhead(run)) return;
	const UpState st = UpscalerState();
	std::string   refused, refused_why;
	{
		std::lock_guard lock(g_up_refused_mutex);
		refused     = g_up_refused;
		refused_why = g_up_refused_why;
	}
	if (!refused.empty()) { // (names the choice that stays, not what stands in for it while it starts: the menu sets the row to it)
		ImagePipeline::ReportFallback("upscaler", refused, up == UpscalerKind::Game && pssr_route ? kPlainScaling : UpscalerName(up), refused_why);
	} else if (st.running.empty()) {
		ImagePipeline::ClearFallback("upscaler");
	} else {
		ImagePipeline::ReportFallback("upscaler", st.asked, st.running, st.why, st.waits);
	}
	const bool stand_in = st.running == UpscalerName(UpscalerKind::Game) && !st.first;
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
		Picture::Fsr3Description::Bytes description;
		if (!Read(params, description.data(), description.size())) {
			return;
		}
		s.n = Picture::Fsr3Description::Numbers(description);
		for (unsigned i = 0; i < kSourceCount; i++) {
			auto& r   = s.res[i];
			r.handle  = At<uint64_t>(params + Picture::Fsr3Description::kImages[i]);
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
			if (!g_pool.Located() && g_sequence >= 60 && g_sequence < 120) {
				const int ph = At<int32_t>(job + (kind ? 0x9408 + b * 8 : 0x8f04 + b * 4));
				ShaderTextureResource pt {};
				if (ph >= 0 && ph < 65536 && Read(table + static_cast<uint64_t>(ph) * 0x54, pt.fields, 32)) {
					PoolNote(name, pt);
				}
			} else if (!g_pool.Located() && g_sequence >= 120) {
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
		g_last_output = (s.n.output.w << 16u) | (s.n.output.h & 0xffffu);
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

// ---- A game's own TAA (picture/adapters/taa) ---------------------------------------------------------------------
// The adapter finds the pass and reads it; what it found is handed on from here: to the boundary at that very dispatch, to the later pass
// that converts the TAA's result, or to the last pass of the frame. All under g_mutex.
namespace {
Taa::Adapter&             TheTaa();       // (defined below, with what it is made of)
std::shared_ptr<Snapshot> g_consumer_taa; // the last TAA run, until its converter comes
// KYTY_HLX_EARLY_GUIDES=0: the composite copies depth and motion itself, as before (the title has reused them by then).
bool EarlyGuidesWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_HLX_EARLY_GUIDES");
		return e == nullptr || e[0] != '0';
	}();
	return v;
}
uint64_t                  g_deferred_taa_sequence = 0;
// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1: the game's TAA always runs, and the upscaler takes its result at the last pass, with no jitter.
// KYTY_UPSCALER_KEEP_TAA_HASHES=1: only while a pass runs that the profile lists (keep_taa_shader_hashes). KYTY_UPSCALER_KEEP_TAA_LOG=1 logs
// the passes there are. All for a last pass that reads a table.
Taa::KeepTaa& KeepTaaHere() {
	static auto& keep = *[] {
		const auto on = [](const char* name) {
			const char* v = std::getenv(name);
			return Prof().taa_composite_table && v != nullptr && v[0] == '1';
		};
		return new Taa::KeepTaa({.always     = on("KYTY_UPSCALER_COMPOSITE_KEEP_TAA"),
		                         .by_pass    = on("KYTY_UPSCALER_KEEP_TAA_HASHES"),
		                         .passes     = Prof().taa_keep_taa_hashes,
		                         .hdr_passes = Prof().taa_keep_taa_hashes_hdr,
		                         .log        = on("KYTY_UPSCALER_KEEP_TAA_LOG")});
	}();
	return keep;
}
// Asked once a frame, at its TAA; what follows in the frame asks g_handover.
bool CompositeKeepsTaa() { return KeepTaaHere().NextFrame(); }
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
bool CompositeRouteWanted() {
	return StartupSized() && Prof().taa_composite_hash != 0 && g_level.load() > 0 && GetMode() == Mode::Hlx && !PssrSession();
}
// The versions of PPSA38500 the TAA and PSSR routes below are for (01.003.001 added 2026-12-22). The profile's TAA shader
// hash is checked beside it, so a version that draws with other shaders still gets nothing.
bool Ppsa38500RouteVersion(const std::string& version) {
	return version == "01.002.001" || version == "01.003.001";
}
// What that TAA's table holds beside the four images (KYTY_PPSA38500_TEMPORAL=0: not used): the reactive mask for the upscaler's own, the
// projection matrix for its camera, and frames that are taken only when they are exact. Null: not here. From dmorazasanchez's fork (68c0ce0f5,
// a195117ee, db9e8a254).
const TemporalInputs* TemporalInputsHere() {
	static const std::optional<TemporalInputs> inputs = []() -> std::optional<TemporalInputs> {
		std::string id, version;
		const char* e = std::getenv("KYTY_PPSA38500_TEMPORAL");
		if ((e != nullptr && std::strcmp(e, "0") == 0) || !Prof().taa_composite_table || Prof().taa_hash != 0xbe611ec637b50b49ull ||
		    !Loader::SystemContentParamSfoGetString("TITLE_ID", &id) || // (its other regions' IDs too)
		    std::strcmp(ImagePipeline::Catalog::CanonicalTitle(id.c_str()), "PPSA38500") != 0 ||
		    !Loader::SystemContentParamSfoGetString("APP_VER", &version) || !Ppsa38500RouteVersion(version)) {
			return std::nullopt;
		}
		return TemporalInputs {.mask = {2, {336}}, .color_format = 71, .depth_format = 22, .motion_format = 29, .output_format = 71};
	}();
	return inputs && !PssrSession() ? &*inputs : nullptr;
}
bool Ppsa38500TemporalWanted() { return TemporalInputsHere() != nullptr; }
} // namespace

bool TaaWanted() {
	return Prof().taa && !PssrSession(); // (KYTY_NATIVE_PSSR=hlx-hdr: the PSSR packets are the route; no TAA work is armed)
}
void TaaNoteIndirect(uint64_t shader, bool compute_ring) {
	if (Prof().taa) TheTaa().Indirect(shader, compute_ring);
}

// ---- frame generation's picture without HUD (graphics/picture/adapters/hud; its ways.h says which way a title has) ----
namespace {
Hud::Hudless g_hudless {g_control, g_fg};
Hud::HdrHud  g_hdr_hud {g_control, g_fg};
bool HudlessDisplayEnv() {
	static const bool on = [] { // KYTY_FRAMEGEN_HUDLESS=0 (A/B runs): Hud::Moment::display_copies
		const char* v = std::getenv("KYTY_FRAMEGEN_HUDLESS");
		return v == nullptr || v[0] != '0';
	}();
	return on;
}
// The ways there are now: none while frame generation does not want the picture.
Hud::Ways HudWays() {
	if (!FgHudlessWanted()) return {};
	return Hud::WaysFor(Prof(), {.upscaler_draws = CompositeRouteWanted(), .hdr = CompositeHdr(), .display_copies = HudlessDisplayEnv()});
}
// TakeComposite: `picture` is the upscaler's of frame `id`, which the title's last pass draws. (The title's own orientation: the pass's explicit
// U transform undoes the vertex shader's mirroring.)
void EmitHudless(const ShaderTextureResource& picture, uint64_t id, std::vector<uint32_t>& ib, bool encoded) {
	if (HudWays().upscaled) g_hudless.CopyUpscaled(Prof(), picture, id, encoded, ib);
}
} // namespace
bool FgHudlessWanted() {
	return g_fg.HasPictures() && FgWanted();
}
bool FgHudlessShaderMatch(uint64_t ps) {
	return FgHudlessWanted() && g_hudless.IsComposite(Prof(), ps, CompositeHdr());
}
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	return HudWays().scene && g_hudless.CopyScene(Prof(), ps, ud, have, ib);
}
bool FgHudlessReplayDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	return HudWays().replay && FgHudlessShaderMatch(ps) && g_hudless.EmptyHud(ud, have, ib);
}
bool FgHudlessReplayCopy(uint64_t display, uint32_t w, uint32_t h, uint32_t tile, std::vector<uint32_t>& ib) {
	return HudWays().replay && g_hudless.CopyReplay(display, {w, h}, tile, ib);
}
bool FgHudlessDisplayWanted() {
	return HudWays().display;
}
bool FgHudlessDisplayCopy(const Hud::DisplayTarget& target, std::vector<uint32_t>& ib) {
	const Hud::Ways ways = HudWays();
	return (ways.display || ways.hdr) && g_hudless.CopyDisplay(Prof(), target, ib);
}
bool FgHdrReplayWanted() {
	return HudWays().hdr;
}
bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib) {
	return HudWays().hdr && g_hdr_hud.SaveScene(Prof(), ps, {.base = target, .size = {w, h}, .format = format, .dcc = dcc}, ib);
}
bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base) {
	*cb_base = g_hdr_hud.EmptyHud(ud, have, ib);
	return *cb_base != 0;
}
bool FgHdrReplayDraw(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	return HudWays().hdr && g_hdr_hud.ReplaceScene(ud, have, ib);
}
void NoteKeepTaaShader(uint64_t shader, bool dispatch) {
	auto& keep = KeepTaaHere();
	if (!keep.Watching()) return;
	keep.Saw(shader, dispatch, {.hdr = CompositeHdr(), .hdr_from_pass = g_composite_seen.load(std::memory_order_relaxed) >= 0, .taa_runs = TheTaa().Runs()});
}
// ---- The TAA adapter's place in this file ----
namespace {
Taa::Diagnostics::Options TaaDiagnosticsWanted() {
	const auto address = [](const char* name) -> uint64_t {
		const char* v = std::getenv(name);
		return v != nullptr ? std::strtoull(v, nullptr, 0) : 0;
	};
	Taa::Diagnostics::Options o {.log_images = std::getenv("KYTY_NATIVE_UPSCALER_LOG_SHADERS") != nullptr,
	                             .images_of  = address("KYTY_NATIVE_UPSCALER_LOG_TABLE"),
	                             .find_image = address("KYTY_NATIVE_UPSCALER_FIND_IMAGE"),
	                             .find_size  = std::getenv("KYTY_NATIVE_UPSCALER_FIND_SIZE") != nullptr,
	                             .log_render = std::getenv("KYTY_NATIVE_UPSCALER_LOG_RENDER") != nullptr};
	if (const char* scan = std::getenv("KYTY_UPSCALER_RES_SCAN")) { // from:to, hexadecimal
		const char* to = std::strchr(scan, ':');
		o.scan_from    = std::strtoull(scan, nullptr, 16);
		o.scan_to      = to != nullptr ? std::strtoull(to + 1, nullptr, 16) : 0;
	}
	return o;
}
Taa::Adapter& TheTaa() {
	static auto& taa = *[] {
		Taa::Adapter::Options o;
		o.log_shaders = std::getenv("KYTY_NATIVE_UPSCALER_LOG_SHADERS") != nullptr;
		o.diagnostics = TaaDiagnosticsWanted();
		if (const char* e = std::getenv("KYTY_HLX_JITTER_CAL_SIZE")) {
			unsigned w = 0, h = 0;
			std::sscanf(e, "%ux%u", &w, &h);
			if (w != 0) o.jitter_measured_at.w = w;
			if (h != 0) o.jitter_measured_at.h = h;
		}
		return new Taa::Adapter(Prof(), o, TheCalibration());
	}();
	return taa;
}
bool OutputsDecided() { return TheTaa().OutputKnown(); }
void DepthDonorScan(uint64_t shader, const uint32_t* ud, uint32_t have) { TheTaa().Depth().Dispatched(shader, ud, have); }

// Caller holds g_mutex.
void QueueForBoundary(std::shared_ptr<Snapshot> s) {
	if (g_pending.size() >= 32) g_pending.pop_front();
	g_pending.push_back(std::move(s));
}
// The TAA pass has been seen: this is the game its profile was made for.
void FirstTaaRun() {
	static std::once_flag once;
	std::call_once(once, [] {
		LogJson("{\"event\":\"fingerprint\",\"ok\":1,\"profile\":\"%s\",\"taa_shader\":\"0x%016llx\"}", Prof().title.c_str(),
		        static_cast<unsigned long long>(Prof().taa_hash));
		EnsureTaaSettings();
		g_title_state = 1;
	});
}
Taa::Adapter::Route TaaRoute() {
	const auto* temporal = TemporalInputsHere();
	return {.exact          = temporal != nullptr && GetMode() == Mode::Hlx && !Calibrating() ? temporal : nullptr,
	        .creation_flags = g_layout_flags.load(std::memory_order_acquire)};
}
void HandOverTaa(const Taa::Run& run, Snapshot s) {
	const bool      composite = CompositeRouteWanted();
	std::lock_guard guard(g_mutex);
	// (with the upscaler only the frames it takes count: the shader can also run for another image)
	if (GetMode() != Mode::Hlx) g_last_output = (s.n.output.w << 16u) | (s.n.output.h & 0xffffu);
	// For the last pass a frame is counted there; its TAA run is no frame of its own to frame generation.
	s.id = composite ? ++g_deferred_taa_sequence : ++g_sequence;
	if (Calibrating()) TheCalibration().AtDispatch(s.id, run.ud.registers.data(), run.ud.have, s.n.render); // (the id its guide set gets)
	NoteInvocation(s);
	TheTaa().Taken(run, s);
	auto        frame  = std::make_shared<Snapshot>(std::move(s));
	const auto& output = frame->res[kOutput].t;
	if (composite && frame->n.render == Picture::Size {output.Width5() + 1u, output.Height5() + 1u}) g_handover.Captured(std::make_shared<Snapshot>(*frame));
	if (Prof().taa_out_consumer_hash != 0) {
		g_consumer_taa = std::move(frame);
		return;
	}
	QueueForBoundary(std::move(frame));
}
// The pass that converts the TAA's result writes `image`: when that is where the last run's result goes, the upscaler takes this pass's place.
void HandOverConverted(const Taa::Pass& pass, const Resource& image) {
	std::lock_guard lock(g_mutex);
	if (g_consumer_taa == nullptr || g_consumer_taa->res[kOutput].t.Base40() != image.t.Base40()) return;
	auto s    = std::exchange(g_consumer_taa, nullptr);
	s->packet = pass.packet;
	s->shader = pass.shader;
	QueueForBoundary(std::move(s));
}
bool JitterRefused() { return TheTaa().JitterRefused(); }
} // namespace

bool DepthTargetWanted() {
	return Prof().taa && Prof().taa_depth_target;
}
void NoteDepthTarget(uint64_t base, uint32_t w, uint32_t h, uint32_t zinfo) { TheTaa().Depth().Wrote(base, {w, h}, zinfo); }

bool TaaBoundaryBeforeDispatch() { return Prof().taa_raster; }
bool TaaRasterShaderMatch(uint64_t shader) { return Prof().taa_raster && TheTaa().RoleOf(shader) == Taa::Adapter::Role::Taa; }
bool TaaRasterConsumerMatch(uint64_t shader) { return Prof().taa_raster && TheTaa().RoleOf(shader) == Taa::Adapter::Role::Reader; }
void TaaRasterCapture(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output) {
	if (output != 0 && TaaRasterShaderMatch(shader)) TheTaa().Raster().Drawn(ud, have, output);
}

void TaaCapture(uint64_t packet, uint64_t shader, const uint32_t* ud, uint32_t ud_have, bool compute_ring) {
	if (PssrSession()) return;
	const Taa::Pass pass {.packet = packet, .shader = shader, .ud = ud, .have = ud_have, .compute_ring = compute_ring};
	const auto      found = TheTaa().Recognise(pass);
	if (found.converted) HandOverConverted(pass, *found.converted);
	const auto& run = found.run;
	if (!run) return;
	FirstTaaRun();
	auto captured = TheTaa().Capture(*run, TaaRoute());
	if (captured.bad_jitter) {
		std::lock_guard lock(g_mutex);
		g_handover.Disarm(); // (every pass of this frame reads this jitter: an earlier frame must not lend it its inputs)
	}
	if (!captured.refused.empty()) NoteFailure(false, std::move(captured.refused));
	if (captured.frame) HandOverTaa(*run, std::move(*captured.frame));
}

// ---- From a frame that a pass or a packet asked for to the work that is put into the game's commands (picture/adapters) ----
namespace {
UpscalerImages RunsImages() {
	return {g_layout.region, g_layout.hlx};
}
AdmissionFacts AdmissionNow() {
	AdmissionFacts f;
	f.chosen  = GetMode() == Mode::Hlx;
	f.checked = RuntimeVerified();
	f.run     = g_session.Now();
	// (which of a title's two last passes it draws decides how the upscaler is told about colours)
	f.starts_later = Prof().taa_composite_hash_hdr != 0 && CompositeRouteWanted() && g_composite_seen.load() < 0;
	return f;
}
Admission AskRun(const Snapshot& s, const AdmissionFacts& f) {
	const Admission answer = Admit(f);
	// (on a thread of its own: an allocation on the translator could wait behind GPU work that waits for the commands it still owes)
	if (answer == Admission::Starts) (void)g_session.Start(ChosenNetwork, [copy = s] { return MakeRoom(copy) && InitDevice(copy); });
	return answer;
}

FitRules RulesNow(const Snapshot& s) {
	const TitleProfile& P = Prof();
	return {.motion_rebuilt   = P.taa_mv_reconstruct,
	        .motion_in_rgba   = P.taa_raster,
	        .scene_format     = P.taa_composite_table ? CompositeSceneFormat() : 0u,
	        .masks_optional   = P.taa || s.stage == kPssrStage,
	        .output_as_target = g_fit_out_extent.load()};
}
void NoteMisfit(const FrameFit::TooSmall& t) {
	FitMisfit(t.output, t.need.w, t.need.h, t.have.w, t.have.h);
}

// KYTY_NATIVE_UPSCALER_SKIP_FSR3=0 lets the game's upscaler run although its picture is replaced, to compare the two.
bool SkipWanted() {
	static const bool v = [] {
		const char* e = std::getenv("KYTY_NATIVE_UPSCALER_SKIP_FSR3");
		return e == nullptr || e[0] != '0';
	}();
	return v && GetMode() == Mode::Hlx;
}
// Whether the upscaler takes this frame: answered at the first of its passes, and kept so that the others agree. g_mutex is held.
bool Decide(Snapshot& s) {
	if (s.use_hlx < 0) {
		AdmissionFacts f = AdmissionNow();
		if (Admit(f) == Admission::Takes) {
			f.in_window = ActiveWindow();
			f.size_fits = s.n.render.w <= g_layout.region[kColor].w && s.n.render.h <= g_layout.region[kColor].h;
		}
		const Admission answer = AskRun(s, f);
		if (answer == Admission::TooLarge) NoteMisfit(WholeColour(s, g_layout.region));
		s.use_hlx = answer == Admission::Takes ? 1 : 0;
		// The game's upscaler gets its memory back when it is really wanted, not while a helper restarts for another network.
		if (s.use_hlx == 0 && g_pool.Away() && Upscale::GameUpscales(g_session.Now(), f.chosen)) PoolTakeSoon();
	}
	if (s.use_hlx == 1) g_session.NoteUse(); // (its first passes are gone, so it must get to its last)
	return s.use_hlx == 1;
}
bool Takes(Snapshot& s, Mode mode) {
	if (s.stage == kPssrStage) return mode == Mode::Hlx && g_session.Running();
	if (mode == Mode::Off || Calibrating() || !OutputsDecided()) return false;
	if (mode == Mode::Hlx) return Decide(s);
	// (a test mode: its buffer is there for good)
	return AskRun(s, {.chosen = true, .checked = true, .run = g_session.Now()}) == Admission::Takes && ActiveWindow();
}

// The game's upscaler has lent its memory, and Kyty's does not take the frame. Nothing would write the output then, and what the game draws
// over it (rain, particles) would pile up for seconds: the scene is stretched into it.
bool InsertStandIn(const std::shared_ptr<Snapshot>& s, const WriterChoice& choice, FrameTables& at, Boundary* out) {
	Decide(*s); // (asks for the memory when the game's upscaler is wanted again)
	out->id            = s->id;
	out->skip_dispatch = choice.drop_pass;
	if (choice.guides) FgEmit(*s, at.slot, at.used, at.compute_ring, out->before);
	if (CtlReady() && CanStretchScene(*s)) {
		const auto& output = s->res[kOutput].t;
		const Picture::Size size {output.Width5() + 1u, output.Height5() + 1u};
		EmitPlainScale(out->before, at, at.Take(2), s->res[kColor].t, s->n.render, output, size);
		static std::atomic<uint64_t> n {0};
		if (n.fetch_add(1) % 300 == 0) {
			LogJson("{\"event\":\"stand_in\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"count\":%llu}",
			        static_cast<unsigned long long>(s->id), s->n.render.w, s->n.render.h, size.w, size.h, static_cast<unsigned long long>(n.load()));
		}
	}
	if (choice.guides && s->fg_set >= 0) {
		s->gated = false;
		OweFrame(s);
	}
	return true;
}

// Only the copies for frame generation, which are in `out` already: no gate, and the game's pass runs.
bool InsertGuidesOnly(const std::shared_ptr<Snapshot>& s, Boundary* out) {
	if (s->fg_set < 0) return false;
	if (s->stage == kPssrStage) { // (plain scaling follows, with work of its own: this frame has no guides)
		g_fg.sets.Drop(s->fg_set);
		s->fg_set = -1;
		return false;
	}
	out->gate     = 0;
	out->gate_ref = 0;
	s->gated      = false;
	if (s->early_guides) g_session.NoteUse(); // (they are copied from there)
	OweFrame(s);
	return true;
}

SceneFilter FilterOf(const Snapshot& s) {
	// (the game's TAA would have averaged the scene's single bright pixels away)
	if (s.stage != kLastPassStage || !Prof().taa_composite_table || g_handover.TaaKept()) return SceneFilter::None;
	const int mode = DespeckleMode();
	return mode == 0 ? SceneFilter::None : mode == 2 ? SceneFilter::Glints : SceneFilter::Specks;
}
InputPlan InputsOf(const Snapshot& s) {
	const TitleProfile& P = Prof();
	if (s.stage == kPssrStage) return {};
	return {.view_depth = P.taa_depth_linear, .rebuilt = P.taa_mv_reconstruct ? &P.taa_mv_params : nullptr, .filter = FilterOf(s)};
}
OutputWay OutputOf(const Snapshot& s, const FrameFit& fit) {
	if (fit.stretched) return OutputWay::Stretch;
	if (s.stage == kPssrStage) return (s.pssr_pack & Pssr::kPackTonemap) != 0 ? OutputWay::Expand : OutputWay::Copy;
	const TitleProfile& P       = Prof();
	const bool          exposed = P.taa && (P.taa_raster || P.taa_scale.Valid() || CalibratedExposure()); // (its TAA applies the exposure)
	return exposed ? OutputWay::TimesExposure : OutputWay::Copy;
}
// The images to the upscaler, and its picture to the game.
void InsertUpscaling(const std::shared_ptr<Snapshot>& s, const WriterChoice& choice, const FrameFit& fit, FrameTables& at, Boundary* out) {
	const bool packet = s->stage == kPssrStage;
	g_last_output     = (s->dims[kOutput][0] << 16u) | (s->dims[kOutput][1] & 0xffffu);
	const InputPlan plan = InputsOf(*s);
	if (static FirstFew tell {1}; plan.filter != SceneFilter::None && Gpu::CopyFor(g_layout.region[kColor].format) == ProgramId::Copy4 && tell()) {
		LogJson("{\"event\":\"despeckle\",\"size\":[%u,%u],\"mode\":\"%s\"}", s->dims[kColor][0], s->dims[kColor][1],
		        plan.filter == SceneFilter::Glints ? "glint" : "speck");
	}
	EmitInputs(out->before, at, *s, RunsImages(), plan);
	if (s->stage != kLastPassStage) { // (the last pass reads the upscaler's own image)
		const OutputWay way = OutputOf(*s, fit);
		EmitOutput(out->after, at, *s, RunsImages(), way, packet || s->raster_history.present);
		if (packet) {
			if (way == OutputWay::Expand) g_pssr_outputs.Compressed(s->id);
			out->retire_id = s->id;
		}
	}
	out->skip_dispatch = choice.drop_pass;
	s->compute_ring    = at.compute_ring;
	OweFrame(s);
}
void InsertTestMode(const std::shared_ptr<Snapshot>& s, Mode mode, FrameTables& at, Boundary* out) {
	const TestMode test = mode == Mode::Probe ? TestMode::Probe : mode == Mode::Roundtrip ? TestMode::Roundtrip : TestMode::Passthrough;
	const uint32_t left_out = EmitTestCopies(out->before, out->after, at, *s, g_layout.region, RulesNow(*s), g_staging.va, test);
	for (unsigned i = 0; i < kResCount && s->id <= 4; i++) {
		if ((left_out >> i & 1u) != 0) {
			LogJson("{\"event\":\"skip_resource\",\"invocation\":%llu,\"name\":\"%s\"}", static_cast<unsigned long long>(s->id), kNames[i]);
		}
	}
	OweFrame(s);
}

// A frame gets its writer and its work. g_mutex is held from the question to OweFrame: a stop of the upscaler asks under the same lock
// whether a frame is owed. `reader`: the pass that the work goes before is not the one that is replaced, it reads its result. False: nothing is inserted.
bool InsertFrame(const std::shared_ptr<Snapshot>& s, bool compute_ring, bool reader, Boundary* out) {
	const Mode mode   = GetMode();
	const bool packet = s->stage == kPssrStage;
	WriterFacts f;
	f.way                = packet ? Way::Packet : s->stage == kLastPassStage ? Way::LastPass : Way::InPlace;
	f.guides             = (packet ? PssrFrameGen() : RuntimeVerified()) && FgGuidesWanted() && FgReady(*s) && CtlReady();
	f.takes              = Takes(*s, mode);
	f.fits               = f.takes; // (looked at below: there are images to compare with only then)
	f.pass_has_no_memory = g_pool.Away();
	f.pass_must_run      = reader || !(Prof().taa_raster || SkipWanted()); // (the comparison is not offered for a TAA that is a draw)
	WriterChoice choice  = ChooseWriter(f);
	FrameTables  at {g_control, static_cast<uint32_t>(s->id % kSlots), compute_ring};
	if (!packet && choice.writer == Writer::PlainScale) return InsertStandIn(s, choice, at, out);
	if (choice.writer != Writer::Upscaler && !choice.guides) return false;

	SetExtents(*s);
	FrameFit fit;
	if (f.takes && mode == Mode::Hlx) {
		fit    = CheckFit(*s, g_layout.region, RulesNow(*s));
		f.fits = fit.ok;
		choice = ChooseWriter(f);
	}
	out->id       = s->id;
	out->gate     = reinterpret_cast<uint64_t>(&g_gates[at.slot]);
	out->gate_ref = static_cast<uint32_t>(s->id);
	if (choice.guides) FgEmit(*s, at.slot, at.used, compute_ring, out->before);
	if (fit.too_small && g_fit.On()) NoteMisfit(*fit.too_small);
	if (fit.inputs_ok) g_fit.Fitted();
	if (choice.writer != Writer::Upscaler) return InsertGuidesOnly(s, out);
	if (mode == Mode::Hlx) {
		InsertUpscaling(s, choice, fit, at, out);
	} else {
		InsertTestMode(s, mode, at, out);
	}
	return true;
}

// ---- A TAA whose result a last pass shows (picture/adapters/composite): the scene is handed on, the upscaler works at the last pass ----

// The game renders at another size than the upscaler was made for: it starts again at that one, and the game's TAA stays meanwhile.
void FollowRenderSize(Picture::Size render, bool whole) {
	const int          seen = LevelOfSize(static_cast<int>(render.w), static_cast<int>(render.h));
	std::optional<int> to;
	const char*        event = "rr_composite_follow";
	int                from  = 0;
	if (const auto& rr = RrCompositeLevels(); rr.first > 0 && rr.second > 0 && rr.first != rr.second) {
		from = g_rr_level.load(std::memory_order_acquire);
		to   = Composite::RenderSizeFollower::AmongWritten(seen, from, {rr.first, rr.second});
		if (to && !g_rr_level.compare_exchange_strong(from, *to)) return;
	} else if (static const bool follow = [] { // KYTY_UPSCALER_LIVE_FOLLOW=0: the route waits for the size of the start
		           const char* v = std::getenv("KYTY_UPSCALER_LIVE_FOLLOW");
		           return v == nullptr || std::strcmp(v, "0") != 0;
	           }();
	           follow && Prof().taa_startup_presets && RuntimeVerified()) {
		const int highest = (2160 - TargetHeight(static_cast<UpscalerKind>(g_upscaler.load()), g_output_h.load())) / 72;
		event             = "composite_follow_live";
		from              = g_level.load();
		to                = g_render_size.Live(seen, from, highest, whole);
	}
	if (!to) return;
	g_level  = *to;
	g_preset = PresetOfLevel(*to);
	if (g_session.Running()) RequestHlxStop();
	LogJson("{\"event\":\"%s\",\"from\":%d,\"to\":%d,\"render\":[%u,%u]}", event, from, *to, render.w, render.h);
}
// Whether the last pass will be able to give this frame to the upscaler: a TAA that is dropped for nothing shows a jittering scene.
bool LastPassCanTake(const Snapshot& s) {
	const auto&         output = s.res[kOutput].t;
	const Picture::Size render = s.n.render;
	const bool          whole  = render == Picture::Size {output.Width5() + 1u, output.Height5() + 1u}; // (the TAA scales nothing itself)
	FollowRenderSize(render, whole);
	const auto level = LevelSize(g_level.load());
	const bool ours  = render == Picture::Size {level.first, level.second};
	if (ours && whole && AskRun(s, AdmissionNow()) == Admission::Takes) {
		g_render_size.EndRefusals();
		return true;
	}
	if (ours || !RuntimeVerified()) {
		g_render_size.EndRefusals();
		return false;
	}
	if (static FirstFew tell {3}; tell()) {
		LogJson("{\"event\":\"composite_route_waits\",\"why\":\"render size is not the preset's\",\"render\":[%u,%u],\"preset\":[%u,%u]}", render.w, render.h,
		        level.first, level.second);
	}
	g_render_size.Refused(render);
	return false;
}
// Depth, motion and the mask into the upscaler's images now.
Composite::Copies EarlyCopies(const Snapshot& s, const FrameTables& at, Boundary* out) {
	const auto copies = EarlyGuidesWanted() ? Composite::PossibleCopies(s, g_layout.region, Ppsa38500TemporalWanted()) : Composite::Copies {};
	if (!copies.guides) return copies;
	EmitEarlyGuides(out->before, at, s, RunsImages(), InputsOf(s));
	if (copies.mask) EmitEarlyMask(out->before, at, s, RunsImages());
	// No gate shows that these copies are under way: with KYTY_HLX_DEFER_FREE the translator marks their end.
	out->early_copies = s.id;
	g_session.NoteUse();
	if (static FirstFew tell {2}; tell()) {
		LogJson("{\"event\":\"early_guides\",\"invocation\":%llu,\"render\":[%u,%u]}", static_cast<unsigned long long>(s.id), s.n.render.w, s.n.render.h);
	}
	return copies;
}
// At the TAA. The game's later passes work at the render size, so nothing is upscaled here: the TAA's place is taken by a copy of the scene
// with its exposure, or the TAA stays when a later pass needs what it writes. g_mutex is held.
bool HandOver(const Snapshot& s, bool compute_ring, Boundary* out) {
	// (the strict rules want exact copies, made in the order of the graphics ring, where the last pass is)
	const bool  strict = Ppsa38500TemporalWanted();
	WriterFacts f;
	f.way                     = Way::HandOver;
	f.takes                   = LastPassCanTake(s);
	f.fits                    = f.takes && (!strict || (!compute_ring && EarlyGuidesWanted() && Composite::ExactCopies(s, g_layout.region)));
	f.game_resolves           = f.fits && (CompositeKeepsTaa() || s.keep_taa);
	const WriterChoice choice = ChooseWriter(f);
	if (choice.writer != Writer::LaterPass) return false;
	const FrameTables at {g_control, static_cast<uint32_t>(s.id % kSlots), compute_ring};
	g_handover.Arm(s.id, EarlyCopies(s, at, out), !choice.drop_pass);
	const uint32_t rank = GlintRank();
	Gpu::Words     copy;
	EmitSceneCopy(copy, at, s, rank); // (its table is written in any case: without the dispatch nothing reads it)
	if (!choice.drop_pass) return !out->before.empty();
	if (static FirstFew tell {1}; rank != 0 && tell()) {
		LogJson("{\"event\":\"glint_filter\",\"rank\":%u,\"render\":[%u,%u]}", rank, s.n.render.w, s.n.render.h);
	}
	out->before.insert(out->before.end(), copy.begin(), copy.end());
	out->skip_dispatch = true;
	return true;
}

// The frame that waits for this packet and shader.
std::shared_ptr<Snapshot> Claim(uint64_t packet, uint64_t shader) {
	const auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](const auto& s) { return s->packet == packet && s->shader == shader; });
	if (it == g_pending.end()) return nullptr;
	auto s = *it;
	g_pending.erase(it);
	return s;
}
bool TakeFrame(uint64_t packet, uint64_t shader, bool compute_ring, bool reader, Boundary* out) {
	if (!Enabled()) return false;
	std::lock_guard lock(g_mutex);
	const auto      s = Claim(packet, shader);
	if (s == nullptr) return false;
	if (CompositeRouteWanted() && !Calibrating()) return HandOver(*s, compute_ring, out);
	return InsertFrame(s, compute_ring, reader, out);
}
} // namespace

uint64_t RefDoneAddr(uint64_t id, bool compute) {
	return g_images.Mark(compute ? Upscale::Reader::Compute : Upscale::Reader::Graphics, id);
}
uint64_t EarlyCopiesDoneAddr(uint64_t id, bool compute) {
	return g_images.Mark(compute ? Upscale::Reader::EarlyCompute : Upscale::Reader::EarlyGraphics, id);
}
uint64_t StallStampAddr(uint64_t id, unsigned which) {
	if (!StallWanted() || !CtlReady()) return 0;
	return CtlVa() + kStamps + (id % kSlots) * 16u + which * 8u;
}

bool SkipFsr3Dispatch(uint64_t packet) {
	if (!SkipWanted() && !g_pool.Away()) return false;
	std::lock_guard guard(g_mutex);
	// A TAA whose result a later pass converts: the upscaler takes that pass's place, and then nobody reads what the TAA itself writes.
	if (Prof().taa_out_consumer_hash != 0 && g_consumer_taa != nullptr && g_consumer_taa->packet == packet) {
		return SkipWanted() && !Calibrating() && Decide(*g_consumer_taa);
	}
	for (auto& s: g_pending) {
		if (std::find(s->job_packets.begin(), s->job_packets.begin() + 3, packet) == s->job_packets.begin() + 3) continue; // (the last one: TakeBoundary)
		const bool upscaled = SkipWanted() && Decide(*s);
		if (upscaled || !g_pool.Away()) return upscaled;
		if (s->use_hlx < 0) Decide(*s); // (asks for the memory when the game's upscaler is wanted again)
		return true;                    // no pass of it may run without
	}
	return false;
}

bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out) {
	return TakeFrame(packet, shader, compute_ring, Prof().taa_raster, out);
}

// A TAA that is a draw: replaced at the draw itself, once the pass that reads its result has shown how it reads it.
bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have,
                        uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary) {
	const auto run = g_session.Now(); // (a stop is no reason to refuse: frame generation still gets this frame's guides)
	if (!TaaRasterShaderMatch(ps) || GetMode() != Mode::Hlx || !RuntimeVerified() || !Upscale::IsUp(run) || run.failed != Upscale::FailedAt::None ||
	    (have & 0xffffu) != 0xffffu) {
		return false;
	}
	ShaderTextureResource history_view {};
	std::memcpy(history_view.fields, ud + 8, 32);
	if (!Plain2D(history_view) || static_cast<uint32_t>(history_view.Format()) != 71u || history_view.MetaCompress() || history_view.WriteCompress() ||
	    history == 0 || history_view.Width5() + 1u != w || history_view.Height5() + 1u != h) {
		return false;
	}
	// (the draw writes one of two history images in turn and reads the other: the same view, at the address of the written one)
	history_view.fields[0] = static_cast<uint32_t>(history >> 8u);
	history_view.fields[1] = (history_view.fields[1] & ~0xffu) | static_cast<uint32_t>((history >> 40u) & 0xffu);
	const auto shown       = TheTaa().Raster().CanReplace(output, {w, h}, history_view);
	if (!shown) return false;
	const uint64_t consumer = shown->reader;
	uint32_t       consumer_ud[16] {};
	std::memcpy(consumer_ud, shown->result.fields, 32);
	TaaCapture(packet, consumer, consumer_ud, 0xffu, false);
	if (!TakeFrame(packet, consumer, false, false, boundary)) return false;
	boundary->skip_dispatch = boundary->gate != 0; // (only the upscaler replaces a draw: without a gate the draw runs, over what was put before it)
	static std::atomic<unsigned> replacements {0};
	if (boundary->skip_dispatch && replacements.fetch_add(1) % 600 == 0) {
		LogJson("{\"event\":\"raster_taa_replaced\",\"invocation\":%llu}", static_cast<unsigned long long>(boundary->id));
	}
	return true;
}

// ---- PSSR packets (picture/adapters/pssr) ----
namespace {
// KYTY_NATIVE_PSSR: what is done at a packet. KYTY_PSSR_BASE=1 without it: hlx-hdr, for which the base console's way exists.
Pssr::Mode PssrMode() {
	static const Pssr::Mode m = [] {
		const char* v    = std::getenv("KYTY_NATIVE_PSSR");
		const char* base = std::getenv("KYTY_PSSR_BASE");
		if ((v == nullptr || *v == '\0') && base != nullptr && std::strcmp(base, "1") == 0) return Pssr::Mode::HlxHdr;
		return Pssr::ParseMode(v);
	}();
	return m;
}
// The Pro console's packets are known of this title alone, in the versions its other routes know.
bool PssrTitle() {
	static const bool matches = [] {
		std::string id, version;
		return Prof().taa_composite_table && Prof().taa_hash == 0xbe611ec637b50b49ull &&
		       Loader::SystemContentParamSfoGetString("TITLE_ID", &id) && // (its other regions' IDs too)
		       std::strcmp(ImagePipeline::Catalog::CanonicalTitle(id.c_str()), "PPSA38500") == 0 &&
		       Loader::SystemContentParamSfoGetString("APP_VER", &version) && Ppsa38500RouteVersion(version);
	}();
	return matches;
}
// Whether the packets are this game's way to the upscaler; then its TAA is not, for the whole run. On the base console the loader decides,
// by the executable; Pro mode (--trinity) is never turned on from here.
bool PssrSession() {
	return PssrMode() == Pssr::Mode::HlxHdr && (Loader::PssrUnlock::Enabled() || (Loader::SystemContentIsTrinityMode() && PssrTitle()));
}
Pssr::BaseSession PssrBaseSession() {
	const auto* s = Loader::PssrUnlock::Active();
	if (s == nullptr) return {};
	return {.on = true, .own_render_size = Loader::PssrUnlock::DynamicInputs(), .output = {s->title->output_w, s->title->output_h},
	        .render_size_ok = Loader::PssrUnlock::SessionRenderSizeOk};
}
// The generators that work with PSSR: MAKO's in Kyty's own runtime, and FSR 3. Both take the packet's depth and motion.
bool PssrMakoFg() {
	return IsMako(static_cast<FrameGenMode>(g_framegen.load(std::memory_order_relaxed))) && Picture::Control::Mako::LocalSelected() && PssrSession();
}
bool PssrFsr3Fg() {
	const int m = g_framegen.load(std::memory_order_relaxed);
	return (m == static_cast<int>(FrameGenMode::Fsr3) || m == static_cast<int>(FrameGenMode::Fsr3Dynamic)) && PssrSession();
}
bool PssrFrameGen() {
	return PssrMakoFg() || PssrFsr3Fg();
}
// KYTY_PSSR_CB_SIL=1 (off by default): repairs a game's checkerboard shadows at the edges of objects (Pssr::kPackCbSil).
bool PssrCbSilWanted() {
	static const bool on = Pssr::SwitchOn(std::getenv("KYTY_PSSR_CB_SIL"));
	return on;
}
// KYTY_PSSR_TONEMAP_BRIDGE=1 (off by default): DLSS gets compressed display colours instead of linear HDR ones (Pssr::kPackTonemap). Thin
// bright edges, a wire against the sky, otherwise leave white specks.
bool PssrTonemapBridgeWanted() {
	static const bool on = Pssr::SwitchOn(std::getenv("KYTY_PSSR_TONEMAP_BRIDGE"));
	return on;
}
// KYTY_PSSR_FG_LIVE_FOV (on unless it is set to something else than 1): FSR 3's frame generation gets the field of view of the scene, where
// a pass of the game shows it (Pssr::SceneProjection), instead of the profile's stand-in.
bool PssrLiveFovWanted() {
	static const bool v = [] {
		const char* e  = std::getenv("KYTY_PSSR_FG_LIVE_FOV");
		const bool  on = e == nullptr || *e == '\0' || std::strcmp(e, "1") == 0;
		if (!on) {
			LogJson("{\"event\":\"pssr_live_fov\",\"on\":0,\"why\":\"KYTY_PSSR_FG_LIVE_FOV set: off, FSR 3.1.4 FG takes the "
			        "profile's field of view\"}");
		}
		return on;
	}();
	return v && PssrFsr3Fg();
}
constexpr Pssr::ScenePass kPssrScenePass {.shader_hash = 0x9de67a7435960e6aull, .constants = 0xd0, .projection = 64}; // (PPSA38500 01.002.001)
Pssr::SceneProjection     g_pssr_scene {kPssrScenePass};
std::atomic<bool>         g_pssr_reverse_depth {true}; // of the last packet meant for the upscaler (FgDepthFlags)
std::atomic<bool>         g_pssr_ready {false};        // the control buffer is there

// KYTY_FRAMEGEN=auto: with the first real frame the count begins that decides whether the game is slow enough for it.
void WatchPssrFrameRate() {
	if (g_pssr.Upscaled().load() != 1 || !g_fg_when_slow.load()) return;
	if (const int fg = g_auto_framegen.exchange(0); fg != 0) std::thread([fg] { FgWhenSlow(fg, g_pssr.Upscaled()); }).detach();
}

// What stands in the way of any packet now, whatever it holds.
Pssr::Reason PssrClosed(uint32_t render_h) {
	const auto run = g_session.Now();
	if (run.failed != Upscale::FailedAt::None || Upscale::StopAhead(run)) return Pssr::Reason::Unavailable;
	if (!Upscale::MayStart(run) || !RoomGuardOn()) return Pssr::Reason::None; // (it starts only with room for it)
	const auto up   = static_cast<UpscalerKind>(g_upscaler.load());
	const long need = NeedMiB(up, static_cast<int>(render_h), TargetHeight(up, g_output_h.load()));
	return Memory::Judge(Memory::ReadSystemMemory(true), need, 0) == Memory::Room::Fits ? Pssr::Reason::None : Pssr::Reason::Memory;
}
// A packet with a sound contract to the upscaler. None: its work is in `out`. g_mutex is held.
Pssr::Reason PssrUpscale(const Pssr::Arrival& p, uint64_t packet, uint64_t id, Boundary* out) {
	using Pssr::Reason;
	if (GetMode() != Mode::Hlx) return Reason::Own;
	if (g_framegen.load() != static_cast<int>(FrameGenMode::Off) && !PssrFrameGen()) return Reason::Settings;
	g_pssr_reverse_depth.store((p.r.flags & Pssr::Packet::kReverseDepth) != 0, std::memory_order_relaxed);
	if (const Reason closed = PssrClosed(p.r.height); closed != Reason::None) return closed;

	const bool dlss     = g_upscaler.load() == static_cast<int>(UpscalerKind::HlxDlss);
	const bool compress = PssrTonemapBridgeWanted() && dlss && Pssr::HasExposureImage(p.r);
	const auto s        = std::make_shared<Snapshot>(Pssr::FrameOf(p.r, p.e, {.id = id, .number = p.number, .packet = packet, .compress = compress,
	                                                                          .shadow_repair = PssrCbSilWanted(), .near_plane = Prof().taa_near,
	                                                                          .far_plane = Prof().taa_far, .fov_y = Prof().taa_fov}));
	g_pssr.NoteColourWay(p, *s, PssrTonemapBridgeWanted() && !compress ? (dlss ? "exposure" : "upscaler") : nullptr);
	const auto step = g_pssr.Follow(p, MonoSec());
	s->n.reset      = step.reset ? 1 : 0;
	s->n.frame_ms   = step.frame_ms;
	s->pssr_fov     = g_pssr.FieldOfView(p, PssrLiveFovWanted());
	if (AskRun(*s, {.chosen = true, .checked = true, .run = g_session.Now()}) != Admission::Takes) return Reason::Starting;

	const auto&         input = g_layout.region[kColor];
	const Pssr::MadeFor made {.render = {input.w, input.h}, .output = {g_pssr_layout_out_w.load(), g_pssr_layout_out_h.load()},
	                          .flags = g_layout_flags.load(), .smaller_too = Loader::PssrUnlock::DynamicInputs()};
	if (!Pssr::Serves(made, *s)) {
		RequestHlxStop();
		g_hlx_reset.store(true);
		return Reason::Layout;
	}
	if ((Enabled() || Loader::PssrUnlock::Enabled()) && InsertFrame(s, p.compute_ring, false, out)) {
		g_pssr.HandedOver(step);
		return Reason::None;
	}
	return g_session.Running() ? Reason::Pack : Reason::Unavailable;
}
} // namespace

void PssrObserveDispatch(uint64_t shader, uint64_t table) {
	float projection[16] {};
	if (PssrLiveFovWanted() && g_pssr_scene.Read(shader, table, projection)) g_pssr.ProjectionSeen(projection);
}

void PreparePssr() {
	// (here and not on the translator: an allocation there can wait behind the GPU work it still owes)
	if (const auto mode = PssrMode(); mode == Pssr::Mode::Linear || mode == Pssr::Mode::HlxHdr) g_pssr_ready = EnsureControl();
}

bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier,
                Boundary* out) {
	using Pssr::Outcome;
	using Pssr::Reason;
	const Pssr::Mode mode = PssrMode();
	Pssr::Arrival    p    = Pssr::Read(body, count, {compute_ring, cond_exec, barrier}, PssrBaseSession());
	g_pssr.Count(p);
	if (mode == Pssr::Mode::Off) {
		if (p.number == 1) {
			LogJson("{\"event\":\"pssr_packet\",\"mode\":\"off\",\"seq\":1,\"action\":\"none\",\"note\":\"output not written natively\"}");
		}
		return false;
	}
	Reason                       reason = p.verdict.LinearReady() ? Reason::Probe : Reason::Unsafe;
	std::optional<Gpu::TableRef> plain; // plain scaling writes the output, with this table
	if (p.verdict.LinearReady() && mode != Pssr::Mode::Probe) {
		if (!g_pssr_ready) {
			reason = Reason::NoControl;
		} else if (mode == Pssr::Mode::Linear) {
			reason = Reason::Requested;
			plain  = {SetId::Pssr, static_cast<uint32_t>(g_pssr.Plain() % kPssrTableCount)}; // (no frame of its own: a ring of tables)
		} else if (!PssrSession()) {
			reason = Reason::Session;
		} else {
			EnsureTaaSettings(); // (the upscaler that the settings choose)
			std::lock_guard lock(g_mutex);
			if (const uint64_t id = g_sequence + 1; g_worker.SlotRead(id) || !g_pssr_outputs.Free(id)) {
				reason = Reason::Busy;
			} else {
				g_sequence = id;
				reason     = Pssr::UpscalerContract(p.r, p.e, p.verdict) ? PssrUpscale(p, packet, id, out) : Reason::Contract;
				if (reason != Reason::None) {
					*out           = Boundary {};
					out->retire_id = id; // (the table is read until then)
					g_pssr_outputs.Scaled(id);
					plain = {SetId::Slot, static_cast<uint32_t>(id % kSlots) * kTablesPerSlot};
				}
			}
		}
	}
	if (plain) {
		const auto        colour = Pssr::Tex(p.r.input), output = Pssr::Tex(p.r.output);
		const FrameTables at {g_control, 0, compute_ring};
		EmitPlainScale(out->before, at, *plain, colour, {p.r.width, p.r.height}, output, {output.Width5() + 1u, output.Height5() + 1u});
	}
	const Outcome outcome = reason == Reason::None ? Outcome::Upscaled : plain ? Outcome::Plain : Outcome::None;
	g_pssr.Done(p, outcome, reason, mode, MonoSec());
	if (outcome == Outcome::Upscaled) WatchPssrFrameRate();
	return outcome != Outcome::None;
}

void OutputComplete(uint64_t id, bool reached) {
	std::lock_guard lock(g_mutex);
	if (g_pssr_outputs.Passed(id, reached, g_control)) g_hlx_reset.store(true);
	g_worker.ReaderPassed(id, reached);
}

// ---- The game's last pass with the upscaler's picture (picture/adapters/composite) ----
namespace {
const char* LastPassName(Composite::LastPass pass) {
	return pass == Composite::LastPass::Hdr ? "hdr" : "sdr";
}
void NoteLastPass(Composite::LastPass pass) {
	const int variant = static_cast<int>(pass);
	if (g_composite_seen.exchange(variant) != variant) {
		LogJson("{\"event\":\"composite_variant\",\"pass\":\"%s\",\"scene_format\":%u,\"hlx_flags_for\":%d}", LastPassName(pass), CompositeSceneFormat(),
		        g_layout_hdr.load());
	}
}
void NoteStrictFrame(const Snapshot& s) {
	const auto counts = g_handover.Strict();
	if (counts.frames != 1 && counts.frames % 1800 != 0) return;
	LogJson("{\"event\":\"ppsa38500_temporal\",\"frames\":%llu,\"resets\":%llu,\"mask\":%d,\"live_camera\":%d,\"near\":%.6g,\"far\":%.6g,"
	        "\"fov\":%.6g,\"flags\":\"0x%x\"}",
	        static_cast<unsigned long long>(counts.frames), static_cast<unsigned long long>(counts.resets), s.res[kReactive].present ? 1 : 0,
	        s.live_camera ? 1 : 0, s.n.near_plane, s.n.far_plane, s.n.fov_y, g_layout_flags.load());
}
bool LastPassArmed() {
	std::lock_guard lock(g_mutex);
	return g_handover.Armed();
}
// The frame whose TAA was handed on, now with its scene. Nothing: this draw shows the game's own.
std::shared_ptr<Snapshot> TakeLastPass(uint64_t packet, uint64_t ps, const Composite::DrawInputs& draw, Boundary* out) {
	const bool strict = Ppsa38500TemporalWanted();
	std::lock_guard lock(g_mutex);
	const auto      frame = g_handover.Take({.packet = packet, .shader = ps, .scene = draw.scene, .scene_at = draw.scene_at, .level = g_level.load(), .strict = strict,
	                                         .display_scene = CompositeLdr(), .upscaler_flags = g_layout_flags.load(std::memory_order_acquire)},
	                                        RunsImages(), MonoSec());
	if (!frame) return nullptr;
	const auto s = std::make_shared<Snapshot>(*frame);
	s->id        = ++g_sequence;
	if (strict) NoteStrictFrame(*s);
	if (!InsertFrame(s, false, false, out)) return nullptr;
	if (strict && out->gate != 0) g_handover.HandedOver();
	return s;
}
} // namespace

bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have,
                   Boundary* out, uint64_t* replacement_ud) {
	if (!CompositeRouteWanted()) return false;
	const TitleProfile& P    = Prof();
	const auto          pass = g_last_pass_shaders.Of(ps, P);
	if (pass == Composite::LastPass::None) return false;
	NoteLastPass(pass); // (also without an upscaler: its start waits for the first one)
	// Only while the upscaler is up: after a failed frame its images may be gone, and a draw that samples them hangs the GPU.
	const uint32_t at = Composite::LastPassUserData(P);
	if (!RuntimeVerified() || Calibrating() || !g_session.Running() || at + 1u >= 16u || ((ud_have >> at) & 3u) != 3u) return false;
	if (static FirstFew tell {2}; g_layout_hdr.load() >= 0 && g_layout_hdr.load() != static_cast<int>(pass) && tell()) {
		LogJson("{\"event\":\"composite_variant_changed\",\"pass\":\"%s\"}", LastPassName(pass)); // (the upscaler was made for the other one's colours)
	}
	const auto level = LevelSize(g_level.load());
	const auto draw  = g_last_pass_reader.Read(ud, ud_have, P, {CompositeSceneFormat(), {level.first, level.second}}, LastPassArmed(), MonoSec());
	if (!draw) return false;
	if (draw->reused) TheTaa().CompositeReused();
	const auto s = TakeLastPass(packet, ps, *draw, out);
	if (s == nullptr) return false;
	const auto id = static_cast<unsigned long long>(s->id);
	if (out->gate == 0) {
		// Guides alone: the upscaler does not take this frame, so its image holds an earlier one. The draw keeps the game's own table.
		out->reads_images = s->early_guides;
		static std::atomic<unsigned> noted {0};
		if (const unsigned n = noted.fetch_add(1); n < 3 || n % 600 == 0) {
			LogJson("{\"event\":\"composite_without_job\",\"invocation\":%llu,\"count\":%u}", id, n + 1);
		}
		return true;
	}
	out->reads_later            = true;
	const auto&         picture = g_layout.hlx[kOutput];
	const Picture::Size size {g_layout.region[kOutput].w, g_layout.region[kOutput].h};
	*replacement_ud             = Composite::WriteDrawInputs(g_control, static_cast<uint32_t>(s->id % kSlots), *draw, P, picture, size);
	// Frame generation's picture without UI is the upscaler's. (Not in HDR, where the scene is not encoded yet: FgHdrReplayWanted.)
	EmitHudless(picture, s->id, out->after, CompositeLdr());
	static FirstFew tell {3};
	if (tell() || s->id % 600 == 0) {
		LogJson("{\"event\":\"hlx_composite\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"scene_va\":\"0x%llx\",\"sampled_va\":\"0x%llx\",\"user_data\":%u}",
		        id, s->n.render.w, s->n.render.h, size.w, size.h, static_cast<unsigned long long>(draw->scene.Base40()),
		        static_cast<unsigned long long>(picture.Base40()), at);
	}
	return true;
}
uint32_t CompositeUserData() {
	return Composite::LastPassUserData(Prof());
}
bool CompositeDrawCount(uint32_t count) {
	const auto& c = Prof().taa_composite_counts;
	return std::find(c.begin(), c.end(), count) != c.end();
}

FrameGenMode FrameGen() {
	return static_cast<FrameGenMode>(g_framegen.load());
}
bool FgHasHudless() {
	return Prof().taa_hl_hash != 0;
}
uint32_t FgDepthFlags() {
	uint32_t   flags      = 0;
	const bool calibrated = CalibratedHlxFlags(&flags);
	return DepthFlags(Prof(), calibrated ? std::optional(flags) : std::nullopt,
	                  PssrFrameGen() ? std::optional(g_pssr_reverse_depth.load(std::memory_order_relaxed)) : std::nullopt);
}
void SetFrameGen(FrameGenMode m) {
	// FSR 3 needs the title's profile. MAKO FG: chosen at start (its own program then has its device semaphore; no
	// profile needed), or Kyty's MAKO runtime with the title's profile, which reads its depth and motion (gaps.md G67:
	// FSR 3 <-> MAKO during play; the presenter frees one before it builds the other).
	namespace MF = Picture::Control::Mako;
	if (m != FrameGenMode::Off && (IsMako(m) ? !(MF::Selected() || (MF::LocalSelected() && TitleSupported())) : !TitleSupported())) return;
	if (!(Prof().taa_dynamic_framegen_only && m == FrameGenMode::Fsr3)) ImagePipeline::ClearFallback("framegen_cadence"); // (runs as asked)
	if (Prof().taa_dynamic_framegen_only && m == FrameGenMode::Fsr3) {
		m = FrameGenMode::Fsr3Dynamic;
		ImagePipeline::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
		                              "this game supports only the dynamic mode"); // (G47 C9)
	}
	g_auto_framegen.store(0); // (the menu's choice replaces a pending automatic start)
	g_fg_changes.fetch_add(1);
	const Memory::SystemMemory ms = Memory::ReadSystemMemory(m != FrameGenMode::Off);
	ImagePipeline::ClearFallback("framegen"); // (a new choice gets its own try; the part that fails says so again)
	const bool paused = g_fg_pause.Chosen(m != FrameGenMode::Off, ms);
	g_framegen        = static_cast<int>(m);
	SetFgStatus(paused ? kWaitsMemory : "");
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\",\"paused\":%d,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gpu_mib\":%ld,"
	        "\"gpu_limit_mib\":%ld}",
	        FrameGenName(m), paused ? 1 : 0, ms.available, ms.swappable, ms.stall, ms.gpu, ms.gpu_limit);
}
bool FgMemoryTick() {
	static const bool guard = [] {
		const char* v = std::getenv("KYTY_FRAMEGEN_MEMORY_GUARD");
		return v == nullptr || v[0] != '0';
	}();
	if (!guard || FrameGen() == FrameGenMode::Off) {
		g_fg_pause.NotChecked();
		return FgWanted();
	}
	const Memory::SystemMemory ms = Memory::ReadSystemMemory(true);
	// While HLX starts or changes network (a new helper), frame generation steps aside: its GPU buffers go to the
	// helper, and it comes back once the helper runs and there is room (the user accepts a pause on a switch).
	// (A start that failed is over: nothing to step aside for until another is chosen.)
	const bool hlx_starting = Upscale::Busy(g_session.Now(), GetMode() == Mode::Hlx);
	using Rule              = Memory::PauseRule;
	const auto answer       = g_fg_pause.Check(hlx_starting, ms);
	if (answer.step == Rule::Step::Pauses || answer.step == Rule::Step::Resumes) {
		const bool paused = answer.step == Rule::Step::Pauses;
		SetFgStatus(paused ? kWaitsMemory : "");
		LogJson("{\"event\":\"framegen\",\"paused\":%d,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gtt_mib\":%ld}", paused ? 1 : 0,
		        ms.available, ms.swappable, ms.stall, ms.gpu);
	} else if (answer.step == Rule::Step::Waits) {
		SetFgStatus(answer.wait == Rule::Wait::Upscaler ? "the upscaler starts first" : kWaitsMemory); // (each time: the choice may be a new one)
		if (answer.new_reason) {
			LogJson("{\"event\":\"framegen\",\"paused\":1,\"why\":\"%s\",\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gtt_mib\":%ld,\"gpu_limit_mib\":%ld,\"need_mib\":%ld}",
			        Memory::Name(answer.wait), ms.available, ms.swappable, ms.stall, ms.gpu, ms.gpu_limit, FgNeedMiB());
		}
	}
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
	if (!g_fg.Ready()) return -1;
	*size       = g_fg.Buffer().Size();
	*generation = 1; // (there is only ever one)
	return g_fg.Buffer().DupFd();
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
	return g_disp_any.load(std::memory_order_relaxed) && g_fg.Ready();
}
// ---- KYTY_NATIVE_GPU_PASSTHROUGH: which draws and dispatches the hooks above act on (picture/adapters/passFilter.h) ----
uint32_t PassthroughHookMask() {
	static const bool by_shader = !PassRoles(Prof(), 0).Empty();
	uint32_t          m         = 0;
	if (by_shader || PssrLiveFovWanted()) m |= kPtHookShader;
	if (FgWatchDisplay()) m |= kPtHookDisplay; // (not for FgPssrDisplayDraw, eight log lines)
	if (Enabled()) m |= kPtHookPacket;
	if (DepthTargetWanted()) m |= kPtHookDepth;
	return m;
}
void PassthroughDepthNote(bool dispatch, uint64_t shader, const uint32_t* ctx, const uint32_t* sh) {
	if (!DepthTargetWanted()) return;
	if (dispatch) { // (its user data registers, all taken as set: one of them may name a depth image)
		if (sh != nullptr && !PssrSession()) DepthDonorScan(shader, sh + 0x240u, 0xffffu);
	} else if (ctx != nullptr) {
		if (const DepthWrite t = DepthWriteOf(ctx); t.base != 0) NoteDepthTarget(t.base, t.w, t.h, t.z_info);
	}
}
uint32_t PassthroughHookShader(uint64_t addr) {
	static PassFilter filter {PassRoles(Prof(), kPssrScenePass.shader_hash)};
	switch (filter.Of(addr)) {
		case Cut::No: return kPtShaderNone;
		case Cut::Every: return kPtShaderCut;
		case Cut::OnceA: return kPtShaderOnce;
		case Cut::OnceB: return kPtShaderOnceB;
		case Cut::OnceEach: return kPtShaderHl;
	}
	return kPtShaderNone;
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
	const uint64_t id = g_fg.sets.Newest();
	if (target == 0 || !g_fg.Ready()) {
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
	if (g_fg.Take(after, want, out)) return true;
	static Picture::FirstFew misses {12};
	if (misses()) {
		LogJson("{\"event\":\"framegen_miss\",\"want\":%llu,\"after\":%llu,\"last_boundary\":%llu,\"sets\":[%s]}", static_cast<unsigned long long>(want),
		        static_cast<unsigned long long>(after), static_cast<unsigned long long>(g_last_boundary.load()), g_fg.sets.Describe().c_str());
	}
	return false;
}
void FgRelease(int set) {
	g_fg.sets.Release(set);
}

void GpuComplete(uint64_t id, bool reached) {
	if (reached) { // (tracker thread, in GPU order with the flips: FgNoteFlip)
		uint64_t last = g_last_boundary.load(std::memory_order_relaxed);
		while (id > last && !g_last_boundary.compare_exchange_weak(last, id, std::memory_order_acq_rel)) {}
	}
	g_worker.InputsDone(id, reached);
}

bool EarlyStartWanted() {
	return g_pipelining.early_start && g_pipelining.prerecord && !PssrSession();
}

bool BoundaryGated(uint64_t id) {
	const auto f = g_worker.Find(id);
	return f != nullptr && f->gated;
}

void BoundarySubmitted(uint64_t id, int fence_fd) {
	Picture::OwnedFd fence(fence_fd);
	if (EarlyStartWanted()) g_worker.Submitted(id, std::move(fence));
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
bool GameStretches() {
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
void ClearRefusal() {}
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
bool FgHdrReplayDraw(const uint32_t*, uint32_t, std::vector<uint32_t>&) { return false; }
bool FgHdrUiBlendReplay(const uint32_t*, uint32_t, std::vector<uint32_t>&, uint64_t*) { return false; }
bool FgHdrReplayWanted() { return false; }
bool FgHudlessDisplayWanted() {
	return false;
}
bool FgHudlessDisplayCopy(const Picture::Adapters::Hud::DisplayTarget&, std::vector<uint32_t>&) {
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
