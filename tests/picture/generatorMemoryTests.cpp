// The figures themselves, so that a change of one is seen (picture_generator_tests holds them against real allocations).
#include "graphics/picture/framegen/fidelityFxBytes.h"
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

// What RADV asks for on this GPU, read from Mesa 26.3.2 with a made-up kernel driver, in blocks of 64 KiB.
PICTURE_TEST(ImageMemory) {
	using FrameGen::ImageBytes;
	constexpr uint64_t kBlock = 0x10000;
	CHECK(ImageBytes({3840, 2160}, 4) == 510 * kBlock && ImageBytes({3840, 2160}, 4, true) == 703 * kBlock);
	CHECK(ImageBytes({3840, 2160}, 1) == 135 * kBlock && ImageBytes({3840, 2160}, 2) == 255 * kBlock && ImageBytes({3840, 2160}, 8) == 1020 * kBlock);
	CHECK(ImageBytes({3840, 2160}, 1, true) == 193 * kBlock);
	CHECK(ImageBytes({1, 1}, 4) == kBlock && ImageBytes({129, 129}, 4) == 4 * kBlock); // (more than RADV: it has smaller blocks for these)
}

PICTURE_TEST(GeneratorMemory) {
	using FrameGen::Fsr3::BytesFor;
	const FrameGen::Fsr3::Settings usual;
	CHECK(MiB(BytesFor(usual, {3840, 2160}, kGuides, true, false)) == 203 && MiB(BytesFor(usual, {3840, 2160}, kGuides, false, false)) == 140);
	CHECK(MiB(BytesFor(usual, {3840, 2160}, kGuides, true, true)) == 200); // the dynamic cadence: a picture for optical flow, no motion check
	CHECK(MiB(BytesFor(usual, {2560, 1440}, kGuides, true, false)) == 131 && MiB(BytesFor(usual, {1920, 1080}, kGuides, true, false)) == 106);

	const FrameGen::Mako::RuntimeSettings mako;
	CHECK(MiB(RuntimeBytesFor(mako, {3840, 2160}, kGuides, true)) == 178 && MiB(RuntimeBytesFor(mako, {3840, 2160}, kGuides, false)) == 146);
	CHECK(MiB(RuntimeBytesFor(mako, {2560, 1440}, kGuides, true)) == 113);
	CHECK(MiB(FrameGen::Mako::ProgramBytesFor({3840, 2160})) == 435);
}
