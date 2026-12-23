#include "graphics/picture/upscale/fsr31/deviceRules.h"
#include "graphics/picture/upscale/fsr31/frameRules.h"
#include "picture/check.h"

#include <limits>
#include <vector>

using namespace Picture::Upscale;
using namespace Picture::Upscale::Fsr31;

namespace {
constexpr float kNan = std::numeric_limits<float>::quiet_NaN(), kInf = std::numeric_limits<float>::infinity();

Wire::WireFrame Usual() {
	Wire::WireFrame f {};
	f.rw = 1280, f.rh = 720, f.ow = 2560, f.oh = 1440;
	f.camera_near = 0.1f, f.camera_far = 900, f.fov_y = 1.25f, f.meters_per_unit = 0.01f;
	f.sharpen = 1, f.sharpness = 0.75f, f.pre_exposure = 1.5f;
	return f;
}
template <class Change>
Wire::WireFrame With(Change change) {
	Wire::WireFrame f = Usual();
	change(f);
	return f;
}
} // namespace

PICTURE_TEST(Fsr31Gpu) {
	const auto pick = [](std::vector<GpuId> all) {
		const auto i = PickGpu(all);
		return i ? static_cast<int>(*i) : -1;
	};
	constexpr GpuId kBoard {0x1002, 0x13fe}, kOther {0x1002, 0x744c}, kThird {0x1002, 0x15bf}, kNotAmd {0x10de, 0x13fe};
	CHECK(pick({}) == -1 && pick({kNotAmd}) == -1);
	CHECK(pick({kNotAmd, kOther, kThird}) == 1); // the first of AMD's
	CHECK(pick({kOther, kNotAmd, kBoard, kThird}) == 2 && pick({kBoard, kOther}) == 0);
}

PICTURE_TEST(Fsr31Queue) {
	constexpr QueueKind kBoth {true, true}, kAlone {true, false}, kDraws {false, true}, kCopies {false, false};
	const auto          is = [](std::vector<QueueKind> all, bool with_graphics, int family, bool compute_only) {
		const auto q = PickQueue(all, with_graphics);
		return family < 0 ? !q : q && q->family == static_cast<uint32_t>(family) && q->compute_only == compute_only;
	};
	CHECK(is({kCopies, kBoth, kAlone, kBoth, kAlone}, false, 2, true));
	CHECK(is({kCopies, kBoth, kAlone, kBoth, kAlone}, true, 1, false));
	CHECK(is({kCopies, kDraws, kBoth}, false, 2, false)); // no family with compute alone
	CHECK(is({kCopies, kAlone}, true, 1, true));          // asked for one that is not there: the other does
	CHECK(is({kDraws, kCopies}, true, -1, false));
	CHECK(is({kDraws, kCopies}, false, -1, false) && is({}, false, -1, false));
}

PICTURE_TEST(Fsr31FrameFits) {
	Wire::WireLayout l {};
	l.r[Wire::kColor].w = 1280, l.r[Wire::kColor].h = 720;
	l.r[Wire::kOutput].w = 2560, l.r[Wire::kOutput].h = 1440;
	CHECK(Fits(Usual(), l)); // exactly
	CHECK(Fits(With([](auto& f) { f.rw = f.rh = f.ow = f.oh = 1; }), l));
	CHECK(!Fits(With([](auto& f) { f.rw = 0; }), l) && !Fits(With([](auto& f) { f.rw = 1281; }), l));
	CHECK(!Fits(With([](auto& f) { f.rh = 0; }), l) && !Fits(With([](auto& f) { f.rh = 721; }), l));
	CHECK(!Fits(With([](auto& f) { f.ow = 0; }), l) && !Fits(With([](auto& f) { f.ow = 2561; }), l));
	CHECK(!Fits(With([](auto& f) { f.oh = 0; }), l) && !Fits(With([](auto& f) { f.oh = 1441; }), l));
}

PICTURE_TEST(Fsr31Camera) {
	const Camera c = CameraOf(Usual());
	CHECK(c.from_game && c.near_plane == 0.1f && c.far_plane == 900 && c.fov_y == 1.25f && c.metres_per_unit == 0.01f);
	const auto helpers = [](const Camera& d) {
		return !d.from_game && d.near_plane == 1e30f && d.far_plane == 0.1f && d.fov_y == 1.0f && d.metres_per_unit == 1.0f;
	};
	for (const float bad: {0.0f, -1.0f, kNan, kInf}) {
		CHECK(helpers(CameraOf(With([&](auto& f) { f.camera_near = bad; }))));
		CHECK(helpers(CameraOf(With([&](auto& f) { f.camera_far = bad; }))));
		CHECK(helpers(CameraOf(With([&](auto& f) { f.fov_y = bad; }))));
		const Camera d = CameraOf(With([&](auto& f) { f.meters_per_unit = bad; })); // the rest is still the game's
		CHECK(d.from_game && d.near_plane == 0.1f && d.metres_per_unit == 1.0f);
	}
	CHECK(helpers(CameraOf(With([](auto& f) { f.fov_y = 3.14159f; }))) && CameraOf(With([](auto& f) { f.fov_y = 3.1415f; })).from_game);
}

PICTURE_TEST(Fsr31SharpeningAndExposure) {
	const auto sharpness = [](float amount) { return SharpeningOf(With([&](auto& f) { f.sharpness = amount; })); };
	for (const float amount: {0.0f, 0.75f, 1.0f}) CHECK(sharpness(amount).on && sharpness(amount).amount == amount);
	for (const float amount: {-0.01f, 1.01f, kNan, kInf}) CHECK(!sharpness(amount).on && sharpness(amount).amount == 0);
	const auto off = SharpeningOf(With([](auto& f) { f.sharpen = 0; }));
	CHECK(!off.on && off.amount == 0);

	CHECK(PreExposureOf(Usual()) == 1.5f);
	for (const float none: {0.0f, -2.0f, kNan, kInf}) CHECK(PreExposureOf(With([&](auto& f) { f.pre_exposure = none; })) == 1.0f);
}
