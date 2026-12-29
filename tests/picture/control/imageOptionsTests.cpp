// Rules of the option resolver that ImagePipelineTests.cpp (one block a title) does not reach: each fails when its rule is taken out.
#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/control/optionCosts.h"
#include "graphics/picture/titles/renderSize.h"
#include "picture/check.h"

#include <string>

using namespace Picture::Control;

namespace {
TitleCaps WithProfile() {
	TitleCaps c;
	c.profile      = true;
	c.fg_guides    = true;
	c.mako_program = true;
	c.mako_dynamic = true;
	c.outputs_kyty = {1800, 1440, 1080};
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = true;
	return c;
}
OptionState Option(const TitleCaps& c, const ImageSettings& s, RowKey k, const char* value) {
	return Resolve(c, s, {}, {}).Row(k).options.at(static_cast<size_t>(OptionIndex(k, value)));
}
std::string Why(const TitleCaps& c, const ImageSettings& s, RowKey k, const char* value) {
	const auto o = Option(c, s, k, value);
	return o.ok ? "ok" : o.reason;
}
} // namespace

// What the menu says the picture's height is, and what the run makes (Titles::TargetLines), for each value of "Upscale to". Where the upscaler takes the place of a
// pass that writes less than 4K, it makes that (PictureRunTests, RunCountsWhatItLaysOut).
PICTURE_TEST(OptionsOutputHeightIsTheRuns) {
	auto c = WithProfile();
	for (const int games: {2160, 1440}) {
		c.output_h = games;
		for (int u = 0; u < static_cast<int>(UpscalerKind::Count); u++) {
			for (const int output: {0, 1800, 1440, 1080, 900}) {
				ImageSettings s;
				s.upscaler = static_cast<UpscalerKind>(u);
				s.output   = output;
				CHECK(Resolve(c, s, {}, {}).output_h == Picture::Titles::TargetLines(s.upscaler != UpscalerKind::Game, output, games));
			}
		}
	}
	c.output_h      = 2160; // (the game's last pass stretches it to the screen)
	c.pass_output_h = 1440;
	for (const int output: {0, 1800, 1440}) {
		ImageSettings s;
		s.output = output;
		CHECK(Resolve(c, s, {}, {}).output_h == 2160);
		s.upscaler = UpscalerKind::Fsr3;
		s.render_h = 1440;
		const auto plan = Resolve(c, s, {}, {});
		CHECK(plan.output_h == 1440 && plan.upscaler_mib == UpscalerMiB(UpscalerKind::Fsr3, 1440, 1440, true));
	}
}

PICTURE_TEST(OptionsPssrIsTheOnlyWay) { // without a profile, and with the path
	TitleCaps c;
	CHECK(!c.PssrOnly());
	c.pssr_path = true;
	CHECK(c.PssrOnly());
	c.profile = true;
	CHECK(!c.PssrOnly());
}

PICTURE_TEST(OptionsMissingFilesTurnOffWhatNeedsThem) {
	auto c = WithProfile();
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4_full") == "ok");
	c.library_missing[static_cast<size_t>(UpscalerKind::HlxFull)] = true;
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4_full") == "missing:hlx_full");
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4") == "ok");
	c.hlx_missing = "missing:proton"; // the helper is what is missing first; one that does without it stays
	CHECK(Why(c, {}, RowKey::Upscaler, "hlx_fsr4_full") == "missing:proton" && Why(c, {}, RowKey::Upscaler, "fsr3") == "ok");
	CHECK(Why(c, {}, RowKey::FrameGen, "mako_dynamic") == "ok");
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = false;
	CHECK(Why(c, {}, RowKey::FrameGen, "mako_dynamic") == "missing:mako_package" && Why(c, {}, RowKey::FrameGen, "mako") == "missing:mako_package");
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3") == "ok" && Why(c, {}, RowKey::FrameGen, "off") == "ok");
	c.mako_dynamic = false; // (no file helps against that)
	CHECK(Why(c, {}, RowKey::FrameGen, "mako_dynamic") == "missing:mako_dynamic");
}

// LSFG runs on any title once its files are there, but the device is made ready for it only at a start with them.
PICTURE_TEST(OptionsLsfg) {
	TitleCaps c;
	CHECK(Why(c, {}, RowKey::FrameGen, "lsfg") == "missing:lsfg");
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Lsfg)] = true;
	CHECK(Why(c, {}, RowKey::FrameGen, "lsfg") == "ok" && Option(c, {}, RowKey::FrameGen, "lsfg").when == When::NextStart);
	c.lsfg_live = true;
	CHECK(Option(c, {}, RowKey::FrameGen, "lsfg").when == When::Apply && Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
}

// Without a profile the row shows for a generator that needs none, once its files are there.
PICTURE_TEST(OptionsShowWhatNeedsNoProfile) {
	TitleCaps c;
	CHECK(!Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = true;
	CHECK(Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
	c.files_there.fill(true);
	c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Mako)] = c.files_there[static_cast<size_t>(Picture::FrameGen::Maker::Lsfg)] = false;
	CHECK(!Resolve(c, {}, {}, {}).Row(RowKey::FrameGen).visible);
}

PICTURE_TEST(OptionsWithoutGuidesFsr3IsOffInBothCadences) {
	auto c      = WithProfile();
	c.fg_guides = false;
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3") == "no_hook");
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3_dynamic") == "no_hook");
	CHECK(Why(c, {}, RowKey::FrameGen, "mako") == "ok");
	c.fg_dynamic_only = true; // (another cadence would not help: the player reads what is in the way of both)
	CHECK(Why(c, {}, RowKey::FrameGen, "fsr3") == "no_hook" && Why(c, {}, RowKey::FrameGen, "fsr3_dynamic") == "no_hook");
}

// Of a title ID that its profile was not checked on, the note goes with the fixed cadence of a generator that works with the profile.
PICTURE_TEST(OptionsSayWhatWasNotChecked) {
	auto c             = WithProfile();
	c.profile_untested = true;
	const auto note    = [&c](const char* mode) { return Option(c, {}, RowKey::FrameGen, mode).note; };
	CHECK(note("fsr3") == "untested" && note("off").empty() && note("fsr3_dynamic").empty() && note("mako").empty() && note("mako_dynamic").empty());
	c.fg_dynamic_only = true;
	CHECK(note("fsr3").empty() && Why(c, {}, RowKey::FrameGen, "fsr3") == "dynamic_only" && Why(c, {}, RowKey::FrameGen, "mako") == "ok");
}

// Nobody has said what frame generation takes: that is not nothing.
PICTURE_TEST(OptionsOfUnknownMemory) {
	const auto c = WithProfile();
	for (const auto& m: Picture::FrameGen::kModes) {
		CHECK(c.framegen_mib[static_cast<size_t>(m.mode)] == (m.mode == FrameGenMode::Off ? 0 : -1));
		if (m.mode != FrameGenMode::Off) CHECK(Option(c, {}, RowKey::FrameGen, m.key).mib == -1);
	}
}

PICTURE_TEST(OptionsMakoProgramHasNoDynamicCadence) {
	ImageSettings s;
	s.framegen = FrameGenMode::Mako;
	CHECK(Why(WithProfile(), s, RowKey::MakoVariant, "program") == "ok");
	s.framegen = FrameGenMode::MakoDynamic;
	CHECK(Why(WithProfile(), s, RowKey::MakoVariant, "program") == "not_with:framegen=mako_dynamic");
}

PICTURE_TEST(OptionsPssrWithoutAPathIsOffForThatReason) {
	ImageSettings s; // (with the game's own upscaler too: the missing path comes first)
	CHECK(Why(WithProfile(), s, RowKey::Source, "pssr") == "no_hook");
	s.upscaler = UpscalerKind::Hlx;
	CHECK(Why(WithProfile(), s, RowKey::Source, "pssr") == "no_hook");
	// A choice of it that is left in the menu file: the row, hidden or not, stands on what runs.
	s.source = Source::Pssr;
	CHECK(Resolve(WithProfile(), s, {}, {}).Row(RowKey::Source).selected == 0);
	auto with_path      = WithProfile();
	with_path.pssr_path = true;
	CHECK(Resolve(with_path, s, {}, {}).Row(RowKey::Source).selected == 1);
}

PICTURE_TEST(OptionsASmallerOutputShowsItsOwnMemory) {
	ImageSettings s;
	s.upscaler = UpscalerKind::Fsr3;
	s.render_h = 1080;
	CHECK(Option(WithProfile(), s, RowKey::Output, "1440").mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 1440, true));
	CHECK(Option(WithProfile(), s, RowKey::Output, "1800").mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 2160, true)); // (measured as 4K)
	CHECK(Option(WithProfile(), s, RowKey::Output, "1080").mib == UpscalerMiB(UpscalerKind::Fsr3, 1080, 1080, true));
	s.upscaler = UpscalerKind::Game;
	CHECK(Option(WithProfile(), s, RowKey::Output, "1440").mib == -1);
}

// Who can make 1080 lines: Kyty's upscalers, the game told of such a screen, both, or nobody.
PICTURE_TEST(OptionsAnOutputByWhoMakesIt) {
	const auto why = [](std::vector<int> kytys, std::vector<int> games, UpscalerKind up, int render_h) {
		auto c         = WithProfile();
		c.outputs_kyty = std::move(kytys);
		c.outputs_game = std::move(games);
		return Why(c, {.render_h = render_h, .upscaler = up}, RowKey::Output, "1080");
	};
	for (const int render_h: {720, 1080}) {
		CHECK(why({1440, 1080}, {}, UpscalerKind::Hlx, render_h) == "ok" && why({1440, 1080}, {}, UpscalerKind::Game, render_h) == "not_with:upscaler=game");
		CHECK(why({}, {1080}, UpscalerKind::Hlx, render_h) == "needs:upscaler=game" && why({}, {1080}, UpscalerKind::Game, render_h) == "ok");
		CHECK(why({1080}, {1080}, UpscalerKind::Hlx, render_h) == "ok" && why({1080}, {1080}, UpscalerKind::Game, render_h) == "ok");
		CHECK(why({1440}, {}, UpscalerKind::Hlx, render_h) == "no_hook" && why({}, {}, UpscalerKind::Game, render_h) == "no_hook");
	}
	CHECK(why({1080}, {}, UpscalerKind::Hlx, 1440) == "below_render");
	CHECK(Why(WithProfile(), {.render_h = 1440, .render_follows = true, .upscaler = UpscalerKind::Hlx}, RowKey::Output, "1080") == "ok"); // (it renders less then)
	CHECK(why({1080}, {1080}, UpscalerKind::Game, 1440) == "ok"); // (the game's own business)
}
