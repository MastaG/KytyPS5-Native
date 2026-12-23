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

PICTURE_TEST(StatusLineMemoryOfNothing) {
	const TitleCaps c;
	CHECK(MemoryLine(Resolve(c, {}, {}, {500}), nullptr).find("Kyty adds nothing") != std::string::npos);
	CHECK(MemoryLine(Resolve(c, {}, {}, {}), nullptr).empty()); // (no known budget)
}

PICTURE_TEST(OptionRowsEveryWhenHasItsOwnWords) {
	const std::string live = WhenText(When::Live), apply = WhenText(When::Apply), next = WhenText(When::NextStart);
	CHECK(!live.empty() && !apply.empty() && !next.empty() && live != apply && apply != next && live != next);
}
