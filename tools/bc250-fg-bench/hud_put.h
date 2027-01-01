// The emulator's own HUD step (graphics/picture/framegen/hud: its shaders, its buffer, its commands) for fg_bench: the HUD of a dumped real frame on a picture made
// without it.
#pragma once
#include <vulkan/vulkan.h>

#include <memory>
#include <string>

struct HudPut {
	struct Frame {
		VkImage  real = VK_NULL_HANDLE, without_hud = VK_NULL_HANDLE; // SHADER_READ_ONLY_OPTIMAL
		VkBuffer vectors = VK_NULL_HANDLE;                            // the title's motion vectors, a row after the other: two 16-bit floats each
		uint32_t vectors_w = 0, vectors_h = 0;
		float    vectors_scale[2] {};
	};
	HudPut(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, uint32_t w, uint32_t h, VkFormat format, bool pq, bool skip); // skip: KYTY_FRAMEGEN_HUD_SKIP
	~HudPut();
	// `follows`: the frame before is the one looked at last, so that elements can move between the two; else all of the HUD stands still.
	void                      Look(VkCommandBuffer command, const Frame& frame, bool follows);
	void                      Put(VkCommandBuffer command, const Frame& frame, VkImage out, float t); // out: GENERAL
	[[nodiscard]] std::string Counted() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};
