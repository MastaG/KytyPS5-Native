#include "graphics/picture/control/statusLine.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "picture/check.h"
#include "picture/control/madeFallbacks.h"

#include <algorithm>
#include <cstdio>
#include <string>

using namespace Picture::Control;
using PictureTests::kGame;
using PictureTests::kPlainly;
using PictureTests::Paused;

PICTURE_TEST(StatusLineAHeightWithoutThePs5sHasNoShare) {
	TitleCaps     c;
	ImageSettings s;
	s.render_h = 1080;
	CHECK(StatusLine(Resolve(c, s, {}, {}), c, s, {}).starts_with("1080p \xe2\x86\x92"));
	c.ps5_h = 1440;
	CHECK(StatusLine(Resolve(c, s, {}, {}), c, s, {}).starts_with("1080p (75 %) \xe2\x86\x92"));
}

// The height in the line is the one that is written, whatever was asked for (G235: 2160p was said of a picture of 2560x1440).
PICTURE_TEST(StatusLineSaysTheHeightThatIsMade) {
	TitleCaps c;
	c.profile       = true;
	c.ps5_h         = 1440;
	c.outputs_kyty  = {1800, 1440};
	ImageSettings s;
	s.upscaler = UpscalerKind::Fsr3;
	s.render_h = 1440;
	s.output   = 1440;
	auto       plan = Resolve(c, s, {}, {});
	const auto now  = [&](const OutputFacts& f) { return OutputNow(plan, s, f); };
	CHECK(now({.made = 1440}) == 1440 && now({.made = 1440, .unused = true}) == 1440);
	plan.output_h = now({.made = 1440});
	CHECK(StatusLine(plan, c, s, {}).starts_with("1440p \xe2\x86\x92 FSR 3.1.6 (Kyty) \xe2\x86\x92 1440p"));
	// Before its first picture, or with another in its place, by what is known.
	CHECK(now({}) == 1440 && now({.unused = true}) == 2160 && now({.stands_in = true, .made = 1440}) == 2160);
	CHECK(now({.engine_writes = true, .unused = true}) == 1440);
	s.render_h = 1656; // (an upscaler makes no picture smaller)
	CHECK(now({}) == 2160 && now({.made = 2160}) == 2160);
	s.upscaler = UpscalerKind::Game;
	s.output   = 0;
	plan       = Resolve(c, s, {}, {});
	CHECK(now({.screen_1080 = true}) == 1080 && now({.made = 1440}) == 2160); // (Kyty's last picture is no longer shown)
	// A size that is kept for one of Kyty's upscalers (I109): the picture is the game's, whatever it writes.
	c.output_h = 1440;
	s.output   = 1080;
	plan       = Resolve(c, s, {}, {});
	CHECK(now({}) == 1440 && now({.unused = true}) == 1440 && PictureLine(plan, c, s).ends_with("\xe2\x86\x92 1440p"));
}

// What the game's own upscaler writes is what it is seen to write, whatever the profile or the screen says.
PICTURE_TEST(StatusLineSaysWhatTheGamesUpscalerWrites) {
	TitleCaps c;
	c.profile      = true;
	c.ps5_h        = 1440;
	c.own_upscaler = "TAA (game)";
	ImageSettings s;
	s.render_h      = 720;
	const auto line = [&](const OwnMade& own, bool by_profile, bool screen_1080 = false) {
		c.own_stretches = OwnStretches(own, by_profile, screen_1080 ? 1080 : 2160);
		auto plan       = Resolve(c, s, {}, {});
		plan.output_h   = OutputNow(plan, s, {.screen_1080 = screen_1080, .own = own});
		return PictureLine(plan, c, s);
	};
	const std::string to = " \xe2\x86\x92 ";
	CHECK(line({}, false).ends_with(to + "TAA (game)" + to + "4K") && line({}, true).ends_with(to + "stretched" + to + "4K")); // before its first run
	CHECK(line({720, 720}, false).ends_with(to + "stretched" + to + "4K") && line({720, 720}, true).ends_with(to + "stretched" + to + "4K"));
	CHECK(line({720, 1440}, true).ends_with(to + "TAA (game)" + to + "1440p") && line({720, 2160}, true).ends_with(to + "TAA (game)" + to + "4K"));
	CHECK(line({720, 720}, false, true).ends_with(to + "stretched" + to + "1080p"));
	CHECK(line({2160, 2160}, false).ends_with(to + "TAA (game)" + to + "4K")); // (nothing to stretch: as before)
}

PICTURE_TEST(StatusLineMemoryOfNothing) {
	const TitleCaps c;
	CHECK(MemoryLine(Resolve(c, {}, {}, {500}), nullptr).find("Kyty 0 MB \xc2\xb7 500 MB left") != std::string::npos);
	CHECK(MemoryLine(Resolve(c, {}, {}, {}), nullptr).empty()); // (no known budget)
}

// Each of the two lines above the menu's rows is one line, whatever is chosen: a second one moves all rows down (G241).
PICTURE_TEST(StatusLineHeaderIsOneLine) {
	const auto width = [](const std::string& s) { return std::count_if(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xc0u) != 0x80u; }); };
	TitleCaps  c;
	c.profile = c.pssr_path = true;
	c.ps5_h                 = 2160;
	c.outputs_kyty          = {1800, 1440};
	c.backend               = Backend::Step; // "up to"
	std::string longest;
	for (int u = 0; u < static_cast<int>(UpscalerKind::Count); u++) {
		for (const FrameGenMode fg: {FrameGenMode::Off, FrameGenMode::Fsr3, FrameGenMode::Fsr3Dynamic, FrameGenMode::Mako, FrameGenMode::MakoDynamic, FrameGenMode::Lsfg}) {
			for (const Source from: {Source::Standard, Source::Pssr}) {
				ImageSettings s;
				s.upscaler = static_cast<UpscalerKind>(u);
				s.framegen = fg;
				s.source   = from;
				s.render_h = 1440;
				Plan now   = Resolve(c, s, {}, {});
				if (const std::string line = HeaderLine(now, c, s); width(line) > width(longest)) longest = line;
				CHECK(HeaderLine(now, c, s).find("cap") == std::string::npos);
				// Four figures each, a part that is not measured, and a staged choice.
				now.budget_mib = 9999, now.kyty_mib = 1111, now.mib_partial = true;
				Plan staged     = now;
				staged.kyty_mib = 1234;
				CHECK(width(MemoryLine(now, &staged)) <= kHeaderChars);
				staged.kyty_mib = 19999;
				CHECK(width(MemoryLine(now, &staged)) <= kHeaderChars);
			}
		}
	}
	if (width(longest) > kHeaderChars) std::printf("%s: %d\n", longest.c_str(), static_cast<int>(width(longest)));
	CHECK(width(longest) <= kHeaderChars && longest.find("dynamic") != std::string::npos);
	ImageSettings s;
	s.framegen = FrameGenMode::Fsr3;
	CHECK(HeaderLine(Resolve(c, s, {}, {}), c, s).ends_with("FG 2x"));
	s.framegen = FrameGenMode::Off;
	CHECK(HeaderLine(Resolve(c, s, {}, {}), c, s).ends_with("FG off"));
}

// An upscaler or a frame generation that waits for memory: the line of what runs, and each of the lines that say what waits.
PICTURE_TEST(StatusLineHeaderIsOneLineWhileItWaits) {
	const auto width = [](const std::string& s) { return std::count_if(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xc0u) != 0x80u; }); };
	TitleCaps  c;
	c.profile = c.pssr_path = true;
	c.ps5_h                 = 2160;
	c.backend               = Backend::Step; // "up to"
	for (int u = 1; u < static_cast<int>(UpscalerKind::Count); u++) {
		for (int fg = 0; fg < static_cast<int>(FrameGenMode::Count); fg++) {
			for (const Source from: {Source::Standard, Source::Pssr}) {
				const ImageSettings s {.render_h = 1440, .upscaler = static_cast<UpscalerKind>(u), .source = from, .framegen = static_cast<FrameGenMode>(fg)};
				for (const Runs& instead: {kGame, kPlainly}) {
					Plan now      = Resolve(c, s, {}, {});
					now.fallbacks = {Paused("upscaler", UpscalerName(s.upscaler), instead, {Because::Memory})};
					if (s.framegen != FrameGenMode::Off) now.fallbacks.push_back(Paused("framegen_pause", FrameGenName(s.framegen), {}, {Because::Memory}));
					const auto lines = FallbackLines(now.fallbacks, [](RowKey) { return false; });
					CHECK(lines.size() == now.fallbacks.size() && HeaderLine(now, c, s).find(instead.value == kGame.value ? "game's upscaler" : "plain scaling") != std::string::npos);
					CHECK(width(HeaderLine(now, c, s)) <= kHeaderChars);
					for (const auto& line: lines) CHECK(width(line) <= kHeaderChars);
				}
			}
		}
	}
}

PICTURE_TEST(StatusLineMemorySaysNowAndThen) {
	Plan now;
	now.budget_mib = 2799, now.kyty_mib = 1106;
	Plan staged     = now;
	staged.kyty_mib = 1559;
	CHECK(MemoryLine(now, nullptr).ends_with("Kyty 1106 MB \xc2\xb7 1693 MB left") && MemoryLine(now, &now) == MemoryLine(now, nullptr));
	CHECK(MemoryLine(now, &staged).ends_with("1693 \xe2\x86\x92 1240 MB left"));
	staged.kyty_mib = 3000;
	CHECK(MemoryLine(now, &staged).ends_with("1693 \xe2\x86\x92 201 MB short") && MemoryLine(staged, nullptr).ends_with("201 MB short") && MemoryLine(staged, &now).ends_with("201 MB short \xe2\x86\x92 1693 MB left"));
}

PICTURE_TEST(OptionRowsEveryWhenHasItsOwnWords) {
	const std::string live = WhenText(When::Live), apply = WhenText(When::Apply), next = WhenText(When::NextStart);
	CHECK(!live.empty() && !apply.empty() && !next.empty() && live != apply && apply != next && live != next);
}

PICTURE_TEST(StatusLinePictureOfTheOverlay) { // the sizes and what upscales, as it runs
	TitleCaps c;
	c.profile = true;
	c.ps5_h   = 1440;
	const ImageSettings s {.render_h = 1080, .upscaler = UpscalerKind::Hlx};
	Plan                now = Resolve(c, s, {}, {});
	const std::string   to  = " \xe2\x86\x92 ";
	CHECK(PictureLine(now, c, s) == "1080p (75 %)" + to + UpscalerName(UpscalerKind::Hlx) + to + "4K");
	now.fallbacks = {Paused("upscaler", UpscalerName(UpscalerKind::Hlx), kGame, {Because::NoScene})};
	now.output_h  = 2160;
	CHECK(PictureLine(now, c, s) == "1080p (75 %)" + to + "game's upscaler" + to + "4K");
	// The same with the PSSR route open: "PSSR" only while the game calls it.
	c.pssr_path        = true;
	ImageSettings pssr = s;
	pssr.source        = Source::Pssr;
	CHECK(PictureLine(now, c, pssr) == "1080p (75 %)" + to + "game's upscaler" + to + "4K");
	now.fallbacks.clear();
	CHECK(PictureLine(now, c, pssr) == "1080p (75 %) \xc2\xb7 PSSR" + to + UpscalerName(UpscalerKind::Hlx) + to + "4K");
	c.backend = Backend::Step;
	CHECK(PictureLine(now, c, s).starts_with("Up to 1080p"));
	// The packets say the size: before the first one there is none, whatever the backend or the PS5's size is.
	c.size_by_packets = true;
	CHECK(PictureLine(now, c, pssr).starts_with("1080p (75 %)"));
	c.size_moves = true;
	CHECK(PictureLine(now, c, pssr).starts_with("Up to 1080p (75 %)"));
	pssr.render_h = 0;
	CHECK(RenderHeight(c, pssr) == 0 && PictureLine(now, c, pssr).starts_with("The game's size \xc2\xb7 PSSR"));
}
