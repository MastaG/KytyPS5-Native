#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICCONTEXT_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICCONTEXT_H_

#include "common/abi.h"
#include "common/common.h"
#include "common/threads.h"
#include "graphics/host_gpu/vulkanCommon.h" // IWYU pragma: export

#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <span>
#include <tuple>
#include <vector>
#include <vk_mem_alloc.h>

namespace Libs::Graphics {

struct VulkanImage;

inline constexpr uint32_t VULKAN_TARGET_API_VERSION = VK_API_VERSION_1_3;

struct GraphicContext {
	vk::Instance                       instance                              = nullptr;
	vk::DebugUtilsMessengerEXT         debug_messenger                       = nullptr;
	vk::PhysicalDevice                 physical_device                       = nullptr;
	vk::PhysicalDeviceProperties       physical_device_properties            = {};
	vk::PhysicalDeviceMemoryProperties physical_device_memory_properties     = {};
	vk::Device                         device                                = nullptr;
	VmaAllocator                       allocator                             = nullptr;
	bool                               memory_budget_ext_enabled             = false;
	bool                               dma_buf_import_enabled                = false; // VK_EXT_external_memory_dma_buf
	bool                               shader_float16_enabled                = false; // 16-bit floats in shaders (FSR 3 frame generation)
	bool                               external_semaphore_fd_enabled         = false; // KYTY_FRAMEGEN=mako, KYTY_FLIP_AHEAD_FENCE
	// For LSFG's model on this device (picture/framegen/lsfg); the first and the last only where LSFG can be chosen
	bool                               shader_float16_enabled                 = false;
	bool                               robust_image_access2_enabled           = false;
	bool                               storage_image_extended_formats_enabled = false;
	// VK_EXT_image_drm_format_modifier, enabled only with KYTY_PRESENT_TILED_IMPORT=1 (swapchain.cpp)
	bool                               drm_modifier_import_enabled           = false;
	Common::Mutex                      queue_mutex;
	uint32_t                           queue_family = static_cast<uint32_t>(-1);
	vk::Queue                          queue        = nullptr;
	bool                               pass_times_enabled                    = false; // time stamps on the presenter's own queue, reset by the CPU (PassTimes)
	// KYTY_PRESENT_QUEUE (0: off): a compute queue of the presenter's own (null: there is none, and all goes to `queue`). The title's native frame holds the one
	// graphics ring for as long as it takes; what lies on a compute ring runs beside it.
	Common::Mutex                      present_queue_mutex;
	uint32_t                           present_queue_family = static_cast<uint32_t>(-1);
	vk::Queue                          present_queue        = nullptr;
	std::array<uint32_t, 2>            both_queue_families {}; // set with present_queue
	// Another one of that family, for the copies of the title's display buffers (KYTY_PRESENT_QUEUE_FLIPS=0: none). Not the presenter's: such a copy waits in its queue
	// until the title's frame is done, and what the presenter puts out meanwhile must not wait behind it. A copy that is queued ahead of its flip is ordered by the fence of
	// the title's job (KYTY_FLIP_AHEAD_FENCE), any other by the flip's interrupt: nothing else holds it back, the kernel does not for every display buffer.
	Common::Mutex                      flip_queue_mutex;
	vk::Queue                          flip_queue = nullptr;
	// All queues at once: for a shutdown.
	void WaitIdle() {
		Common::LockGuard graphics(queue_mutex), presents(present_queue_mutex), flips(flip_queue_mutex); // (nobody else holds two of them)
		(void)device.waitIdle();
	}
	// An image or a buffer that both queues use, by turns.
	template <class CreateInfo>
	void ShareWithPresentQueue(CreateInfo& create) const {
		if (present_queue == nullptr) return;
		create.sharingMode           = vk::SharingMode::eConcurrent;
		create.queueFamilyIndexCount = static_cast<uint32_t>(both_queue_families.size());
		create.pQueueFamilyIndices   = both_queue_families.data();
	}

	[[nodiscard]] const vk::PhysicalDeviceProperties& GetPhysicalDeviceProperties() const {
		return physical_device_properties;
	}

	[[nodiscard]] vk::FormatProperties GetFormatProperties(vk::Format format) const {
		std::scoped_lock lock(m_format_properties_mutex);
		auto [it, inserted] = m_format_properties.try_emplace(format);
		if (inserted) {
			physical_device.getFormatProperties(format, &it->second);
		}
		return it->second;
	}

	// A compute shader can write an image of this format with optimal tiling, also where it does not name the format (`writeonly image2D`).
	[[nodiscard]] bool WritesWithoutFormat(vk::Format format) const {
		// (asked for every picture, by several threads, about a handful of formats: remembered without a lock)
		const auto asks = [&] {
			vk::FormatProperties3 all {};
			vk::FormatProperties2 properties {.pNext = &all};
			physical_device.getFormatProperties2(format, &properties);
			constexpr auto need = vk::FormatFeatureFlagBits2::eStorageImage | vk::FormatFeatureFlagBits2::eStorageWriteWithoutFormat;
			return (all.optimalTilingFeatures & need) == need;
		};
		const uint64_t known = (uint64_t {static_cast<uint32_t>(format)} + 1) << 1u;
		for (auto& one: m_writes_without_format) {
			uint64_t had = one.load(std::memory_order_relaxed);
			if (had == 0) {
				const uint64_t now = known | (asks() ? 1u : 0u);
				if (one.compare_exchange_strong(had, now, std::memory_order_relaxed)) had = now;
			}
			if ((had & ~uint64_t {1}) == known) return (had & 1u) != 0;
		}
		return asks();
	}

	[[nodiscard]] vk::Result GetImageFormatProperties(vk::Format format, vk::ImageType type,
	                                                  vk::ImageTiling            tiling,
	                                                  vk::ImageUsageFlags        usage,
	                                                  vk::ImageCreateFlags       flags,
	                                                  vk::ImageFormatProperties* properties) const {
		using Key = std::tuple<vk::Format, vk::ImageType, vk::ImageTiling, vk::ImageUsageFlags,
		                       vk::ImageCreateFlags>;
		std::scoped_lock lock(m_image_format_properties_mutex);
		auto [it, inserted] =
		    m_image_format_properties.try_emplace(Key {format, type, tiling, usage, flags});
		if (inserted) {
			it->second.first = physical_device.getImageFormatProperties(format, type, tiling, usage,
			                                                            flags, &it->second.second);
		}
		if (properties != nullptr) {
			*properties = it->second.second;
		}
		return it->second.first;
	}

	[[nodiscard]] vk::DeviceSize StorageMinAlignment() const {
		const auto alignment = physical_device_properties.limits.minStorageBufferOffsetAlignment;
		return alignment != 0 ? alignment : 1;
	}

	[[nodiscard]] bool CreateAllocator();
	void               DestroyAllocator();
	void               LogMemoryBudget() const;
	[[nodiscard]] bool CanReportMemoryUsage() const noexcept { return memory_budget_ext_enabled; }
	[[nodiscard]] uint64_t GetDeviceMemoryUsage() const;
	[[nodiscard]] uint64_t GetTotalMemoryBudget() const;

	struct HeapUsage {
		uint64_t usage        = 0; // Whole process, as reported by VK_EXT_memory_budget.
		uint64_t budget       = 0;
		uint32_t allocations  = 0;
		bool     device_local = false;
	};
	[[nodiscard]] uint32_t GetHeapUsage(std::span<HeapUsage, VK_MAX_MEMORY_HEAPS> heaps) const;
	[[nodiscard]] bool     CreateImage(const vk::ImageCreateInfo& info, VulkanImage& image);
	void                   DeleteImage(VulkanImage& image);

	uint32_t screen_width  = 0;
	uint32_t screen_height = 0;

private:
	mutable std::mutex                                 m_format_properties_mutex;
	mutable std::map<vk::Format, vk::FormatProperties> m_format_properties;
	mutable std::array<std::atomic<uint64_t>, 16>      m_writes_without_format {}; // 0: free; else the format + 1, and the lowest bit is the answer
	mutable std::mutex                                 m_image_format_properties_mutex;
	mutable std::map<std::tuple<vk::Format, vk::ImageType, vk::ImageTiling, vk::ImageUsageFlags,
	                            vk::ImageCreateFlags>,
	                 std::pair<vk::Result, vk::ImageFormatProperties>>
	    m_image_format_properties;
};

struct VulkanImageState {
	vk::PipelineStageFlags2 pl_stage    = vk::PipelineStageFlagBits2::eAllCommands;
	vk::AccessFlags2        access_mask = vk::AccessFlagBits2::eNone;
	vk::ImageLayout         layout      = vk::ImageLayout::eUndefined;
};

struct VulkanImage {
	VulkanImage() = default;
	KYTY_CLASS_NO_COPY(VulkanImage);

	vk::Format                    format      = vk::Format::eUndefined;
	vk::ImageType                 image_type  = vk::ImageType::e2D;
	vk::Extent3D                  extent      = {1, 1, 1};
	uint32_t                      layers      = 1;
	uint32_t                      mip_levels  = 1;
	uint32_t                      samples     = 1;
	vk::ImageUsageFlags           usage       = {};
	vk::ImageCreateFlags          flags       = {};
	vk::Image                     image       = nullptr;
	VulkanImageState              state;
	std::vector<VulkanImageState> subresource_states;
	VmaAllocation                allocation = nullptr;
};



} // namespace Libs::Graphics

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICCONTEXT_H_ */
