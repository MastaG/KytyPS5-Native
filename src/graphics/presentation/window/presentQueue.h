// Which queue shows the pictures (KYTY_PRESENT_QUEUE), as far as it can be said without a device.
#pragma once
#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>
#include <span>

namespace Libs::Graphics {

inline constexpr uint32_t kNoQueueFamily = static_cast<uint32_t>(-1);

// The first family whose queues compute, do not draw and can show pictures (`presents(family)`): on the BC-250 the one of the compute rings, which run beside the graphics
// ring. kNoQueueFamily: there is none, and everything stays on the graphics queue.
template <class Presents>
[[nodiscard]] uint32_t PresentQueueFamily(std::span<const vk::QueueFamilyProperties> families, Presents&& presents) {
	for (uint32_t family = 0; family < families.size(); family++) {
		const auto flags = families[family].queueFlags;
		if (families[family].queueCount != 0 && (flags & vk::QueueFlagBits::eCompute) && !(flags & vk::QueueFlagBits::eGraphics) && presents(family)) return family;
	}
	return kNoQueueFamily;
}

// What one picture needs. By the compute pass goes a picture alone, with the performance overlay's panel at most; the rest is drawn, on the graphics queue.
struct PictureNeeds {
	bool own_queue  = false; // the presenter has one, and has not left it (OwnQueueWatch)
	bool storage    = false; // the display's images can be written by a compute shader
	bool picture    = false; // there is one
	bool second_bus = false, post_effects = false, marks = false; // drawn over it, or into it
	bool taken      = false; // KytyLink's app gets it too, by draws
};
[[nodiscard]] inline bool ByComputePass(const PictureNeeds& n) {
	return n.own_queue && n.storage && n.picture && !n.second_bus && !n.post_effects && !n.marks && !n.taken;
}

} // namespace Libs::Graphics
