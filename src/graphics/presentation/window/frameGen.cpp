#include "graphics/presentation/window/frameGen.h"

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)

#include "graphics/picture/control/fallbackStore.h"
#include "graphics/native_gpu/nativeUpscaler.h"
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

} // namespace

bool Enabled() {
	return NativeUpscaler::FrameGen() != NativeUpscaler::FrameGenMode::Off;
}

bool Dynamic() {
	const auto m = NativeUpscaler::FrameGen();
	return m == NativeUpscaler::FrameGenMode::Fsr3Dynamic || m == NativeUpscaler::FrameGenMode::MakoDynamic;
}

bool Mako() {
	return NativeUpscaler::IsMako(NativeUpscaler::FrameGen());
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

std::unique_ptr<Generator> NewGenerator(GraphicContext& graphics) {
	Kept&                                kept = TheKept();
	const Picture::FrameGen::Fsr3::Front front {.take        = NativeUpscaler::FgTake,
	                                            .release     = NativeUpscaler::FgRelease,
	                                            .buffer_fd   = NativeUpscaler::FgBufferFd,
	                                            .depth_flags = NativeUpscaler::FgDepthFlags,
	                                            .has_hudless = NativeUpscaler::FgHasHudless,
	                                            .running     = TellRunning,
	                                            .off         = TellOff};
	return std::make_unique<Generator>(graphics, Picture::FrameGen::Fsr3::Setup {kept.settings, front, g_started, &kept.frames_told});
}

} // namespace Libs::Graphics::FrameGen

#else // frame generation needs the native GPU path's guides

namespace Libs::Graphics::FrameGen {
bool Enabled() {
	return false;
}
bool Dynamic() {
	return false;
}
bool Mako() {
	return false;
}
bool Active() {
	return false;
}
std::unique_ptr<Generator> NewGenerator(GraphicContext&) {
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
