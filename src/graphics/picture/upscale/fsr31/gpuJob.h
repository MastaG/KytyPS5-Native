// The server's work on its queue: one command buffer at a time, recorded, run to its end and timed.
#pragma once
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
	bool            Wait(uint64_t id); // id: the frame, for the log. False: it was not done in kWaitNs
	float           GpuMs();           // of what was recorded between the two clock calls; 0: this queue has no timestamps

	// Whether the GPU is done with every job, waited for so long at most. Before that nothing it was given may be destroyed.
	bool Done(uint64_t limit_ns);

private:
	bool Did(VkResult r, const char* what); // false: the log has it

	// Within the time Kyty waits for an answer (HelperLink::kFrameMs, 0.5 s). The first frame of a context gets more there, and what takes long
	// about it, FidelityFX's pipelines, is done before the job is submitted.
	static constexpr uint64_t kWaitNs = 450'000'000;

	const Device&   device_;
	VkCommandPool   pool_    = VK_NULL_HANDLE;
	VkCommandBuffer command_ = VK_NULL_HANDLE;
	VkFence         fence_   = VK_NULL_HANDLE;
	VkQueryPool     clock_   = VK_NULL_HANDLE; // two timestamps
	bool            runs_    = false;          // submitted, and its end has not been seen
};

} // namespace Picture::Upscale::Fsr31
