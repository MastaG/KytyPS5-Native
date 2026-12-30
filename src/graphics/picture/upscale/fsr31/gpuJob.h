// The server's work on its queue: one command buffer at a time, recorded, run to its end and timed.
#pragma once
#include <cstdint>
#include <functional>

#include "graphics/picture/upscale/fsr31/device.h"

namespace Picture::Upscale::Fsr31 {

class GpuJob {
public:
	explicit GpuJob(const Device& device): device_(device) {}
	~GpuJob(); // the GPU must be done with it
	GpuJob(const GpuJob&)            = delete;
	GpuJob& operator=(const GpuJob&) = delete;

	bool Make(); // false: the log has it

	// The steps of a job, in this order. One that Vulkan refuses (null, false; the log has it) is its last.
	VkCommandBuffer Begin();
	void            StartClock();
	void            StopClock();
	bool            End();
	bool            Submit();
	// id: the frame, for the log. `wanted` is asked every kWaitNs that the GPU is not done. False: nobody waits for it any more, or Vulkan refuses.
	bool            Wait(uint64_t id, const std::function<bool()>& wanted);
	float           GpuMs();           // of what was recorded between the two clock calls; 0: this queue has no timestamps

	// Whether the GPU is done with every job, waited for so long at most. Before that nothing it was given may be destroyed.
	bool Done(uint64_t limit_ns);

private:
	bool Did(VkResult r, const char* what); // false: the log has it

	// Kyty decides what is too late (upscale/session.h, FrameFailed), and closes the connection then. With the last wait for the GPU (server.cpp) this is less than
	// the 5 s that it gives the server for its end.
	static constexpr uint64_t kWaitNs = 450'000'000;

	const Device&   device_;
	VkCommandPool   pool_    = VK_NULL_HANDLE;
	VkCommandBuffer command_ = VK_NULL_HANDLE;
	VkFence         fence_   = VK_NULL_HANDLE;
	VkQueryPool     clock_   = VK_NULL_HANDLE; // two timestamps
	bool            runs_    = false;          // submitted, and its end has not been seen
};

} // namespace Picture::Upscale::Fsr31
