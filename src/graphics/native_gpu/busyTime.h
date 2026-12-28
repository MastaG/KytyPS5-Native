// How long something was at work in all: from when it was given the first thing to do until it had done the last.
#pragma once
#include <mutex>

namespace Libs::Graphics::NativeGpu {

// Times in seconds, on one clock. Safe from any thread.
class BusyTime {
public:
	void Begin(double now) { // it has something to do; nothing changes if it had
		std::lock_guard lock(m_mutex);
		if (m_since == 0) m_since = now;
	}
	void End(double now) { // it has nothing left
		std::lock_guard lock(m_mutex);
		if (m_since != 0 && now > m_since) m_total += now - m_since;
		m_since = 0;
	}
	[[nodiscard]] double Total(double now) const { // with what it is at now
		std::lock_guard lock(m_mutex);
		return m_total + (m_since != 0 && now > m_since ? now - m_since : 0);
	}

private:
	mutable std::mutex m_mutex;
	double             m_total = 0;
	double             m_since = 0; // 0: it rests
};

} // namespace Libs::Graphics::NativeGpu
