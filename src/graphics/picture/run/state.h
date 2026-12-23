// The variables of the game's run, for the files of this folder and the golden test. All are made in state.cpp, in one order: some read others while
// they are made, and between files C++ has no order. What each is, and which lock it needs, is said there. The groups below are the objects they are
// to become members of, one each.
#pragma once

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
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/flipPairing.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/hudPicture.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/upscale/frameWorker.h"

namespace NativeUpscaler {

using Picture::FirstFew;
using Picture::LogJson;
using Picture::MonoSec;
namespace Memory   = Picture::Memory;
namespace Control  = Picture::Control;
namespace Titles   = Picture::Titles;
using Control::Choices;
using Control::Mode;
using namespace Picture::Adapters; // (the images by role: kColor ... kDilatedDepth)
using Snapshot = CapturedFrame;
namespace Taa  = Picture::Adapters::Taa;
using Picture::Facts::TitleProfile;
namespace Gpu = Picture::Gpu;
using Gpu::kSlots;
using Gpu::SetId;

constexpr uint64_t kStamps         = Gpu::Get(SetId::Stamps).at;

namespace Upscale = Picture::Upscale;
namespace Wire    = Picture::Upscale::Wire;

// The rest of Kyty (native_gpu/nativeUpscaler.cpp).
extern const Picture::Run::Emulator& kEmulator;

// What is known of the title.
extern Picture::Run::Title&     g_title;
extern const Control::Switches& g_switches;

// The player's choices.
extern Picture::Run::Choices&  g_choices;
extern Control::Refusal        g_refusal;

// The upscaler that runs.
extern Picture::Run::OwnPage&             g_page;
extern Picture::Run::Upscaler&            g_upscaler;
extern Upscale::FrameWorker&              g_worker;
extern const Upscale::FrameWorker::Gates& g_gates;

// The game's frames (g_mutex: the frames' lock).
extern std::mutex                            g_mutex;
extern std::map<uint64_t, Snapshot>          g_building;
extern std::deque<std::shared_ptr<Snapshot>> g_pending;
extern uint64_t                              g_sequence;
extern uint64_t                              g_deferred_taa_sequence;
extern std::shared_ptr<Snapshot>             g_consumer_taa;
extern Pssr::OutputSlots                     g_pssr_outputs;
extern Pssr::PacketRoute                     g_pssr;
extern std::atomic<bool>                     g_pssr_ready;
extern Composite::Handover                   g_handover;
extern Composite::RenderSizeFollower         g_render_size;
extern Misfits                               g_misfits;
extern Fsr3Images                            g_fsr3_images;
extern Composite::LastPassShaders            g_last_pass_shaders;
extern Composite::LastPassReader             g_last_pass_reader;

// What frame generation takes.
extern Picture::Run::Guides&     g_guides;
extern Picture::Run::HudPicture& g_hud;

// The pairing of flips.
extern Picture::Run::FlipPairing& g_flips;

} // namespace NativeUpscaler
