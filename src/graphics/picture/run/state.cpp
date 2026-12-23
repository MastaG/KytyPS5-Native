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
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/run/desk.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/hudPicture.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/run/workerHooks.h"
#include "graphics/picture/upscale/frameWorker.h"

namespace NativeUpscaler {

// The first: the others read them while they are made, and some log. Never freed: the run's threads go on until the process has gone.
Picture::Run::Title&     g_title    = *new Picture::Run::Title(kEmulator, InputProven);
const Control::Switches& g_switches = g_title.Switches();

Picture::Run::Choices& g_choices = *new Picture::Run::Choices(g_title, kEmulator);
Control::Refusal      g_refusal; // the upscaler ApplySettings did not take

Pssr::PacketRoute             g_pssr {kEmulator.output_written}; // the PSSR packets' way
// The way to the game's last pass. g_handover and g_render_size: under g_mutex.
Composite::RenderSizeFollower g_render_size;
Composite::Handover           g_handover;
Composite::LastPassShaders    g_last_pass_shaders;
Composite::LastPassReader     g_last_pass_reader;
Misfits               g_misfits; // under g_mutex: the frames the running upscaler could not take

// ---- Kyty-owned GPU memory: code + descriptor tables (uncached) and linear staging (cached) ------
Picture::Run::OwnPage&    g_page   = *new Picture::Run::OwnPage(g_title);
Picture::Run::Guides&     g_guides = *new Picture::Run::Guides(g_title, g_choices, g_page, kEmulator, FgFacts);
Picture::Run::HudPicture& g_hud    = *new Picture::Run::HudPicture(g_title, g_choices, g_guides, g_page);

std::mutex                            g_mutex;
std::map<uint64_t, Snapshot>          g_building;
std::deque<std::shared_ptr<Snapshot>> g_pending;
Pssr::OutputSlots g_pssr_outputs; // under g_mutex
uint64_t                              g_sequence = 0;

// One of each for the process, never freed: their threads run until it has gone.
Picture::Run::Upscaler& g_upscaler = *new Picture::Run::Upscaler(g_title, g_choices, g_guides, g_page, kEmulator, [] { g_worker.Start(); });
// KYTY_HLX_RT: a real-time thread (the helper's Vulkan route reads the same variable).
Upscale::FrameWorker& g_worker = *new Upscale::FrameWorker(g_upscaler.Session(), g_page.Page(),
                                                           {.between_frames     = BetweenFrames,
                                                            .way                = WayOfFrame,
                                                            .complete           = CompleteNumbers,
                                                            .inputs_done        = FrameInputsDone,
                                                            .served             = FrameServed,
                                                            .wake_held          = kEmulator.wake_held,
                                                            .writer_fence       = Gpu::WriterFence,
                                                            .graphics_waits_for = kEmulator.graphics_waits_for},
                                                           g_upscaler.Pipelining(), g_switches.helper.realtime);
const Upscale::FrameWorker::Gates& g_gates = g_worker.GateWords();

Fsr3Images g_fsr3_images; // under g_mutex: what is known of its memory, until Upscaler::GameMemory is located

std::shared_ptr<Snapshot> g_consumer_taa; // the last TAA run, until its converter comes
uint64_t                  g_deferred_taa_sequence = 0;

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
