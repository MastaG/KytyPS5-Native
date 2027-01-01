// The pictures the presenter shows: the frames a flip is copied into, frame generation's output among them, and their pool.
#pragma once
#include "common/common.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/spareFrames.h"
#include "graphics/presentation/fkat.h"
#include "graphics/presentation/presenter.h"
#include "graphics/presentation/window/displaySource.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace Libs::Graphics {

class CommandScheduler;

struct Presenter::Frame {
	VulkanImage   image;
	vk::ImageView view         = nullptr;
	uint64_t      present_tick = 0;
	uint64_t      coming       = 0; // a generated picture that its generator has still to put in (FrameGen::Driver::Bring): its number there. It is neither drawn nor shown until then
	uint64_t      made_tick    = 0; // the render context's scheduler's: what fills it
	bool          made_on_graphics = false; // on the graphics queue
	uint64_t      last_acquire = 0; // the pool's acquisition count when this frame was last handed out
	bool          busy         = false;
	uint32_t      source_flags = 0;
	bool          blank        = false;
	bool          generated    = false; // by frame generation, between two of the title's
	uint64_t      fg_boundary  = 0; // frame generation: the boundary whose guides are this frame's (SetFrameGuides)
	// Changes each time the frame leaves the pool: tells a prepared frame from a later one in the same object.
	uint64_t      serial       = 0;
	uint64_t      streamed     = 0; // the serial with which KytyLink's app has had it
	FkatMark     mark;             // KYTY_FKAT

	[[nodiscard]] bool IsHdr() const { return (source_flags & 4u) != 0; }
	[[nodiscard]] bool IsLinear() const { return (source_flags & 8u) != 0; }
	void Configure(GraphicContext& graphics, vk::Extent2D extent, vk::Format format);
	void EnsureView(GraphicContext& graphics);
	void Transit(vk::CommandBuffer command, vk::ImageLayout layout, vk::AccessFlags2 access);
	// The frame's pixels from a linear buffer (DisplaySource::Detile).
	void UploadFrom(CommandBuffer& command, const DisplayUpload& upload);
	// The same picture in this frame's format, by a blit (the red and blue of a 10-bit format change places).
	void ConvertFrom(CommandBuffer& command, Frame& source);
	// KYTY_PRESENT_TILED_IMPORT: the frame's pixels copied from the display buffer imported as a tiled image.
	void CopyFromTiled(CommandBuffer& command, vk::Image source, vk::Extent2D extent, bool fresh);
	// KYTY_PRESENT_DCC_IMPORT: the frame's pixels copied from the display buffer imported with its DCC.
	void CopyFromDcc(CommandBuffer& command, vk::Image source, vk::Extent2D extent, uint32_t queue_family);
	void Clear(CommandBuffer& command, const vk::ClearColorValue& color);
	// While the frame is being filled by `maker`. At the end, on every way out, it is said when the frame is there: what is recorded can make the scheduler submit in between
	// (a stream buffer that begins anew), and the rest is in a later submission then.
	class Filling {
	public:
		Filling(Frame& frame, CommandScheduler& maker): m_frame(frame), m_maker(maker) {}
		~Filling();
		KYTY_CLASS_NO_COPY(Filling);

	private:
		Frame&            m_frame;
		CommandScheduler& m_maker;
	};
	// Before `reader` submits what reads the frame: that waits until the frame is filled, where another queue does it.
	void WhenMade(CommandScheduler& reader) const;
};

class FramePool final {
public:
	FramePool(WindowContext& window, CommandScheduler& scheduler);
	~FramePool();
	KYTY_CLASS_NO_COPY(FramePool);

	void       Initialize(uint32_t count, vk::Format format);
	void       SetFormat(vk::Format format);
	vk::Format GetFormat();

	Presenter::Frame* Acquire(vk::Extent2D extent, vk::Format format);
	void              Release(Presenter::Frame* frame);

	// Frame generation has made its generator, or freed it: what the pool has more by then goes back, a frame at a time as they are free.
	void FrameGenBegan();
	void FrameGenEnded();

private:
	size_t Images() const; // frames that have one; m_mutex is held
	void   FreeImage(Presenter::Frame& frame);

	// Unless KYTY_FRAMEPOOL_GROW=0, the pool grows past a free frame still being presented only up to this many frames;
	// beyond it Acquire waits for that presentation, as it always does with the setting off.
	static constexpr size_t kGrowCap = 5;

	WindowContext&                                 m_window;
	CommandScheduler&                              m_scheduler;
	Common::Mutex                                  m_mutex;
	std::vector<std::unique_ptr<Presenter::Frame>> m_frames;
	std::vector<Presenter::Frame*>                 m_free;
	vk::Format                                     m_format = vk::Format::eUndefined;
	uint64_t                                       m_acquisitions = 0;
	uint64_t                                       m_serial       = 0;
	Picture::FrameGen::SpareFrames                 m_spare;
};

} // namespace Libs::Graphics
