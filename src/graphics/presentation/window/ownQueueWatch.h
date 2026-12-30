// Whether the presenter's own compute queue (KYTY_PRESENT_QUEUE) still gets its share of the GPU. A title that leaves the compute units no room starves what lies on
// another queue: a pass of 1.5 ms then took 380 ms beside a made-up load of that kind. Its pictures go over the graphics queue for a while, in turn with the title's work.
// Judged by the pass's own time on the GPU, behind all that it waits for: a title that stutters, a copy or an image of the display that comes late is no reason.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace Libs::Graphics {

class OwnQueueWatch {
public:
	enum class Change : uint8_t { None, Leaves, Returns };
	struct Pass {
		enum class State : uint8_t { Waits, Runs, Done };
		State  state = State::Waits;
		double took  = 0; // seconds, of one that is done
	};

	explicit OwnQueueWatch(double slow): m_slow_from(slow) {}

	// The next pass was given to the own queue: they are numbered 1, 2, 3 ...
	void Sent(uint64_t number, double now) {
		if (m_sent.empty() && now - m_last_sent > kForSo) m_slow = 0; // (after a pause, what was slow before it says nothing any more)
		m_last_sent = now;
		if (m_sent.size() == kMost) m_sent.pop_front();
		m_sent.push_back({number, 0});
	}
	// Before each picture, in seconds of a clock that only goes on. `of(number)`: that pass as the GPU has it now.
	template <class Of>
	[[nodiscard]] Change Look(double now, Of&& of) {
		while (!m_sent.empty()) {
			One&       first = m_sent.front();
			const Pass pass  = of(first.number);
			if (pass.state == Pass::State::Done) {
				if (m_took.size() < kTimes) m_took.push_back(static_cast<float>(pass.took));
				if (first.number != m_counted) Count(now, pass.took > m_slow_from);
				m_sent.pop_front();
				continue;
			}
			// One that is not done is judged by when it was first seen at work, and once.
			if (pass.state == Pass::State::Runs) {
				if (first.runs_since == 0) first.runs_since = now;
				if (now - first.runs_since > m_slow_from && first.number != m_counted) {
					m_counted = first.number;
					Count(now, true);
				}
			}
			break;
		}
		if (m_away) {
			if (m_times > kBack.size() || now < m_back_at) return Change::None;
			m_away  = false;
			m_slow  = 0;
			m_since = now;
			m_sent.clear();
			return Change::Returns;
		}
		if (m_times != 0 && now - m_since > kForgets) m_times = 0;
		if (m_slow < kInARow || now - m_slow_since < kForSo) return Change::None;
		m_away = true;
		if (m_times < kBack.size()) m_back_at = now + kBack[m_times];
		m_times++;
		return Change::Leaves;
	}
	[[nodiscard]] bool     Away() const { return m_away; }
	[[nodiscard]] bool     ForGood() const { return m_away && m_times > kBack.size(); }
	[[nodiscard]] uint64_t Slow() const { return m_slow_ever; } // passes, since the start
	// How long the passes took since it was last asked, in seconds.
	struct Took {
		size_t passes = 0;
		double middle = 0, longest = 0;
	};
	[[nodiscard]] Took TakeTimes() {
		auto took = std::exchange(m_took, {});
		if (took.empty()) return {};
		const auto middle = took.begin() + static_cast<std::ptrdiff_t>(took.size() / 2);
		std::nth_element(took.begin(), middle, took.end());
		return {took.size(), *middle, *std::max_element(took.begin(), took.end())};
	}

	static constexpr size_t                kMost   = 32;
	static constexpr size_t                kTimes  = 4096;      // kept at most until somebody asks
	static constexpr uint32_t              kInARow = 3;
	static constexpr double                kForSo  = 1.0;       // seconds without one in time: a single long job of the title's holds up several passes at once
	static constexpr std::array<double, 2> kBack {60.0, 300.0}; // it is tried again after so long, and after the third time no more
	static constexpr double                kForgets = 600.0;    // seconds without trouble, after which the times before do not count

private:
	struct One {
		uint64_t number     = 0;
		double   runs_since = 0;
	};
	void Count(double now, bool slow) {
		if (!slow) {
			m_slow = 0;
			return;
		}
		if (m_slow++ == 0) m_slow_since = now;
		m_slow_ever++;
	}

	const double    m_slow_from;
	std::deque<One> m_sent;
	std::vector<float> m_took;
	uint64_t        m_counted    = 0; // the last one that was counted before it was done
	uint32_t        m_slow       = 0; // so many in a row
	double          m_slow_since = 0;
	uint64_t        m_slow_ever  = 0;
	size_t          m_times      = 0; // so often it has left
	double          m_back_at    = 0;
	double          m_since      = 0; // the last return
	double          m_last_sent  = 0;
	bool            m_away       = false;
};

} // namespace Libs::Graphics
