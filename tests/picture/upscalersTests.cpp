#include "graphics/picture/upscale/upscalers.h"
#include "picture/check.h"

using namespace Picture::Upscale;

// The two versions of HLX FSR 4 are one upscaler to all but the disk and the log: what holds for the one that stands in holds for the other.
PICTURE_TEST(UpscalersThatStandIn) {
	for (const auto& d: kUpscalers) {
		if (d.stand_in == Kind::Game) continue;
		const auto& other = Of(d.stand_in);
		CHECK(d.comes == Library::InSomeReleases && other.comes == Library::WithTheHelper); // (one that can be missing itself is no help)
		CHECK(d.server == other.server && d.backend == other.backend && d.argument == other.argument && d.library != other.library);
		CHECK(d.told_encoded == other.told_encoded && d.tonemapped == other.tonemapped && d.on_vulkan == other.on_vulkan);
		CHECK(d.per_size == other.per_size);
	}
	CHECK(Of(Kind::HlxFull).stand_in == Kind::Hlx);
}

PICTURE_TEST(UpscalersOfANumberThatIsNone) {
	CHECK(Of(Kind::Count).kind == Kind::Game && Of(static_cast<Kind>(200)).server == Server::None); // (the game's own)
}
