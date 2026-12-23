#include "graphics/presentation/window/frameGen.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/makoVariant.h"

#include <cstdio>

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
	Clock::time_point                       memory_checked {};
};
Kept& TheKept() {
	static Kept kept;
	return kept;
}

// The row "framegen" of the image options: status line, notice and plan file.
void TellOff(const char* why) {
	Picture::Control::ReportFallback("framegen", NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()), "Off", why);
}
void TellRunning() {
	Picture::Control::ClearFallback("framegen");
}

// With this process's switches (KYTY_FRAMEGEN_*) and the running game's guides.
std::unique_ptr<Picture::FrameGen::Fsr3::Generator> NewFsr3(GraphicContext& graphics) {
	Kept&                                kept = TheKept();
	const Picture::FrameGen::Fsr3::Front front {.take        = NativeUpscaler::FgTake,
	                                            .release     = NativeUpscaler::FgRelease,
	                                            .buffer_fd   = NativeUpscaler::FgBufferFd,
	                                            .depth_flags = NativeUpscaler::FgDepthFlags,
	                                            .has_hudless = NativeUpscaler::FgHasHudless,
	                                            .running     = TellRunning,
	                                            .off         = TellOff};
	return std::make_unique<Picture::FrameGen::Fsr3::Generator>(graphics, Picture::FrameGen::Fsr3::Setup {kept.settings, front, g_started, &kept.frames_told});
}

} // namespace

bool Enabled() {
	return NativeUpscaler::FrameGen() != NativeUpscaler::FrameGenMode::Off;
}

Choice Chosen() {
	return Picture::FrameGen::Choose(Active(), MakerSet(), DynamicSet());
}

Maker MakerSet() {
	return NativeUpscaler::IsMako(NativeUpscaler::FrameGen()) ? Maker::Mako : Maker::Fsr3;
}

bool DynamicSet() {
	const auto mode = NativeUpscaler::FrameGen();
	return mode == NativeUpscaler::FrameGenMode::Fsr3Dynamic || mode == NativeUpscaler::FrameGenMode::MakoDynamic;
}

bool Active() {
	if (!Enabled()) {
		return false;
	}
	// Every 250 ms: free RAM, which is the GPU's too on this machine.
	auto&      checked = TheKept().memory_checked;
	const auto now     = Clock::now();
	if (now - checked >= std::chrono::milliseconds(250)) {
		checked = now;
		return NativeUpscaler::FgMemoryTick();
	}
	return NativeUpscaler::FrameGenActive();
}

} // namespace Libs::Graphics::FrameGen

#else // frame generation needs the native GPU path's guides

namespace Libs::Graphics::FrameGen {
bool Enabled() {
	return false;
}
bool Active() {
	return false;
}
Choice Chosen() {
	return {};
}
Maker MakerSet() {
	return Maker::None;
}
bool DynamicSet() {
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

void Generators::KeepOnly(Maker maker) {
	if (maker != Maker::Fsr3) m_fsr3.reset();
	if (maker != Maker::Mako) m_mako.reset();
}

void Generators::CadenceChanges() {
	m_fsr3.reset();
	if (m_mako != nullptr) m_mako->Reset();
}

void Generators::MakeMako() {
	if (MakoSwitches::LocalSelected()) {
		m_mako = MakoFg::MakeRuntime(m_graphics, m_scheduler, MakoSwitches::ReadRuntimeSettings());
	} else {
		auto settings    = MakoSwitches::ReadProgramSettings();
		settings.host    = MakoModel::HostPath();
		settings.package = MakoModel::HostPackage();
		m_mako           = MakoFg::MakeProgram(m_graphics, m_scheduler, std::move(settings));
	}
	if (m_mako_told) Picture::Control::ClearFallback("framegen"); // a new one gets its own try
	m_mako_told = false;
}

void Generators::TellMakoFailed() { // (the generator logs the cause)
	if (m_mako_told) return;
	m_mako_told = true;
	Picture::Control::ReportFallback("framegen", NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()), "Off", "it could not start");
}

bool Generators::Ready(const Choice& choice) {
	using Picture::FrameGen::Change;
	if (choice.maker == Maker::Fsr3) {
		if (m_fsr3 == nullptr) m_fsr3 = NewFsr3(m_graphics);
		return true;
	}
	const uint32_t variant = MakoVariant::Epoch().load(std::memory_order_relaxed);
	const Change   change  = Picture::FrameGen::ChangeFor(m_mako != nullptr, m_mako_variant, variant);
	m_mako_variant         = variant;
	if (change == Change::Renew) {
		std::fprintf(stderr, "[MAKO FG] variant changed to %s during play: a new generator\n", MakoVariant::Value(MakoVariant::Current()));
		m_mako.reset();
	}
	if (change != Change::Keep) {
		MakeMako();
		if (choice.dynamic && !m_mako->CanDynamic()) {
			std::fprintf(stderr, "[MAKO FG] the dynamic cadence (KYTY_FRAMEGEN=mako_dynamic) needs Kyty's runtime "
			                     "(MAKO FG variant: a Kyty one): MAKO FG's program generates nothing at it\n");
		}
	}
	if (m_mako->Failed()) TellMakoFailed();
	return !m_mako->Failed();
}

bool Generators::WorksDynamic(Maker maker) const {
	if (maker == Maker::Mako) return m_mako != nullptr && !m_mako->Failed() && m_mako->CanDynamic();
	return m_fsr3 != nullptr;
}

void Generators::Retire() {
	if (m_fsr3 != nullptr) m_fsr3->Retire([this](uint64_t tick) { return m_scheduler.IsFree(tick); });
}

} // namespace Libs::Graphics::FrameGen
