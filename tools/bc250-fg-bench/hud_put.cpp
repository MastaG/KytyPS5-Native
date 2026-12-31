#include "hud_put.h"

#include "graphics/host_gpu/graphicContext.h"
#include "graphics/picture/framegen/hud/moves.h"

#include <cstdio>
#include <cstdlib>
#include <map>

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace Hud = Picture::FrameGen::Hud;

namespace {
template <class T>
T Good(vk::ResultValue<T> made) {
	if (made.result == vk::Result::eSuccess) return made.value;
	std::fprintf(stderr, "hud_put: %s\n", vk::to_string(made.result).c_str());
	std::exit(1);
}
VkPhysicalDevice phys;
VkDevice         dev;
} // namespace

struct HudPut::Impl {
	Libs::Graphics::GraphicContext   g;
	vk::Format                       format;
	bool                             pq, skip;
	Picture::Size                    size;
	Hud::Moves                       moves {g};
	Hud::Pair                        pair;
	Hud::Constants                   constants;
	std::map<VkImage, vk::ImageView> views; // (of images that live as long as the program)

	Hud::Seen See(VkImage image, vk::ImageLayout layout) {
		auto& view = views[image];
		if (!view) {
			vk::ImageViewCreateInfo info {};
			info.image            = image;
			info.viewType         = vk::ImageViewType::e2D;
			info.format           = format;
			info.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			view                  = Good(g.device.createImageView(info));
		}
		return {view, layout};
	}
};

HudPut::HudPut(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, uint32_t w, uint32_t h, VkFormat format, bool pq, bool skip) {
	phys = physical_device, dev = device;
	auto& d = VULKAN_HPP_DEFAULT_DISPATCHER;
	d.init(&vkGetInstanceProcAddr);
	d.init(vk::Instance(instance));
	d.init(vk::Device(device));
	m_impl           = std::make_unique<Impl>();
	m_impl->format   = static_cast<vk::Format>(format);
	m_impl->pq       = pq;
	m_impl->skip     = skip;
	m_impl->size     = {w, h};
	m_impl->g.device = device;
	if (const char* why = m_impl->moves.Make({m_impl->size}); why != nullptr) {
		std::fprintf(stderr, "hud_put: %s\n", why);
		std::exit(1);
	}
}
HudPut::~HudPut() {
	for (const auto& [image, view]: m_impl->views) m_impl->g.device.destroyImageView(view);
}

void HudPut::Look(VkCommandBuffer command, const Frame& f, bool follows) {
	auto& i = *m_impl;
	// (as fsr3/generator.cpp's LookAtHud)
	const Hud::Limits limits {.weigh = i.pq ? Hud::Limits::Weigh::Fsr3Pq : Hud::Limits::Weigh::Fsr3Srgb, .lo = 0.0015f, .peak = i.pq ? 1000.0f : 1.0f};
	i.constants      = Hud::ConstantsFor(i.size, i.format == vk::Format::eA2B10G10R10UnormPack32, limits, {0, f.vectors_w, {f.vectors_w, f.vectors_h}, {f.vectors_scale[0], f.vectors_scale[1]}});
	const auto pair  = i.pair.Looked(follows);
	i.constants.turn = pair.turn;
	i.moves.Look(command, i.constants, pair.follows, i.skip, i.See(f.real, vk::ImageLayout::eShaderReadOnlyOptimal), i.See(f.without_hud, vk::ImageLayout::eShaderReadOnlyOptimal), f.vectors);
}
void HudPut::Put(VkCommandBuffer command, const Frame& f, VkImage out, float t) {
	auto& i       = *m_impl;
	i.constants.t = t;
	i.moves.Put(command, i.constants, i.format == vk::Format::eA2B10G10R10UnormPack32, i.skip, i.See(f.real, vk::ImageLayout::eShaderReadOnlyOptimal),
	            i.See(f.without_hud, vk::ImageLayout::eShaderReadOnlyOptimal), i.See(out, vk::ImageLayout::eGeneral).view);
}
std::string HudPut::Counted() const { return Hud::Text(m_impl->moves.Counted(), {}); }

// The emulator's allocator, as far as the step uses it.
extern "C" {
VkResult vmaCreateBuffer(VmaAllocator, const VkBufferCreateInfo* info, const VmaAllocationCreateInfo* how, VkBuffer* out, VmaAllocation* allocation, VmaAllocationInfo* made) {
	*made = {};
	if (const auto r = vkCreateBuffer(dev, info, nullptr, out); r != VK_SUCCESS) return r;
	VkMemoryRequirements needs;
	vkGetBufferMemoryRequirements(dev, *out, &needs);
	VkPhysicalDeviceMemoryProperties p;
	vkGetPhysicalDeviceMemoryProperties(phys, &p);
	const bool host = (how->flags & VMA_ALLOCATION_CREATE_MAPPED_BIT) != 0;
	const auto want = static_cast<VkMemoryPropertyFlags>(host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	uint32_t   type = 0;
	while (type < p.memoryTypeCount && !((needs.memoryTypeBits >> type & 1u) != 0 && (p.memoryTypes[type].propertyFlags & want) == want)) type++;
	const VkMemoryAllocateInfo info_memory {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, needs.size, type};
	VkDeviceMemory             memory = VK_NULL_HANDLE;
	if (const auto r = vkAllocateMemory(dev, &info_memory, nullptr, &memory); r != VK_SUCCESS) return r;
	*allocation = reinterpret_cast<VmaAllocation>(memory);
	if (host) {
		if (const auto r = vkMapMemory(dev, memory, 0, VK_WHOLE_SIZE, 0, &made->pMappedData); r != VK_SUCCESS) return r;
	}
	return vkBindBufferMemory(dev, *out, memory, 0);
}
void vmaDestroyBuffer(VmaAllocator, VkBuffer buffer, VmaAllocation allocation) {
	vkDestroyBuffer(dev, buffer, nullptr);
	vkFreeMemory(dev, reinterpret_cast<VkDeviceMemory>(allocation), nullptr);
}
}
