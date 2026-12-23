// The variables of the game's run, for the files of this folder and the golden test. All are made in state.cpp, in one order: some read others while
// they are made, and between files C++ has no order. What each is, and which lock it needs, is said there. The groups below are the objects they are
// to become members of, one each.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>

#include "graphics/picture/adapters/capturedFrame.h"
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
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/titles/resolutionTable.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/helperLink.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sharedImages.h"
#include "graphics/picture/upscale/wire.h"

namespace NativeUpscaler {

using Picture::FirstFew;
using Picture::LogJson;
using Picture::MonoSec;
namespace Memory   = Picture::Memory;
namespace Control  = Picture::Control;
namespace Titles   = Picture::Titles;
using Control::Choices;
using Control::Mode;
namespace Hud = Picture::Adapters::Hud;
using namespace Picture::Adapters; // (the images by role: kColor ... kDilatedDepth)
using Snapshot = CapturedFrame;
namespace Taa  = Picture::Adapters::Taa;
using Picture::Facts::TitleProfile;
namespace Gpu = Picture::Gpu;
using Gpu::kSlots;
using Gpu::SetId;
using Region = Gpu::LinearPlane;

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

// The images the running upscaler was laid out for, by Res; kExposure unused.
struct Layout {
	std::array<Region, kResCount>                region {};
	std::array<Gpu::Texture, kResCount> hlx {}; // the server's shared textures
	uint64_t                                     bytes = 0;
};

namespace Upscale = Picture::Upscale;
namespace Wire    = Picture::Upscale::Wire;
constexpr unsigned kHlxOrder[6] = {kColor, kDepth, kMotion, kReactive, kComposition, kOutput}; // (Wire::Region order)
static_assert(Wire::kRegions == 6);

namespace Guides = Picture::FrameGen;

// Per display buffer, the boundaries of the last frames drawn into it (translation order, newest last).
struct FgDisplayRecord {
	uint64_t addr = 0;
	uint64_t ids[4] {};
	unsigned n = 0;
};

struct FgPairing {
	uint64_t flips = 0, same = 0, earlier = 0, later = 0, no_image = 0, no_tag = 0, stale = 0;
};

// The rest of Kyty (native_gpu/nativeUpscaler.cpp).
extern const Picture::Run::Emulator& kEmulator;

// What is known of the title.
extern const Control::Switches&     g_switches;
extern Titles::ResolutionTable      g_table;
extern std::atomic<int>             g_title_state;
extern Picture::Adapters::LiveCheck g_check;
extern std::atomic<bool>            g_title_hdr;

// The player's choices.
extern Control::PlayerChoices  g_choices;
extern Control::AutomaticStart g_automatic;
extern std::atomic<bool>       g_output_kept_told;
extern std::atomic<bool>       g_full_missing;
extern Control::Refusal        g_refusal;
extern std::atomic<uint32_t>   g_last_output;
extern std::atomic<float>      g_last_hlx_ms;

// The upscaler that runs.
extern Gpu::ControlPage                   g_control;
extern KfdBuffer                          g_staging;
extern Layout                             g_layout;
extern std::atomic<uint32_t>              g_layout_flags;
extern std::atomic<int>                   g_layout_hdr;
extern std::atomic<uint32_t>              g_pssr_layout_out_w;
extern std::atomic<uint32_t>              g_pssr_layout_out_h;
extern Upscale::SharedImages&             g_images;
extern Upscale::Session&                  g_session;
extern Upscale::FrameWorker&              g_worker;
extern const Upscale::FrameWorker::Gates& g_gates;
extern const Upscale::Pipelining          g_pipelining;
extern Picture::Upscale::FitPolicy        g_fit;
extern std::atomic<bool>                  g_fit_out_extent;
extern Memory::LentMemory                 g_pool;
extern std::atomic<bool>                  g_hlx_reset;

// The game's frames (g_mutex: the frames' lock).
extern std::mutex                            g_mutex;
extern std::map<uint64_t, Snapshot>          g_building;
extern std::deque<std::shared_ptr<Snapshot>> g_pending;
extern uint64_t                              g_sequence;
extern uint64_t                              g_deferred_taa_sequence;
extern std::shared_ptr<Snapshot>             g_consumer_taa;
extern Pssr::OutputSlots                     g_pssr_outputs;
extern Pssr::PacketRoute                     g_pssr;
extern std::atomic<uint32_t>                 g_pssr_flags;
extern std::atomic<bool>                     g_pssr_ready;
extern Composite::Handover                   g_handover;
extern Composite::RenderSizeFollower         g_render_size;
extern Misfits                               g_misfits;
extern Fsr3Images                            g_fsr3_images;
extern Composite::LastPassShaders            g_last_pass_shaders;
extern Composite::LastPassReader             g_last_pass_reader;
extern std::atomic<int>                      g_composite_seen;

// What frame generation takes.
extern Guides::RoleImages g_fg;
extern GuideCopy          g_guide_copy;
extern Guides::Stage&     g_fg_stage;
extern Hud::Hudless       g_hudless;
extern Hud::HdrHud        g_hdr_hud;

// The pairing of flips.
extern std::atomic<uint64_t>                 g_last_boundary;
extern std::array<std::atomic<uint64_t>, 16> g_flip_boundary;
extern std::mutex                            g_fg_display_mutex;
extern std::array<FgDisplayRecord, 16>       g_fg_display;
extern std::array<std::atomic<uint64_t>, 16> g_disp_addr;
extern std::array<std::atomic<uint64_t>, 16> g_disp_size;
extern std::atomic<bool>                     g_disp_any;
extern FgPairing                             g_fg_pairing;
extern constinit thread_local bool           t_fg_display_recorded;

} // namespace NativeUpscaler
