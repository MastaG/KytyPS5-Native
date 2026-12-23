#include "graphics/picture/control/statusLine.h"
#include "picture/check.h"

#include <string>

using namespace Picture::Control;

PICTURE_TEST(StatusLineAHeightWithoutThePs5sHasNoShare) {
	TitleCaps     c;
	ImageSettings s;
	s.render_h = 1080;
	CHECK(StatusLine(Resolve(c, s, {}, {}), c, s, {}).starts_with("Renders 1080p \xe2\x86\x92"));
	c.ps5_h = 1440;
	CHECK(StatusLine(Resolve(c, s, {}, {}), c, s, {}).starts_with("Renders 1080p (75 %) \xe2\x86\x92"));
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
	CHECK(StatusLine(plan, c, s, {}).starts_with("Renders 1440p (PS5) \xe2\x86\x92 FSR 3.1.4 (Kyty) \xe2\x86\x92 1440p"));
	// Before its first picture, or with another in its place, by what is known.
	CHECK(now({}) == 1440 && now({.unused = true}) == 2160 && now({.stands_in = true, .made = 1440}) == 2160);
	CHECK(now({.engine_writes = true, .unused = true}) == 1440);
	s.render_h = 1656; // (an upscaler makes no picture smaller)
	CHECK(now({}) == 2160 && now({.made = 2160}) == 2160);
	s.upscaler = UpscalerKind::Game;
	s.output   = 0;
	plan       = Resolve(c, s, {}, {});
	CHECK(now({.screen_1080 = true}) == 1080 && now({.made = 1440}) == 2160); // (Kyty's last picture is no longer shown)
}

PICTURE_TEST(StatusLineMemoryOfNothing) {
	const TitleCaps c;
	CHECK(MemoryLine(Resolve(c, {}, {}, {500}), nullptr).find("Kyty adds nothing") != std::string::npos);
	CHECK(MemoryLine(Resolve(c, {}, {}, {}), nullptr).empty()); // (no known budget)
}

PICTURE_TEST(OptionRowsEveryWhenHasItsOwnWords) {
	const std::string live = WhenText(When::Live), apply = WhenText(When::Apply), next = WhenText(When::NextStart);
	CHECK(!live.empty() && !apply.empty() && !next.empty() && live != apply && apply != next && live != next);
}
