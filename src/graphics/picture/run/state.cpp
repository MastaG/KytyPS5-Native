#include "graphics/picture/run/state.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/fsr3Memory.h"
#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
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
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/desk.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/run/workerHooks.h"
#include "graphics/picture/upscale/convention.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/fsr31/host.h"
#include "graphics/picture/upscale/fsr31/server.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sharedImages.h"

namespace NativeUpscaler {

// The first: the others read them while they are made, and some log. Never freed: the run's threads go on until the process has gone.
Picture::Run::Title&     g_title    = *new Picture::Run::Title(kEmulator, InputProven);
const Control::Switches& g_switches = g_title.Switches();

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

std::atomic<int>  g_layout_hdr {-1};     // the variant HLX's flags were sent for
// The PSSR context's output size the running helper was laid out for. Its own output image is smaller with Upscale to
// 1800p / 1440p, so the packets are compared with this (Pssr::MadeFor), not with the helper's output region.
std::atomic<uint32_t> g_pssr_layout_out_w {0}, g_pssr_layout_out_h {0};
Pssr::PacketRoute             g_pssr {kEmulator.output_written}; // the PSSR packets' way
// The way to the game's last pass. g_handover and g_render_size: under g_mutex.
Composite::RenderSizeFollower g_render_size;
Composite::Handover           g_handover;
Composite::LastPassShaders    g_last_pass_shaders;
Composite::LastPassReader     g_last_pass_reader;
Misfits               g_misfits; // under g_mutex: the frames the running upscaler could not take
std::atomic<uint32_t> g_layout_flags {0}; // the creation flags the running helper got (ExactInputsHere's camera convention)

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
                                                            .wake_held          = kEmulator.wake_held,
                                                            .writer_fence       = Gpu::WriterFence,
                                                            .graphics_waits_for = kEmulator.graphics_waits_for},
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
Memory::LentMemory g_pool {kEmulator.lend};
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
