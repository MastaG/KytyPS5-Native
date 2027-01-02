#include "graphics/presentation/window/frameGen.h"

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/helixSwitches.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/gameHold.h"
#include "graphics/presentation/window/frameGenSetting.h"
#include "graphics/presentation/window/presenterFrames.h"

#include <algorithm>
#include <atomic>

namespace Libs::Graphics::FrameGen {
namespace {

std::unique_ptr<Driver> MakeDriver(Maker maker, const DriverParts& parts) {
	switch (maker) {
		case Maker::None: break;
		case Maker::Fsr3: return MakeFsr3Driver(parts);
		case Maker::Helix: return MakeHelixDriver(parts);
		case Maker::Mako: return MakeMakoDriver(parts);
		case Maker::Lsfg: return MakeLsfgDriver(parts);
		case Maker::Xefg: return MakeXefgDriver(parts);
	}
	return nullptr;
}

std::atomic<double> g_game_held {0}, g_game_work {0};

} // namespace

double GameHeld() {
	return g_game_held.load(std::memory_order_relaxed);
}
void HoldGame(double seconds) {
	g_game_held.store(seconds, std::memory_order_relaxed);
}
void NoteGameFrame(double busy, double least) {
	static double before = 0; // (the present thread alone)
	g_game_work.store(busy > 0 ? std::max(busy - std::exchange(before, busy), least) : 0, std::memory_order_relaxed);
}
double GameWork() {
	return g_game_work.load(std::memory_order_relaxed);
}

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)
bool Enabled() {
	return NativeUpscaler::FrameGen() != NativeUpscaler::FrameGenMode::Off;
}
bool Runs() {
	return NativeUpscaler::FrameGenRuns();
}
#else // frame generation needs the native GPU path's guides
bool Enabled() {
	return false;
}
bool Runs() {
	return false;
}
#endif

Presenter::Frame& NewGenerated(GraphicContext& graphics, FramePool& frames, const Presenter::Frame& real) {
	return NewGenerated(graphics, frames, real, ExtentOf(real));
}
Presenter::Frame& NewGenerated(GraphicContext& graphics, FramePool& frames, const Presenter::Frame& real, vk::Extent2D extent) {
	Presenter::Frame&  f      = *frames.Acquire(extent, real.image.format);
	f.source_flags            = real.source_flags;
	f.blank                   = false;
	f.generated               = true;
	f.fg_boundary             = 0;
	f.Configure(graphics, extent, real.image.format);
	return f;
}

void Generators::TellLost() const {
	if (m_driver != nullptr && m_driver->Failed()) NativeUpscaler::FgLost(m_grant, m_driver->HowEnded());
}

void Generators::KeepOnly(const Grant& grant) {
	if (m_grant.choice.maker == Maker::None || m_grant == grant) return;
	m_driver.reset();
	m_grant = {};
	m_frames.FrameGenEnded();
	NativeUpscaler::FgLetGo();
}

Generators::~Generators() {
	m_driver.reset();
	if (m_errands != nullptr) m_errands->WaitForAll();
}

bool Generators::Ready(const Grant& grant) {
	if (m_grant != grant) {
		if (grant.choice.maker == Maker::Mako && grant.choice.dynamic && !Picture::Control::Mako::LocalSelected()) {
			NativeUpscaler::FgBroke(Picture::FrameGen::Trouble::OnlyDouble);
			return false;
		}
		if (const auto missing = grant.choice.maker == Maker::Helix ? Picture::Control::HelixMissing() : Picture::FrameGen::Trouble::None; missing != Picture::FrameGen::Trouble::None) {
			NativeUpscaler::FgBroke(missing);
			return false;
		}
		if (!NativeUpscaler::FgHold(grant)) return false;
		m_grant   = grant;
		m_errands = grant.errands;
		m_frames.FrameGenBegan();
		m_driver = MakeDriver(grant.choice.maker, {m_graphics, m_scheduler, m_frames, *m_errands});
	}
	return m_driver != nullptr && m_driver->Ready();
}

bool Generators::WorksDynamic() const {
	return m_driver != nullptr && m_driver->Ready() && m_driver->CanDynamic();
}

void Generators::Retire() {
	if (m_driver != nullptr) m_driver->Retire();
}

} // namespace Libs::Graphics::FrameGen
