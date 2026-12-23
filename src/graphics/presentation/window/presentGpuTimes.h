// How long the presenter's own work takes on the GPU.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace Libs::Graphics {

// KYTY_PRESENT_GPU_TIMES=1 (diagnostic, read once; off by default): GPU timestamps around Kyty's presentation passes.
// Job 1 (PrepareFrame, the flip's frame at its EOP interrupt; KYTY_PRESENT_DIRECT_DETILE path only): before the detile,
// after it, after the copy into the frame image. Job 2 (Draw, at the vblank): its start, before RecordPresentCommands
// (after the system overlay's preparation), after it. Each record's 3 timestamps are read without waiting 16 records
// later; every 600 job-1 records the p50/p90 of each part, and the time on the GPU from the end of job 1 to the start of
// job 2, go to stderr. A fixed pool of 3 x 32 records x 3 timestamps; nothing else changes.
class PresentGpuTimes {
public:
	static PresentGpuTimes& Get() {
		static PresentGpuTimes t;
		return t;
	}
	static bool On() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_PRESENT_GPU_TIMES");
			return v != nullptr && v[0] == '1' && v[1] == '\0';
		}();
		return on;
	}
	// A record of job `job` (0: job 1, 1: job 2, 2: FSR 3 frame generation's command buffer, fixed 2x) starts in `cmd`
	// (outside a render pass); returns its first query.
	uint32_t Begin(const GraphicContext& ctx, vk::CommandBuffer cmd, int job) {
		std::lock_guard lock(m_mutex);
		if (!m_pool) {
			if (m_failed) return kNone;
			vk::QueryPoolCreateInfo info {};
			info.queryType  = vk::QueryType::eTimestamp;
			info.queryCount = kQueries;
			if (ctx.device.createQueryPool(&info, nullptr, &m_pool) != vk::Result::eSuccess) {
				m_failed = true;
				std::fprintf(stderr, "presenter: KYTY_PRESENT_GPU_TIMES: no query pool, off\n");
				return kNone;
			}
			m_device = ctx.device;
			m_tick_ns = ctx.physical_device_properties.limits.timestampPeriod;
			std::fprintf(stderr, "presenter: KYTY_PRESENT_GPU_TIMES: on (tick %.2f ns)\n", m_tick_ns);
		}
		const uint64_t n    = m_next[job]++;
		const uint32_t base = (static_cast<uint32_t>(job) * kRecords + static_cast<uint32_t>(n % kRecords)) * 3u;
		if (n >= kLag) Collect(job, (static_cast<uint32_t>(job) * kRecords + static_cast<uint32_t>((n - kLag) % kRecords)) * 3u);
		cmd.resetQueryPool(m_pool, base, 3);
		cmd.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_pool, base);
		return base;
	}
	void Mark(vk::CommandBuffer cmd, uint32_t base, uint32_t i) {
		if (base == kNone) return;
		cmd.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_pool, base + i);
	}
	static constexpr uint32_t kNone = ~0u;

private:
	static constexpr uint32_t kRecords = 32;
	static constexpr uint64_t kLag     = 16;
	static constexpr uint32_t kQueries = 3 * kRecords * 3;
	static constexpr size_t   kStats   = 600;

	// Under m_mutex: a record written kLag records ago (normally long done; not available yet: skipped).
	void Collect(int job, uint32_t base) {
		uint64_t r[6] {}; // value, availability x 3
		const auto res = m_device.getQueryPoolResults(m_pool, base, 3, sizeof(r), r, 2 * sizeof(uint64_t),
		                                              vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);
		if (res != vk::Result::eSuccess || r[1] == 0 || r[3] == 0 || r[5] == 0 || r[2] < r[0] || r[4] < r[2]) {
			m_skipped++;
			return;
		}
		const double t0 = static_cast<double>(r[0]), t1 = static_cast<double>(r[2]), t2 = static_cast<double>(r[4]);
		auto ms = [&](double a, double b) { return (b - a) * m_tick_ns * 1e-6; };
		if (job == 0) {
			m_v[0].push_back(ms(t0, t1)); // detile
			m_v[1].push_back(ms(t1, t2)); // copy into the frame image
			m_j1_end[m_j1_n++ % 128] = r[4];
		} else if (job == 2) {
			m_v[5].push_back(ms(t0, t1)); // frame generation's inputs: guides, HUD-less frame, optical flow's copy (Begin)
			m_v[6].push_back(ms(t1, t2)); // frame generation's interpolation: FSR prepare, optical flow, interpolation (Record)
		} else {
			m_v[2].push_back(ms(t0, t1)); // job 2 start to the present pass (overlay preparation, barriers)
			m_v[3].push_back(ms(t1, t2)); // RecordPresentCommands' work (blit into the swapchain image, overlay)
			uint64_t best = 0; // the latest job-1 end before this job 2 started
			for (uint64_t i = 0; i < std::min<uint64_t>(m_j1_n, 128); i++) {
				if (m_j1_end[i] <= r[0] && m_j1_end[i] > best) best = m_j1_end[i];
			}
			if (best != 0 && ms(static_cast<double>(best), t0) < 50.0) m_v[4].push_back(ms(static_cast<double>(best), t0));
		}
		if (m_v[0].size() >= kStats || m_v[5].size() >= kStats) Report();
	}
	void Report() {
		static const char* names[7] = {"job 1 detile", "job 1 copy into the frame", "job 2 before the pass",
		                               "job 2 present pass", "job 1 end to job 2 start (GPU)", "frame generation inputs",
		                               "frame generation interpolation"};
		std::string line = "presenter: KYTY_PRESENT_GPU_TIMES (ms, p50/p90/mean):";
		for (int i = 0; i < 7; i++) {
			auto& v = m_v[i];
			if (v.empty()) continue;
			std::sort(v.begin(), v.end());
			double sum = 0;
			for (double x: v) sum += x;
			char buf[128];
			std::snprintf(buf, sizeof(buf), " %s %.3f/%.3f/%.3f (n %zu);", names[i], v[v.size() / 2], v[v.size() * 9 / 10],
			              sum / static_cast<double>(v.size()), v.size());
			line += buf;
			v.clear();
		}
		std::fprintf(stderr, "%s skipped %llu\n", line.c_str(), static_cast<unsigned long long>(m_skipped));
		m_skipped = 0;
	}

	std::mutex          m_mutex;
	vk::Device          m_device = nullptr;
	vk::QueryPool       m_pool   = nullptr;
	bool                m_failed = false;
	double              m_tick_ns = 1.0;
	uint64_t            m_next[3] {};
	uint64_t            m_skipped = 0;
	std::vector<double> m_v[7];
	uint64_t            m_j1_end[128] {};
	uint64_t            m_j1_n = 0;
};

} // namespace Libs::Graphics
