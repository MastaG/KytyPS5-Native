// When frame generation has stood still for so long that the player is told, and with which words.
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/ledger/missingGuides.h"
#include "picture/check.h"

#include <set>
#include <string>

using namespace Picture;

namespace {
const FlipFrame kGood {.shown = {FrameId {9}, false}, .id = 7}, kUnnumbered {.shown = {FrameId {9}, false}, .id = 0};
FlipFrame None(NoFrame why) { return {.shown = {why, false}, .id = 0}; }
void      Flips(MissingGuides& m, uint32_t n, const FlipFrame& f) {
	for (uint32_t i = 0; i < n; i++) m.Flip(f);
}
} // namespace

PICTURE_TEST(MissingGuidesAfterAWhile) {
	MissingGuides m;
	CHECK(m.Lasting(true) == NoGuides::None);
	Flips(m, MissingGuides::kFlips - 1, None(NoFrame::UnseenWriter));
	CHECK(m.Lasting(true) == NoGuides::None);
	m.Flip(None(NoFrame::UnseenWriter));
	CHECK(m.Lasting(true) == NoGuides::UnseenWriter);
	m.Flip(kGood); // the first good flip ends it
	CHECK(m.Lasting(true) == NoGuides::None);
	Flips(m, MissingGuides::kFlips - 1, kUnnumbered);
	CHECK(m.Lasting(true) == NoGuides::None);
	m.Flip(kUnnumbered);
	CHECK(m.Lasting(true) == NoGuides::NoNumber); // a frame, and no guides of it
}

PICTURE_TEST(MissingGuidesMostOften) {
	MissingGuides m;
	Flips(m, 50, None(NoFrame::NoCall)), Flips(m, 60, None(NoFrame::NotFinished)), Flips(m, 10, None(NoFrame::Lost));
	CHECK(m.Lasting(true) == NoGuides::NotFinished);
	for (const auto why: {NoFrame::NoCall, NoFrame::UnseenWriter, NoFrame::FromCpu, NoFrame::FromCompute, NoFrame::Lost, NoFrame::NotFinished}) {
		m.Flip(kGood), Flips(m, MissingGuides::kFlips, None(why));
		CHECK(static_cast<size_t>(m.Lasting(true)) == static_cast<size_t>(why) + 1);
	}
}

PICTURE_TEST(MissingGuidesOnlyWhileWanted) { // frame generation off or paused, then on again: what was shown meanwhile does not count
	MissingGuides m;
	Flips(m, 500, kUnnumbered);
	CHECK(m.Lasting(false) == NoGuides::None && m.Lasting(true) == NoGuides::None);
	Flips(m, MissingGuides::kFlips - 1, kUnnumbered);
	CHECK(m.Lasting(true) == NoGuides::None);
	m.Flip(kUnnumbered);
	CHECK(m.Lasting(true) == NoGuides::NoNumber);
}

PICTURE_TEST(MissingGuidesInWords) { // one sentence for each reason, that fits behind "FSR 3 is waiting: "
	CHECK(Control::WhyNoGuides(NoGuides::None) == Control::Because::None);
	std::set<std::string> all;
	for (size_t i = 1; i <= static_cast<size_t>(NoGuides::NoNumber); i++) {
		const std::string why = Control::WhyText({Control::WhyNoGuides(static_cast<NoGuides>(i))});
		CHECK(!why.empty() && why.back() != '.' && why.find('_') == std::string::npos && why.size() < 80);
		all.insert(why);
	}
	CHECK(all.size() == 4); // (the player can do nothing with which queue it was: those are one)
}
