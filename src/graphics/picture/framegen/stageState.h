// What frame generation is doing, from the player's choice until its memory is back: the states, and what each event does to them. No thread,
// clock or log: the caller holds its own lock round every call. The menu's status, the overlay and whether frames are copied for it follow from
// this state alone.
#pragma once
#include <cstdint>

namespace Picture::FrameGen {

enum class State : uint8_t {
	Off,      // not chosen
	Waiting,  // chosen: its question is still to be asked, or something else comes first
	Refused,  // asked, and there was no room for it
	Starting, // it may take its memory; no picture yet
	Running,  // it has made a picture
	Paused,   // it ran, or was starting, and gives everything back
	Failed,   // it could not start or was lost: no other try before the player chooses again, or the game shows another kind of frames
};

// What it waits for: Waiting, Refused, Paused; and Frames and TooSlow alone while it may run, or Frames when it has Failed for them.
enum class Why : uint8_t {
	None,
	Upscaler,  // which takes its memory first (memory/order.h)
	Measuring, // the game's TAA is being calibrated, which reads the same planes
	Memory,
	GpuWindow, // the GPU's window of the system's memory is full
	Pressure,  // there is room, but the system is still busy making it
	Settling,  // there is room, but not for long enough
	LastRun,   // the guide buffer of the last run does not suit it, and something still uses that
	Stuck,     // the same, and the GPU will not be done with it any more: too many have been kept already (memory/keptForGpu.h)
	Frame,     // the game's first frame that could have guides
	Unusable,  // Kyty cannot read the frames there are
	Late,      // the last one gave no answer in time: a while, and then another
	Frames,    // the generator can make nothing from the frames there are: it keeps its memory, for others that come
	Format,    // the same, and it has never made a picture and is sure: it gives everything back until the game shows another kind of frames
	TooSlow,   // its pictures come too late: it goes on, for a time when the game leaves it more
};
constexpr bool OfMemory(Why w) {
	return w == Why::Memory || w == Why::GpuWindow || w == Why::Pressure || w == Why::Settling;
}

enum class Event : uint8_t {
	Chosen, // by the player, also another generator or cadence than before; or a failed one gets another try
	Off,
	Hold,     // something else comes first
	Refuse,   // no room
	Grant,    // room
	Worked,   // a picture was made
	TakeBack, // it has to go for a while
	Broke,    // with Why::Frames: for the frames there are, not by itself
	Idle, // with Why::Frames or TooSlow; with None it is over
};

struct Machine {
	State       state = State::Off;
	Why         why   = Why::None;
	friend bool operator==(const Machine&, const Machine&) = default;
};

constexpr bool MayRun(State s) { // it has the grant, and the memory with it
	return s == State::Starting || s == State::Running;
}
constexpr bool Asks(State s) { // it wants to run and has no grant
	return s == State::Waiting || s == State::Refused || s == State::Paused;
}

// `why` for Hold, Refuse, TakeBack, Broke and Idle. An event that says nothing in the present state changes nothing: they come from several threads.
constexpr Machine Step(Machine m, Event e, Why why = Why::None) {
	switch (e) {
		case Event::Off: return {};
		case Event::Chosen: return {State::Waiting};
		case Event::Hold: // (what has not run yet is told that it waits, whether it was refused before or not)
			if (!Asks(m.state)) return m;
			return {m.state == State::Paused ? State::Paused : State::Waiting, why};
		case Event::Refuse:
			if (!Asks(m.state)) return m;
			return {m.state == State::Paused ? State::Paused : State::Refused, why};
		case Event::Grant: return Asks(m.state) ? Machine {State::Starting} : m;
		case Event::Worked: return MayRun(m.state) ? Machine {State::Running} : m;
		case Event::TakeBack: return MayRun(m.state) ? Machine {State::Paused, why} : m;
		case Event::Broke: return MayRun(m.state) ? Machine {State::Failed, why} : m;
		case Event::Idle: return MayRun(m.state) ? Machine {m.state, why} : m;
	}
	return m;
}

constexpr const char* Name(State s) { // for log lines, as the next
	constexpr const char* kNames[] = {"off", "waiting", "refused", "starting", "running", "paused", "failed"};
	return kNames[static_cast<uint8_t>(s)];
}
constexpr const char* Name(Why w) {
	constexpr const char* kNames[] = {"", "hlx_starting", "measuring", "memory", "gpu_limit", "memory_pressure", "stabilizing", "last_run", "stuck", "frame", "unusable", "late", "frames", "format", "too_slow"};
	return kNames[static_cast<uint8_t>(w)];
}

} // namespace Picture::FrameGen
