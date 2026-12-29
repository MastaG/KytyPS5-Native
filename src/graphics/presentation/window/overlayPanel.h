// The performance overlay in an image of its own, for a presenter with a queue of its own (KYTY_PRESENT_QUEUE): drawing needs the graphics queue, which the title's
// frame holds, so a picture does not wait for it but takes the last panel that is done (PresentPass lays it on). What the overlay shows is a picture or two late.
// Only a small panel: a menu or a notice is drawn with the picture, as ever.
#pragma once
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/presentation/systemOverlay.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace Libs::Graphics {

class OverlayPanel { // present thread
public:
	OverlayPanel(RenderContext& renderer, GraphicContext& graphics): m_graphics(graphics), m_scheduler(renderer, graphics) {}
	~OverlayPanel(); // nobody reads the images any more
	KYTY_CLASS_NO_COPY(OverlayPanel);

	struct Shown {
		vk::ImageView view; // premultiplied, in the display's encoding, SHADER_READ_ONLY_OPTIMAL
		vk::Rect2D    rect; // where it lies on the display; the image begins there and can be larger
		size_t        slot = 0;
	};
	// Draws the overlay's frame (SystemOverlay::PrepareFrame came before), unless it is as drawn last or all images are in use. `presenter`: whose submissions read
	// them. False: it is no small panel, or there is no memory for it.
	[[nodiscard]] bool Draw(SystemOverlay& overlay, CommandScheduler& presenter, vk::Extent2D display, bool hdr);
	// The last one that the GPU has drawn for such a display; none in the first moment. A submission that reads it is told of (Used).
	[[nodiscard]] std::optional<Shown> Newest(vk::Extent2D display, bool hdr);
	// The overlay's last frame is not in Newest's yet.
	[[nodiscard]] bool Behind();
	// The overlay is off: what was drawn is not shown again.
	void Forget() { m_forgotten = m_turn, m_key = 0; }
	void Used(const Shown& shown, uint64_t tick) { m_slots[shown.slot].read = tick; }

private:
	struct Slot {
		VulkanImage   image;
		vk::ImageView view = nullptr;
		vk::Rect2D    rect {};
		vk::Extent2D  display {}; // what it was drawn for
		bool          hdr = false;
		uint64_t      drawn = 0; // m_scheduler's tick; 0: nothing in it
		uint64_t      read  = 0; // the presenter's
		uint64_t      turn  = 0; // the later the larger
	};
	bool Fit(Slot& slot, vk::Extent2D size, vk::Format format);
	void Free(Slot& slot);
	Slot* NewestSlot(vk::Extent2D display, bool hdr);

	GraphicContext&     m_graphics;
	CommandScheduler    m_scheduler; // on the graphics queue
	std::array<Slot, 3> m_slots {};  // one is read, one is the newest, one is drawn
	uint64_t            m_turn = 0, m_key = 0, m_forgotten = 0; // m_forgotten: the last turn that is not shown any more
	bool                m_waits = false; // the last Draw found no image free
	std::chrono::steady_clock::time_point m_failed {}; // no memory then; tried again after a while
};

} // namespace Libs::Graphics
