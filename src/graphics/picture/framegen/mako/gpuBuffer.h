// A buffer of the runtime's own, and the barrier between its passes.
#pragma once
#include "graphics/host_gpu/graphicContext.h"

namespace Picture::FrameGen::Mako {

struct GpuBuffer {
	vk::Buffer     buffer     = nullptr;
	VmaAllocation  allocation = nullptr;
	void*          mapped     = nullptr; // host-visible ones
	vk::DeviceSize size       = 0;

	bool Create(const Libs::Graphics::GraphicContext& graphics, vk::DeviceSize bytes, vk::BufferUsageFlags usage, bool host_visible);
	void Destroy(const Libs::Graphics::GraphicContext& graphics); // the GPU is done with it; empty again
};

// All a pass or copy before wrote is there for the next one.
void PassBarrier(vk::CommandBuffer command);

} // namespace Picture::FrameGen::Mako
