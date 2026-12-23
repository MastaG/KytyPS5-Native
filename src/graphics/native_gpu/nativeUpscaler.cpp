#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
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
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/turns.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/titles/drsWatch.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/titles/titleCheck.h"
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
namespace Control  = Picture::Control;
namespace Titles   = Picture::Titles;
using Control::Choices;
using Control::Mode;
bool CalibratedHlxFlags(uint32_t* flags); // (taa_static_v1 calibration; defined with it)
bool CompositeRouteWanted();               // (the startup-preset composite route; defined with TakeComposite's helpers)
bool Ppsa38500TemporalWanted();                  // (KYTY_PPSA38500_TEMPORAL; defined with TakeComposite's helpers)
bool PssrSession();                        // (KYTY_NATIVE_PSSR=hlx-hdr in Pro mode on PPSA38500; defined with PssrPacket)
bool PssrMakoFg();                         // (KYTY_FRAMEGEN=mako on that route; defined with PssrSession)
bool PssrFrameGen();                       // (PssrMakoFg or FSR 3 FG on that route; defined with PssrSession)
void FrameGenWhenSlow(FrameGenMode fg, const std::atomic<int>& frames); // (KYTY_FRAMEGEN=auto; defined with the live check's events)
bool PssrTonemapBridgeWanted();                   // (KYTY_PSSR_TONEMAP_BRIDGE; defined with the PSSR route)
bool JitterRefused(); // (the TAA adapter's: for so long that the player is told; defined with TheTaa)
// The first of this file's statics: the others read them, and some log. Never freed: threads of this file run until the process has gone.
const Control::Switches& g_switches = *new Control::Switches(Control::ReadSwitches("KYTY_PPSA38500_TEMPORAL"));
[[maybe_unused]] const bool g_log_file_set = (Picture::LogSetFile(g_switches.log_file.c_str()), true);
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

// The player's choices. MAKO FG chosen at the start needs no title profile, so it is here before LoadSettings, which may never run.
Control::PlayerChoices g_choices {[] {
	namespace MF = Picture::Control::Mako;
	Choices c;
	c.despeckle = g_switches.despeckle.value_or(c.despeckle);
	if (MF::Selected()) c.framegen = MF::DynamicSelected() ? FrameGenMode::MakoDynamic : FrameGenMode::Mako;
	return c;
}()};
// One of them, for code that asks for no more than one.
template <auto kMember>
struct OneChoice {
	int load(std::memory_order = std::memory_order_seq_cst) const { return static_cast<int>(g_choices.Now().*kMember); }
};
constexpr OneChoice<&Choices::upscaler> g_upscaler;
constexpr OneChoice<&Choices::level>    g_level; // (titles/renderSize.h)
constexpr OneChoice<&Choices::sharpness> g_sharpness;
constexpr OneChoice<&Choices::framegen> g_framegen;
Control::AutomaticStart g_automatic;
std::atomic<bool> g_output_kept_told {false}; // hlx_output_kept logged (once a run)
std::atomic<bool> g_full_missing {false};     // HLX FSR 4 Full asked for at start, its DLL missing: Lite runs (FallbackTick)
std::atomic<bool> g_hlx_reset {true}; // the next HLX frame starts a new history (activation, resolution change)
// What Kyty does at the game's upscaler: a diagnostic mode (KYTY_NATIVE_UPSCALER), else what the player's choice needs. FSR 3.1 in this process
// is served as the helper's networks are: Mode::Hlx too.
Mode GetMode() {
	const Mode fixed = g_switches.mode;
	if (fixed != Mode::Off && fixed != Mode::Hlx) return fixed;
	return g_choices.Now().upscaler == UpscalerKind::Game ? Mode::Off : Mode::Hlx;
}
// Last seen per frame, for the menu's status line.
std::atomic<uint32_t> g_last_output {0}; // (w << 16) | h
std::atomic<float>    g_last_hlx_ms {0.0f};
Control::Refusal      g_refusal; // the upscaler ApplySettings did not take
const char* ModeName(Mode m) {
	return Control::Name(m);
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
	const std::string& dir = g_switches.title.profile_folder;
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
	if (const std::string& path = g_switches.title.profile; !path.empty()) return Profiles::LoadProfileFile(path.c_str());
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
	static const bool on = Prof().taa_composite_table && g_switches.title.slow_reads;
	return on;
}

// The sizes the render mode table wrote at this start, when the title's env file asks for them (KYTY_UPSCALER_RR_COMPOSITE=1): the composite
// route then works at one of them. Decided at the first question, which comes after the loader has patched the executable.
Titles::WrittenSize& Written() {
	static auto& size = *[] {
		if (!g_switches.title.written_size) return new Titles::WrittenSize({});
		const TitleProfile& P       = Prof();
		const auto          table   = Loader::RenderModeTable::State();
		const auto          written = Titles::LevelsWritten(P.usable && P.taa && P.taa_composite_hash != 0, P.taa_startup_presets, table);
		LogJson("{\"event\":\"rr_composite\",\"level\":%d,\"render\":[%d,%d],\"cinematic_level\":%d,\"cinematic\":[%d,%d],\"why\":\"%s\"}", written.first,
		        table.width, table.height, written.second, table.cin_width, table.cin_height, written.why);
		return new Titles::WrittenSize(written);
	}();
	return size;
}
// The render size is fixed for this start: by a startup render preset plan, or by the render mode table.
bool StartupSized() {
	return Prof().taa_startup_presets || Written().Now() > 0;
}
Titles::Sizing Sizing() {
	return {.table = Prof().drs, .at_start = StartupSized(), .plan_lines = Prof().taa_preset_reference_height};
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
Pssr::PacketRoute             g_pssr {Picture::StampOutputWritten}; // the PSSR packets' way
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
	return g_switches.diagnostics.stall;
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
// dmorazasanchez's (picture/upscale/wire.h).
const Upscale::Pipelining g_pipelining {.prerecord     = g_switches.helper.prerecord,
                                        .early_start   = g_switches.helper.early_start, // (what it starts early is a prerecorded job)
                                        .early_release = g_switches.helper.early_release};
const Upscale::HelperPaths& HlxPaths() {
	return g_switches.helper.paths;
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
Upscale::SharedImages& g_images  = *new Upscale::SharedImages(g_control, {Gpu::ImportImage, Gpu::FreeImported}, g_switches.helper.defer_free);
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
                                                           g_pipelining, g_switches.helper.realtime);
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
Picture::Upscale::FitPolicy g_fit {g_switches.helper.fit_images};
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
	if (const auto& wanted = g_switches.helper.flags) flags = *wanted;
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
	f.output_lines = static_cast<uint32_t>(Control::TargetLines(g_choices.Now()));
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
	} else if (g_switches.diagnostics.fill_staging) {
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
	std::thread([copy, r, id, which, dir_s = g_switches.diagnostics.dump_folder] {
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
	return g_switches.game_fsr3.lend_memory;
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
// Memory guard. On the BC-250 the GPU's memory is the system's: Yotei holds ~12.7 GB of 15.2. Running out
// makes the kernel evict GPU buffers under the native rings (GPU page fault, reset) and kill processes.
// Frame generation takes 250 to 550 MiB of it (FgCost) and pauses only in an emergency (Memory::PauseRule). A last resort: in Gaming
// Mode (nothing but the emulator) it never acts; it keeps a cluttered session from the kernel's OOM killer.
// KYTY_FRAMEGEN_MEMORY_GUARD=0: off.
constinit Memory::PauseRule g_fg_pause;
namespace Guides = Picture::FrameGen;
std::mutex     g_fg_status_mutex;
std::string    g_fg_status;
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
	return g_switches.framegen.mako_lines;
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
	return g_switches.framegen.trim_planes;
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
	const auto level = LevelSize(g_level.load()); // (presets apply to 4K output only: titles/resolutionTable.h)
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
		const int               key = static_cast<int>(g_automatic.FrameGenChoices()) * 16 + m; // (with the mode: SetFrameGen counts before it stores it)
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
	if (const auto& file = g_switches.title.calibration) return *file;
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
// (Diagnostics::dump_count)
void DumpSome(const Snapshot& s) {
	const unsigned  count = g_switches.diagnostics.dump_count, every = g_switches.diagnostics.dump_every;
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
// ---- The render size (graphics/picture/titles) and the player's choices (graphics/picture/control) ----------------
namespace RR = RenderResolution;
Titles::ResolutionTable g_table; // the title's own resolution controller, where the profile maps it
std::atomic<int>        g_title_state {0}; // 1 this build, -1 another executable, 0 not checked yet

Control::ChangeFacts ChangeFacts() {
	return {.sizing = Sizing(), .written_level = Written().Now(), .best_level = g_table.BestLevel()};
}
Picture::Size LastOutput() { // {0, 0}: not seen yet
	const uint32_t o = g_last_output.load(std::memory_order_relaxed);
	return {o >> 16u, o & 0xffffu};
}

// The Sharpening row to whoever sharpens: a Kyty upscaler does it itself (`sharpness`, in its frame message), else CAS after the game's.
void ApplySharpen() {
	namespace PostFx = Libs::Graphics::PostFx;
	const int          step = PostFx::SharpenStep();
	const UpscalerKind up   = g_choices.Now().upscaler;
	const bool         kyty = up != UpscalerKind::Game;
	g_choices.Change([&](Choices& c) { c.sharpness = kyty ? step : -1; });
	PostFx::SetSharpenStep(step, kyty);
	LogJson("{\"event\":\"sharpen\",\"step\":%d,\"to\":\"%s\",\"upscaler\":\"%s\",\"cas\":%d}", step, ImagePipeline::SharpenTarget(step, kyty),
	        UpscalerName(up), !kyty && step > 0 ? step * 10 : 0);
}
void ReportDynamicFrameGen() {
	ImagePipeline::ReportFallback("framegen_cadence", FrameGenName(FrameGenMode::Fsr3), FrameGenName(FrameGenMode::Fsr3Dynamic),
	                              "this game supports only the dynamic mode");
}

// Once the title is known: what the menu file and the environment ask for, as far as it goes here.
void LoadSettings() {
	const auto start = Control::StartWith(g_choices.Now(), g_switches.start,
	                                      {.sizing                = Sizing(),
	                                       .written_level         = Written().Now(),
	                                       .dynamic_framegen_only = Prof().taa_dynamic_framegen_only,
	                                       .full_missing          = HlxFullMissing});
	g_choices.Change([&](Choices& c) { Control::TakeStart(start, &c); });
	g_automatic.Wait(start, g_switches.start.framegen_when_slow);
	if (start.full_missing) g_full_missing = true;
	if (start.find_best) g_table.FindBest();
	if (start.framegen_dynamic) ReportDynamicFrameGen();
	ApplySharpen(); // (before the line below: it has the sharpness in use)
	const auto now = g_choices.Now();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"auto\":%d,\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d,\"framegen\":\"%s\"}",
	        UpscalerName(now.upscaler), start.automatic ? 1 : 0, PresetName(now.preset), now.level, now.output_h, now.sharpness,
	        FrameGenName(start.automatic ? start.automatic_framegen : now.framegen));
}

// The controller has shown the best its mode allows: a row that is a share of it takes its level now. The level in use from here on.
int ModeBestFound(const Titles::ResolutionTable::Best& best) {
	const auto now   = g_choices.Now();
	const bool runs  = now.upscaler != UpscalerKind::Game && Upscale::IsUp(g_session.Now());
	auto       facts = ChangeFacts();
	facts.best_level = best.level;
	const auto next  = Control::AtBestLevel(now, runs, facts);
	const int  level = next ? next->level : now.level;
	if (next) {
		g_choices.Change([&](Choices& c) {
			c.level  = next->level;
			c.preset = next->preset;
		});
		g_hlx_reset = true;
	}
	const auto size = Titles::LevelSize(level);
	LogJson("{\"event\":\"render_resolution\",\"mode_best\":{\"height\":%u,\"index\":%d,\"level\":%d,\"steady\":%d},\"choice\":\"%s\","
	        "\"level\":%d,\"size\":[%u,%u],\"applied\":%d}",
	        best.lines, best.entry, best.level, best.steady ? 1 : 0, RR::Key(now.Row()).c_str(), level, size.w, size.h, next ? 1 : 0);
	return level;
}
// Game thread, once a frame of the title's own FSR 3, before it picks its render size.
void DrsHook() {
	static Titles::DrsDiagnostics diagnostics(g_switches.drs);
	const TitleProfile&           P = Prof();
	diagnostics.Before(P);
	if (P.drs) {
		g_table.Frame({.sizes = reinterpret_cast<volatile uint32_t*>(P.drs_table),
		               .held  = reinterpret_cast<volatile int32_t*>(P.drs_override),
		               .now   = reinterpret_cast<const volatile uint32_t*>(P.drs_render_size),
		               .entry = reinterpret_cast<const volatile int32_t*>(P.drs_index)},
		              g_choices.Now().level, LastOutput(), ModeBestFound);
	}
	diagnostics.After(P);
}
// On the game thread, at a dispatch from the profile's verified return address (CaptureHost).
void CheckTitle() {
	const bool ours = Titles::IsProfiledTitle(Prof());
	if (ours) {
		LoadSettings();
		if (const auto& at = g_switches.diagnostics.floats_at) Titles::ProbeFloats(*at);
	}
	g_title_state = ours ? 1 : -1;
}
// The title was seen rendering at `level`: the size Kyty counts on from now on, until the player asks for another.
void RenderAt(int level) {
	g_choices.Change([level](Choices& c) {
		c.level  = level;
		c.preset = Titles::PresetOfLevel(level, Control::TargetLines(c), Sizing());
	});
}
} // namespace

bool UpscalerAvailable(UpscalerKind u) {
	return u != UpscalerKind::HlxFull || !HlxFullMissing();
}
bool HlxDlssBuilt() {
	return !HlxDlssMissing(); // (looked for at each call: the Decky plugin may build it before a game)
}
int PresetLevel(Preset p) {
	const auto now = g_choices.Now();
	return p == Preset::Custom && Sizing().Known() ? now.level : Titles::LevelOfPreset(p, Control::TargetLines(now), Sizing());
}
std::pair<uint32_t, uint32_t> LevelSize(int level) {
	const auto size = Titles::LevelSize(level);
	return {size.w, size.h};
}
std::pair<uint32_t, uint32_t> TargetSize() {
	const auto out  = OutputSize();
	const auto size = Control::TargetSize(g_choices.Now(), {out.first, out.second});
	return {size.w, size.h};
}
std::pair<uint32_t, uint32_t> OutputSize() {
	const auto out = LastOutput();
	return out != Picture::Size {} ? std::pair {out.w, out.h} : std::pair {3840u, 2160u};
}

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
	const auto           now = g_choices.Now();
	const auto           seen = g_table.Seen();
	const int            best = g_table.BestLevel();
	RenderResolutionInfo i;
	i.kind        = static_cast<int>(now.row);
	i.value       = now.row_value;
	i.mode_best_h = best >= 0 ? RR::LevelHeight(best) : 0;
	i.game_lo_h   = seen.lowest;
	i.game_hi_h   = seen.highest;
	i.now_h       = seen.now;
	i.probing     = g_table.Finding();
	return i;
}
void RenderResolutionSet(int kind, int value, bool now) {
	if (!RenderTableMapped()) return;
	const RR::Choice row {static_cast<RR::Kind>(kind), value};
	const auto       key = RR::Key(row);
	if (!now) {
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"next start\"}", key.c_str());
		return;
	}
	g_choices.Change([&](Choices& c) {
		c.row       = row.kind;
		c.row_value = row.value;
	});
	if (row.kind == RR::Kind::Scale) { // (ModeBestFound applies it)
		g_table.FindBest();
		LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now, after a probe\"}", key.c_str());
		return;
	}
	const auto s = Control::WithRow(g_choices.Now(), row, ChangeFacts());
	LogJson("{\"event\":\"render_resolution\",\"choice\":\"%s\",\"applies\":\"now\",\"level\":%d}", key.c_str(), s.level);
	ApplySettings(s);
}
void RenderResolutionReprobe() {
	if (RenderTableMapped() && g_choices.Now().row == RR::Kind::Scale) g_table.FindBest();
}

Settings CurrentSettings() {
	return g_choices.Now();
}
int Sharpen() {
	return Libs::Graphics::PostFx::SharpenStep();
}
void SetSharpen(int step) {
	Libs::Graphics::PostFx::SetSharpenStep(step, false);
	ApplySharpen(); // (to the upscaler in use; the game's own on a title without a profile)
}
int Despeckle() {
	return g_choices.Now().despeckle;
}
void SetDespeckle(int mode) {
	const int despeckle = std::clamp(mode, 0, 2);
	g_choices.Change([&](Choices& c) { c.despeckle = despeckle; });
	LogJson("{\"event\":\"settings\",\"despeckle\":%d}", despeckle);
}
// The composite route matches the profile's SDR composite only: in HDR the title runs its HDR pass, which the profile
// does not have, and the route never takes it (TakeComposite: variant -1), so the game's own picture shows.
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
// Off: an upscaler starts even where it does not fit (a helper is then what the kernel ends first; FSR 3.1 runs in this process, and other
// programs go).
bool RoomGuardOn() {
	return g_switches.helper.room_guard;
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
	const int  output_h = s.stage == kPssrStage || sized ? Control::TargetLines(g_choices.Now()) : Titles::kFullLines;
	if (RoomFor(up, render_h, output_h, g_pool.MiB(), "start") != Memory::Room::Fits) {
		g_session.RefuseForMemory();
		return false;
	}
	g_pool.Give();
	return true;
}

void ApplySettings(const Settings& in) {
	if (!TitleSupported()) return;
	g_automatic.UpscalerChosen(); // (by the player, or by the automatic start itself)
	if (!UpscalerAvailable(in.upscaler)) { // (the menu does not offer it then)
		g_refusal.Set(in.upscaler, Control::kNotInTheFiles);
		LogJson("{\"event\":\"settings\",\"refused\":\"%s\",\"why\":\"missing\"}", UpscalerName(in.upscaler));
		return;
	}
	const auto now = g_choices.Now();
	if (in.upscaler != UpscalerKind::Game && in.upscaler != now.upscaler && !Upscale::IsUp(g_session.Now())) {
		// (Frame generation steps aside while it starts, but keeps its guide buffer.
		// Its start gives FSR3's memory back first, and looks again: MakeRoom.)
		const auto level    = Titles::LevelSize(in.level);
		const int  render_h = level.h != 0 ? static_cast<int>(level.h) : Titles::kFullLines;
		const long back     = g_pool.MiB() + (FgWanted() ? FgCost().given_back : 0);
		if (RoomFor(in.upscaler, render_h, Control::TargetLines(in), back, "choice") != Memory::Room::Fits) {
			g_refusal.Set(in.upscaler, Control::kNoMemoryNow);
			return;
		}
	}
	const auto to = Control::ChangeTo(now, in, ChangeFacts());
	if (to.other_upscaler) { // (not at a render size's change: that comes here too)
		g_full_missing = false; // (another choice: Full is no longer the one asked)
		g_refusal.Forget();
		g_render_size.ForgetRefused();
	}
	// A helper goes, running or still starting, when the choice is no longer the one it was started for: another network gets a
	// fresh one, the title's FSR3 none, and its textures and network are sized for the render and output sizes. Asked for
	// before the new choice is stored (no frame of it goes to the old helper) and after (for a start in between that has read the
	// old one). At worst one restart too many.
	const auto stop_old = [&] {
		if (Upscale::StopNeeded(g_session.Now(), to.other_images)) RequestHlxStop();
	};
	stop_old();
	if (to.next.level != now.level) g_hlx_reset = true;
	g_choices.Change([&](Choices& c) {
		c.upscaler = to.next.upscaler;
		c.level    = to.next.level;
		c.output_h = to.next.output_h;
		c.preset   = to.next.preset;
	});
	if (in.upscaler != UpscalerKind::Game && to.other_upscaler) { // (after the choice is stored: a start from here on is the new one's)
		g_session.NewAttempt();
		g_hlx_reset = true; // the other network starts its own history
	}
	stop_old();
	// (live: the next frame's) A sharpness other than the one in use is the former menu's FSR 3.1 row (KYTY_MENU_LEGACY).
	if (in.sharpness != g_choices.Now().sharpness) {
		Libs::Graphics::PostFx::SetSharpenStep(in.sharpness >= 0 && in.sharpness <= 10 ? in.sharpness : -1, false);
	}
	ApplySharpen();
	LogJson("{\"event\":\"settings\",\"upscaler\":\"%s\",\"preset\":\"%s\",\"level\":%d,\"output_h\":%d,\"sharpness\":%d}",
	        UpscalerName(in.upscaler), PresetName(in.preset), to.next.level, to.next.output_h, g_choices.Now().sharpness);
}

void ClearRefusal() {
	g_refusal.Forget();
	g_full_missing = false;
}

namespace {
// ---- What waits for the proof that the title's input is what its profile says (graphics/picture/adapters/liveCheck.h) ----
// Both events come on the frame's thread: what they start writes files, starts a helper or waits, so it gets one of its own.
void InputProven();
void InputNotReadable();
Picture::Adapters::LiveCheck g_check({.passed = InputProven, .gave_up = InputNotReadable});

void KeepCheckResult() {
	const TitleProfile& P = Prof();
	WriteCheckResult(g_switches.title.runtime_results.value_or(CheckResultPath(P.path)), {.sha256 = P.sha256, .title = P.title}, g_check.Result());
}
// Frame generation `fg` once the title is slow. `frames` counts its frames (TAA route: those of the check; PSSR route: the packets handed to
// the upscaler). On a thread of its own: it waits.
void FrameGenWhenSlow(FrameGenMode fg, const std::atomic<int>& frames) {
	const auto fps = g_automatic.WaitUntilSlow(frames, {.now = MonoSec, .sleep = [](int s) { std::this_thread::sleep_for(std::chrono::seconds(s)); }});
	if (!fps) return;
	SetFrameGen(fg);
	LogJson("{\"event\":\"auto\",\"framegen\":\"%s\",\"real_fps\":%.1f}", FrameGenName(fg), *fps);
}
void InputProven() {
	std::thread([] {
		KeepCheckResult();
		const FrameGenMode fg = g_automatic.TakeFrameGen(); // (before the upscaler: a choice of the player's from here on stands)
		if (const auto up = g_automatic.TakeUpscaler()) {
			Settings s = CurrentSettings();
			s.upscaler = *up;
			ApplySettings(s);
			LogJson("{\"event\":\"auto\",\"upscaler\":\"%s\"}", UpscalerName(s.upscaler));
		}
		if (fg == FrameGenMode::Off) return;
		if (g_automatic.FrameGenWhenSlow()) {
			FrameGenWhenSlow(fg, g_check.GoodFrames());
		} else {
			SetFrameGen(fg);
			LogJson("{\"event\":\"auto\",\"framegen\":\"%s\"}", FrameGenName(fg));
		}
	}).detach();
}
void InputNotReadable() {
	std::thread(KeepCheckResult).detach();
}

bool RuntimeVerified() {
	return g_check.Passed();
}
void NoteFailure(bool mismatch, std::string why) {
	using Failure = Picture::Adapters::LiveCheck::Failure;
	g_check.Failed(mismatch ? Failure::Mismatch : Failure::Refused, std::move(why));
}
// A complete frame: every image its passes bind is the one its description names.
void NoteInvocation(const Snapshot& s) {
	g_check.Frame(s, {.taa = Prof().taa, .motion_rebuilt = Prof().taa_mv_reconstruct});
}

// ---- What the menu is told (graphics/picture/control/upscalerStatus.h) ----
Control::UpscalerFacts UpscalerFactsNow() {
	const auto             up  = g_choices.Now().upscaler;
	const auto             run = g_session.Now();
	Control::UpscalerFacts f;
	f.upscaler     = up;
	f.full_missing = g_full_missing.load();
	f.not_built    = up == UpscalerKind::HlxDlss && HlxDlssMissing();
	f.frame_failed = run.failed == Upscale::FailedAt::Frame;
	f.start_failed = run.failed == Upscale::FailedAt::Start;
	f.no_memory    = g_session.NoRoom();
	f.files_missing = f.start_failed && up != UpscalerKind::Fsr3 && HlxNotSetUp();
	f.runs         = Upscale::IsUp(run);
	f.pssr         = Loader::PssrUnlock::Enabled();
	if (f.pssr) {
		const auto now         = g_pssr.Now();
		f.packets.upscaled     = PssrSession();
		f.packets.plain_reason = now.plain_reason;
		if (now.plain_since_ms != 0) f.packets.plain_seconds = std::max(0.0, MonoSec() - static_cast<double>(now.plain_since_ms) / 1e3);
		f.packets.unwritten_ms = now.unwritten_ms;
		f.packets.taken        = g_pssr.Upscaled().load();
		return f;
	}
	f.title_supported  = TitleSupported();
	f.input_proven     = g_check.Passed();
	f.input_unreadable = g_check.GaveUp();
	f.hdr_refused      = CompositeSdrOnly() && g_title_hdr.load() && GetMode() == Mode::Hlx;
	if (CompositeRouteWanted()) f.refused_size = g_render_size.RefusedSize();
	f.jitter_refused = JitterRefused();
	f.calibrating    = Calibrating;
	return f;
}
void Report(const char* row, const std::optional<Control::Shortfall>& s) {
	if (s) {
		ImagePipeline::ReportFallback(row, s->asked, s->running, s->why, s->waits);
	} else {
		ImagePipeline::ClearFallback(row);
	}
}
// HLX DLSS on Vulkan was asked for, and the helper says it serves on D3D12. A helper that does not say is not reported.
bool BackendFellBack() {
	return g_switches.helper.vulkan && g_choices.Now().upscaler == UpscalerKind::HlxDlss && Upscale::IsUp(g_session.Now()) &&
	       g_session.RunsOn().on == Wire::kRunsD3d12;
}
void LogBackend() {
	std::string why = g_session.RunsOn().why;
	if (why.empty()) why = "the helper did not take its Vulkan route";
	static std::string logged; // (GameMenuTick: one thread at a time)
	if (why == std::exchange(logged, why)) return;
	LogJson("{\"event\":\"hlx_backend\",\"asked\":\"vulkan\",\"runs\":\"d3d12\",\"why\":%s}",
	        nlohmann::json(why).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).c_str());
}
// With the title's own upscaler in place of Kyty's, CAS takes the Sharpening row's step; back on Kyty's, its own sharpening.
void SharpenWith(bool title_stands_in) {
	static bool before = false;
	if (title_stands_in) Libs::Graphics::PostFx::SetSharpenStep(Libs::Graphics::PostFx::SharpenStep(), false); // (each time: the row may have changed)
	if (title_stands_in == std::exchange(before, title_stands_in)) return;
	if (!title_stands_in) ApplySharpen();
	LogJson("{\"event\":\"sharpen\",\"follows\":\"%s\"}", title_stands_in ? "the title's own upscaler (CAS)" : "Kyty's upscaler");
}
} // namespace

std::string Status() {
	if (!Loader::PssrUnlock::Enabled() && !TitleSupported()) return "";
	const auto now  = g_choices.Now();
	const auto out  = LastOutput();
	const bool runs = now.upscaler != UpscalerKind::Game && Control::UpscalerState(UpscalerFactsNow()).AsAsked();
	return Control::StatusText({.as_asked       = runs,
	                            .upscaler_ms    = static_cast<double>(g_last_hlx_ms.load()),
	                            .size_no_effect = Prof().drs && now.level >= 0 && out != Picture::Size {} && out != Titles::LevelSize(0),
	                            .slower_shaders = runs && now.upscaler == UpscalerKind::Hlx && !HlxTierNote().empty()});
}

// The rows that do not run as asked, into ImagePipeline's store: the only place that reports or clears them. From the menu's tick (presents and
// direct flips), every half second at most.
void FallbackTick() {
	static double last = -1;
	const double  time = MonoSec();
	const bool    pssr = Loader::PssrUnlock::Enabled(); // (a title with the route and no upscaler profile: its notice only)
	if ((last >= 0 && time - last < 0.5) || (!TitleSupported() && !pssr)) return;
	last = time;
	if (pssr) EnsureTaaSettings(); // (the upscaler the settings choose, before the first packet)
	const auto up = g_choices.Now().upscaler;
	// The engine's own TAA upsampling follows the upscaler asked for: on with Kyty's, so it writes at the output size.
	if (!Prof().taa_upsampling_hashes.empty()) Loader::RenderDrsBounds::WantUpsampling(up != UpscalerKind::Game);
	if (up == UpscalerKind::Hlx) (void)HlxTierNote(); // (its log line comes also when no menu is opened)
	// A frame refused for its jitter has no frame generation guides either, whichever upscaler runs.
	const bool no_guides = JitterRefused() && FgGuidesWanted() && !Calibrating();
	Report("framegen_inputs", no_guides ? std::optional<Control::Shortfall>({FrameGenName(FrameGen()), "paused", Control::kUnusable, true}) : std::nullopt);
	const bool d3d12 = BackendFellBack();
	if (d3d12) LogBackend();
	Report("hlx_backend", d3d12 ? std::optional<Control::Shortfall>({"Vulkan", "D3D12", "it did not start on this PC"}) : std::nullopt);
	// (a helper that ended is being cleared away, 5 s at most: how it ended, the reason to give, is known after that)
	if (const auto run = g_session.Now(); run.failed == Upscale::FailedAt::Frame && Upscale::StopAhead(run)) return;
	const auto facts = UpscalerFactsNow();
	const auto state = Control::UpscalerState(facts);
	Report("upscaler", Control::UpscalerRow(state, g_refusal.Get(), facts));
	SharpenWith(state.running == UpscalerName(UpscalerKind::Game) && !state.starting);
}

bool Enabled() {
	return TitleSupported();
}

namespace {
bool ActiveWindow() { // (under g_mutex)
	static Control::Turns turns(g_switches.diagnostics.ab_seconds);
	return turns.Ours(MonoSec());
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
			const bool        log_resources = g_switches.diagnostics.fsr3_resources;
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
		if (g_pending.size() >= 32) g_pending.pop_front();
		g_pending.push_back(std::make_shared<Snapshot>(s));
		g_upscale_calls.fetch_add(1, std::memory_order_release);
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
	return g_switches.taa.early_guides;
}
uint64_t                  g_deferred_taa_sequence = 0;
// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1: the game's TAA always runs, and the upscaler takes its result at the last pass, with no jitter.
// KYTY_UPSCALER_KEEP_TAA_HASHES=1: only while a pass runs that the profile lists (keep_taa_shader_hashes). KYTY_UPSCALER_KEEP_TAA_LOG=1 logs
// the passes there are. All for a last pass that reads a table.
Taa::KeepTaa& KeepTaaHere() {
	static auto& keep = *[] {
		const bool table = Prof().taa_composite_table;
		return new Taa::KeepTaa({.always     = table && g_switches.taa.keep_always,
		                         .by_pass    = table && g_switches.taa.keep_by_pass,
		                         .passes     = Prof().taa_keep_taa_hashes,
		                         .hdr_passes = Prof().taa_keep_taa_hashes_hdr,
		                         .log        = table && g_switches.diagnostics.log_keep_taa});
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
int DespeckleMode() {
	return g_choices.Now().despeckle;
}
// KYTY_HLX_GLINT_RANK=1..4: the composite route's TAA stand-in clamps the jittered HDR colour, before the title's
// bloom spreads its fireflies, between the darkest of each pixel's 8 neighbours and the RANK-th brightest
// (despeckle4gs.s). Unset or 0: the plain copy.
uint32_t GlintRank() {
	return g_switches.taa.glint_rank;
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
		if (!g_switches.taa.exact_inputs || !Prof().taa_composite_table || Prof().taa_hash != 0xbe611ec637b50b49ull ||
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
UpscaleCalls UpscaleCallsBy() {
	if (Prof().taa) return Prof().taa_raster || PssrSession() ? UpscaleCalls::None : UpscaleCalls::ByShader;
	return Enabled() ? UpscaleCalls::ByPacket : UpscaleCalls::None;
}
bool StartsUpscaleCall(uint64_t shader) { return UpscaleCallsBy() == UpscaleCalls::ByShader && TheTaa().RoleOf(shader) == Taa::Adapter::Role::Taa; }
uint32_t UpscaleCallPackets(uint64_t* packets, uint32_t room) {
	std::lock_guard guard(g_mutex);
	uint32_t        n = 0;
	for (const auto& s: g_pending) {
		if (n < room && s->job_packets[0] != 0) packets[n++] = s->job_packets[0];
	}
	return n;
}

// ---- frame generation's picture without HUD (graphics/picture/adapters/hud; its ways.h says which way a title has) ----
namespace {
Hud::Hudless g_hudless {g_control, g_fg};
Hud::HdrHud  g_hdr_hud {g_control, g_fg};
// The ways there are now: none while frame generation does not want the picture.
Hud::Ways HudWays() {
	if (!FgHudlessWanted()) return {};
	return Hud::WaysFor(Prof(), {.upscaler_draws = CompositeRouteWanted(), .hdr = CompositeHdr(), .display_copies = g_switches.framegen.hudless_display});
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
	const auto&               d = g_switches.diagnostics;
	Taa::Diagnostics::Options o {.log_images = d.log_shaders, .images_of = d.table_of, .find_image = d.find_image, .find_size = d.find_size,
	                             .log_render = d.log_render};
	if (d.find_size_in) std::tie(o.scan_from, o.scan_to) = *d.find_size_in;
	return o;
}
Taa::Adapter& TheTaa() {
	static auto& taa = *new Taa::Adapter(Prof(), {.jitter_measured_at = g_switches.taa.jitter_measured_at,
	                                              .log_shaders        = g_switches.diagnostics.log_shaders,
	                                              .diagnostics        = TaaDiagnosticsWanted(),
	                                              .began              = Picture::LedgerCallBegan},
	                                     TheCalibration());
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

// (without the switch the game's upscaler runs although its picture is replaced, to compare the two)
bool SkipWanted() {
	return g_switches.game_fsr3.skip && GetMode() == Mode::Hlx;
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
	const int          seen = Titles::LevelOfSize(render);
	std::optional<int> to;
	const char*        event = "rr_composite_follow";
	int                from  = 0;
	if (auto& written = Written(); written.TwoModes()) {
		from = written.Now();
		if (written.Follow(seen)) to = seen;
	} else if (g_switches.taa.follow_size && Prof().taa_startup_presets && RuntimeVerified()) {
		const auto now = g_choices.Now();
		event          = "composite_follow_live";
		from           = now.level;
		to             = g_render_size.Live(seen, from, Titles::LevelOfOutput(Control::TargetLines(now)), whole);
	}
	if (!to) return;
	RenderAt(*to);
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
	if (s->job_packets[0] != 0) g_upscale_calls.fetch_add(1, std::memory_order_release);
	return s;
}
bool TakeFrame(uint64_t packet, uint64_t shader, bool compute_ring, bool reader, Boundary* out) {
	if (!Enabled()) return false;
	std::lock_guard lock(g_mutex);
	const auto      s = Claim(packet, shader);
	if (s == nullptr) return false;
	Picture::StampMade(*s);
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
Pssr::Mode PssrMode() {
	return g_switches.pssr.mode;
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
	return g_switches.pssr.repair_shadows;
}
// KYTY_PSSR_TONEMAP_BRIDGE=1 (off by default): DLSS gets compressed display colours instead of linear HDR ones (Pssr::kPackTonemap). Thin
// bright edges, a wire against the sky, otherwise leave white specks.
bool PssrTonemapBridgeWanted() {
	return g_switches.pssr.tonemap;
}
// KYTY_PSSR_FG_LIVE_FOV (on unless it is set to something else than 1): FSR 3's frame generation gets the field of view of the scene, where
// a pass of the game shows it (Pssr::SceneProjection), instead of the profile's stand-in.
bool PssrLiveFovWanted() {
	static const bool v = [] {
		const bool on = g_switches.pssr.live_fov;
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
	if (g_pssr.Upscaled().load() != 1 || !g_automatic.FrameGenWhenSlow()) return;
	if (const auto fg = g_automatic.TakeFrameGen(); fg != FrameGenMode::Off) std::thread([fg] { FrameGenWhenSlow(fg, g_pssr.Upscaled()); }).detach();
}

// What stands in the way of any packet now, whatever it holds.
Pssr::Reason PssrClosed(uint32_t render_h) {
	const auto run = g_session.Now();
	if (run.failed != Upscale::FailedAt::None || Upscale::StopAhead(run)) return Pssr::Reason::Unavailable;
	if (!Upscale::MayStart(run) || !RoomGuardOn()) return Pssr::Reason::None; // (it starts only with room for it)
	const auto up   = static_cast<UpscalerKind>(g_upscaler.load());
	const long need = NeedMiB(up, static_cast<int>(render_h), Control::TargetLines(g_choices.Now()));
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
	if (Picture::LedgerStampOn()) Picture::StampInstall(EnsureControl() ? &g_control : nullptr);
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
	Picture::StampMade(*s);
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
		ReportDynamicFrameGen();
	}
	g_automatic.FrameGenChosen(); // (by the player, or by the automatic start itself)
	const Memory::SystemMemory ms = Memory::ReadSystemMemory(m != FrameGenMode::Off);
	ImagePipeline::ClearFallback("framegen"); // (a new choice gets its own try; the part that fails says so again)
	const bool paused = g_fg_pause.Chosen(m != FrameGenMode::Off, ms);
	g_choices.Change([&](Choices& c) { c.framegen = m; });
	SetFgStatus(paused ? Control::kWaitsForMemory : "");
	LogJson("{\"event\":\"framegen\",\"mode\":\"%s\",\"paused\":%d,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gpu_mib\":%ld,"
	        "\"gpu_limit_mib\":%ld}",
	        FrameGenName(m), paused ? 1 : 0, ms.available, ms.swappable, ms.stall, ms.gpu, ms.gpu_limit);
}
bool FgMemoryTick() {
	if (!g_switches.framegen.memory_guard || FrameGen() == FrameGenMode::Off) {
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
		SetFgStatus(paused ? Control::kWaitsForMemory : "");
		LogJson("{\"event\":\"framegen\",\"paused\":%d,\"available_mib\":%ld,\"swappable_mib\":%ld,\"stall\":%.1f,\"gtt_mib\":%ld}", paused ? 1 : 0,
		        ms.available, ms.swappable, ms.stall, ms.gpu);
	} else if (answer.step == Rule::Step::Waits) {
		SetFgStatus(answer.wait == Rule::Wait::Upscaler ? "the upscaler starts first" : Control::kWaitsForMemory); // (each time: the choice may be a new one)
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
// The one `address` lies in; 0: none.
uint64_t DisplayBufferAt(uint64_t address) {
	for (unsigned i = 0; i < g_disp_addr.size() && address != 0; i++) {
		const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire);
		if (a != 0 && address >= a && address < a + g_disp_size[i].load(std::memory_order_acquire)) return a;
	}
	return 0;
}
struct FgPairing {
	uint64_t flips = 0, same = 0, earlier = 0, later = 0, no_image = 0, no_tag = 0, stale = 0;
} g_fg_pairing; // (g_fg_display_mutex)
} // namespace
int RenderSizeRestart() {
	if (!Prof().taa_has_startup_presets) return 0;
	return Titles::RestartForSize(Prof().taa_startup_presets, g_switches.title.player_preset, g_choices.Now().upscaler != UpscalerKind::Game);
}
void NoteTitleHdr(bool hdr) {
	g_title_hdr.store(hdr, std::memory_order_relaxed);
}
void FgAddDisplayBuffer(uint64_t addr, uint64_t size) {
	if (addr == 0 || size == 0) {
		return;
	}
	for (unsigned i = 0; i < g_disp_addr.size(); i++) { // (filled in order, never emptied: its entry, or the first free one)
		const uint64_t a = g_disp_addr[i].load(std::memory_order_acquire);
		if (a != 0 && a != addr) continue;
		g_disp_size[i].store(size, std::memory_order_release);
		g_disp_addr[i].store(addr, std::memory_order_release);
		g_disp_any.store(true, std::memory_order_release);
		return;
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
	return DisplayBufferAt(base) != 0;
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
	const uint64_t buffer = DisplayBufferAt(target);
	if (buffer == 0) {
		return false;
	}
	if (id == 0) {
		return true;
	}
	std::lock_guard  lock(g_fg_display_mutex);
	const auto r = std::find_if(g_fg_display.begin(), g_fg_display.end(), [&](const auto& e) { return e.addr == buffer || e.addr == 0; });
	if (r == g_fg_display.end()) {
		return true;
	}
	r->addr = buffer; // (filled in order, never emptied)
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
	if (DisplayBufferAt(target) != target) return;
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
UpscaleCalls UpscaleCallsBy() { return UpscaleCalls::None; }
bool     StartsUpscaleCall(uint64_t) { return false; }
uint32_t UpscaleCallPackets(uint64_t*, uint32_t) { return 0; }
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
