#include "graphics/picture/adapters/frameFit.h"

#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "picture/check.h"
#include "picture/frames.h"

using namespace Picture;
using namespace Picture::Adapters;
using namespace PictureTests;

namespace {
const Upscaler kFull({3840, 2160}, {3840, 2160});

bool Ok(const CapturedFrame& s, const Upscaler& u = kFull, const FitRules& rules = {}) {
	return CheckFit(s, u.plane, rules).ok;
}
} // namespace

PICTURE_TEST(FitExtents) {
	CapturedFrame s = Frame();
	CHECK((s.dims[kColor] == std::array<uint32_t, 2> {2560, 1440}) && (s.dims[kOutput] == std::array<uint32_t, 2> {3840, 2160}));
	s.res[kReactive].t = Image(1280, 2160, kR8, 0x1000000);
	SetExtents(s);
	CHECK((s.dims[kReactive] == std::array<uint32_t, 2> {1280, 1440})); // an image smaller than the frame keeps its own size
	s.n.render = {};
	SetExtents(s);
	CHECK((s.dims[kColor] == std::array<uint32_t, 2> {3840, 2160})); // no render size known: the images whole
}

PICTURE_TEST(FitSizes) {
	const CapturedFrame s = Frame();
	CHECK(Ok(s));
	CHECK(Ok(s, Upscaler({2560, 1440}, {3840, 2160})));
	const Upscaler narrow({2559, 1440}, {3840, 2160});
	const auto     fit = CheckFit(s, narrow.plane, {});
	CHECK(!fit.ok && !fit.inputs_ok && fit.too_small);
	CHECK(!fit.too_small->output && fit.too_small->need == (Size {3840, 2160}) && fit.too_small->have == (Size {2559, 1440}));
}

PICTURE_TEST(FitForms) {
	CapturedFrame s = Frame();
	s.res[kDepth].t = Image(3840, 2160, 13, 0x1000000);
	const auto fit  = CheckFit(s, kFull.plane, {});
	CHECK(!fit.ok && !fit.too_small); // (larger images would not help)
	CHECK(!Fits(s, kDepth, kFull.plane, {}) && Fits(s, kColor, kFull.plane, {}));
	s = Frame();
	s.res[kMotion].present = false;
	CHECK(!Ok(s));
	// The motion image in another format: only where a program reads it that does not mind.
	s = Frame();
	s.res[kMotion].t = Image(3840, 2160, kRgba16f, 0x1000000);
	CHECK(!Ok(s) && Ok(s, kFull, {.motion_in_rgba = true}) && Ok(s, kFull, {.motion_rebuilt = true}));
	s.res[kMotion].t = Image(3840, 2160, 34, 0x1000000);
	CHECK(!Ok(s, kFull, {.motion_in_rgba = true}) && Ok(s, kFull, {.motion_rebuilt = true}));
}

PICTURE_TEST(FitLastPassScene) {
	CapturedFrame s  = Frame(kLastPassStage);
	s.res[kColor].t  = Image(3840, 2160, 50, 0x1000000);
	const FitRules r = {.scene_format = 50};
	CHECK(Ok(s, kFull, r) && !Ok(s) && !Ok(s, kFull, {.scene_format = 36}));
	s.stage = 4;
	CHECK(!Ok(s, kFull, r)); // (a TAA's colour is not that scene)
}

PICTURE_TEST(FitMasks) {
	CapturedFrame s          = Frame();
	s.res[kReactive].present = s.res[kComposition].present = false;
	CHECK(!Ok(s) && Ok(s, kFull, {.masks_optional = true}));
	Upscaler none = kFull;
	none.plane[kReactive].bytes = 0;
	CHECK(!Ok(s, none, {.masks_optional = true})); // there is no image to clear
}

PICTURE_TEST(FitOutput) {
	CapturedFrame  s = Frame();
	const Upscaler small({3840, 2160}, {2560, 1440}), wide({3840, 2160}, {3840, 1440}), tall({3840, 2160}, {2560, 2160});
	auto           fit = CheckFit(s, small.plane, {});
	CHECK(fit.ok && fit.stretched && fit.inputs_ok);
	fit = CheckFit(s, small.plane, {.output_as_target = true}); // made for the output it had: a larger one asks for larger images
	CHECK(!fit.ok && !fit.inputs_ok && fit.too_small && fit.too_small->output && fit.too_small->have == (Size {2560, 1440}));
	fit = CheckFit(s, wide.plane, {});
	CHECK(!fit.ok && fit.stretched && fit.inputs_ok && !fit.too_small); // stretched one way only
	fit = CheckFit(s, tall.plane, {});
	CHECK(!fit.ok && fit.stretched);
	s.res[kOutput].t = Image(3840, 2160, 36, 0x1000000);
	CHECK(!Ok(s, small) && !Ok(s));
}

PICTURE_TEST(FitPacket) {
	CapturedFrame s = Frame(kPssrStage);
	s.res[kReactive].present = s.res[kComposition].present = false;
	const FitRules r = {.masks_optional = true};
	s.res[kOutput].t = Image(3840, 2160, 36, 0x1000000); // any format: the packet's check has seen it
	s.res[kDepth].t  = Image(3840, 2160, 7, 0x2000000);
	CHECK(Ok(s, kFull, r));
	const Upscaler small({3840, 2160}, {2560, 1440});
	CHECK(Ok(s, small, r));
	s.pssr_pack = Pssr::kPackTonemap;
	CHECK(Ok(s, kFull, r) && !Ok(s, small, r)); // compressed colours cannot be stretched
	s.pssr_pack = Pssr::kPackCbSil;
	CHECK(Ok(s, small, r));
	const auto fit = CheckFit(s, Upscaler({1280, 720}, {3840, 2160}).plane, r);
	CHECK(!fit.ok && !fit.too_small);
}

PICTURE_TEST(FitMisfitsInARow) {
	Misfits m;
	for (int i = 0; i < 119; i++) m.Note(false);
	CHECK(!m.Lasting());
	m.Note(false);
	CHECK(m.Lasting());
	m.Note(true);
	CHECK(!m.Lasting());
	m.Note(false);
	CHECK(!m.Lasting());
}

PICTURE_TEST(FitWholeColour) {
	CapturedFrame s = Frame();
	const auto    t = WholeColour(s, Upscaler({1920, 1080}, {3840, 2160}).plane);
	CHECK(!t.output && t.need == (Size {3840, 2160}) && t.have == (Size {1920, 1080}));
	s.res[kColor].present = false;
	CHECK(WholeColour(s, kFull.plane).need == (Size {2560, 1440}));
}

PICTURE_TEST(FitStretchScene) {
	CHECK(CanStretchScene(Frame()));
	const auto with = [](auto change) {
		CapturedFrame s = Frame();
		change(s);
		return CanStretchScene(s);
	};
	CHECK(!with([](auto& s) { s.res[kColor].present = false; }) && !with([](auto& s) { s.res[kOutput].present = false; }));
	for (const uint32_t format: {36u, 50u}) { // (what is sampled and stored is converted by the hardware)
		CHECK(with([&](auto& s) { s.res[kColor].t = Image(3840, 2160, format, 0x1000000); }) && with([&](auto& s) { s.res[kOutput].t = Image(3840, 2160, format, 0x1000000); }));
	}
	CHECK(!with([](auto& s) { s.res[kColor].t = Image(3840, 2160, kRg16f, 0x1000000); }) && !with([](auto& s) { s.res[kOutput].t = Image(3840, 2160, kR32f, 0x1000000); }));
	CHECK(!with([](auto& s) { s.n.render = {}; }) && !with([](auto& s) { s.n.render = {3841, 2160}; }) && with([](auto& s) { s.n.render = {3840, 2160}; }));
}
