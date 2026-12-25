#include "graphics/picture/adapters/fsr3Memory.h"
#include "picture/check.h"
#include "picture/fakeShaders.h"
#include "picture/images.h"

using namespace Picture;
using namespace Picture::Adapters;
using namespace PictureTests;
using Ranges = std::vector<Memory::LentMemory::Range>;

namespace {
constexpr uint64_t kAt = 0x10000000, kColour = 2560ull * 1440 * 8, kLuma = 2560ull * 1440 * 4;

Gpu::Texture Rendered(uint32_t format, uint64_t at) { return Image(2560, 1440, format, at); }
Fsr3Images   Histories() { // two of each, one behind the other
	Fsr3Images images;
	images.Bound("rw_internal_upscaled_color", Rendered(kRgba16f, kAt));
	images.Bound("r_internal_upscaled_color", Rendered(kRgba16f, kAt + kColour));
	images.Bound("rw_luma_history", Rendered(56, kAt + 2 * kColour));
	images.Bound("r_luma_history", Rendered(56, kAt + 2 * kColour + kLuma));
	return images;
}
constexpr uint64_t kEnd = kAt + 2 * kColour + 2 * kLuma;
} // namespace

PICTURE_TEST(Fsr3HistoriesCanBeLent) {
	const LogLines log;
	CHECK(Fsr3Images().Empty() && Fsr3Images().Lendable().empty());
	auto images = Histories();
	CHECK(!images.Empty() && (images.Lendable() == Ranges {{kAt, kEnd}}));
	images.Bound("r_luma_history", Rendered(56, kAt + 2 * kColour)); // next frame they have changed places: the last one counts
	images.Bound("rw_luma_history", Rendered(56, kAt + 2 * kColour + kLuma));
	CHECK((images.Lendable() == Ranges {{kAt, kEnd}}));
	images.Bound("r_input_depth", Rendered(kR32f, 0)); // not there
	CHECK((images.Lendable() == Ranges {{kAt, kEnd}}));
	CHECK(log.Any("\"fsr3_pool\",\"span\":[\"0x10000000\""));
}

PICTURE_TEST(Fsr3ScratchStays) { // the game may use its memory for something else
	const LogLines log;
	auto           images = Histories();
	images.Bound("rw_dilated_depth", Rendered(kR32f, kAt + kColour));
	CHECK((images.Lendable() == Ranges {{kAt, kAt + kColour}, {kAt + kColour + 2560ull * 1440 * 4, kEnd}}));
	images.Bound("rw_locks", Rendered(99, kAt)); // of a format whose size is not known: its first byte at least
	CHECK((images.Lendable().front() == Memory::LentMemory::Range {kAt + 1, kAt + kColour}));
	auto only = Fsr3Images();
	only.Bound("rw_dilated_depth", Rendered(kR32f, kAt));
	CHECK(!only.Empty() && only.Lendable().empty());
}

PICTURE_TEST(Fsr3HistoriesInOneRun) {
	const LogLines log;
	auto           images = Histories();
	images.Bound("r_luma_history", Rendered(56, kEnd + 0x4000000)); // far behind the others: what lies between is not known
	CHECK(images.Lendable().empty());
	images = Histories();
	images.Bound("r_luma_history", Rendered(56, kEnd - kLuma + 0x10000)); // the rest of a page or two is no gap
	CHECK((images.Lendable() == Ranges {{kAt, kEnd + 0x10000}}));
	images.Bound("r_luma_history", Rendered(99, kEnd - kLuma)); // not known how large: not counted
	CHECK((images.Lendable() == Ranges {{kAt, kEnd - kLuma}}));
}
