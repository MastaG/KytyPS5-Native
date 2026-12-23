#include "graphics/picture/run/state.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/native_gpu/gemBacking.h"
#include "graphics/native_gpu/nativeShaderPatches.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/fsr3Memory.h"
#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/liveCheck.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fsr31Settings.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/guestRead.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/desk.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/run/workerHooks.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/upscale/convention.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sharedImages.h"
#include "kernel/memory.h"

namespace NativeUpscaler {

// The first: the others read them while they are made, and some log. Never freed: the run's threads go on until the process has gone.
const Control::Switches& g_switches = *new Control::Switches(Control::ReadSwitches("KYTY_PPSA38500_TEMPORAL"));
[[maybe_unused]] const bool g_log_file_set = (Picture::LogSetFile(g_switches.log_file.c_str()), true);

namespace {
// What the guest reads (graphics/picture/gpu/guestRead.h) need from here. Set above every static that could read, and long before the
// first packet.
bool GuestCopy(uint64_t va, void* dst, size_t n) {
	auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	return gem != nullptr && gem->ReadGuest(va, dst, n) == n;
}
Picture::Gpu::GuestBacking::Try GuestTryCopy(uint64_t va, void* dst, size_t n) {
	using Try = Picture::Gpu::GuestBacking::Try;
	auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	if (gem == nullptr) return Try::NoBacking;
	bool busy = false;
	if (gem->TryReadGuest(va, dst, n, &busy) == n) return Try::Copied;
	return busy ? Try::NotNow : Try::NoBacking;
}

[[maybe_unused]] const bool g_guest_backing_set =
    (Picture::Gpu::SetGuestBacking({GuestCopy, GuestTryCopy, Libs::Graphics::NativeGpu::NativePatchedShaderHash, GuestProcMemWhenBusy}), true);
} // namespace

// The player's choices. MAKO FG chosen at the start needs no title profile, so it is here before LoadSettings, which may never run.
Control::PlayerChoices g_choices {[] {
	namespace MF = Picture::Control::Mako;
	Choices c;
	c.despeckle = g_switches.despeckle.value_or(c.despeckle);
	if (MF::Selected()) c.framegen = MF::DynamicSelected() ? FrameGenMode::MakoDynamic : FrameGenMode::Mako;
	return c;
}()};
Control::AutomaticStart g_automatic;
std::atomic<bool> g_output_kept_told {false}; // hlx_output_kept logged (once a run)
std::atomic<bool> g_full_missing {false};     // HLX FSR 4 Full asked for at start, its DLL missing: Lite runs (FallbackTick)
std::atomic<bool> g_hlx_reset {true}; // the next HLX frame starts a new history (activation, resolution change)

// Last seen per frame, for the menu's status line.
std::atomic<uint32_t> g_last_output {0}; // (w << 16) | h
std::atomic<float>    g_last_hlx_ms {0.0f};
Control::Refusal      g_refusal; // the upscaler ApplySettings did not take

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
Pssr::PacketRoute             g_pssr {[](const auto& output) { Picture::LedgerOutputWritten(output), Picture::StampMade(output); }}; // the PSSR packets' way
// The way to the game's last pass. g_handover and g_render_size: under g_mutex.
Composite::RenderSizeFollower g_render_size;
Composite::Handover           g_handover;
Composite::LastPassShaders    g_last_pass_shaders;
Composite::LastPassReader     g_last_pass_reader;
Misfits               g_misfits; // under g_mutex: the frames the running upscaler could not take
std::atomic<uint32_t> g_layout_flags {0}; // the creation flags the running helper got (ExactInputsHere's camera convention)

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

// ---- Kyty-owned GPU memory: code + descriptor tables (uncached) and linear staging (cached) ------
Gpu::ControlPage g_control; // opened by EnsureControl
KfdBuffer        g_staging; // the diagnostic modes' linear images
Layout g_layout;

std::mutex                            g_mutex;
std::map<uint64_t, Snapshot>          g_building;
std::deque<std::shared_ptr<Snapshot>> g_pending;
Pssr::OutputSlots g_pssr_outputs; // under g_mutex
uint64_t                              g_sequence = 0;

// dmorazasanchez's (picture/upscale/wire.h).
const Upscale::Pipelining g_pipelining {.prerecord     = g_switches.helper.prerecord,
                                        .early_start   = g_switches.helper.early_start, // (what it starts early is a prerecorded job)
                                        .early_release = g_switches.helper.early_release};

// One of each for the process, never freed: their threads run until it has gone.
// KYTY_HLX_DEFER_FREE: a stopped helper's images stay until the GPU has passed their last reader (RefDoneAddr).
Upscale::SharedImages& g_images  = *new Upscale::SharedImages(g_control, {Gpu::ImportImage, Gpu::FreeImported}, g_switches.helper.defer_free);

namespace {
Upscale::Fsr31::Host&  g_fsr31   = *new Upscale::Fsr31::Host(Upscale::Fsr31::Serve, Picture::Control::ReadFsr31Settings());
} // namespace

Upscale::Session&      g_session = *new Upscale::Session({.paths       = HlxPaths(),
                                                          .tier        = HlxTier(),
                                                          .images      = g_images,
                                                          .fsr31_start = [] { return g_fsr31.Start(); },
                                                          .fsr31_join  = [](double seconds) { return g_fsr31.Join(seconds); },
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

// KYTY_UPSCALER_FIT=1: the shared images, and with them every server's context, take the job's size instead of the largest a title of its kind
// reaches. Measured without a game (native_fsr3_bench, 2026-12-12), a 2560x1440 job: FSR 3.1.4 (Kyty) 706 -> 334 MiB, HLX FSR 4 677 -> 477.
Picture::Upscale::FitPolicy g_fit {g_switches.helper.fit_images};
std::atomic<bool>           g_fit_out_extent {false}; // the running layout's output has the size of the title's target (ImageLayout::output_as_target)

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
                            [](uint64_t va, uint64_t bytes) -> Memory::LentMemory::Ops::Taken {
	                            auto* gem = Libs::LibKernel::Memory::GetGemBacking();
	                            if (gem == nullptr) return {};
	                            const uint32_t blocks = gem->PromoteGuestRange(va, bytes);
	                            return {blocks, gem->GuestRangeResident(va, bytes)};
                            }}};
Fsr3Images g_fsr3_images; // under g_mutex: what is known of its memory, until g_pool is located

// ---- Frame generation (graphics/picture/framegen: stage.h owns what it does and its memory) ----------------------------
Guides::RoleImages g_fg;        // the images frame generation reads
GuideCopy          g_guide_copy {g_control, g_fg};

Guides::Stage& g_fg_stage = *new Guides::Stage({.facts         = FgFacts,
                                                .plan          = FgPlan,
                                                .memory        = [] { return Memory::ReadSystemMemory(true); },
                                                .before_guides = EnsureControl,
                                                .changed       = FgTell},
                                               g_fg, g_switches.framegen.memory_guard);

Titles::ResolutionTable g_table; // the title's own resolution controller, where the profile maps it
std::atomic<int>        g_title_state {0}; // 1 this build, -1 another executable, 0 not checked yet

// ---- What waits for the proof that the title's input is what its profile says (graphics/picture/adapters/liveCheck.h) ----
// Both events come on the frame's thread: what they start writes files, starts a helper or waits, so it gets one of its own.
Picture::Adapters::LiveCheck g_check({.passed = InputProven, .gave_up = InputNotReadable});

std::shared_ptr<Snapshot> g_consumer_taa; // the last TAA run, until its converter comes
uint64_t                  g_deferred_taa_sequence = 0;

Hud::Hudless g_hudless {g_control, g_fg};
Hud::HdrHud  g_hdr_hud {g_control, g_fg};
[[maybe_unused]] const bool g_hdr_hud_given_back = (g_fg_stage.AlsoGivesBack(g_hdr_hud.Copy()), true);

std::atomic<uint32_t>     g_pssr_flags {Upscale::kInverted}; // of the last packet meant for the upscaler (FgDepthFlags)
std::atomic<bool>         g_pssr_ready {false};        // the control buffer is there

std::atomic<uint64_t>                 g_last_boundary {0}; // the newest boundary the GPU has passed (tracker order)
std::array<std::atomic<uint64_t>, 16> g_flip_boundary {};  // by display buffer index

std::mutex                       g_fg_display_mutex;
std::array<FgDisplayRecord, 16> g_fg_display {};
// The title's video-out buffers (registration order; written before `addr` is published).
std::array<std::atomic<uint64_t>, 16> g_disp_addr {}, g_disp_size {};
std::atomic<bool>                     g_disp_any {false};

FgPairing g_fg_pairing; // (g_fg_display_mutex)

constinit thread_local bool t_fg_display_recorded = false; // FgDisplayRecorded

} // namespace NativeUpscaler
