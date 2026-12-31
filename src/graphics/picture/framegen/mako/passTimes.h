// How long each part of the runtime's work takes on the GPU (KYTY_MAKO_FG_LATENCY=1, a diagnostic): a timestamp after each part, read without
// waiting some recordings later; every 600 generated frames the median and the 90th percentile of each part go to stderr. The parts stand behind
// barriers, so one's time is from the end of the part before it. A game's own work on the GPU at that time counts in.
#pragma once
#include "graphics/host_gpu/graphicContext.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace Picture::FrameGen::Mako {

class PassTimes {
public:
	PassTimes(Libs::Graphics::GraphicContext& graphics, bool on): m_graphics(graphics), m_on(on) {}
	~PassTimes() { Destroy(); }
	PassTimes(const PassTimes&)            = delete;
	PassTimes& operator=(const PassTimes&) = delete;

	void Start(vk::CommandBuffer command); // of a recording; what follows it is timed
	void Mark(vk::CommandBuffer command, const char* part); // the part recorded since the last mark, or the start, ends here
	void Generated();                      // a frame was: counts towards the next report
	void Destroy();                        // the GPU is done with every recording

private:
	static constexpr uint32_t kRecordings = 32, kMarks = 12, kLag = 16;
	struct Recording {
		uint32_t                         marks = 0; // 0: none
		std::array<const char*, kMarks> parts {};
	};
	void Collect(uint32_t slot);
	void Report();

	Libs::Graphics::GraphicContext&               m_graphics;
	bool                                          m_on;
	vk::QueryPool                                 m_pool = nullptr;
	std::array<Recording, kRecordings>            m_ring {};
	uint64_t                                      m_started = 0, m_generated = 0;
	std::vector<const char*>                      m_order; // the parts as they came
	std::map<std::string, std::vector<double>>    m_ms;
};

} // namespace Picture::FrameGen::Mako
