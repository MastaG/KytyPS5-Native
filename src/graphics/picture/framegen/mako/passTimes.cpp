#include "graphics/picture/framegen/mako/passTimes.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace Picture::FrameGen::Mako {

void PassTimes::Start(vk::CommandBuffer command) {
	if (!m_on) return;
	if (!m_pool) {
		vk::QueryPoolCreateInfo info {};
		info.queryType  = vk::QueryType::eTimestamp;
		info.queryCount = kRecordings * kMarks;
		if (m_graphics.device.createQueryPool(&info, nullptr, &m_pool) != vk::Result::eSuccess) {
			std::fprintf(stderr, "[MAKO FG] Kyty's runtime: no timestamps, its parts are not timed\n");
			m_on = false;
			return;
		}
	}
	if (m_started >= kLag) Collect(static_cast<uint32_t>((m_started - kLag) % kRecordings));
	const auto slot = static_cast<uint32_t>(m_started++ % kRecordings);
	m_ring[slot]    = {.marks = 1};
	command.resetQueryPool(m_pool, slot * kMarks, kMarks);
	command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_pool, slot * kMarks);
}

void PassTimes::Mark(vk::CommandBuffer command, const char* part) {
	if (!m_on || m_started == 0) return;
	const auto slot = static_cast<uint32_t>((m_started - 1) % kRecordings);
	Recording& r    = m_ring[slot];
	if (r.marks == 0 || r.marks == kMarks) return;
	r.parts[r.marks] = part;
	command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_pool, slot * kMarks + r.marks++);
}

// (A recording that is not through yet, or was never submitted, is left out.)
void PassTimes::Collect(uint32_t slot) {
	const Recording r = std::exchange(m_ring[slot], {});
	if (r.marks < 2) return;
	std::array<uint64_t, kMarks * 2> t {}; // value, whether it is there
	const auto done = m_graphics.device.getQueryPoolResults(m_pool, slot * kMarks, r.marks, sizeof(t), t.data(), 2 * sizeof(uint64_t),
	                                                        vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);
	if (done != vk::Result::eSuccess) return;
	const double tick_ms = static_cast<double>(m_graphics.physical_device_properties.limits.timestampPeriod) * 1e-6;
	for (uint32_t i = 1; i < r.marks; i++) {
		if (t[2 * i + 1] == 0 || t[2 * i - 1] == 0 || t[2 * i] < t[2 * i - 2]) continue;
		auto& ms = m_ms[r.parts[i]];
		if (ms.empty() && std::none_of(m_order.begin(), m_order.end(), [&](const char* p) { return std::strcmp(p, r.parts[i]) == 0; })) m_order.push_back(r.parts[i]);
		ms.push_back(static_cast<double>(t[2 * i] - t[2 * i - 2]) * tick_ms);
	}
}

void PassTimes::Generated() {
	if (m_on && ++m_generated % 600 == 0) Report();
}

void PassTimes::Report() {
	std::string line;
	double      sum = 0;
	for (const char* part: m_order) {
		auto& ms = m_ms[part];
		if (ms.empty()) continue;
		std::sort(ms.begin(), ms.end());
		const double middle = ms[ms.size() / 2];
		sum += middle;
		char text[160];
		std::snprintf(text, sizeof(text), " %s %.3f/%.3f (n %zu);", part, middle, ms[ms.size() * 9 / 10], ms.size());
		line += text;
		ms.clear();
	}
	std::fprintf(stderr, "[MAKO FG] Kyty's runtime: GPU ms p50/p90:%s sum of p50 %.3f\n", line.c_str(), sum);
}

void PassTimes::Destroy() {
	if (m_pool) m_graphics.device.destroyQueryPool(m_pool);
	m_pool    = nullptr;
	m_started = 0;
	m_ring    = {};
}

} // namespace Picture::FrameGen::Mako
