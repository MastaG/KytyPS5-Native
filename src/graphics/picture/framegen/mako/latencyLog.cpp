#include "graphics/picture/framegen/mako/latencyLog.h"

#include "graphics/picture/base/base.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace Picture::FrameGen::Mako {
namespace {

double Percentile(std::vector<float>& ms, double p) {
	std::sort(ms.begin(), ms.end());
	return ms.empty() ? 0.0 : static_cast<double>(ms[std::min(ms.size() - 1, static_cast<size_t>(p * ms.size()))]);
}

} // namespace

void LatencyLog::Add(uint64_t input, uint64_t output, double submitted) {
	if (!m_thread.joinable()) m_thread = std::thread([this] { Run(); });
	{
		std::lock_guard lock(m_mutex);
		if (m_frames.size() >= 64) m_frames.pop_front();
		m_frames.push_back({input, output, submitted});
	}
	m_wake.notify_one();
}

void LatencyLog::Clear() {
	std::lock_guard lock(m_mutex);
	m_frames.clear();
}

void LatencyLog::Stop() {
	{
		std::lock_guard lock(m_mutex);
		m_stop = true;
	}
	m_wake.notify_all();
	if (m_thread.joinable()) m_thread.join();
}

bool LatencyLog::Reached(uint64_t value) {
	for (;;) {
		const auto r = m_wait(value, 20'000'000); // (short steps, so that nobody who takes the timeline away is held up)
		if (r != Timeline::Wait::NotYet) return r == Timeline::Wait::Reached;
		std::lock_guard lock(m_mutex);
		if (m_stop) return false;
	}
}

void LatencyLog::Run() {
	std::vector<float> in_ms, mako_ms, total_ms;
	for (;;) {
		Frame f {};
		{
			std::unique_lock lock(m_mutex);
			m_wake.wait(lock, [&] { return m_stop || !m_frames.empty(); });
			if (m_stop) return;
			f = m_frames.front();
			m_frames.pop_front();
		}
		if (!Reached(f.input)) continue;
		const double in = MonoSec();
		if (!Reached(f.output)) continue;
		const double out = MonoSec();
		in_ms.push_back(static_cast<float>((in - f.submitted) * 1000.0));
		mako_ms.push_back(static_cast<float>((out - in) * 1000.0));
		total_ms.push_back(static_cast<float>((out - f.submitted) * 1000.0));
		if (total_ms.size() < 600) continue;
		std::fprintf(stderr,
		             "[MAKO FG] latency, last 600 frames, ms p10/p50/p90/max: input %.1f/%.1f/%.1f/%.1f, mako %.1f/%.1f/%.1f/%.1f, "
		             "total %.1f/%.1f/%.1f/%.1f\n",
		             Percentile(in_ms, .1), Percentile(in_ms, .5), Percentile(in_ms, .9), Percentile(in_ms, 1), Percentile(mako_ms, .1),
		             Percentile(mako_ms, .5), Percentile(mako_ms, .9), Percentile(mako_ms, 1), Percentile(total_ms, .1), Percentile(total_ms, .5),
		             Percentile(total_ms, .9), Percentile(total_ms, 1));
		in_ms.clear();
		mako_ms.clear();
		total_ms.clear();
	}
}

} // namespace Picture::FrameGen::Mako
