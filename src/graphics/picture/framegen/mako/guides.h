// The title's guides as the runtime reads them: which sets it holds and until when, and the buffer they are in (the native side's,
// imported as a DMA-BUF).
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/guideFrame.h"

#include <cstdint>
#include <deque>
#include <string>

namespace Libs::Graphics {
class CommandScheduler;
} // namespace Libs::Graphics

namespace Picture::FrameGen::Mako {

class Guides {
public:
	Guides(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, const GuideSource& source)
	    : m_graphics(graphics), m_scheduler(scheduler), m_source(source) {}

	bool TitleHasHudless() const { return m_source.has_hudless(); }                // the title's profile names a picture without HUD
	bool TitleDepthInverted() const { return (m_source.depth_flags() & 1u) != 0; } // nearer is larger
	void Drop(const GuideFrame& frame) { m_source.release(frame.set); }            // taken, and nothing will read it

	// The set of that boundary (0: the newest), newer than any before; the caller holds it until it Reads or Drops it.
	bool Take(uint64_t boundary, GuideFrame* out);
	// What is being recorded reads that set. It is given back once the submission is done; `for_pair`: once the last submission before
	// the next real frame is (the flow is made again from it for other times t).
	void Read(const GuideFrame& frame, bool for_pair);
	void Submitted(uint64_t tick);
	void NextFrame(uint64_t last_tick); // the pair's set is not read by what comes: last_tick was its last submission
	void GiveBackDone();                // without waiting, unless more than kHeld are held
	void GiveBackAll();                 // waits

	// The buffer all sets are in, imported anew when the native side made a new one (last_tick: the last submission that may read the
	// old one). Null and an empty `why`: there is none yet; null and a text: it cannot be had.
	vk::Buffer Refresh(uint64_t last_tick, std::string* why);
	vk::Buffer Buffer() const { return m_buffer; } // as last imported
	void       DestroyBuffer();                    // the GPU is done with it

private:
	static constexpr size_t kHeld = 3;
	struct Held {
		int      set;
		uint64_t tick; // the last submission that reads it
	};
	vk::Buffer Import(int fd, uint64_t size, std::string* why);
	void       GiveBackFirst();

	Libs::Graphics::GraphicContext&   m_graphics;
	Libs::Graphics::CommandScheduler& m_scheduler;
	const GuideSource                 m_source;
	uint64_t                          m_last_boundary = 0;
	int                               m_recorded = -1, m_pair = -1; // sets: read by what is being recorded; kept for the pair
	bool                              m_for_pair = false;
	std::deque<Held>                  m_held;
	vk::Buffer                        m_buffer     = nullptr;
	vk::DeviceMemory                  m_memory     = nullptr;
	uint64_t                          m_generation = 0;
};

} // namespace Picture::FrameGen::Mako
