#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_

#include "common/common.h"
#include "common/threads.h"
#include "graphics/host_gpu/rangeSet.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "kernel/eventQueue.h"

#include <memory>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

namespace Libs::VideoOut {
class VideoOutDriver;
}

namespace Libs::Graphics {

class GuestGpu;

// What the title's GPU and its display share on the host: the queue of Vulkan work (the presenter's copies; the title's
// own work goes to amdgpu directly, native_gpu/), the guest GPU's thread, the guest ranges mapped for the GPU and the
// event queues that take its interrupts.
class RenderContext {
public:
	explicit RenderContext(GraphicContext& graphics);
	~RenderContext();
	KYTY_CLASS_NO_COPY(RenderContext);

	[[nodiscard]] GraphicContext&           GetGraphics() const noexcept { return m_graphics; }
	void                                    InitializeGpu(VideoOut::VideoOutDriver* video_out);
	void                                    ShutdownGpu();
	[[nodiscard]] GuestGpu&                 GetGpu() const;
	[[nodiscard]] VideoOut::VideoOutDriver& GetVideoOut() const;

	Common::Mutex&    GetMutex() { return m_mutex; }
	CommandScheduler& GetCommandScheduler() { return m_command_scheduler; }

	[[nodiscard]] bool IsMapped(uint64_t vaddr, uint64_t size) const noexcept;
	void               MapMemory(uint64_t vaddr, uint64_t size);
	void               UnmapMemory(uint64_t vaddr, uint64_t size);
	void               UnmapMemoryBatch(std::span<const std::pair<uint64_t, uint64_t>> ranges);

	void AddInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id);
	void DeleteInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id);
	void TriggerInterrupt(int event_id, uint32_t context_id);

private:
	struct InterruptEqRegistration {
		LibKernel::EventQueue::KernelEqueue eq       = LibKernel::EventQueue::KERNEL_EQUEUE_INVALID;
		int                                 event_id = 0;
	};

	GraphicContext&           m_graphics;
	Common::Mutex             m_mutex;
	CommandScheduler          m_command_scheduler;
	mutable std::shared_mutex m_mapped_ranges_mutex;
	RangeSet                  m_mapped_ranges;
	std::unique_ptr<GuestGpu> m_gpu;
	VideoOut::VideoOutDriver* m_video_out = nullptr;

	Common::Mutex                        m_interrupt_mutex;
	std::vector<InterruptEqRegistration> m_interrupt_eqs;
};

// A guest interrupt's event data is delivered as (context id << 16) | event id, and
// AgcDriverGetEqEventType/GetEqContextId decode that word (upstream Kyty 8adeaa1e). KYTY_AGC_EVENT_DATA_PACKED=0: the data
// is the bare context id and the accessors read ident/data as before. Parsed once; the trigger and both
// accessors read this one value so they cannot disagree.
bool AgcEventDataPacked();

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_
