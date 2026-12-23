// When MAKO FG's runtime gives the game's guide sets back: not before the last submission that reads one is done, and then each of them, once.
#include "generators/makoWorld.h"
#include "graphics/picture/framegen/mako/guides.h"
#include "picture/check.h"

#include <string>

using GeneratorTests::MakoWorld;
using GeneratorTests::TheBooks;
using Picture::FrameGen::GuideFrame;

namespace {
struct Reader {
	Reader() { TheBooks().behind = 100; } // (the GPU does nothing before a test says so)
	~Reader() { guides.DestroyBuffer(); }

	GuideFrame Take() { // the next frame's
		GuideFrame f;
		CHECK(guides.Take(++TheBooks().frame, &f) && f.seq == TheBooks().frame && Has(f));
		return f;
	}
	uint64_t Submit() {
		guides.Submitted(++TheBooks().tick);
		return TheBooks().tick;
	}
	static bool Has(const GuideFrame& f) { return TheBooks().held.contains(f.set); }

	MakoWorld                       world; // (the device, and who asks for the guides)
	const int                       others = FakeVulkan::Living("Buffer");
	Picture::FrameGen::Mako::Guides guides {world.Graphics(), GeneratorTests::Scheduler(), GeneratorTests::Guides()};
};
} // namespace

PICTURE_TEST(MakoGuidesGoBackWhenTheyAreRead) {
	Reader     r;
	const auto a = r.Take();
	r.guides.Read(a, false);
	const uint64_t read = r.Submit();
	const auto     b    = r.Take();
	r.guides.Read(b, false);
	r.Submit();
	r.guides.GiveBackDone();
	CHECK(r.Has(a) && r.Has(b));
	TheBooks().done = read;
	r.guides.GiveBackDone();
	CHECK(!r.Has(a) && r.Has(b));
	CHECK(TheBooks().waits.empty());
	const auto c = r.Take();
	r.guides.Drop(c);
	GuideFrame again; // a frame's guides are taken once
	CHECK(!r.guides.Take(c.seq, &again));
	r.guides.GiveBackAll();
	CHECK(TheBooks().held.empty());
}

// The dynamic cadence makes the pair's flow again for other times, in later submissions.
PICTURE_TEST(MakoGuidesOfAPairStayForIt) {
	Reader     r;
	const auto a = r.Take();
	r.guides.Read(a, true);
	TheBooks().done = r.Submit();
	r.guides.GiveBackDone();
	CHECK(r.Has(a)); // its first submission is done, and another may come
	const uint64_t last = r.Submit();
	r.guides.NextFrame(last);
	r.guides.GiveBackDone();
	CHECK(r.Has(a));
	TheBooks().done = last;
	r.guides.GiveBackDone();
	CHECK(TheBooks().held.empty() && TheBooks().waits.empty());
}

PICTURE_TEST(MakoGuidesAreFewAtATime) { // of a GPU that is far behind: the game needs the sets
	Reader r;
	for (int i = 0; i < 4; i++) {
		r.guides.Read(r.Take(), false);
		r.Submit();
	}
	r.guides.GiveBackDone();
	CHECK(TheBooks().held.size() == 3 && TheBooks().waits == std::vector<uint64_t> {1});
	r.guides.GiveBackAll();
}

PICTURE_TEST(MakoGuidesAllGoBack) { // at the end, whatever they are held for, and after the GPU
	Reader     r;
	const auto submitted = r.Take(), pair = r.Take(), recorded = r.Take(), dropped = r.Take();
	r.guides.Read(submitted, false);
	r.Submit();
	r.guides.Read(pair, true);
	r.Submit();
	r.guides.Read(recorded, false); // (that recording is never submitted)
	r.guides.Drop(dropped);
	CHECK(!r.Has(dropped) && r.Has(submitted) && r.Has(pair) && r.Has(recorded));
	r.guides.GiveBackAll();
	CHECK(TheBooks().held.empty() && TheBooks().waits == std::vector<uint64_t> {1});
	r.guides.GiveBackAll();
}

PICTURE_TEST(MakoGuideBufferIsImportedOnce) { // and again when another has taken its place, once nothing reads the old one
	Reader      r;
	std::string why;
	const auto  first = r.guides.Refresh(0, &why);
	CHECK(first && r.guides.Refresh(0, &why) == first && FakeVulkan::Living("Buffer") == r.others + 1);
	TheBooks().tick   = 5;
	TheBooks().buffer = 2;
	const auto second = r.guides.Refresh(5, &why);
	CHECK(second && second != first && second == r.guides.Buffer() && TheBooks().waits == std::vector<uint64_t> {5});
	CHECK(FakeVulkan::Living("Buffer") == r.others + 1);
	TheBooks().buffer = 0;
	CHECK(!r.guides.Refresh(5, &why) && why.empty()); // none yet, which is no failure
}
