#include "graphics/presentation/window/frameGen.h"

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/control/fsr3Settings.h"

#include <chrono>

namespace Libs::Graphics::FrameGen {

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
	static std::chrono::steady_clock::time_point checked {};
	if (!Enabled()) {
		return false;
	}
	// Every 250 ms (presenter thread): free RAM, which is the GPU's too on this machine.
	const auto now = std::chrono::steady_clock::now();
	if (now - checked >= std::chrono::milliseconds(250)) {
		checked = now;
		return NativeUpscaler::FgMemoryTick();
	}
	return NativeUpscaler::FrameGenActive();
}

std::unique_ptr<Generator> NewGenerator(GraphicContext& graphics) {
	static const auto settings = Picture::Control::ReadFsr3Settings();
	return std::make_unique<Generator>(graphics, settings);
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
bool Generator::TakeGuides(NativeUpscaler::FgFrame*, uint64_t) {
	return false;
}
void Generator::DropGuides(const NativeUpscaler::FgFrame&) {}
bool Generator::Advance(vk::CommandBuffer, const Target*, const Target&, const NativeUpscaler::FgFrame&, bool) {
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
