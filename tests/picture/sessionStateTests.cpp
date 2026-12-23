#include "graphics/picture/upscale/sessionState.h"
#include "picture/check.h"

#include <algorithm>
#include <iterator>
#include <vector>

using namespace Picture::Upscale;

namespace {

// (NoRoom, which only adds a word to a failure, and GiveWay, which is a failure with that word, have tests of their own.)
constexpr Event kEvents[] = {Event::StartAsked,  Event::StopAsked, Event::NewAttempt, Event::StartDone, Event::StartFailed,
                             Event::FrameFailed, Event::Drained, Event::StopDone, Event::BuildAsked, Event::BuildDone, Event::BuildFailed};

// Every state a run can be in: generation 5, for FSR 4.
Machine In(Phase phase, FailedAt failed = FailedAt::None, bool stop_asked = false) {
	return {.phase = phase, .generation = 5, .kind = Kind::Hlx, .stop_asked = stop_asked, .failed = failed};
}
const Machine kOff         = In(Phase::Off);
const Machine kStarting    = In(Phase::Starting);
const Machine kStartingStop= In(Phase::Starting, FailedAt::None, true);
const Machine kRunning     = In(Phase::Running);
const Machine kBuilding    = In(Phase::Building);
const Machine kBuildingStop= In(Phase::Building, FailedAt::None, true);
const Machine kDraining    = In(Phase::Draining);
const Machine kDrainingBad = In(Phase::Draining, FailedAt::Frame);
const Machine kStopping    = In(Phase::Stopping);
const Machine kStoppingBad = In(Phase::Stopping, FailedAt::Frame);
const Machine kNoStart     = In(Phase::Failed, FailedAt::Start);
const Machine kNoFrame     = In(Phase::Failed, FailedAt::Frame);
const Machine kStarted     = {.phase = Phase::Starting, .generation = 6, .kind = Kind::HlxDlss}; // (the tests ask for DLSS)

const Machine kStates[] = {kOff, kStarting, kStartingStop, kRunning, kBuilding, kBuildingStop, kDraining, kDrainingBad, kStopping, kStoppingBad, kNoStart, kNoFrame};

// What does something. Everything else changes nothing: Ignore for what comes from anywhere, Unexpected for what a run's own thread says.
struct Cell {
	Machine from;
	Event   event;
	Act     act;
	Machine then;
};
const Cell kTable[] = {
    {kOff, Event::StartAsked, Act::Start, kStarted},

    {kStarting, Event::StopAsked, Act::None, kStartingStop}, // the start is not interrupted
    {kStarting, Event::StartDone, Act::None, kRunning},
    {kStarting, Event::StartFailed, Act::None, kNoStart},
    {kStartingStop, Event::StopAsked, Act::None, kStartingStop},
    {kStartingStop, Event::StartDone, Act::CloseAdmission, kDraining},
    {kStartingStop, Event::StartFailed, Act::None, kOff}, // the new choice has not been tried

    {kRunning, Event::StopAsked, Act::CloseAdmission, kDraining},
    {kRunning, Event::FrameFailed, Act::CloseAdmission, kDrainingBad},

    {kRunning, Event::BuildAsked, Act::CloseAdmission, kBuilding},
    {kBuilding, Event::BuildDone, Act::None, kRunning},
    {kBuilding, Event::BuildFailed, Act::CloseAdmission, kDrainingBad},
    {kBuilding, Event::FrameFailed, Act::CloseAdmission, kDrainingBad}, // (one that was let in before)
    {kBuilding, Event::StopAsked, Act::None, kBuildingStop},            // it is not interrupted
    {kBuildingStop, Event::StopAsked, Act::None, kBuildingStop},
    {kBuildingStop, Event::BuildDone, Act::CloseAdmission, kDraining},
    {kBuildingStop, Event::BuildFailed, Act::CloseAdmission, kDraining}, // the new choice has not been tried
    {kBuildingStop, Event::FrameFailed, Act::CloseAdmission, kDraining},

    {kDraining, Event::FrameFailed, Act::None, kDraining}, // it was let in for the former choice or size: the next start is a new try
    {kDrainingBad, Event::FrameFailed, Act::None, kDrainingBad},
    {kDrainingBad, Event::NewAttempt, Act::None, kDraining},
    {kDraining, Event::Drained, Act::Stop, kStopping},
    {kDrainingBad, Event::Drained, Act::Stop, kStoppingBad},

    {kStoppingBad, Event::NewAttempt, Act::None, kStopping},
    {kStopping, Event::StopDone, Act::None, kOff},
    {kStoppingBad, Event::StopDone, Act::None, kNoFrame},

    {kNoStart, Event::NewAttempt, Act::None, kOff},
    {kNoFrame, Event::NewAttempt, Act::None, kOff},
};

bool OfARun(Event e) {
	return e != Event::StartAsked && e != Event::StopAsked && e != Event::NewAttempt && e != Event::BuildAsked;
}
// The same state, of whichever run.
bool Alike(Machine a, const Machine& b) {
	a.generation = b.generation;
	a.kind       = b.kind;
	return a == b;
}

} // namespace

PICTURE_TEST(SessionEveryEventInEveryState) {
	int listed = 0;
	for (const Machine& from: kStates) {
		for (const Event e: kEvents) {
			Cell want {from, e, OfARun(e) ? Act::Unexpected : Act::Ignore, from};
			for (const Cell& c: kTable) {
				if (c.from == from && c.event == e) {
					want = c;
					listed++;
				}
			}
			Machine   m   = from;
			const Act act = Step(m, e, 5, Kind::HlxDlss);
			CHECK(act == want.act && m == want.then);
		}
	}
	CHECK(listed == static_cast<int>(std::size(kTable)));
}

// kStates is all there is: from Off nothing leads elsewhere, and each of them is reached.
PICTURE_TEST(SessionReachesTheseStates) {
	std::vector<Machine> seen {Machine {}};
	for (size_t at = 0; at < seen.size(); at++) {
		for (const Event e: kEvents) {
			Machine m = seen[at];
			(void)Step(m, e, m.generation, Kind::Hlx);
			if (std::none_of(seen.begin(), seen.end(), [&](const Machine& s) { return Alike(s, m); })) seen.push_back(m);
		}
	}
	CHECK(seen.size() == std::size(kStates));
	for (const Machine& s: kStates) CHECK(std::any_of(seen.begin(), seen.end(), [&](const Machine& r) { return Alike(r, s); }));
}

// What a former run still reports does nothing to the present one, whatever it is.
PICTURE_TEST(SessionFormerRunIsIgnored) {
	for (const Machine& from: kStates) {
		for (const Event e: kEvents) {
			for (const uint32_t other: {4u, 6u}) {
				Machine m = from;
				if (OfARun(e)) CHECK(Step(m, e, other) == Act::Ignore && m == from);
			}
		}
	}
}

// "Not enough memory" is said of the present choice or not at all: it comes and goes with what counts for that, and changes nothing else.
PICTURE_TEST(SessionNoRoomIsTheChoices) {
	for (const Machine& from: kStates) {
		Machine told = from;
		CHECK(Step(told, Event::NoRoom, 5) == (CountsForTheChoice(from) ? Act::None : Act::Ignore));
		CHECK(told.no_room == CountsForTheChoice(from));
		for (const Event e: kEvents) {
			Machine   then = from, after = told;
			const Act act  = Step(then, e, 5, Kind::HlxDlss);
			CHECK(Step(after, e, 5, Kind::HlxDlss) == act);
			then.no_room = told.no_room && CountsForTheChoice(then);
			CHECK(after == then);
		}
		Machine former = from;
		CHECK(Step(former, Event::NoRoom, 4) == Act::Ignore && former == from);
	}
}

// Too little memory for a run that is there: it ends as one that has failed for that. Any other state has nothing to give back, or does so already.
PICTURE_TEST(SessionGivesWay) {
	for (const Machine& from: kStates) {
		Machine   m   = from;
		const Act act = Step(m, Event::GiveWay, 5);
		if (from == kRunning) {
			Machine then = kDrainingBad;
			then.no_room = true;
			CHECK(act == Act::CloseAdmission && m == then);
		} else {
			CHECK(act == Act::Ignore && m == from);
		}
		m = from;
		CHECK(Step(m, Event::GiveWay, 4) == Act::Ignore && m == from);
	}
}

PICTURE_TEST(SessionQuestions) {
	for (const Machine& m: kStates) {
		const bool runs = m.phase != Phase::Off && m.phase != Phase::Failed;
		CHECK(MayStart(m) == (m == kOff));
		CHECK(StopNeeded(m, true) == runs && !StopNeeded(m, false));
		CHECK(IsUp(m) == (runs && m.phase != Phase::Starting));
		CHECK(StopAhead(m) == (runs && m != kStarting && m != kRunning && m != kBuilding));
		CHECK(!Busy(m, false) && GameUpscales(m, false)); // the game's own is chosen
		// Frame generation comes back once the upscaler runs, or once there is nothing to wait for.
		CHECK(Busy(m, true) == (m == kOff || m == kStarting || m == kStartingStop || m == kDraining || m == kStopping));
		CHECK(CountsForTheChoice(m) == (m == kStarting || m == kBuilding || m.failed != FailedAt::None));
		// Between two of Kyty's upscalers the game's own does not get its memory back; after a failure it does, without waiting for the stop.
		CHECK(GameUpscales(m, true) == (m == kNoStart || m == kNoFrame || m == kDrainingBad || m == kStoppingBad));
	}
}
