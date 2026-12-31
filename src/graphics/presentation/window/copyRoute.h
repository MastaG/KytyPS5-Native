// Over which queue the copy of the title's display buffer goes, with a compute queue of the presenter's own (KYTY_PRESENT_QUEUE).
#pragma once
#include <cstdint>
#include <utility>

namespace Libs::Graphics {

class CopyRoute {
public:
	// Once for each copy. `detours`: how often the presenter has gone over the graphics queue so far (CommandScheduler::Detours). While it does, and for some pictures
	// after, the copy goes there too, right behind the title's frame: from another queue it would come when the title's next frame has the graphics queue, and what the
	// presenter draws or generates there would wait behind that one.
	[[nodiscard]] bool OnGraphics(uint64_t detours) {
		if (std::exchange(m_seen, detours) != detours) m_left = kPictures;
		return m_left != 0 && m_left-- != 0;
	}

	static constexpr uint32_t kPictures = 30; // (frame generation without a picture for a frame or two is no reason to change)

private:
	uint64_t m_seen = 0;
	uint32_t m_left = 0;
};

} // namespace Libs::Graphics
