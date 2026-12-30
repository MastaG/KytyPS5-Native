// Which queue shows the pictures (KYTY_PRESENT_QUEUE), as far as it can be said without a device.
#pragma once
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/picture/control/fallbackReasons.h"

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

// KYTY_PRESENT_QUEUE_HIGH=1: the queue asks for a higher priority than any other. Off: it keeps pictures coming beside work that fills all compute units, but the same pass took
// 0.8 ms in place of 0.2 there with PPSA21564, for a reason not known, and the generated pictures were ready 3 ms later. kytyps5-run.sh and Decky's plugin read it the same way.
[[nodiscard]] inline bool HighPriorityAsked(const char* value) {
	return value != nullptr && value[0] != '\0' && !(value[0] == '0' && value[1] == '\0');
}

// Why the presenter runs at normal priority though a higher one was asked for, for the player's notice; None: none was asked for, or it has it.
struct HighPriority {
	bool       asked   = false; // HighPriorityAsked
	bool       own     = false; // KYTY_PRESENT_QUEUE is on
	bool       queue   = false; // the device has a queue for it
	bool       offered = false; // the driver knows VK_KHR_global_priority
	vk::Result made    = vk::Result::eSuccess; // the device with it
};
[[nodiscard]] inline Picture::Control::Because NoHighPriority(const HighPriority& h) {
	using Picture::Control::Because;
	if (!h.asked) return Because::None;
	if (!h.own) return Because::GameQueue;
	if (!h.queue) return Because::NoQueue;
	if (!h.offered) return Because::NotOffered;
	if (h.made == vk::Result::eErrorNotPermitted) return Because::NoRight;
	return h.made == vk::Result::eSuccess ? Because::None : Because::DriverRefused;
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

// What the copy of the title's display buffer into a frame needs. A copy of the same bits goes by any queue.
struct CopyNeeds {
	bool headset    = false; // a headset's picture is put together by draws
	bool other_bits = false; // the frame has another format: a blit
	bool marks      = false; // drawn into it
	bool follows    = false; // the presenter draws: the copy stays on its queue (CopyRoute)
};
// `dcc`: the title's colour compression that the buffer is read with, null: none. In a layout that the texture unit cannot read the driver has the colour block undo it first,
// and it leaves that step out without a word on a queue that does not draw (RADV with patch 0009, ac_bc250_kyty_dcc_texture_readable).
[[nodiscard]] inline bool CopyOnGraphics(const CopyNeeds& n, const NativeGpu::NativeDisplayDcc* dcc) {
	return n.headset || n.other_bits || n.marks || n.follows || (dcc != nullptr && NativeGpu::DisplayDccNeedsColourBlock(*dcc));
}

} // namespace Libs::Graphics
