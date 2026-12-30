// One run of an upscaler, from the wish to start it until its memory is back: which phase it is in, what each event does to that, and what
// the others may conclude from it. No thread, clock, socket or log: the caller holds its own lock round every call, and does what Step answers.
#pragma once
#include "graphics/picture/upscale/upscalers.h"

#include <cstdint>
#include <utility>

namespace Picture::Upscale {

enum class Phase : uint8_t {
	Off,      // nothing runs, a start is allowed
	Starting, // on the start's own thread: memory, process, connection, shared images, and a trial, for which the network is built
	Running,  // frames are let in, and in no other phase
	Building, // the network is built again, for frames of another size (networkSize.h): those let in are served first, then it is made, on a thread of its own
	Draining, // a stop is wanted: no frame is let in any more, those let in are still served, well or not
	Stopping, // nobody reads the shared images any more: the process goes, and the memory with it
	Failed,   // the start or a frame failed: no new start before the player makes another choice
	Waiting,  // the same for something that passes (ComesBack): a new start when there is room again or, where it was late, after a while, or with another choice
};
enum class FailedAt : uint8_t { None, Start, Frame /* or in play without one: GiveWay */ };

enum class Event : uint8_t {
	// From anywhere, about whatever runs now
	StartAsked, // a frame wants an upscaler
	StopAsked,  // the choice or a size has changed
	NewAttempt, // the player has made another choice: a failure of the old one no longer counts
	BuildAsked, // a frame came in a size that the network is not for
	// From the thread that works for one run; they carry its generation
	StartDone,
	StartFailed,
	FrameFailed,
	BuildDone,   // or there was no need any more
	BuildFailed,
	GiveWay, // the system has too little memory left for it
	NoRoom,  // what fails, or has just failed, does so for lack of memory
	Late,    // ... because its server, which lives, gave no answer in time
	RoomAgain, // there is room again for the run that has failed so (memory/returnRule.h)
	Drained, // no frame is owed and nobody reads the shared images
	StopDone,
};

struct Machine {
	Phase    phase      = Phase::Off;
	uint32_t generation = 0; // counts the starts: what a former run still reports is told apart by it
	Kind     kind       = Kind::Game; // what the run (the last one, when none runs) was started for
	bool     stop_asked = false; // during Starting and Building only: they are not interrupted, their end is a stop
	// Failed and Waiting: what failed. Draining and Stopping: whether a failure was why they began, and so whether they end in one of the two or in Off.
	FailedAt    failed  = FailedAt::None;
	bool        no_room = false; // for lack of memory. Only while CountsForTheChoice
	bool        late    = false; // likewise: for an answer that did not come in time
	bool        waits   = true;  // somebody looks for room, so a run that ends for lack of memory ends in Waiting. False: in Failed, as nobody would start it again
	friend bool operator==(const Machine&, const Machine&) = default;
};

enum class Act : uint8_t {
	None,
	Start,          // start `kind`, on a thread of its own
	CloseAdmission, // let no frame in any more
	Stop,           // stop the process and free the images
	Ignore,         // nothing to do with the present run
	Unexpected,     // cannot happen: a mistake in the caller, worth a log line
};

// Whether a bad end of this run now would be told of the present choice: not when the run is only being cleared away for another start.
constexpr bool CountsForTheChoice(const Machine& m) {
	return m.phase == Phase::Starting || m.phase == Phase::Building ? !m.stop_asked : m.failed != FailedAt::None;
}

// Whether why it failed says nothing of the next start, and it is started again by itself.
constexpr bool ComesBack(const Machine& m) {
	return m.late || (m.no_room && m.waits);
}

// What `e` does to `m`. `generation`: the run a working thread reports about. `asked`: with StartAsked, what to start.
[[nodiscard]] inline Act Step(Machine& m, Event e, uint32_t generation = 0, Kind asked = Kind::Game) {
	const auto end = [&m](FailedAt failed) {
		m.phase      = failed == FailedAt::None ? Phase::Off : ComesBack(m) ? Phase::Waiting : Phase::Failed;
		m.failed     = failed;
		m.stop_asked = false;
		return Act::None;
	};
	const auto stop_for = [&m](FailedAt failed) {
		m.phase      = Phase::Draining;
		m.failed     = m.stop_asked ? FailedAt::None : failed;
		m.stop_asked = false;
		return Act::CloseAdmission;
	};
	const auto forget_why = [&m] {
		m.no_room = false;
		m.late    = false;
	};
	const auto because = [&m](auto say) { // (the word can come after the end)
		if (!CountsForTheChoice(m)) return Act::Ignore;
		say();
		if (m.phase == Phase::Failed && ComesBack(m)) m.phase = Phase::Waiting;
		return Act::None;
	};
	if (e >= Event::StartDone && generation != m.generation) return Act::Ignore;
	switch (e) {
		case Event::StartAsked:
			if (m.phase != Phase::Off) return Act::Ignore;
			m = {.phase = Phase::Starting, .generation = m.generation + 1, .kind = asked, .waits = m.waits};
			return Act::Start;
		case Event::StopAsked:
			if (m.phase == Phase::Starting || m.phase == Phase::Building) {
				m.stop_asked = true;
				forget_why();
				return Act::None;
			}
			if (m.phase != Phase::Running) return Act::Ignore;
			m.phase = Phase::Draining;
			return Act::CloseAdmission;
		case Event::NewAttempt:
			if (m.failed == FailedAt::None) return Act::Ignore; // (a start that no stop was asked for is the new choice's own)
			m.failed = FailedAt::None;
			forget_why();
			if (m.phase == Phase::Failed || m.phase == Phase::Waiting) m.phase = Phase::Off;
			return Act::None;
		case Event::BuildAsked:
			if (m.phase != Phase::Running) return Act::Ignore;
			m.phase = Phase::Building;
			return Act::CloseAdmission;
		case Event::StartDone:
			if (m.phase != Phase::Starting) return Act::Unexpected;
			m.phase = m.stop_asked ? Phase::Draining : Phase::Running;
			forget_why();
			return std::exchange(m.stop_asked, false) ? Act::CloseAdmission : Act::None;
		case Event::StartFailed: // (after a stop was asked for, it was the start of a choice that no longer holds: the new one has not been tried)
			if (m.phase != Phase::Starting) return Act::Unexpected;
			return end(m.stop_asked ? FailedAt::None : FailedAt::Start);
		case Event::FrameFailed:
			if (m.phase == Phase::Draining) return Act::None; // (this run is given up already, and the present choice is not to blame for its last frames)
			if (m.phase != Phase::Running && m.phase != Phase::Building) return Act::Unexpected; // (one that was let in before the build)
			return stop_for(FailedAt::Frame);
		case Event::BuildDone:
			if (m.phase != Phase::Building) return Act::Unexpected;
			if (m.stop_asked) return stop_for(FailedAt::None);
			m.phase = Phase::Running;
			forget_why();
			return Act::None;
		case Event::BuildFailed:
			if (m.phase != Phase::Building) return Act::Unexpected;
			return stop_for(FailedAt::Frame);
		case Event::GiveWay: // (a run that is over already goes anyway; one that builds is asked again when it has)
			if (m.phase != Phase::Running) return Act::Ignore;
			m.failed  = FailedAt::Frame;
			m.no_room = true;
			m.phase   = Phase::Draining;
			return Act::CloseAdmission;
		case Event::NoRoom: return because([&m] { m.no_room = true; });
		case Event::Late: return because([&m] { m.late = true; });
		case Event::RoomAgain:
			if (m.phase != Phase::Waiting) return Act::Ignore;
			m.phase  = Phase::Off;
			m.failed = FailedAt::None;
			forget_why();
			return Act::None;
		case Event::Drained:
			if (m.phase != Phase::Draining) return Act::Unexpected;
			m.phase = Phase::Stopping;
			return Act::Stop;
		case Event::StopDone:
			if (m.phase != Phase::Stopping) return Act::Unexpected;
			return end(m.failed);
	}
	return Act::Unexpected;
}

// `wanted`: the player has chosen an upscaler of Kyty's, not the game's own.
constexpr bool MayStart(const Machine& m) {
	return m.phase == Phase::Off;
}
// Whether its server is there, with the memory that takes: from the end of the start until that of the stop.
constexpr bool IsUp(const Machine& m) {
	return m.phase == Phase::Running || m.phase == Phase::Building || m.phase == Phase::Draining || m.phase == Phase::Stopping;
}
// Whether a stop has been asked for and has not ended.
constexpr bool StopAhead(const Machine& m) {
	return m.stop_asked || m.phase == Phase::Draining || m.phase == Phase::Stopping;
}
// Whether a change of the choice, or of a size the images were laid out for, needs a stop: something runs, or is starting, for the old one.
constexpr bool StopNeeded(const Machine& m, bool changed) {
	return changed && m.phase != Phase::Off && m.phase != Phase::Failed && m.phase != Phase::Waiting;
}
// Whether a start (or a restart) is ahead or under way, so that frame generation leaves it its memory: until it runs, for then it has all it takes. Not of one
// that waits for room (memory/order.h).
constexpr bool Busy(const Machine& m, bool wanted) {
	return wanted && m.failed == FailedAt::None && m.phase != Phase::Running && m.phase != Phase::Building;
}
// Whether the game's own upscaler does the work, and needs its memory back: not while another one of Kyty's is only on its way.
constexpr bool GameUpscales(const Machine& m, bool wanted) {
	return !wanted || m.failed != FailedAt::None;
}

} // namespace Picture::Upscale
