#include "graphics/presentation/window/frameGen.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/frameGenSetting.h"
#include "graphics/presentation/window/presenterFrames.h"

#include <cstdio>

namespace Libs::Graphics::FrameGen {
namespace {

// The running game's, for every generator that reads them.
constexpr Picture::FrameGen::GuideSource kGuides {.take        = NativeUpscaler::FgTake,
                                                  .release     = NativeUpscaler::FgRelease,
                                                  .buffer_fd   = NativeUpscaler::FgBufferFd,
                                                  .depth_flags = NativeUpscaler::FgDepthFlags,
                                                  .has_hudless = NativeUpscaler::FgHasHudless};

} // namespace
} // namespace Libs::Graphics::FrameGen

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)

#include "graphics/picture/control/fsr3Settings.h"

#include <chrono>

namespace Libs::Graphics::FrameGen {
namespace {

using Clock = std::chrono::steady_clock;

const Clock::time_point g_started = Clock::now(); // set as the emulator is loaded

// What outlives a generator: they come and go with the player's choice, the mode and the free memory.
struct Kept {
	const Picture::FrameGen::Fsr3::Settings settings = Picture::Control::ReadFsr3Settings();
	unsigned                                frames_told = 0; // Setup::frames_told
};
Kept& TheKept() {
	static Kept kept;
	return kept;
}

// With this process's switches (KYTY_FRAMEGEN_*).
std::unique_ptr<Picture::FrameGen::Fsr3::Generator> NewFsr3(GraphicContext& graphics) {
	Kept&                                kept  = TheKept();
	const Picture::FrameGen::Fsr3::Front front {.guides = kGuides, .running = NativeUpscaler::FgWorks, .off = NativeUpscaler::FgBroke};
	return std::make_unique<Picture::FrameGen::Fsr3::Generator>(graphics, Picture::FrameGen::Fsr3::Setup {kept.settings, front, g_started, &kept.frames_told});
}

} // namespace

bool Enabled() {
	return NativeUpscaler::FrameGen() != NativeUpscaler::FrameGenMode::Off;
}
bool Runs() {
	return NativeUpscaler::FrameGenRuns();
}

} // namespace Libs::Graphics::FrameGen

#else // frame generation needs the native GPU path's guides

namespace Libs::Graphics::FrameGen {
bool Enabled() {
	return false;
}
bool Runs() {
	return false;
}
static std::unique_ptr<Picture::FrameGen::Fsr3::Generator> NewFsr3(GraphicContext&) {
	return nullptr;
}
} // namespace Libs::Graphics::FrameGen

// picture/framegen/fsr3 is not in this build (CMakeLists.txt): what the presenter calls of it, never reached.
namespace Picture::FrameGen::Fsr3 {
struct Generator::Impl {};
Generator::~Generator() = default;
void Generator::SetHdr(bool) {}
bool Generator::Begin(vk::CommandBuffer, const Target&) {
	return false;
}
bool Generator::Record(vk::CommandBuffer, const Target&, const Target&) {
	return false;
}
void Generator::Submitted(uint64_t) {}
bool Generator::TakeGuides(Guides*, uint64_t) {
	return false;
}
bool Generator::Advance(vk::CommandBuffer, const Target*, const Target&, const Guides&, bool) {
	return false;
}
bool Generator::Generate(vk::CommandBuffer, const Target&, const Target&, float) {
	return false;
}
void Generator::Retire(const std::function<bool(uint64_t)>&) {}
void Generator::Reset() {}
bool Generator::DumpRecord(vk::CommandBuffer, const Target&, const Target&) {
	return false;
}
void Generator::DumpWrite() {}
} // namespace Picture::FrameGen::Fsr3

#endif

namespace Libs::Graphics::FrameGen {

namespace MakoFg       = Picture::FrameGen::Mako;
namespace MakoSwitches = Picture::Control::Mako;

void Generators::TellLost() const {
	if (m_mako != nullptr && m_mako->Failed()) NativeUpscaler::FgLost(m_grant); // (it logs the cause itself)
}

void Generators::KeepOnly(const Grant& grant) {
	if (m_grant.choice.maker == Maker::None || m_grant == grant) return;
	m_fsr3.reset();
	m_mako.reset();
	m_grant = {};
	m_frames.FrameGenEnded();
	NativeUpscaler::FgLetGo();
}

Generators::~Generators() {
	m_mako.reset();
	if (m_errands != nullptr) m_errands->WaitForAll();
}

void Generators::MakeMako(bool dynamic) {
	if (MakoSwitches::LocalSelected()) {
		m_mako = MakoFg::MakeRuntime(m_graphics, m_scheduler, *m_errands, kGuides, MakoSwitches::ReadRuntimeSettings());
	} else {
		auto settings    = MakoSwitches::ReadProgramSettings();
		settings.host    = MakoModel::HostPath();
		settings.package = MakoModel::HostPackage();
		m_mako           = MakoFg::MakeProgram(m_graphics, m_scheduler, *m_errands, std::move(settings));
	}
	if (dynamic && !m_mako->CanDynamic()) {
		std::fprintf(stderr, "[MAKO FG] the dynamic cadence (KYTY_FRAMEGEN=mako_dynamic) needs Kyty's runtime "
		                     "(MAKO FG variant: a Kyty one): MAKO FG's program generates nothing at it\n");
	}
}

bool Generators::Ready(const Grant& grant) {
	if (m_grant != grant) {
		if (!NativeUpscaler::FgHold(grant)) return false;
		m_grant   = grant;
		m_errands = grant.errands;
		m_frames.FrameGenBegan();
		if (grant.choice.maker == Maker::Fsr3) {
			m_fsr3 = NewFsr3(m_graphics);
		} else {
			MakeMako(grant.choice.dynamic);
		}
	}
	return m_mako == nullptr || m_mako->Ready();
}

bool Generators::WorksDynamic() const {
	return m_mako != nullptr ? m_mako->Ready() && m_mako->CanDynamic() : m_fsr3 != nullptr;
}

void Generators::Retire() {
	if (m_fsr3 != nullptr) m_fsr3->Retire([this](uint64_t tick) { return m_scheduler.IsFree(tick); });
}

} // namespace Libs::Graphics::FrameGen
