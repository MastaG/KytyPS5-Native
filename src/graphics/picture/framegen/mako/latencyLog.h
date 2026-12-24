// KYTY_MAKO_FG_LATENCY=1 (diagnostic): a thread waits on the shared timeline for each generated frame and every 600 frames prints, in ms:
// `input` from Kyty's submission of the real frame's copy to its completion (how long that copy queues on the GPU), `mako` from there to
// the program's output (its work, queueing included), and `total`. At most 64 frames wait; older ones are dropped.
#pragma once
#include "graphics/picture/framegen/mako/timeline.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace Picture::FrameGen::Mako {

class LatencyLog {
public:
	using WaitFor = std::function<Timeline::Wait(uint64_t value, uint64_t ns)>; // any thread
	explicit LatencyLog(WaitFor wait): m_wait(std::move(wait)) {}
	~LatencyLog() { Stop(); }

	// A frame was asked for: its input was submitted at `submitted` (seconds, Picture::MonoSec) and signals `input`, its output `output`.
	void Add(uint64_t input, uint64_t output, double submitted);
	void Clear(); // the values belong to a timeline that goes
	void Stop();

private:
	struct Frame {
		uint64_t input, output;
		double   submitted;
	};
	void Run();
	bool Reached(uint64_t value);

	const WaitFor           m_wait;
	std::mutex              m_mutex;
	std::condition_variable m_wake;
	std::deque<Frame>       m_frames;
	bool                    m_stop = false;
	std::thread             m_thread; // started by the first frame
};

} // namespace Picture::FrameGen::Mako
