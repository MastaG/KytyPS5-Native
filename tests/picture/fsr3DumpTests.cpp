#include "graphics/picture/framegen/fsr3/dumpFormat.h"
#include "picture/check.h"

using namespace Picture::FrameGen::Fsr3;

PICTURE_TEST(Fsr3DumpSchedule) {
	DumpSchedule s({10.0, 20.0, 100.0}, 2);
	CHECK(!s.Due(9.9) && s.Due(10.0));
	CHECK(!s.Written() && s.Due(10.1) && s.Written()); // two in a row
	CHECK(!s.Due(10.2)); // and no third
	CHECK(!s.Due(50.1) && !s.Due(99.0)); // 20 s missed by more than 30: left out, and 100 not taken early
	CHECK(s.Due(130.0) && !s.Written() && s.Written() && !s.Due(131.0)); // late, but not too late; then none is left
	CHECK(!DumpSchedule({}, 3).Due(1000.0));
}

PICTURE_TEST(Fsr3DumpLayout) {
	const auto l = LayoutOfDump({10, 10}, {5, 3}, true); // 400 and 60 bytes
	CHECK(l.offset == (std::array<uint64_t, 5> {0, 512, 1024, 1280, 1536}) && l.total == 2048 && l.FileBytes() == 1936);
	const auto without = LayoutOfDump({10, 10}, {5, 3}, false);
	CHECK(without.bytes[DumpLayout::WithoutHud] == 0 && without.total == 1536 && without.FileBytes() == 1340);
	CHECK(LayoutOfDump({64, 1}, {64, 1}, false).total == 1024); // no gap after a multiple of 256
	CHECK(LayoutOfDump({3840, 2160}, {1280, 720}, true).total == 3 * 33177600ull + 2 * 3686400ull);
}

PICTURE_TEST(Fsr3DumpLine) {
	DumpNumbers d;
	d.n               = 7;
	d.seconds         = 90.0125;
	d.frame           = {3840, 2160};
	d.guides          = {1280, 720};
	d.render          = {2560, 1440};
	d.vk_format       = 64;
	d.boundary        = 5400;
	d.wanted_boundary = 5401;
	d.frame_id        = 12;
	d.jitter[0]       = 0.25f;
	d.jitter[1]       = -0.125f;
	d.mv_scale[0]     = 1280;
	d.mv_scale[1]     = -720;
	d.factor          = 2;
	d.frame_ms        = 33.333f;
	d.near_plane      = 0.1f;
	d.far_plane       = 1000;
	d.fov_y           = 1;
	d.reset           = true;
	CHECK(DumpLine(d, LayoutOfDump(d.frame, d.guides, false)) ==
	      "{\"n\":7,\"t\":90.013,\"w\":3840,\"h\":2160,\"vk_format\":64,\"gw\":1280,\"gh\":720,\"seq\":5400,\"want\":5401,\"frame_id\":12,"
	      "\"jitter\":[0.25,-0.125],\"mv_scale\":[1280,-720],\"render\":[2560,1440],\"factor\":2,\"frame_ms\":33.33,\"near\":0.1,\"far\":1000,"
	      "\"fov\":1,\"reset\":1,\"off\":[0,33177600,66355200,70041600,73728000],\"hudless\":0}\n");
	CHECK(DumpLine(d, LayoutOfDump(d.frame, d.guides, true)).ends_with("73728000],\"hudless\":1}\n"));
	CHECK(DumpFileName(7) == "fg-007.bin");
}
