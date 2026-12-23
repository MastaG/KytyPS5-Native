#include "graphics/picture/framegen/roleImages.h"
#include "picture/guideWorld.h"

#include <cstdlib>
#include <map>
#include <unistd.h>

using namespace Picture;
using namespace Picture::FrameGen;
using Phase = Gpu::LateBuffer::Phase;
using State = GuideSets::State;
using PictureTests::FakeKfd;
using PictureTests::KeepLog;
using PictureTests::Soon;

namespace {
int Recorded(GuideSets& sets, uint64_t frame) {
	const int set = sets.Reserve(frame);
	if (set >= 0) sets.Record({.seq = frame, .set = set}, {});
	return set;
}
int Ready(GuideSets& sets, uint64_t frame) {
	const int set = Recorded(sets, frame);
	sets.Complete(set);
	return set;
}
} // namespace

PICTURE_TEST(SetsOneRound) {
	GuideSets sets;
	CHECK(sets.Newest() == 0);
	const int set = Recorded(sets, 41);
	CHECK(set == 0 && sets.Newest() == 41 && sets.At(set).state == State::Queued);
	GuideFrame f;
	CHECK(!sets.Take(0, 41, &f)); // the GPU has not made it yet
	sets.Complete(set);
	CHECK(sets.Take(40, 41, &f) && f.seq == 41 && f.set == set && sets.At(set).state == State::Held);
	CHECK(!sets.Take(40, 41, &f)); // one taker
	sets.Complete(set);
	sets.Drop(set);
	CHECK(sets.At(set).state == State::Held); // the GPU's report does not free what the presenter holds
	sets.Release(set);
	CHECK(sets.At(set).state == State::Free);
	sets.Release(-1); // (a presenter without a set)
	sets.Release(kSets);
}

PICTURE_TEST(SetsDroppedAreFree) {
	GuideSets sets;
	const int set = Recorded(sets, 7);
	sets.Drop(set);
	CHECK(sets.At(set).state == State::Free && sets.Newest() == 7); // (what is drawn next still belongs to frame 7)
	const int done = Ready(sets, 8);
	sets.Drop(done);
	CHECK(sets.At(done).state == State::Complete); // a report that comes late changes nothing
}

// All busy: the oldest complete set goes to the new frame, but never the only complete one.
PICTURE_TEST(SetsRecycled) {
	KeepLog   log;
	GuideSets sets;
	for (uint64_t frame = 1; frame <= kSets; frame++) CHECK(Recorded(sets, frame) == static_cast<int>(frame) - 1);
	CHECK(sets.Reserve(7) == -1 && KeepLog::Count("\"recycled\":1,\"invocation\":7,\"got\":0") == 1);
	sets.Complete(3);
	CHECK(sets.Reserve(8) == -1 && sets.At(3).state == State::Complete);
	sets.Complete(1);
	CHECK(sets.Reserve(9) == 1 && sets.At(1).state == State::Queued && KeepLog::Count("\"recycled\":3,\"invocation\":9,\"got\":1") == 1);
	CHECK(sets.Reserve(10) == -1 && PictureTests::g_lines.size() == 3); // said three times, then every 300th
}

PICTURE_TEST(SetsTakenByFrame) {
	GuideSets sets;
	const int first = Ready(sets, 1), second = Ready(sets, 2), third = Ready(sets, 3);
	GuideFrame f;
	CHECK(sets.Take(0, 2, &f) && f.seq == 2);
	CHECK(sets.At(first).state == State::Free && sets.At(second).state == State::Held && sets.At(third).state == State::Complete); // older: gone; newer: kept
	CHECK(!sets.Take(3, 3, &f) && sets.At(third).state == State::Complete); // that frame has been shown
	CHECK(!sets.Take(0, 9, &f) && sets.At(third).state == State::Free); // not there: what is older will not be shown either
}

PICTURE_TEST(SetsNotForAFlipWithoutAFrame) { // it takes none, and the ones that wait stay for the next flip
	GuideSets sets;
	const int first = Ready(sets, 1), second = Ready(sets, 2);
	GuideFrame f;
	CHECK(!sets.Take(0, kNoGuides, &f) && sets.At(first).state == State::Complete && sets.At(second).state == State::Complete);
	CHECK(sets.Take(0, 1, &f) && f.seq == 1);
}

PICTURE_TEST(SetsTakenNewest) {
	GuideSets sets;
	const int first = Ready(sets, 1), second = Ready(sets, 2);
	GuideFrame f;
	CHECK(sets.Take(0, 0, &f) && f.seq == 2 && sets.At(first).state == State::Free && sets.At(second).state == State::Held);
	const int third = Ready(sets, 3);
	CHECK(!sets.Take(3, 0, &f) && sets.At(third).state == State::Free); // shown already: of no use to anybody
	const int fourth = Ready(sets, 4);
	CHECK(!sets.Take(4, 0, &f) && sets.At(fourth).state == State::Free && sets.At(second).state == State::Held);
	CHECK(sets.Describe() == "[0,4],[3,2],[0,0],[0,0],[0,0],[0,0]");
}

// Against a plain model: frames recorded, reported, shown and given back in any order. No set may be with two at once, and what is taken is
// the frame that was asked for.
PICTURE_TEST(SetsAtRandom) {
	KeepLog             log;
	GuideSets           sets;
	std::srand(1);
	uint64_t            next = 1, shown = 0;
	std::map<int, uint64_t> queued, held;
	for (int step = 0; step < 200000; step++) {
		switch (std::rand() % 4) {
			case 0:
				if (const int set = Recorded(sets, next++); set >= 0) {
					CHECK(!queued.contains(set) && !held.contains(set));
					queued[set] = next - 1;
				}
				break;
			case 1:
				if (queued.empty()) break;
				std::rand() % 8 != 0 ? sets.Complete(queued.begin()->first) : sets.Drop(queued.begin()->first);
				queued.erase(queued.begin());
				break;
			case 2: {
				const uint64_t want = std::rand() % 2 != 0 ? 0 : shown + 1 + static_cast<uint64_t>(std::rand() % 3);
				GuideFrame     f;
				if (!sets.Take(shown, want, &f)) break;
				CHECK(f.seq > shown && (want == 0 || f.seq == want) && !queued.contains(f.set) && !held.contains(f.set));
				held[f.set] = shown = f.seq;
				break;
			}
			default:
				if (held.empty()) break;
				sets.Release(held.begin()->first);
				held.erase(held.begin());
		}
	}
	CHECK(shown > 1000);
}

PICTURE_TEST(PicturesInTurn) {
	HudPictures pictures;
	CHECK(pictures.Last() == 0 && !pictures.Has(5) && !pictures.Of(0) && !pictures.Of(5));
	for (uint64_t frame = 1; frame <= kSets; frame++) {
		const int i = pictures.Begin();
		CHECK(i == static_cast<int>(frame) - 1 && !pictures.Has(frame));
		pictures.End(i, frame, {1920, static_cast<uint32_t>(frame)});
		CHECK(pictures.Has(frame));
	}
	CHECK(pictures.Of(1)->index == 0 && (pictures.Of(6)->size == Size {1920, 6}));
	CHECK(pictures.Begin() == 0 && !pictures.Of(1) && pictures.Of(2)); // being rewritten: it is nobody's
}

PICTURE_TEST(RoleImagesAreMadeOnce) {
	KeepLog     log;
	FakeKfd&    kfd = FakeKfd::Install();
	RoleImages  images;
	const auto  layout = LayOutGuides(PictureTests::kAsk);
	CHECK(images.State() == Phase::None && !images.HasPictures());
	CHECK(!images.Enter() && images.Make(PictureTests::kAsk) && images.Make({}) && images.Ready() && images.HasPictures());
	CHECK(kfd.created == 1 && kfd.bytes == layout.total && !kfd.uncached && images.Buffer().Size() == layout.total);
	CHECK(images.Layout().plane_bytes == layout.plane_bytes && images.Layout().planes == 4);
	CHECK(KeepLog::Count("{\"event\":\"framegen_guides\",\"sets\":6,\"capacity\":[1282,720],\"lines\":720,\"planes\":4,\"bytes\":293732352,") == 1);
	uint64_t  bytes = 0, number = 0;
	const int fd = images.File(&bytes, &number);
	CHECK(fd >= 0 && close(fd) == 0 && bytes == layout.total && number == 1);
}

PICTURE_TEST(RoleImagesThatFail) {
	KeepLog    log;
	FakeKfd&   kfd = FakeKfd::Install();
	RoleImages images;
	kfd.refuse = true;
	CHECK(!images.Make(PictureTests::kAsk) && images.State() == Phase::Failed && !images.HasPictures() && !images.Enter());
	CHECK(KeepLog::Count("frame generation guide buffer") == 1);
	kfd.refuse = false; // (when to try again is the caller's to say)
	CHECK(images.Make(PictureTests::kAsk) && images.HasPictures());
}

PICTURE_TEST(RoleImagesGivenBack) {
	PictureTests::GuideWorld world;
	auto&                    images = world.images;
	auto&                    kfd    = FakeKfd::The();
	const int                freed  = kfd.freed;
	const int                shown = Ready(images.sets, 1), waits = Ready(images.sets, 2), written = Recorded(images.sets, 3);
	images.pictures.End(images.pictures.Begin(), 3, {1920, 1080});
	GuideFrame f;
	CHECK(images.sets.Take(0, 1, &f) && f.set == shown);
	{
		const auto use = images.Enter(); // commands are being written
		CHECK(use);
		images.Close();
		uint64_t bytes = 0, number = 0;
		CHECK(images.State() == Phase::Leaving && !images.Ready() && !images.HasPictures() && !images.Enter() && images.File(&bytes, &number) == -1);
		images.sets.Release(shown);
		images.sets.Complete(written);
		CHECK(!images.Unused());
	}
	CHECK(images.Unused() && images.sets.At(waits).state == State::Free); // nobody shows the complete ones any more
	images.Free();
	CHECK(images.State() == Phase::None && kfd.freed == freed + 1 && images.sets.Newest() == 0 && images.pictures.Last() == 0 && !images.pictures.Of(3));
	CHECK(images.Make(PictureTests::kAsk) && images.Enter()); // and another one
	uint64_t bytes = 0, number = 0;
	const int fd = images.File(&bytes, &number);
	CHECK(fd >= 0 && close(fd) == 0 && number == 2); // which the presenter does not take for the first
}

PICTURE_TEST(RoleImagesNotGivenBackWhileUsed) {
	PictureTests::GuideWorld world;
	auto&                    sets = world.images.sets;
	const int                queued = Recorded(sets, 1);
	world.images.Close();
	CHECK(!world.images.Unused()); // the GPU has yet to write it
	sets.Complete(queued);
	CHECK(world.images.Unused());
	world.images.Reopen();
	GuideFrame f;
	Ready(sets, 2);
	CHECK(sets.Take(1, 2, &f));
	world.images.Close();
	CHECK(!world.images.Unused()); // the presenter reads it
	sets.Release(f.set);
	CHECK(world.images.Unused());
	const int lost = Recorded(sets, 3); // (reopened or not: the state of a set is its own)
	sets.Lost(lost);
	CHECK(!world.images.Unused() && sets.At(lost).state == State::Free && sets.HasLost()); // it may still be written, at any time

	const int later = Recorded(sets, 4), later_lost = Recorded(sets, 5);
	auto aside = world.images.SetAside(); // the next one has nothing to do with that
	CHECK(aside.Size() != 0 && aside.Va() == PictureTests::FakeKfd::kVa && !sets.AsideIdle());
	CHECK(world.images.State() == Gpu::LateBuffer::Phase::None && world.images.Unused() && !sets.HasLost() && sets.Newest() == 0);
	const int freed = PictureTests::FakeKfd::The().freed;
	CHECK(world.images.Make(PictureTests::kAsk) && PictureTests::FakeKfd::The().freed == freed);
	for (int i = 0; i < kSets; i++) { // the two that are under way are nobody's until their marks come
		const int set = sets.Reserve(static_cast<uint64_t>(10 + i));
		CHECK(set != later && set != later_lost && (set >= 0) == (i < kSets - 2));
	}
	sets.Complete(later);
	sets.Lost(later_lost);
	CHECK(!sets.HasLost() && sets.At(later).state == State::Free && sets.At(later_lost).state == State::Free);
	CHECK(sets.AsideLost() && !sets.AsideIdle()); // that one's is
	aside.Free();
	CHECK(PictureTests::FakeKfd::The().freed == freed + 1 && world.images.Ready());
}

PICTURE_TEST(RoleImagesTakenTogether) {
	PictureTests::GuideWorld world;
	auto&                    images = world.images;
	const auto&              layout = images.Layout();
	Ready(images.sets, 1);
	Ready(images.sets, 2);
	images.pictures.End(images.pictures.Begin(), 9, {});
	images.pictures.End(images.pictures.Begin(), 2, {1920, 1080});
	GuideFrame f;
	CHECK(images.Take(0, 1, &f) && !f.hudless_ok && f.hudless.width == 0);
	CHECK(images.Take(1, 2, &f) && f.hudless_ok && f.hudless.offset == layout.hud_base + layout.hud_bytes);
	CHECK(f.hudless.width == 1920 && f.hudless.height == 1080 && f.hudless.pitch == 1920);
	CHECK(!images.Take(2, 0, &f));
	// How many in a row came without: frames that were not taken say nothing, one with a picture begins anew, and so does another buffer.
	CHECK(images.WithoutPicture() == 0);
	for (uint64_t frame = 3; frame < 6; frame++) {
		Ready(images.sets, frame);
		images.sets.Release(f.set);
		CHECK(images.Take(frame - 1, frame, &f) && images.WithoutPicture() == frame - 2 && !images.Take(frame, frame, &f));
	}
	images.sets.Release(f.set);
	images.Close();
	images.Free();
	CHECK(images.Make(PictureTests::kAsk) && images.WithoutPicture() == 0);
}

PICTURE_TEST(RoleImagesWithoutPictures) {
	PictureTests::GuideWorld world({.render = {1920, 1080}, .lines = 720, .sets = kSets, .planes = 2});
	CHECK(world.images.Ready() && !world.images.HasPictures());
	GuideFrame f;
	Ready(world.images.sets, 1);
	CHECK(world.images.Take(0, 1, &f) && world.images.WithoutPicture() == 0); // (none was to come)
}
