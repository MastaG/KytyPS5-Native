#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_RINGWATCH_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_RINGWATCH_H_

// The tracker's decisions about a ring whose next point does not come (LabelPipeline::JudgeRings does the I/O), each ring
// for itself: a compute queue may stand at a wait for a label of the title's as long as the title likes, as on the PS5;
// only one that neither moves nor waits is a failure. Pure (tests/NativeGpuWatchTests.cpp).

#include <algorithm>
#include <cstdint>

namespace Libs::Graphics::NativeGpu {

// The time in which the tracker's thread watched, in ms: what lies between two of its looks counts for 100 ms at most. It
// looks every 10 ms while anything is outstanding, so more is a standstill of its own (the process stopped, the machine
// starved), after which the first look must not find a ring silent for all of it.
class WatchedTime {
public:
	double Look(double now_ms) {
		m_ms += std::clamp(now_ms - m_last, 0.0, kMostMs);
		m_last = now_ms;
		return m_ms;
	}

private:
	static constexpr double kMostMs = 100.0;
	double                  m_last = 0.0, m_ms = 0.0;
};

// Of a segment's guest waits (WaitCond, in order) the one its ring stands at, null: none of them. `passed(seq)`: the ring
// has passed that point; `read(wait, &value)`: the label now, false when it cannot be read. A wait lies between two
// points: before the first the ring has work left, behind the second it is past the wait. The translator sees to it that a
// compute queue's work has a point between it and the wait behind it, so work that never ends is not taken for the wait.
template <typename Waits, typename Passed, typename Read>
const typename Waits::value_type* StandsAt(const Waits& waits, const Passed& passed, const Read& read) {
	for (const auto& w: waits) {
		if (w.to != 0 && passed(w.to)) {
			continue;
		}
		if (w.from != 0 && !passed(w.from)) {
			return nullptr;
		}
		uint64_t value = 0;
		if (!read(w, &value)) {
			return nullptr;
		}
		if (!w.Met(value)) {
			return &w;
		}
	}
	return nullptr;
}

struct RingLook {
	bool given = false; // the point asked about is in a job the GPU has (else Kyty still holds the work)
	int  fence = 1;     // the ring's last job: 0 ended, 1 not yet, -errno: amdgpu reset it
	bool waits = false; // it stands at a wait for a label that is not set
};

enum class RingVerdict {
	None,
	LogWait,     // told once for a standing ring: it waits for the title, no limit
	LogNotGiven, // told again and again: the work is still Kyty's to submit
	Lost,        // all its jobs have ended and the point never came
	Stuck,       // neither moves nor waits
	Reset,       // amdgpu reset its job
};

class RingJudge {
public:
	static constexpr double kAgainMs = 60000.0; // from one LogNotGiven to the next

	// Times are WatchedTime's. True when the ring is due for a look: it has stood for a second, and not looked at since.
	bool Due(double now_ms, uint32_t tracker, uint64_t first) {
		if (!m_known || tracker != m_tracker || first != m_first) {
			m_known   = true;
			m_tracker = tracker;
			m_first   = first;
			m_stood = m_since = m_looked = now_ms;
			m_tell                       = 0.0;
			return false;
		}
		return now_ms - m_looked >= 1000.0;
	}
	RingVerdict Judge(double now_ms, const RingLook& look, double lost_ms, double stuck_ms) {
		m_looked = now_ms;
		if (look.fence < 0) {
			return RingVerdict::Reset;
		}
		if (!look.given || look.waits) {
			m_since = now_ms; // the GPU owes nothing meanwhile
			if (now_ms - m_stood < std::max(lost_ms, m_tell)) {
				return RingVerdict::None;
			}
			m_tell = look.given ? kNever : now_ms - m_stood + kAgainMs;
			return look.given ? RingVerdict::LogWait : RingVerdict::LogNotGiven;
		}
		if (look.fence == 0) {
			return now_ms - m_since >= lost_ms ? RingVerdict::Lost : RingVerdict::None;
		}
		return now_ms - m_since >= stuck_ms ? RingVerdict::Stuck : RingVerdict::None;
	}
	[[nodiscard]] double StoodMs(double now_ms) const { return now_ms - m_stood; }

private:
	static constexpr double kNever = 1e300;

	bool     m_known   = false;
	double   m_tell    = 0.0; // the next line of what it stands for, that long after it stopped
	uint32_t m_tracker = 0;
	uint64_t m_first   = 0;
	double   m_stood   = 0.0; // since when it has not moved
	double   m_since   = 0.0; // since when that is the GPU's
	double   m_looked  = 0.0;
};

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_RINGWATCH_H_
