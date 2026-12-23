// The figures themselves, so that a change of one is seen (picture_generator_tests holds them against real allocations).
#include "graphics/picture/framegen/fsr3/memoryNeed.h"
#include "graphics/picture/framegen/mako/memoryNeed.h"
#include "picture/check.h"

using namespace Picture;

namespace {
constexpr Size kGuides {1280, 720};

int MiB(uint64_t bytes) {
	return static_cast<int>(bytes >> 20u);
}
} // namespace

PICTURE_TEST(GeneratorMemory) {
	using FrameGen::Fsr3::BytesFor;
	const FrameGen::Fsr3::Settings usual;
	CHECK(MiB(BytesFor(usual, {3840, 2160}, kGuides, true, false)) == 194 && MiB(BytesFor(usual, {3840, 2160}, kGuides, false, false)) == 131);
	CHECK(MiB(BytesFor(usual, {3840, 2160}, kGuides, true, true)) == 191); // the dynamic cadence: a picture for optical flow, no motion check
	CHECK(MiB(BytesFor(usual, {2560, 1440}, kGuides, true, false)) == 122 && MiB(BytesFor(usual, {1920, 1080}, kGuides, true, false)) == 97);

	const FrameGen::Mako::RuntimeSettings mako;
	CHECK(MiB(RuntimeBytesFor(mako, {3840, 2160}, kGuides, true)) == 173 && MiB(RuntimeBytesFor(mako, {3840, 2160}, kGuides, false)) == 141);
	CHECK(MiB(RuntimeBytesFor(mako, {2560, 1440}, kGuides, true)) == 107);
	CHECK(MiB(FrameGen::Mako::ProgramBytesFor({3840, 2160})) == 434);
}
