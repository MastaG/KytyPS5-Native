// Whether the presenter's own compute queue (KYTY_PRESENT_QUEUE) still brings its pictures in time. A title that leaves the compute units no room starves what lies on
// another queue: a pass of 1.5 ms then took 380 ms beside a made-up load of that kind. Its pictures go over the graphics queue for a while, in turn with the title's work.
#pragma once
#include <array>
#include <cstdint>
#include <deque>

namespace Libs::Graphics {

class OwnQueueWatch {
public:
	enum class Change : uint8_t { None, Leaves, Returns };

	explicit OwnQueueWatch(double late): m_late_after(late) {}

	// A picture was given to the own queue, in seconds of a clock that only goes on.
	void Sent(uint64_t tick, double now) {
		if (m_sent.size() < kMost) m_sent.push_back({tick, now});
	}
	// Before each picture. `done(tick)`: the GPU is done with that one. Only one that is seen waiting counts as late: when nobody has looked for a while, one that is done
	// may have been done long ago.
	template <class Done>
	[[nodiscard]] Change Look(double now, Done&& done) {
		while (!m_sent.empty() && done(m_sent.front().tick)) {
			if (now - m_sent.front().at <= m_late_after) m_late = 0;
			m_sent.pop_front();
		}
		if (m_away) {
			if (m_times > kBack.size() || now < m_back_at) return Change::None;
			m_away = false;
			m_late = 0;
			m_sent.clear();
			return Change::Returns;
		}
		if (m_sent.empty() || now - m_sent.front().at <= m_late_after || m_sent.front().tick == m_counted) return Change::None;
		m_counted = m_sent.front().tick;
		if (++m_late < kInARow) return Change::None;
		m_away = true;
		if (m_times < kBack.size()) m_back_at = now + kBack[m_times];
		m_times++;
		return Change::Leaves;
	}
	[[nodiscard]] bool Away() const { return m_away; }

	static constexpr uint32_t              kInARow = 3;
	static constexpr std::array<double, 2> kBack {60.0, 300.0}; // it is tried again after so long, and after the third time no more

private:
	struct One {
		uint64_t tick = 0;
		double   at   = 0;
	};
	static constexpr size_t kMost = 32;

	const double    m_late_after;
	std::deque<One> m_sent;
	uint64_t        m_counted = 0; // the last one that was late
	uint32_t        m_late    = 0; // so many of them in a row
	size_t          m_times   = 0; // so often it has left
	double          m_back_at = 0;
	bool            m_away    = false;
};

} // namespace Libs::Graphics
