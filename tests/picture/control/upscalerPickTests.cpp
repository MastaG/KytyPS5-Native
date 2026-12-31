// Which upscaler Kyty runs on a game's PSSR path (control/upscalerPick.h): the player's, else QSSR, else FSR 3.1.6 (Kyty), and what he is told.
#include "graphics/picture/control/upscalerPick.h"
#include "picture/check.h"

namespace {
using namespace Picture::Control;
using Picture::Memory::SystemMemory;
constexpr auto kGame = UpscalerKind::Game, kFsr3 = UpscalerKind::Fsr3, kLite = UpscalerKind::Hlx, kQssr = UpscalerKind::Qssr;
constexpr SystemMemory kPlenty {6000, 500, 0.0, 5000, 14000, 30000}, kNone {100, 0, 0.0, 5000, 14000, 30000};

struct Player {
	UpscalerPick        pick;
	UpscalerPick::Facts facts;
	SystemMemory        memory = kPlenty;
	UpscalerKind        runs   = kGame;

	explicit Player(UpscalerKind chosen = kGame) {
		facts.need = {0, 300, 700, 900, 1200, 200};
		pick.Choose(chosen);
	}
	Cause&       Against(UpscalerKind which) { return facts.against[static_cast<size_t>(which)]; }
	UpscalerKind Tick() { return runs = pick.Next(facts, runs, memory, 0); }
	void         Fails(Because why, bool passes = false) { pick.Failed(runs, {why}, passes, facts.need[static_cast<size_t>(runs)]); }
	auto         Told() const { return pick.ToTell(facts, runs); }
};
} // namespace

// Nothing chosen: QSSR with a copy, FSR 3.1.6 without one, and no word of that.
PICTURE_TEST(PickWithNothingChosen) {
	Player with;
	CHECK(with.Tick() == kQssr && with.Told().asked == kGame && with.pick.Chosen() == kGame);
	for (const auto why: {Because::QssrNoCopy, Because::QssrChecking, Because::QssrRefused, Because::NotHere, Because::QssrDamaged, Because::StillATest}) {
		Player without;
		without.Against(kQssr) = {why};
		CHECK(without.Tick() == kFsr3 && without.Told().asked == kGame);
		without.Against(kQssr) = {}; // (the copy has been looked at, or stored)
		CHECK(without.Tick() == kQssr && without.pick.Chosen() == kGame);
	}
	// It would have run, but for how the last run with it ended: that is worth a word.
	Player bad;
	bad.Against(kQssr) = {Because::BadEnd};
	CHECK(bad.Tick() == kFsr3 && bad.Told().asked == kQssr && bad.Told().why.code == Because::BadEnd);
}

// His choice runs, and stays his whatever becomes of it.
PICTURE_TEST(PickWhatThePlayerChose) {
	for (const bool copy: {true, false}) {
		Player p(kLite);
		if (!copy) p.Against(kQssr) = {Because::QssrNoCopy};
		CHECK(p.Tick() == kLite && p.Told().asked == kGame);
		p.pick.Runs(kLite);
		p.Fails(Because::Stopped);
		const auto next = copy ? kQssr : kFsr3;
		CHECK(p.Tick() == next && p.Told().asked == kLite && p.Told().why.code == Because::Stopped && p.pick.Chosen() == kLite);
		for (int i = 0; i < 5000; i++) CHECK(p.Tick() == next); // (it does not come back by itself)
		p.pick.Choose(kLite);
		CHECK(p.Tick() == kLite && p.Told().asked == kGame);

		Player none(kLite);
		if (!copy) none.Against(kQssr) = {Because::QssrNoCopy};
		none.Against(kLite) = {Because::FilesMissing};
		CHECK(none.Tick() == next && none.Told().asked == kLite && none.Told().why.code == Because::FilesMissing);
	}
	Player fsr3(kFsr3); // (QSSR does not come before a choice)
	CHECK(fsr3.Tick() == kFsr3 && fsr3.Told().asked == kGame);
}

// QSSR fails during play: FSR 3.1.6, for this run. The reason is QSSR's, for whoever has chosen it or nothing; else that of the choice.
PICTURE_TEST(PickAfterQssrFails) {
	for (const auto chosen: {kGame, kQssr}) {
		Player p(chosen);
		CHECK(p.Tick() == kQssr);
		p.pick.Runs(kQssr);
		p.Fails(Because::StoppedFor);
		CHECK(p.Tick() == kFsr3 && p.Told().asked == kQssr && p.Told().why.code == Because::StoppedFor && p.pick.Chosen() == chosen);
	}
	Player p(kLite);
	p.Against(kLite) = {Because::NotSetUp};
	CHECK(p.Tick() == kQssr);
	p.Fails(Because::NoStart);
	CHECK(p.Tick() == kFsr3 && p.Told().asked == kLite && p.Told().why.code == Because::NotSetUp);
	// All have failed: the last one stays, and its own failure is what is told.
	Player all;
	(void)all.Tick(), all.Fails(Because::Stopped);
	(void)all.Tick(), all.Fails(Because::NoStart);
	CHECK(all.Tick() == kFsr3);
}

// No room: only what needs less is tried in its place. It comes back when there has been room for a while, and not at the first glimpse of it.
PICTURE_TEST(PickWithoutRoom) {
	Player p(kLite);
	(void)p.Tick();
	CHECK(!p.pick.WaitsForMemory());
	p.memory = kNone;
	p.Fails(Because::Memory, true);
	CHECK(p.pick.WaitsForMemory() && p.Tick() == kQssr && p.Told().asked == kLite && p.Told().why.code == Because::Memory);
	Player none = p;
	none.Fails(Because::Memory, true);
	CHECK(none.Tick() == kLite); // (FSR 3.1.6 needs more than QSSR, which had no room: the choice waits, by its own session)
	p.memory  = kPlenty;
	int ticks = 0;
	while (p.Tick() != kLite && ticks < 1000) ticks++;
	CHECK(ticks >= 5 && ticks < 60);
	// At other sizes it may try at once.
	Player other(kLite);
	(void)other.Tick();
	other.memory = kNone;
	other.Fails(Because::Memory, true);
	CHECK(other.Tick() == kQssr);
	other.pick.OtherSize();
	CHECK(other.Tick() == kLite);
	// To and fro costs it more time with each turn.
	Player turns(kLite);
	int    last = 0;
	for (int i = 0; i < 4; i++) {
		turns.runs = kLite, turns.memory = kNone;
		turns.Fails(Because::Memory, true);
		CHECK(turns.Tick() == kQssr);
		turns.memory = kPlenty;
		int waited   = 0;
		while (turns.Tick() != kLite && waited < 5000) waited++;
		CHECK(waited > last && waited < 5000);
		last = waited;
	}
}

// What the menu offers for one that has failed: once more, and FSR 3.1 where the game has none of its own to go back to. Nothing for one that passes by itself, or was
// never set up: pressing again would not help.
PICTURE_TEST(PickOffersAnotherTry) {
	const auto failed = [](UpscalerKind which, Because why, bool keeps = true) {
		return AsFallback("upscaler", {.asked = UpscalerName(which), .runs = RunsAs(UpscalerKind::Fsr3), .why = {why}, .keeps = keeps});
	};
	for (const auto why: {Because::BadEnd, Because::Stopped, Because::StoppedFor, Because::NoStart, Because::NoStartFor, Because::NoMemory}) {
		const auto f = failed(UpscalerKind::Qssr, why);
		CHECK(OfferOf(f, true, UpscalerKind::Qssr).again && OfferOf(f, true, UpscalerKind::Qssr).fsr3 && OfferOf(f, false, UpscalerKind::Qssr).again && !OfferOf(f, false, UpscalerKind::Qssr).fsr3);
		CHECK(OfferOf(failed(UpscalerKind::Fsr3, why), true, UpscalerKind::Qssr).again && !OfferOf(failed(UpscalerKind::Fsr3, why), true, UpscalerKind::Qssr).fsr3);
		CHECK(!OfferOf(failed(UpscalerKind::Qssr, why, false), true, UpscalerKind::Qssr).again);
		CHECK(OfferOf(f, true, UpscalerKind::Fsr3).again && !OfferOf(f, true, UpscalerKind::Fsr3).fsr3); // (Kyty has picked it already)
	}
	for (const auto why: {Because::FilesMissing, Because::QssrNoCopy, Because::QssrRefused, Because::NotInPro}) CHECK(!OfferOf(failed(UpscalerKind::Qssr, why), true, UpscalerKind::Qssr).again);
	auto other = failed(UpscalerKind::Qssr, Because::Stopped);
	other.state = FallbackState::Paused;
	CHECK(!OfferOf(other, true, UpscalerKind::Qssr).again);
	other     = failed(UpscalerKind::Qssr, Because::Stopped);
	other.row = "framegen";
	CHECK(!OfferOf(other, true, UpscalerKind::Qssr).again);
}

// One runs in the place of another until something has passed: there is no dialog for that. There is one for what has failed, and for a choice that Kyty does not keep.
PICTURE_TEST(PickThatComesBack) {
	const auto instead = [](Because why, bool keeps, FallbackState state) {
		return AsFallback("upscaler", {.asked = UpscalerName(UpscalerKind::Hlx), .runs = RunsAs(UpscalerKind::Qssr), .why = {why}, .state = state, .keeps = keeps});
	};
	for (const auto why: {Because::Memory, Because::NoAnswer, Because::QssrChecking}) {
		CHECK(ComesBack(instead(why, true, FallbackState::Off)) && FallbackLasting(instead(why, true, FallbackState::Off)));
		CHECK(!ComesBack(instead(why, false, FallbackState::Off)) && !ComesBack(instead(why, true, FallbackState::Paused)));
	}
	for (const auto why: {Because::NoMemory, Because::Stopped, Because::FilesMissing, Because::BadEnd, Because::QssrNoCopy}) CHECK(!ComesBack(instead(why, true, FallbackState::Off)));
}
