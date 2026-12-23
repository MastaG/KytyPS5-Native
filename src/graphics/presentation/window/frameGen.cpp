#include "graphics/presentation/window/frameGen.h"

#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/picture/control/fallbackStore.h"

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER) && defined(__linux__)
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/window/fgMvCheck.spv.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_frameinterpolation.h>
#include <FidelityFX/host/ffx_opticalflow.h>

#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The FidelityFX Vulkan backend's few global Vulkan calls (3rdparty/fidelityfx/src/ffx_linux_compat.h), routed
// to the emulator's dispatcher: the emulator loads Vulkan at run time.
extern "C" {
void kyty_ffx_vkGetPhysicalDeviceFeatures(VkPhysicalDevice device, VkPhysicalDeviceFeatures* features) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceFeatures(device, features);
}
void kyty_ffx_vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* features) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceFeatures2(device, features);
}
void kyty_ffx_vkGetPhysicalDeviceProperties(VkPhysicalDevice device, VkPhysicalDeviceProperties* properties) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties(device, properties);
}
void kyty_ffx_vkGetPhysicalDeviceProperties2(VkPhysicalDevice device, VkPhysicalDeviceProperties2* properties) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties2(device, properties);
}
void kyty_ffx_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties* properties) {
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceMemoryProperties(device, properties);
}
VkResult kyty_ffx_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice device, const char* layer, uint32_t* count,
                                                       VkExtensionProperties* properties) {
	return VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateDeviceExtensionProperties(device, layer, count, properties);
}
PFN_vkVoidFunction kyty_ffx_vkGetDeviceProcAddr(VkDevice device, const char* name) {
	return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr(device, name);
}
}

namespace Libs::Graphics::FrameGen {

namespace {

bool g_made_frame = false; // (presenter thread) the generator in use has shown a generated frame

void Report(const char* format, ...) {
	char         line[512];
	std::va_list args;
	va_start(args, format);
	std::vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	std::fprintf(stderr, "[frame generation] %s", line);
	// A failure that turns FSR 3 frame generation off ("...; off"): the image pipeline's fallback (gaps.md G47: status
	// line, notice, plan file), not a log line only. The line above has the cause.
	std::string text(line);
	while (!text.empty() && text.back() == '\n') text.pop_back();
	if (text.size() > 5 && text.compare(text.size() - 5, 5, "; off") == 0) {
		Picture::Control::ReportFallback("framegen", NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()), "Off",
		                                 g_made_frame ? "it stopped by itself" : "it could not start");
	}
}

bool Supported(vk::Format f) {
	return f == vk::Format::eA2B10G10R10UnormPack32 || f == vk::Format::eR8G8B8A8Unorm || f == vk::Format::eB8G8R8A8Unorm;
}

// PQ frames: FSR works on linear light scaled to this peak (it converts PQ to linear, interpolates and back with
// the same factor, so the value sets only the range its luminance-based steps see). A typical HDR TV's peak.
constexpr float kHdrPeakNits = 1000.0f;

const auto g_fg_process_start = std::chrono::steady_clock::now(); // (KYTY_FRAMEGEN_DUMP_AT times count from here)

struct AlignedFree {
	void operator()(uint8_t* p) const { std::free(p); }
};

// A Kyty-owned image FidelityFX reads, with its layout tracked here.
struct OwnedImage {
	VulkanImage      image;
	vk::ImageLayout  layout = vk::ImageLayout::eUndefined;
	VkImageCreateInfo info {};
};

void Barrier(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to, vk::PipelineStageFlags2 src_stage,
             vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
	vk::ImageMemoryBarrier2 b {};
	b.srcStageMask        = src_stage;
	b.srcAccessMask       = src_access;
	b.dstStageMask        = dst_stage;
	b.dstAccessMask       = dst_access;
	b.oldLayout           = from;
	b.newLayout           = to;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image               = image;
	b.subresourceRange    = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo d {};
	d.imageMemoryBarrierCount = 1;
	d.pImageMemoryBarriers    = &b;
	command.pipelineBarrier2(d);
}

FfxResource ToResource(vk::Image image, const VkImageCreateInfo& info, const wchar_t* name, bool written, bool static_view = false) {
	auto description =
	    ffxGetImageResourceDescriptionVK(static_cast<VkImage>(image), info, written ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY);
	if (static_view) description.flags = static_cast<FfxResourceFlags>(description.flags | KYTY_FFX_RESOURCE_FLAG_STATIC_VIEW);
	return ffxGetResourceVK(static_cast<VkImage>(image), description, name,
	                        written ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
}
VkImageCreateInfo InfoOf(vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage) {
	VkImageCreateInfo info {};
	info.sType       = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType   = VK_IMAGE_TYPE_2D;
	info.format      = static_cast<VkFormat>(format);
	info.extent      = {extent.width, extent.height, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = VK_SAMPLE_COUNT_1_BIT;
	info.tiling      = VK_IMAGE_TILING_OPTIMAL;
	info.usage       = static_cast<VkImageUsageFlags>(usage);
	return info;
}

} // namespace

bool Enabled() {
	return NativeUpscaler::FrameGen() != NativeUpscaler::FrameGenMode::Off;
}

bool Dynamic() {
	const auto m = NativeUpscaler::FrameGen();
	return m == NativeUpscaler::FrameGenMode::Fsr3Dynamic || m == NativeUpscaler::FrameGenMode::MakoDynamic;
}

bool Mako() {
	return NativeUpscaler::IsMako(NativeUpscaler::FrameGen());
}

bool Active() {
	static std::chrono::steady_clock::time_point checked {};
	if (!Enabled()) {
		return false;
	}
	// Every 250 ms (presenter thread): free RAM, which is the GPU's too on this machine.
	const auto now = std::chrono::steady_clock::now();
	if (now - checked >= std::chrono::milliseconds(250)) {
		checked = now;
		return NativeUpscaler::FgMemoryTick();
	}
	return NativeUpscaler::FrameGenActive();
}

struct Generator::Impl {
	explicit Impl(GraphicContext& graphics): g(graphics) { g_made_frame = false; }
	~Impl() { Destroy(true); }

	GraphicContext& g;

	// FidelityFX: a backend over three effect contexts (optical flow, frame interpolation, shared resources).
	VkDeviceContext                          device_context {};
	std::unique_ptr<uint8_t, AlignedFree>    scratch;
	FfxInterface                             backend {};
	alignas(64) FfxOpticalflowContext        optical_flow {};
	alignas(64) FfxFrameInterpolationContext interpolation {};
	uint32_t                                 shared = 0;
	FfxResourceInternal                      flow_vectors {}, scene_change {}, dilated_depth {}, dilated_motion {}, previous_depth {};
	bool                                     created = false, failed = false;
	int                                      told_format = -1; // (C4: the format and size last reported)
	uint32_t                                 told_w = 0, told_h = 0;
	vk::Extent2D                             display {}, max_render {};
	vk::Format                               format = vk::Format::eUndefined;
	bool                                     linear_source = false;
	bool                                     hdr_wanted    = false; // SetHdr selects the next input's encoding.
	bool                                     hdr           = false; // Encoding of the current contexts.

	FfxBackbufferTransferFunction TransferFunction() const {
		if (hdr) return FFX_BACKBUFFER_TRANSFER_FUNCTION_PQ;
		return linear_source ? FFX_BACKBUFFER_TRANSFER_FUNCTION_SCRGB : FFX_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
	}

	float MaxLuminance() const {
		if (hdr) return kHdrPeakNits;
		// FidelityFX divides scRGB by (max - min) / 80. A 0..80 range preserves normalized linear SDR.
		return linear_source ? 80.0f : 1.0f;
	}

	// The guide buffer (imported DMA-BUF) and Kyty's own images FidelityFX reads.
	vk::Buffer       buffer       = nullptr;
	vk::DeviceMemory memory       = nullptr;
	uint64_t         buffer_gen   = 0;
	OwnedImage       depth, motion, flow_color;
	vk::Extent2D     flow_extent {}; // optical flow's grid (1/2 or 1/4 of the frame), with or without flow_color
	// The frame without its UI (NativeUpscaler FgFrame::hudless; titles whose profile names their UI composite): FSR's
	// currentBackBuffer_HUDLess, optical flow's and the vector check's source. Display format A2B10G10R10 only.
	OwnedImage       hudless_images[2], hudless_full;
	unsigned         hudless_index = 0;
	OwnedImage& Hudless() { return hudless_images[hudless_index]; }
	OwnedImage& PreviousHudless() { return hudless_images[hudless_index ^ 1u]; }
	OwnedImage       working_current, working_previous, working_output;
	bool             hudless_previous_valid = false;
	bool             hudless_valid = false;

	// Motion-vector check (fgMvCheck.comp; KYTY_FRAMEGEN_MV_CHECK=0 turns it off): the real frames at guide size
	// (ping-pong by frame), the verdicts, the pipeline and a descriptor set per parity.
	OwnedImage              mvc_small[2], mvc_mask, mvc_corr;
	vk::ImageView           mvc_small_view[2] {}, mvc_mask_view {}, mvc_motion_view {}, mvc_depth_view {}, mvc_corr_view {};
	vk::Sampler             mvc_sampler {};
	vk::ShaderModule        mvc_module {};
	vk::DescriptorSetLayout mvc_set_layout {};
	vk::PipelineLayout      mvc_layout {};
	vk::Pipeline            mvc_pipeline {};
	vk::DescriptorPool      mvc_pool {};
	vk::DescriptorSet       mvc_set[2] {};
	uint64_t                mvc_seq[2] {};
	int                     mvc_parity = 0;
	bool                    mvc_ready  = false;
	struct MvcPush {
		float    mv_scale[2];
		int32_t  size[2];
		float    min_px, ratio, floor_err, k_zero, frac, depth_tol;
		int32_t  prev_valid, pass;
		float    refine_floor, refine_ratio, refine_cost;
		int32_t  refine_range;
		float    con_min, k_mv, refine_k, refine_max;
	};

	NativeUpscaler::FgFrame             frame {};
	uint64_t                            last_seq = 0, frame_id = 0;

	// Fallbacks to the current frame (FfxFrameInterpolationDispatchDescription::kytyLocal).
	static void SetLocal(FfxFrameInterpolationDispatchDescription& d) {
		static const bool edge = [] { // KYTY_FRAMEGEN_EDGE=0: off
			const char* e = std::getenv("KYTY_FRAMEGEN_EDGE");
			return e == nullptr || e[0] != '0';
		}();
		// KYTY_FRAMEGEN_LOCAL=strength,lo,hi (default 1,0.10,0.30; strength 0 = off; relative luma)
		static const auto local = [] {
			std::array<float, 3> r {1.0f, 0.10f, 0.30f};
			if (const char* e = std::getenv("KYTY_FRAMEGEN_LOCAL"); e != nullptr && *e != '\0') {
				float s = 0, lo = r[1], hi = r[2];
				std::sscanf(e, "%f,%f,%f", &s, &lo, &hi);
				r[0] = std::clamp(s, 0.0f, 1.0f);
				if (lo >= 0.0f && hi > lo) {
					r[1] = lo;
					r[2] = hi;
				}
			}
			return r;
		}();
		for (size_t i = 0; i < local.size(); i++) d.kytyLocal[i] = local[i];
		if (edge) d.kytyLocal[0] += 2.0f;
		static const auto on = [](const char* name) { // default on; =0: off
			const char* e = std::getenv(name);
			return e == nullptr || e[0] != '0';
		};
		static const bool occluder = on("KYTY_FRAMEGEN_PG"); // the edge of a still occluder over fast ground
		if (occluder) d.kytyLocal[0] += 4.0f;
		static const bool steady = on("KYTY_FRAMEGEN_STEADY"); // the steadier local mask
		if (steady) d.kytyLocal[0] += 8.0f;
	}
	bool                                reset = true;
	// Dynamic mode: the pair's id (FSR's frameID for every frame generated between the same two) and whether the
	// next generation primes the history.
	uint64_t                            pair_id = 0;
	bool                                fi_reset_pending = true;
	int                                 pending_set = -1;
	std::deque<std::pair<uint64_t, int>> held; // (tick, set) the presenter's submissions still read

	void WaitIdle() {
		Common::LockGuard lock(g.queue_mutex);
		(void)g.queue.waitIdle();
	}

	void DestroyContexts() {
		if (!created) return;
		auto& b = backend;
		for (auto* r: {&flow_vectors, &scene_change, &dilated_depth, &dilated_motion, &previous_depth}) {
			if (r->internalIndex) b.fpDestroyResource(&b, *r, shared);
			*r = {};
		}
		b.fpDestroyBackendContext(&b, shared);
		ffxFrameInterpolationContextDestroy(&interpolation);
		ffxOpticalflowContextDestroy(&optical_flow);
		created = false;
	}
	void DestroyImage(OwnedImage& i) {
		if (i.image.image != nullptr) g.DeleteImage(i.image);
		i.layout = vk::ImageLayout::eUndefined;
	}
	void Destroy(bool all) {
		if (created || depth.image.image != nullptr || (all && (buffer || working_current.image.image != nullptr ||
		    working_previous.image.image != nullptr || working_output.image.image != nullptr))) {
			WaitIdle();
		}
		DestroyContexts();
		MvCheckDestroy();
		DestroyImage(Hudless());
		DestroyImage(PreviousHudless());
		DestroyImage(hudless_full);
		hudless_previous_valid = false;
		hudless_valid = false;
		DestroyImage(depth);
		DestroyImage(motion);
		DestroyImage(flow_color);
		flow_extent = {};
		if (all) {
			DestroyImage(working_current);
			DestroyImage(working_previous);
			DestroyImage(working_output);
			if (buffer) g.device.destroyBuffer(buffer);
			if (memory) g.device.freeMemory(memory);
			buffer = nullptr;
			memory = nullptr;
			for (auto& h: held) NativeUpscaler::FgRelease(h.second);
			held.clear();
			if (pending_set >= 0) NativeUpscaler::FgRelease(pending_set);
			pending_set = -1;
			DumpFree();
		}
	}

	// The native side's guide buffer as a transfer source (same import as BufferCache's native sources).
	bool EnsureBuffer() {
		uint64_t size = 0, generation = 0;
		const int fd = NativeUpscaler::FgBufferFd(&size, &generation);
		if (fd < 0) return false;
		if (buffer && generation == buffer_gen) {
			::close(fd);
			return true;
		}
		if (!g.dma_buf_import_enabled) {
			::close(fd);
			Report("the Vulkan device cannot import DMA-BUFs; off\n");
			failed = true;
			return false;
		}
		if (buffer) {
			WaitIdle();
			g.device.destroyBuffer(buffer);
			g.device.freeMemory(memory);
			buffer = nullptr;
			memory = nullptr;
		}
		vk::ExternalMemoryBufferCreateInfo external {};
		external.handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		vk::BufferCreateInfo info {};
		info.pNext         = &external;
		info.size          = size;
		info.usage         = vk::BufferUsageFlagBits::eTransferSrc;
		info.sharingMode   = vk::SharingMode::eExclusive;
		const auto created_buffer = g.device.createBuffer(info);
		if (created_buffer.result != vk::Result::eSuccess) {
			::close(fd);
			return false;
		}
		const auto requirements = g.device.getBufferMemoryRequirements(created_buffer.value);
		const auto properties   = g.device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, fd);
		const uint32_t types =
		    properties.result == vk::Result::eSuccess ? properties.value.memoryTypeBits & requirements.memoryTypeBits : 0u;
		if (types == 0) {
			::close(fd);
			g.device.destroyBuffer(created_buffer.value);
			Report("guide buffer: no importable memory type; off\n");
			failed = true;
			return false;
		}
		vk::ImportMemoryFdInfoKHR import {};
		import.handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT;
		import.fd         = fd; // the import owns it from here
		vk::MemoryAllocateInfo allocate {};
		allocate.pNext           = &import;
		allocate.allocationSize  = requirements.size;
		allocate.memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(types));
		const auto allocated     = g.device.allocateMemory(allocate);
		if (allocated.result != vk::Result::eSuccess) {
			::close(fd);
			g.device.destroyBuffer(created_buffer.value);
			return false;
		}
		if (g.device.bindBufferMemory(created_buffer.value, allocated.value, 0) != vk::Result::eSuccess) {
			g.device.freeMemory(allocated.value);
			g.device.destroyBuffer(created_buffer.value);
			return false;
		}
		buffer     = created_buffer.value;
		memory     = allocated.value;
		buffer_gen = generation;
		Report("guide buffer imported: %llu MiB\n", static_cast<unsigned long long>(size >> 20u));
		return true;
	}

	bool MakeImage(OwnedImage& i, vk::Format f, vk::Extent2D e, vk::ImageUsageFlags usage) {
		vk::ImageCreateInfo create {};
		create.sType         = vk::StructureType::eImageCreateInfo;
		create.imageType     = vk::ImageType::e2D;
		create.extent        = vk::Extent3D {e.width, e.height, 1};
		create.mipLevels     = 1;
		create.arrayLayers   = 1;
		create.format        = f;
		create.tiling        = vk::ImageTiling::eOptimal;
		create.initialLayout = vk::ImageLayout::eUndefined;
		create.usage         = usage;
		create.sharingMode   = vk::SharingMode::eExclusive;
		create.samples       = vk::SampleCountFlagBits::e1;
		if (!g.CreateImage(create, i.image)) return false;
		i.layout = vk::ImageLayout::eUndefined;
		i.info   = InfoOf(f, e, usage);
		return true;
	}

	static bool MvCheckWanted() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_FRAMEGEN_MV_CHECK");
			return v == nullptr || v[0] != '0';
		}();
		return on;
	}
	// KYTY_FRAMEGEN_MV_CHECK_CHAIN=1 (dmorazasanchez, 4ef35f53): the vector check's guide-size copy of the frame
	// (mvc_small) is scaled from optical flow's copy (flow_color, 1/2 or 1/4 size, made from the same source just
	// before) instead of from the full frame, when flow_color is at least the guides' size: a quarter of the reads at
	// the usual divisor 2. Not bit-identical: two linear steps instead of one. flow_color then also gets TRANSFER_SRC
	// usage. Unset: one step from the frame, flow_color's usage as before. Read once.
	static bool MvcChainWanted() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_FRAMEGEN_MV_CHECK_CHAIN");
			return v != nullptr && v[0] == '1';
		}();
		return on;
	}
	// KYTY_FRAMEGEN_FLOW_DIRECT (dmorazasanchez, a49d9386c), on by default: in fixed 2x, optical flow samples its source itself (the
	// HUD-less frame, else the real one, both SHADER_READ_ONLY by then) at its own grid with the linear sampler, instead of
	// reading flow_color, a 1/2- or 1/4-size copy blitted from that source every frame: one blit, its barriers and the
	// image (8 MiB at 4K) less. The same filter as the blit (bilinear at each grid texel's centre), without the copy's
	// 10- or 8-bit rounding. Not with KYTY_FRAMEGEN_MV_CHECK_CHAIN (the vector check's copy is scaled from flow_color).
	// The dynamic cadence keeps flow_color (its real frame is a transfer source while optical flow runs there); the image
	// is then made at its first use. KYTY_FRAMEGEN_FLOW_DIRECT=0: flow_color as before. Read once.
	static bool FlowDirect() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_FRAMEGEN_FLOW_DIRECT");
			return v == nullptr || v[0] != '0';
		}();
		return on && !MvcChainWanted();
	}
	// flow_color at flow_extent, made if it is not there (KYTY_FRAMEGEN_FLOW_DIRECT: the dynamic cadence's first frame).
	bool FlowColor(vk::Format f) {
		if (flow_color.image.image != nullptr) return true;
		const auto read = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		return MakeImage(flow_color, f, flow_extent, MvcChainWanted() ? read | vk::ImageUsageFlagBits::eTransferSrc : read);
	}
	vk::ImageView MakeView(vk::Image image, vk::Format f) {
		vk::ImageViewCreateInfo info {};
		info.image            = image;
		info.viewType         = vk::ImageViewType::e2D;
		info.format           = f;
		info.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		const auto r          = g.device.createImageView(info);
		return r.result == vk::Result::eSuccess ? r.value : vk::ImageView {};
	}
	void MvCheckDestroy() {
		auto& d = g.device;
		for (auto* v: {&mvc_small_view[0], &mvc_small_view[1], &mvc_mask_view, &mvc_motion_view, &mvc_depth_view, &mvc_corr_view}) {
			if (*v) d.destroyImageView(*v);
			*v = nullptr;
		}
		if (mvc_pool) d.destroyDescriptorPool(mvc_pool);
		if (mvc_pipeline) d.destroyPipeline(mvc_pipeline);
		if (mvc_layout) d.destroyPipelineLayout(mvc_layout);
		if (mvc_set_layout) d.destroyDescriptorSetLayout(mvc_set_layout);
		if (mvc_module) d.destroyShaderModule(mvc_module);
		if (mvc_sampler) d.destroySampler(mvc_sampler);
		mvc_pool       = nullptr;
		mvc_set[0]     = nullptr;
		mvc_set[1]     = nullptr;
		mvc_pipeline   = nullptr;
		mvc_layout     = nullptr;
		mvc_set_layout = nullptr;
		mvc_module     = nullptr;
		mvc_sampler    = nullptr;
		DestroyImage(mvc_small[0]);
		DestroyImage(mvc_small[1]);
		DestroyImage(mvc_mask);
		DestroyImage(mvc_corr);
		mvc_seq[0] = mvc_seq[1] = 0;
		mvc_ready             = false;
	}
	// After depth and motion exist (motion with storage usage), for real frames of `real_format`.
	bool MvCheckCreate(vk::Format real_format, vk::Extent2D cap) {
		const auto small_usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		if (!MakeImage(mvc_small[0], real_format, cap, small_usage) || !MakeImage(mvc_small[1], real_format, cap, small_usage) ||
		    !MakeImage(mvc_mask, vk::Format::eR8Unorm, cap, vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled) ||
		    !MakeImage(mvc_corr, vk::Format::eR16G16Sfloat, cap, vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled)) {
			return false;
		}
		mvc_small_view[0] = MakeView(mvc_small[0].image.image, real_format);
		mvc_small_view[1] = MakeView(mvc_small[1].image.image, real_format);
		mvc_mask_view     = MakeView(mvc_mask.image.image, vk::Format::eR8Unorm);
		mvc_motion_view   = MakeView(motion.image.image, vk::Format::eR16G16Sfloat);
		mvc_depth_view    = MakeView(depth.image.image, vk::Format::eR32Sfloat);
		mvc_corr_view     = MakeView(mvc_corr.image.image, vk::Format::eR16G16Sfloat);
		if (!mvc_small_view[0] || !mvc_small_view[1] || !mvc_mask_view || !mvc_motion_view || !mvc_depth_view || !mvc_corr_view) {
			return false;
		}
		vk::SamplerCreateInfo si {};
		si.magFilter    = vk::Filter::eNearest;
		si.minFilter    = vk::Filter::eNearest;
		si.addressModeU = vk::SamplerAddressMode::eClampToEdge;
		si.addressModeV = vk::SamplerAddressMode::eClampToEdge;
		si.addressModeW = vk::SamplerAddressMode::eClampToEdge;
		const auto sampler = g.device.createSampler(si);
		if (sampler.result != vk::Result::eSuccess) return false;
		mvc_sampler = sampler.value;
		vk::ShaderModuleCreateInfo mi {};
		mi.codeSize       = sizeof(kFgMvCheckSpv);
		mi.pCode          = kFgMvCheckSpv;
		const auto module = g.device.createShaderModule(mi);
		if (module.result != vk::Result::eSuccess) return false;
		mvc_module = module.value;
		// 0-4 and 7 sampled (current, previous, motion, mask, depth, offsets); 5, 6 and 8 written (motion, mask, offsets).
		std::array<vk::DescriptorSetLayoutBinding, 9> bindings {};
		for (uint32_t i = 0; i < bindings.size(); i++) {
			bindings[i].binding         = i;
			bindings[i].descriptorType  = (i < 5 || i == 7) ? vk::DescriptorType::eCombinedImageSampler : vk::DescriptorType::eStorageImage;
			bindings[i].descriptorCount = 1;
			bindings[i].stageFlags      = vk::ShaderStageFlagBits::eCompute;
		}
		vk::DescriptorSetLayoutCreateInfo li {};
		li.bindingCount = static_cast<uint32_t>(bindings.size());
		li.pBindings    = bindings.data();
		const auto set_layout = g.device.createDescriptorSetLayout(li);
		if (set_layout.result != vk::Result::eSuccess) return false;
		mvc_set_layout = set_layout.value;
		vk::PushConstantRange pr {};
		pr.stageFlags = vk::ShaderStageFlagBits::eCompute;
		pr.size       = sizeof(MvcPush);
		vk::PipelineLayoutCreateInfo pli {};
		pli.setLayoutCount         = 1;
		pli.pSetLayouts            = &mvc_set_layout;
		pli.pushConstantRangeCount = 1;
		pli.pPushConstantRanges    = &pr;
		const auto layout = g.device.createPipelineLayout(pli);
		if (layout.result != vk::Result::eSuccess) return false;
		mvc_layout = layout.value;
		vk::ComputePipelineCreateInfo ci {};
		ci.stage.stage  = vk::ShaderStageFlagBits::eCompute;
		ci.stage.module = mvc_module;
		ci.stage.pName  = "main";
		ci.layout       = mvc_layout;
		if (g.device.createComputePipelines(nullptr, 1, &ci, nullptr, &mvc_pipeline) != vk::Result::eSuccess) return false;
		const std::array<vk::DescriptorPoolSize, 2> sizes {vk::DescriptorPoolSize {vk::DescriptorType::eCombinedImageSampler, 12},
		                                                   vk::DescriptorPoolSize {vk::DescriptorType::eStorageImage, 6}};
		vk::DescriptorPoolCreateInfo pi {};
		pi.maxSets       = 2;
		pi.poolSizeCount = static_cast<uint32_t>(sizes.size());
		pi.pPoolSizes    = sizes.data();
		const auto pool  = g.device.createDescriptorPool(pi);
		if (pool.result != vk::Result::eSuccess) return false;
		mvc_pool = pool.value;
		const std::array<vk::DescriptorSetLayout, 2> layouts {mvc_set_layout, mvc_set_layout};
		vk::DescriptorSetAllocateInfo ai {};
		ai.descriptorPool     = mvc_pool;
		ai.descriptorSetCount = 2;
		ai.pSetLayouts        = layouts.data();
		if (g.device.allocateDescriptorSets(&ai, mvc_set) != vk::Result::eSuccess) return false;
		for (int k = 0; k < 2; k++) {
			const std::array<vk::DescriptorImageInfo, 9> images {
			    vk::DescriptorImageInfo {mvc_sampler, mvc_small_view[k], vk::ImageLayout::eShaderReadOnlyOptimal},
			    vk::DescriptorImageInfo {mvc_sampler, mvc_small_view[1 - k], vk::ImageLayout::eShaderReadOnlyOptimal},
			    vk::DescriptorImageInfo {mvc_sampler, mvc_motion_view, vk::ImageLayout::eGeneral},
			    vk::DescriptorImageInfo {mvc_sampler, mvc_mask_view, vk::ImageLayout::eGeneral},
			    vk::DescriptorImageInfo {mvc_sampler, mvc_depth_view, vk::ImageLayout::eShaderReadOnlyOptimal},
			    vk::DescriptorImageInfo {nullptr, mvc_motion_view, vk::ImageLayout::eGeneral},
			    vk::DescriptorImageInfo {nullptr, mvc_mask_view, vk::ImageLayout::eGeneral},
			    vk::DescriptorImageInfo {mvc_sampler, mvc_corr_view, vk::ImageLayout::eGeneral},
			    vk::DescriptorImageInfo {nullptr, mvc_corr_view, vk::ImageLayout::eGeneral}};
			std::array<vk::WriteDescriptorSet, 9> writes {};
			for (uint32_t i = 0; i < writes.size(); i++) {
				writes[i].dstSet          = mvc_set[k];
				writes[i].dstBinding      = i;
				writes[i].descriptorCount = 1;
				writes[i].descriptorType  = bindings[i].descriptorType;
				writes[i].pImageInfo      = &images[i];
			}
			g.device.updateDescriptorSets(static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
		}
		mvc_ready = true;
		return true;
	}
	// In Begin, after the guides' copies: `real` in TRANSFER_SRC_OPTIMAL, depth and motion in SHADER_READ_ONLY_OPTIMAL
	// (left so). Zeroes the vectors the two real frames contradict (fgMvCheck.comp).
	void MvCheckRecord(vk::CommandBuffer command, const Target& real, const NativeUpscaler::FgFrame& f) {
		if (!mvc_ready) return;
		using S = vk::PipelineStageFlagBits2;
		using A = vk::AccessFlagBits2;
		using L = vk::ImageLayout;
		const int  k          = mvc_parity;
		const bool prev_valid = mvc_seq[1 - k] != 0 && mvc_seq[1 - k] + 1 == f.seq;
		// This real frame at guide size (linear filter), into this parity's image.
		Barrier(command, mvc_small[k].image.image, L::eUndefined, L::eTransferDstOptimal, S::eComputeShader, A::eShaderRead, S::eTransfer,
		        A::eTransferWrite);
		const vk::Extent2D flow_extent {flow_color.info.extent.width, flow_color.info.extent.height};
		if (MvcChainWanted() && flow_extent.width >= f.depth.width && flow_extent.height >= f.depth.height) {
			// From flow_color (Begin blitted it from this same source and left it SHADER_READ_ONLY for optical flow;
			// it goes back there).
			Barrier(command, flow_color.image.image, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, S::eTransfer | S::eComputeShader,
			        A::eTransferWrite, S::eTransfer, A::eTransferRead);
			Blit(command, flow_color.image.image, flow_extent, mvc_small[k].image.image, {f.depth.width, f.depth.height});
			Barrier(command, flow_color.image.image, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead,
			        S::eComputeShader, A::eShaderRead);
		} else {
			vk::ImageBlit blit {};
			blit.srcSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			blit.dstSubresource = blit.srcSubresource;
			blit.srcOffsets[1]  = vk::Offset3D {static_cast<int32_t>(real.extent.width), static_cast<int32_t>(real.extent.height), 1};
			blit.dstOffsets[1]  = vk::Offset3D {static_cast<int32_t>(f.depth.width), static_cast<int32_t>(f.depth.height), 1};
			command.blitImage(real.image, L::eTransferSrcOptimal, mvc_small[k].image.image, L::eTransferDstOptimal, 1, &blit, vk::Filter::eLinear);
		}
		Barrier(command, mvc_small[k].image.image, L::eTransferDstOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferWrite,
		        S::eComputeShader, A::eShaderRead);
		Barrier(command, motion.image.image, L::eShaderReadOnlyOptimal, L::eGeneral, S::eComputeShader, A::eShaderRead, S::eComputeShader,
		        A::eShaderRead | A::eShaderWrite);
		Barrier(command, mvc_mask.image.image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eShaderRead, S::eComputeShader,
		        A::eShaderWrite);
		Barrier(command, mvc_corr.image.image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eShaderRead, S::eComputeShader,
		        A::eShaderWrite);
		command.bindPipeline(vk::PipelineBindPoint::eCompute, mvc_pipeline);
		command.bindDescriptorSets(vk::PipelineBindPoint::eCompute, mvc_layout, 0, 1, &mvc_set[k], 0, nullptr);
		MvcPush pc {};
		pc.mv_scale[0] = f.mv_scale[0];
		pc.mv_scale[1] = f.mv_scale[1];
		pc.size[0]     = static_cast<int32_t>(f.depth.width);
		pc.size[1]     = static_cast<int32_t>(f.depth.height);
		// Tuned offline on Demon's Souls frame-generation dumps (fg_dump_view.py; fast pans with motion blur, a followed
		// character, slow walking): HUD and the followed character zeroed, ~0.2% of the background touched in fast pans.
		pc.min_px       = 1.5f; // guide pixels
		pc.ratio        = 0.2f;
		pc.floor_err    = 0.02f;
		pc.k_zero       = 0.3f;
		pc.frac         = 0.5f;
		pc.depth_tol    = 0.15f;
		pc.prev_valid   = prev_valid ? 1 : 0;
		pc.refine_floor = 0.01f;
		pc.refine_ratio = 0.35f;
		pc.refine_cost  = 0.001f;
		pc.refine_range = 6;
		pc.con_min      = 0.01f;
		pc.k_mv         = 0.8f;
		pc.refine_k     = 1.2f;
		pc.refine_max   = 24.0f;
		const uint32_t gx = (f.depth.width + 7u) / 8u, gy = (f.depth.height + 7u) / 8u;
		for (int32_t pass = 0; pass < 2; pass++) {
			pc.pass = pass;
			command.pushConstants(mvc_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(pc), &pc);
			command.dispatch(gx, gy, 1);
			if (pass == 0) {
				for (vk::Image i: {mvc_mask.image.image, mvc_corr.image.image}) {
					Barrier(command, i, L::eGeneral, L::eGeneral, S::eComputeShader, A::eShaderWrite, S::eComputeShader, A::eShaderRead);
				}
			}
		}
		Barrier(command, motion.image.image, L::eGeneral, L::eShaderReadOnlyOptimal, S::eComputeShader, A::eShaderWrite | A::eShaderRead,
		        S::eComputeShader, A::eShaderRead);
		mvc_seq[k] = f.seq;
		mvc_parity = 1 - k;
	}

#define KYTY_FG_CHECK(call)                                                                                  \
	do {                                                                                                     \
		if (const FfxErrorCode kyty_fg_error = (call); kyty_fg_error != FFX_OK) {                            \
			Report("%s failed (0x%x); off\n", #call, static_cast<unsigned>(kyty_fg_error));                 \
			failed = true;                                                                                   \
			return false;                                                                                    \
		}                                                                                                    \
	} while (false)

	// FidelityFX contexts and Kyty's images for this display size, format and render size.
	bool EnsureResources(const Target& real, vk::Extent2D render) {
		if (linear_source != real.linear) {
			linear_source = real.linear;
			reset = true;
			fi_reset_pending = true;
		}
		if (created && display == real.extent && format == real.format && hdr == hdr_wanted &&
		    render.width <= max_render.width && render.height <= max_render.height) {
			return true;
		}
		const vk::Extent2D cap = render;
		Destroy(false);
		const auto read = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
		static const uint32_t flow_divisor = [] {
			const char* v = std::getenv("KYTY_FRAMEGEN_OPTICAL_FLOW_DIVISOR");
			return v != nullptr && std::strcmp(v, "4") == 0 ? 4u : 2u;
		}();
		flow_extent = {std::max(real.extent.width / flow_divisor, 1u), std::max(real.extent.height / flow_divisor, 1u)};
		if (!MakeImage(depth, vk::Format::eR32Sfloat, cap, read) ||
		    !MakeImage(motion, vk::Format::eR16G16Sfloat, cap, read | vk::ImageUsageFlagBits::eStorage) ||
		    (!FlowDirect() && !FlowColor(real.format))) {
			Report("image allocation failed; off\n");
			failed = true;
			return false;
		}
		if (!scratch) {
			device_context.vkDevice         = static_cast<VkDevice>(g.device);
			device_context.vkPhysicalDevice = static_cast<VkPhysicalDevice>(g.physical_device);
			device_context.vkDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
			const size_t size = (ffxGetScratchMemorySizeVK(device_context.vkPhysicalDevice, 3) + 63u) & ~size_t {63};
			scratch.reset(static_cast<uint8_t*>(std::aligned_alloc(64, size)));
			if (!scratch) {
				failed = true;
				return false;
			}
			std::memset(scratch.get(), 0, size);
			KYTY_FG_CHECK(ffxGetInterfaceVK(&backend, ffxGetDeviceVK(&device_context), scratch.get(), size, 3));
		}
		auto&                            b = backend;
		FfxOpticalflowContextDescription flow {};
		flow.backendInterface = b;
		flow.resolution       = {flow_extent.width, flow_extent.height};
		KYTY_FG_CHECK(ffxOpticalflowContextCreate(&optical_flow, &flow));
		FfxFrameInterpolationContextDescription description {};
		// The title's depth convention, from its profile (Yotei: inverted, finite; Demon's Souls: inverted, infinite).
		const uint32_t depth_flags = NativeUpscaler::FgDepthFlags();
		description.flags = ((depth_flags & 1u) != 0 ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INVERTED : 0u) |
		                    ((depth_flags & 2u) != 0 ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INFINITE : 0u) |
		                    (hdr_wanted ? FFX_FRAMEINTERPOLATION_ENABLE_HDR_COLOR_INPUT : 0u);
		description.maxRenderSize                     = {cap.width, cap.height};
		description.displaySize                       = {real.extent.width, real.extent.height};
		description.backBufferFormat                  = ffxGetSurfaceFormatVK(static_cast<VkFormat>(real.format));
		description.previousInterpolationSourceFormat = description.backBufferFormat;
		description.backendInterface                  = b;
		KYTY_FG_CHECK(ffxFrameInterpolationContextCreate(&interpolation, &description));
		KYTY_FG_CHECK(b.fpCreateBackendContext(&b, FFX_EFFECT_SHAREDRESOURCES, nullptr, &shared));
		FfxOpticalflowSharedResourceDescriptions flow_resources {};
		KYTY_FG_CHECK(ffxOpticalflowGetSharedResourceDescriptions(&optical_flow, &flow_resources));
		KYTY_FG_CHECK(b.fpCreateResource(&b, &flow_resources.opticalFlowVector, shared, &flow_vectors));
		KYTY_FG_CHECK(b.fpCreateResource(&b, &flow_resources.opticalFlowSCD, shared, &scene_change));
		FfxFrameInterpolationSharedResourceDescriptions resources {};
		KYTY_FG_CHECK(ffxFrameInterpolationGetSharedResourceDescriptions(&interpolation, &resources));
		KYTY_FG_CHECK(b.fpCreateResource(&b, &resources.dilatedDepth, shared, &dilated_depth));
		KYTY_FG_CHECK(b.fpCreateResource(&b, &resources.dilatedMotionVectors, shared, &dilated_motion));
		KYTY_FG_CHECK(b.fpCreateResource(&b, &resources.reconstructedPrevNearestDepth, shared, &previous_depth));
		// Only for a profile that names its UI composite (NativeUpscaler::FgHasHudless): otherwise nothing can ever fill
		// the image (UploadHudless runs only for FgFrame::hudless_ok, which FgTake sets only from the guide buffer's
		// HUD-less slots, made only for such a profile), and PreviousHudless, made only beside it, is not made either.
		// 2 x output size x 4 bytes: about 63 MiB at 4K output, 16 MiB at 1080p.
		if (NativeUpscaler::FgHasHudless() &&
		    (real.format == vk::Format::eA2B10G10R10UnormPack32 || real.format == vk::Format::eR8G8B8A8Unorm) &&
		    !MakeImage(Hudless(), real.format, real.extent,
		               vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled)) {
			Report("HUD-less image unavailable\n");
			DestroyImage(Hudless());
		}
		if (Hudless().image.image != nullptr && !MakeImage(PreviousHudless(), real.format, real.extent,
		    vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled)) DestroyImage(PreviousHudless());
		if (MvCheckWanted() && !MvCheckCreate(real.format, cap)) {
			Report("motion-vector check unavailable (its resources could not be created)\n");
			MvCheckDestroy();
		}
		created    = true;
		Picture::Control::ClearFallback("framegen"); // (a picture format it did not take, or an earlier failure: it works now)
		display    = real.extent;
		format     = real.format;
		hdr        = hdr_wanted;
		max_render = cap;
		reset      = true;
		Report("FSR 3.1 frame interpolation %ux%u, depth and motion up to %ux%u, optical flow %ux%u (FidelityFX SDK 1.1.4)\n",
		       display.width, display.height, cap.width, cap.height, flow_extent.width, flow_extent.height);
		return true;
	}

	bool Begin(vk::CommandBuffer command, const Target& real) {
		if (failed) return false;
		if (!Supported(real.format) || real.extent.width < 64 || real.extent.height < 64) {
			// (inventory C4: every frame, silently) once per format and size; the frames show without generated ones
			if (static_cast<int>(real.format) != told_format || real.extent.width != told_w || real.extent.height != told_h) {
				told_format = static_cast<int>(real.format), told_w = real.extent.width, told_h = real.extent.height;
				Report("frames not taken: format %s, %ux%u\n", vk::to_string(real.format).c_str(), real.extent.width, real.extent.height);
				Picture::Control::ReportFallback("framegen", NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()), "Off",
				                                 "it can't use this game's picture format");
			}
			return false;
		}

		NativeUpscaler::FgFrame f {};
		if (!NativeUpscaler::FgTake(last_seq, &f, real.guides)) {
			reset = true; // a flip without this frame's guides: the history no longer follows the frames
			return false;
		}
		if (f.seq != last_seq + 1 || f.reset) reset = true;
		last_seq = f.seq;
		frame    = f;
		// The interpolator and its images are sized once, for the largest plane any frame can have (<= 720 lines).
		const vk::Extent2D render {std::max(f.capacity_w, f.depth.width), std::max(f.capacity_h, f.depth.height)};
		if (!EnsureBuffer() || !EnsureResources(real, render) || f.depth.width != f.motion.width ||
		    f.depth.height != f.motion.height || !std::isfinite(f.fov_y) || f.fov_y <= 0.0f || f.frame_ms <= 0.0f) {
			NativeUpscaler::FgRelease(f.set);
			reset = true;
			return false;
		}
		pending_set = f.set;
		if (WorkingHeight() != 0 && f.output_h > real.extent.height) {
			CopyInputs(command, real, f, !FlowDirect());
			return true;
		}

		// The native GPU wrote the guides through its own mappings; its EOP passed before this flip.
		vk::BufferMemoryBarrier2 bb {};
		bb.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
		bb.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
		bb.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
		bb.dstAccessMask       = vk::AccessFlagBits2::eTransferRead;
		bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.buffer              = buffer;
		bb.offset              = 0;
		bb.size                = VK_WHOLE_SIZE;
		vk::DependencyInfo dep {};
		dep.bufferMemoryBarrierCount = 1;
		dep.pBufferMemoryBarriers    = &bb;
		command.pipelineBarrier2(dep);
		const bool flow_copy = !FlowDirect(); // (KYTY_FRAMEGEN_FLOW_DIRECT: optical flow samples the frame itself in Record)
		for (auto* i: {&depth, &motion, &flow_color}) {
			if (i == &flow_color && !flow_copy) continue;
			Barrier(command, i->image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
			        vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead, vk::PipelineStageFlagBits2::eTransfer,
			        vk::AccessFlagBits2::eTransferWrite);
		}
		auto copy = [&](OwnedImage& dst, const NativeUpscaler::FgPlane& p) {
			vk::BufferImageCopy region {};
			region.bufferOffset      = p.offset;
			region.bufferRowLength   = p.pitch;
			region.bufferImageHeight = 0;
			region.imageSubresource  = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			region.imageOffset       = vk::Offset3D {0, 0, 0};
			region.imageExtent       = vk::Extent3D {p.width, p.height, 1};
			command.copyBufferToImage(buffer, dst.image.image, vk::ImageLayout::eTransferDstOptimal, 1, &region);
		};
		copy(depth, f.depth);
		copy(motion, f.motion);
		// The HUD-less frame (this frame's, saved at the title's UI composite) when there is one: what is interpolated.
		// A frame without one never reuses the previous frame's (it is in another layout and shows other pixels).
		hudless_valid = f.hudless_ok && UploadHudless(command, real.extent, f.hudless);
		const Target source = hudless_valid ? Target {Hudless().image.image, real.format, real.extent, real.usage, real.guides, real.linear} : real;
		if (flow_copy) {
			// Optical flow's half-size frame (linear filter: a 2x2 box at exactly half).
			vk::ImageBlit blit {};
			blit.srcSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			blit.dstSubresource = blit.srcSubresource;
			blit.srcOffsets[1]  = vk::Offset3D {static_cast<int32_t>(real.extent.width), static_cast<int32_t>(real.extent.height), 1};
			blit.dstOffsets[1]  = vk::Offset3D {static_cast<int32_t>(flow_color.info.extent.width), static_cast<int32_t>(flow_color.info.extent.height), 1};
			command.blitImage(source.image, vk::ImageLayout::eTransferSrcOptimal, flow_color.image.image, vk::ImageLayout::eTransferDstOptimal, 1,
			                  &blit, vk::Filter::eLinear);
		}
		for (auto* i: {&depth, &motion, &flow_color}) {
			if (i == &flow_color && !flow_copy) continue;
			Barrier(command, i->image.image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
			        vk::AccessFlagBits2::eShaderRead);
			i->layout = vk::ImageLayout::eShaderReadOnlyOptimal;
		}
		MvCheckRecord(command, source, f); // (the title's vectors against the image: see fgMvCheck.comp)
		if (hudless_valid) {
			Barrier(command, Hudless().image.image, vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead, vk::PipelineStageFlagBits2::eComputeShader,
			        vk::AccessFlagBits2::eShaderRead);
			Hudless().layout = vk::ImageLayout::eShaderReadOnlyOptimal;
		}
		return true;
	}

	// The HUD-less frame (the display after the title's composite, before its UI) into Hudless(): a direct copy when it
	// is the image's size, else a linear scale through hudless_full (frame generation at a working height). Leaves
	// Hudless() in TRANSFER_SRC_OPTIMAL, the optical flow's and the vector check's source.
	bool UploadHudless(vk::CommandBuffer command, vk::Extent2D extent, const NativeUpscaler::FgPlane& p) {
		hudless_valid = false;
		if (p.width == 0 || p.height == 0 || p.pitch < p.width || Hudless().image.image == nullptr) return false;
		using S = vk::PipelineStageFlagBits2; using A = vk::AccessFlagBits2; using L = vk::ImageLayout;
		vk::BufferImageCopy region {};
		region.bufferOffset      = p.offset;
		region.bufferRowLength   = p.pitch;
		region.bufferImageHeight = 0;
		region.imageSubresource  = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		region.imageExtent       = vk::Extent3D {p.width, p.height, 1};
		if (p.width == extent.width && p.height == extent.height) {
			Barrier(command, Hudless().image.image, Hudless().layout, L::eTransferDstOptimal, S::eAllCommands,
			        A::eMemoryRead | A::eMemoryWrite, S::eTransfer, A::eTransferWrite);
			command.copyBufferToImage(buffer, Hudless().image.image, L::eTransferDstOptimal, 1, &region);
		} else {
			if (!WorkingImage(hudless_full, static_cast<vk::Format>(Hudless().info.format), {p.width, p.height})) return false;
			Barrier(command, hudless_full.image.image, hudless_full.layout, L::eTransferDstOptimal, S::eAllCommands,
			        A::eMemoryRead | A::eMemoryWrite, S::eTransfer, A::eTransferWrite);
			command.copyBufferToImage(buffer, hudless_full.image.image, L::eTransferDstOptimal, 1, &region);
			Barrier(command, hudless_full.image.image, L::eTransferDstOptimal, L::eTransferSrcOptimal, S::eTransfer, A::eTransferWrite,
			        S::eTransfer, A::eTransferRead);
			Barrier(command, Hudless().image.image, Hudless().layout, L::eTransferDstOptimal, S::eAllCommands,
			        A::eMemoryRead | A::eMemoryWrite, S::eTransfer, A::eTransferWrite);
			Blit(command, hudless_full.image.image, {p.width, p.height}, Hudless().image.image, extent);
			Barrier(command, hudless_full.image.image, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead,
			        S::eAllCommands, A::eMemoryRead);
			hudless_full.layout = L::eShaderReadOnlyOptimal;
		}
		Barrier(command, Hudless().image.image, L::eTransferDstOptimal, L::eTransferSrcOptimal, S::eTransfer, A::eTransferWrite,
		        S::eTransfer, A::eTransferRead);
		Hudless().layout = L::eTransferSrcOptimal;
		hudless_valid    = true;
		return true;
	}

	static uint32_t WorkingHeight() {
		static const uint32_t h = [] { const char* v = std::getenv("KYTY_FRAMEGEN_WORKING_HEIGHT");
			const unsigned n = v ? static_cast<unsigned>(std::atoi(v)) : 0u;
			return n == 720 || n == 1080 || n == 1440 ? n : 0u; }();
		return h;
	}
	bool UsesWorking(const Target& real) const { return WorkingHeight() != 0 && real.extent.height > WorkingHeight(); }
	bool WorkingImage(OwnedImage& i, vk::Format f, vk::Extent2D e, bool storage = false) {
		if (i.image.image != nullptr && i.info.extent.width == e.width && i.info.extent.height == e.height && i.info.format == static_cast<VkFormat>(f)) return true;
		if (i.image.image != nullptr) { WaitIdle(); DestroyImage(i); }
		return MakeImage(i, f, e, vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst |
			vk::ImageUsageFlagBits::eSampled | (storage ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlags {}));
	}
	void Blit(vk::CommandBuffer command, vk::Image src, vk::Extent2D se, vk::Image dst, vk::Extent2D de) {
		vk::ImageBlit b {};
		b.srcSubresource = b.dstSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		b.srcOffsets[1] = vk::Offset3D {static_cast<int32_t>(se.width), static_cast<int32_t>(se.height), 1};
		b.dstOffsets[1] = vk::Offset3D {static_cast<int32_t>(de.width), static_cast<int32_t>(de.height), 1};
		command.blitImage(src, vk::ImageLayout::eTransferSrcOptimal, dst, vk::ImageLayout::eTransferDstOptimal, b, vk::Filter::eLinear);
	}
	bool Downsample(vk::CommandBuffer command, const Target& src, OwnedImage& dst, vk::ImageLayout source_layout,
	                vk::ImageLayout result_layout, Target* result) {
		const vk::Extent2D e {static_cast<uint32_t>(static_cast<uint64_t>(src.extent.width) * WorkingHeight() / src.extent.height), WorkingHeight()};
		if (!WorkingImage(dst, src.format, e)) return false;
		using S = vk::PipelineStageFlagBits2; using A = vk::AccessFlagBits2; using L = vk::ImageLayout;
		if (source_layout != L::eTransferSrcOptimal) Barrier(command, src.image, source_layout, L::eTransferSrcOptimal, S::eAllCommands, A::eMemoryRead | A::eMemoryWrite, S::eTransfer, A::eTransferRead);
		Barrier(command, dst.image.image, dst.layout, L::eTransferDstOptimal, S::eAllCommands, A::eMemoryRead | A::eMemoryWrite, S::eTransfer, A::eTransferWrite);
		Blit(command, src.image, src.extent, dst.image.image, e);
		Barrier(command, dst.image.image, L::eTransferDstOptimal, result_layout, S::eTransfer, A::eTransferWrite, S::eAllCommands, A::eMemoryRead);
		dst.layout = result_layout;
		if (source_layout != L::eTransferSrcOptimal) Barrier(command, src.image, L::eTransferSrcOptimal, source_layout, S::eTransfer, A::eTransferRead, S::eAllCommands, A::eMemoryRead);
		*result = {dst.image.image, src.format, e, dst.image.usage, src.guides, src.linear};
		return true;
	}

	// The guides into Kyty's images and the half-size copy of `real` (TRANSFER_SRC_OPTIMAL) for optical flow.
	bool WorkingRecord(vk::CommandBuffer command, const Target& real, const Target& output, bool fixed, float phase = 0.5f) {
	auto& i = *this;
	const vk::Extent2D e {i.working_current.info.extent.width, i.working_current.info.extent.height};
	if (!i.WorkingImage(i.working_output, output.format, e, true)) return false;
	using S = vk::PipelineStageFlagBits2; using A = vk::AccessFlagBits2; using L = vk::ImageLayout;
	Barrier(command, i.working_current.image.image, i.working_current.layout, L::eShaderReadOnlyOptimal,
	    S::eAllCommands, A::eMemoryRead | A::eMemoryWrite, S::eComputeShader, A::eShaderRead);
	i.working_current.layout = L::eShaderReadOnlyOptimal;
	Barrier(command, i.working_output.image.image, i.working_output.layout, L::eGeneral,
	    S::eAllCommands, A::eMemoryRead | A::eMemoryWrite, S::eComputeShader, A::eShaderWrite);
	const Target cur {i.working_current.image.image, real.format, e, i.working_current.image.usage, real.guides, real.linear};
	const Target out {i.working_output.image.image, output.format, e, i.working_output.image.usage};
	i.working_output.layout = L::eGeneral;
	if (!(fixed ? i.Record(command, cur, out) : i.Generate(command, cur, out, phase))) return false;
	Barrier(command, i.working_output.image.image, L::eGeneral, L::eTransferSrcOptimal, S::eComputeShader, A::eShaderWrite, S::eTransfer, A::eTransferRead);
	i.working_output.layout = L::eTransferSrcOptimal;
	Barrier(command, output.image, L::eGeneral, L::eTransferDstOptimal, S::eAllCommands, A::eMemoryRead | A::eMemoryWrite, S::eTransfer, A::eTransferWrite);
	i.Blit(command, i.working_output.image.image, e, output.image, output.extent);
	Barrier(command, output.image, L::eTransferDstOptimal, L::eGeneral, S::eTransfer, A::eTransferWrite, S::eAllCommands, A::eMemoryRead | A::eMemoryWrite);
	return true;
	}

	// flow_copy: optical flow's flow_color blitted from the frame (else optical flow samples the frame itself, FlowDirect).
	void CopyInputs(vk::CommandBuffer command, const Target& real, const NativeUpscaler::FgFrame& f, bool flow_copy) {
		vk::BufferMemoryBarrier2 bb {};
		bb.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
		bb.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
		bb.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
		bb.dstAccessMask       = vk::AccessFlagBits2::eTransferRead;
		bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.buffer              = buffer;
		bb.offset              = 0;
		bb.size                = VK_WHOLE_SIZE;
		vk::DependencyInfo dep {};
		dep.bufferMemoryBarrierCount = 1;
		dep.pBufferMemoryBarriers    = &bb;
		command.pipelineBarrier2(dep);
		for (auto* i: {&depth, &motion, &flow_color}) {
			if (i == &flow_color && !flow_copy) continue;
			Barrier(command, i->image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
			        vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead, vk::PipelineStageFlagBits2::eTransfer,
			        vk::AccessFlagBits2::eTransferWrite);
		}
		auto copy = [&](OwnedImage& dst, const NativeUpscaler::FgPlane& p) {
			vk::BufferImageCopy region {};
			region.bufferOffset      = p.offset;
			region.bufferRowLength   = p.pitch;
			region.bufferImageHeight = 0;
			region.imageSubresource  = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			region.imageOffset       = vk::Offset3D {0, 0, 0};
			region.imageExtent       = vk::Extent3D {p.width, p.height, 1};
			command.copyBufferToImage(buffer, dst.image.image, vk::ImageLayout::eTransferDstOptimal, 1, &region);
		};
		copy(depth, f.depth);
		copy(motion, f.motion);
		hudless_previous_valid = hudless_valid;
		hudless_index ^= 1u;
		hudless_valid = false;
		using S = vk::PipelineStageFlagBits2; using A = vk::AccessFlagBits2; using L = vk::ImageLayout;
		if (f.hudless_ok) UploadHudless(command, real.extent, f.hudless);
		if (flow_copy) {
			const Target source = hudless_valid ? Target {Hudless().image.image, real.format, real.extent, Hudless().image.usage, real.guides, real.linear} : real;
			vk::ImageBlit blit {};
			blit.srcSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			blit.dstSubresource = blit.srcSubresource;
			blit.srcOffsets[1]  = vk::Offset3D {static_cast<int32_t>(real.extent.width), static_cast<int32_t>(real.extent.height), 1};
			blit.dstOffsets[1]  = vk::Offset3D {static_cast<int32_t>(flow_color.info.extent.width), static_cast<int32_t>(flow_color.info.extent.height), 1};
			command.blitImage(source.image, vk::ImageLayout::eTransferSrcOptimal, flow_color.image.image, vk::ImageLayout::eTransferDstOptimal, 1,
			                  &blit, vk::Filter::eLinear);
		}
		for (auto* i: {&depth, &motion, &flow_color}) {
			if (i == &flow_color && !flow_copy) continue;
			Barrier(command, i->image.image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
			        vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eComputeShader,
			        vk::AccessFlagBits2::eShaderRead);
			i->layout = vk::ImageLayout::eShaderReadOnlyOptimal;
		}
		if (hudless_valid) {
			Barrier(command, Hudless().image.image, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead, S::eAllCommands, A::eMemoryRead);
			Hudless().layout = L::eShaderReadOnlyOptimal;
		}
	}

#define KYTY_FG_CHECK2(call)                                                                                 \
	do {                                                                                                     \
		if (const FfxErrorCode kyty_fg_error = (call); kyty_fg_error != FFX_OK) {                            \
			Report("%s failed (0x%x); off\n", #call, static_cast<unsigned>(kyty_fg_error));                 \
			failed = true;                                                                                   \
			return false;                                                                                    \
		}                                                                                                    \
	} while (false)

	bool Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const NativeUpscaler::FgFrame& f, bool pair_reset) {
		const vk::Extent2D render {std::max(f.capacity_w, f.depth.width), std::max(f.capacity_h, f.depth.height)};
		if (failed || !Supported(real.format) || real.extent.width < 64 || real.extent.height < 64 || !EnsureBuffer() ||
		    !EnsureResources(real, render) || !FlowColor(real.format) || f.depth.width != f.motion.width ||
		    f.depth.height != f.motion.height || !std::isfinite(f.fov_y) || f.fov_y <= 0.0f || f.frame_ms <= 0.0f) {
			NativeUpscaler::FgRelease(f.set);
			fi_reset_pending = true;
			return false;
		}
		pending_set = f.set;
		frame       = f;
		CopyInputs(command, real, f, true);
		auto&      b    = backend;
		const auto list = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
		const bool cont = prev != nullptr && !pair_reset && !reset;
		if (cont) {
			const auto pr = hudless_previous_valid ? ToResource(PreviousHudless().image.image, PreviousHudless().info, L"KytyFgPreviousHudless", false)
			    : ToResource(prev->image, InfoOf(prev->format, prev->extent, prev->usage), L"KytyFgPrevious", false);
			KYTY_FG_CHECK2(ffxFrameInterpolationKytyStorePrevious(&interpolation, list, &pr));
		}
		pair_id = ++frame_id;
		FfxFrameInterpolationPrepareDescription prepare {};
		prepare.commandList             = list;
		prepare.renderSize              = {f.depth.width, f.depth.height};
		prepare.jitterOffset            = {f.jitter[0], f.jitter[1]};
		prepare.motionVectorScale       = {f.mv_scale[0], f.mv_scale[1]};
		prepare.frameTimeDelta          = f.frame_ms;
		prepare.cameraNear              = f.near_plane;
		prepare.cameraFar               = f.far_plane;
		prepare.viewSpaceToMetersFactor = 1.0f;
		prepare.cameraFovAngleVertical  = f.fov_y;
		prepare.depth                   = ToResource(depth.image.image, depth.info, L"KytyFgDepth", false);
		prepare.motionVectors           = ToResource(motion.image.image, motion.info, L"KytyFgMotion", false);
		prepare.frameID                 = pair_id;
		prepare.dilatedDepth            = b.fpGetResource(&b, dilated_depth);
		prepare.dilatedMotionVectors    = b.fpGetResource(&b, dilated_motion);
		prepare.reconstructedPrevDepth  = b.fpGetResource(&b, previous_depth);
		KYTY_FG_CHECK2(ffxFrameInterpolationPrepare(&interpolation, &prepare));
		FfxOpticalflowDispatchDescription flow {};
		flow.commandList                = list;
		flow.color                      = ToResource(flow_color.image.image, flow_color.info, L"KytyFgFlowColor", false);
		flow.opticalFlowVector          = b.fpGetResource(&b, flow_vectors);
		flow.opticalFlowSCD             = b.fpGetResource(&b, scene_change);
		flow.reset                      = !cont;
		flow.backbufferTransferFunction = TransferFunction();
		flow.minMaxLuminance            = {0.0f, MaxLuminance()};
		KYTY_FG_CHECK2(ffxOpticalflowContextDispatch(&optical_flow, &flow));
		if (!cont) fi_reset_pending = true;
		reset = false;
		return true;
	}

	bool Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase) {
		if (failed || !created) return false;
		auto&      b    = backend;
		const auto list = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
		const auto fv = b.fpGetResource(&b, flow_vectors);
		const auto& f = frame;
		FfxFrameInterpolationDispatchDescription d {};
		d.commandList                     = list;
		d.displaySize                     = {display.width, display.height};
		d.renderSize                      = {f.depth.width, f.depth.height};
		d.currentBackBuffer               = ToResource(real.image, InfoOf(real.format, real.extent, real.usage), L"KytyFgColor", false);
		if (hudless_valid) d.currentBackBuffer_HUDLess = ToResource(Hudless().image.image, Hudless().info, L"KytyFgHudless", false);
		d.output                          = ToResource(output.image, InfoOf(output.format, output.extent, output.usage), L"KytyFgOutput", true);
		d.interpolationRect               = {0, 0, static_cast<int32_t>(display.width), static_cast<int32_t>(display.height)};
		d.opticalFlowVector               = fv;
		d.opticalFlowSceneChangeDetection = b.fpGetResource(&b, scene_change);
		d.opticalFlowBufferSize           = {fv.description.width, fv.description.height};
		d.opticalFlowScale                = {1.0f / static_cast<float>(flow_extent.width), 1.0f / static_cast<float>(flow_extent.height)};
		d.opticalFlowBlockSize            = 8;
		d.cameraNear                      = f.near_plane;
		d.cameraFar                       = f.far_plane;
		d.cameraFovAngleVertical          = f.fov_y;
		d.viewSpaceToMetersFactor         = 1.0f;
		d.frameTimeDelta                  = f.frame_ms;
		d.reset                           = fi_reset_pending;
		d.backBufferTransferFunction      = TransferFunction();
		d.minMaxLuminance[0]              = 0.0f;
		d.minMaxLuminance[1]              = MaxLuminance();
		d.frameID                         = pair_id;
		d.dilatedDepth                    = b.fpGetResource(&b, dilated_depth);
		d.dilatedMotionVectors            = b.fpGetResource(&b, dilated_motion);
		d.reconstructedPrevDepth          = b.fpGetResource(&b, previous_depth);
		d.kytyPhase                       = std::clamp(phase, 0.01f, 0.99f);
		d.kytyFlags                       = KYTY_FI_DISPATCH_NO_STORE;
		SetLocal(d);
		KYTY_FG_CHECK2(ffxFrameInterpolationDispatch(&interpolation, &d));
		const bool shown = !fi_reset_pending;
		g_made_frame     = g_made_frame || shown;
		fi_reset_pending = false;
		return shown;
	}
#undef KYTY_FG_CHECK2

	bool Record(vk::CommandBuffer command, const Target& real, const Target& output) {
		if (failed || !created) return false;
		auto&      b     = backend;
		const auto list  = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
		const auto color = ToResource(real.image, InfoOf(real.format, real.extent, real.usage), L"KytyFgColor", false);
		const auto out   = ToResource(output.image, InfoOf(output.format, output.extent, output.usage), L"KytyFgOutput", true);
		const auto fv = b.fpGetResource(&b, flow_vectors), fs = b.fpGetResource(&b, scene_change);
		const auto dd = b.fpGetResource(&b, dilated_depth), dm = b.fpGetResource(&b, dilated_motion),
		           pd = b.fpGetResource(&b, previous_depth);
		const auto& f = frame;

		FfxFrameInterpolationPrepareDescription prepare {};
		prepare.commandList             = list;
		prepare.renderSize              = {f.depth.width, f.depth.height};
		prepare.jitterOffset            = {f.jitter[0], f.jitter[1]};
		prepare.motionVectorScale       = {f.mv_scale[0], f.mv_scale[1]}; // the title's own, as its FSR3 upscaler takes them
		prepare.frameTimeDelta          = f.frame_ms;
		prepare.cameraNear              = f.near_plane;
		prepare.cameraFar               = f.far_plane;
		prepare.viewSpaceToMetersFactor = 1.0f;
		prepare.cameraFovAngleVertical  = f.fov_y;
		prepare.depth                   = ToResource(depth.image.image, depth.info, L"KytyFgDepth", false, true);
		prepare.motionVectors           = ToResource(motion.image.image, motion.info, L"KytyFgMotion", false, true);
		prepare.frameID                 = frame_id;
		prepare.dilatedDepth            = dd;
		prepare.dilatedMotionVectors    = dm;
		prepare.reconstructedPrevDepth  = pd;
		KYTY_FG_CHECK(ffxFrameInterpolationPrepare(&interpolation, &prepare));

		FfxOpticalflowDispatchDescription flow {};
		flow.commandList                = list;
		flow.color = !FlowDirect()   ? ToResource(flow_color.image.image, flow_color.info, L"KytyFgFlowColor", false, true)
		             : hudless_valid ? ToResource(Hudless().image.image, Hudless().info, L"KytyFgHudless", false, true)
		                             : color;
		flow.opticalFlowVector          = fv;
		flow.opticalFlowSCD             = fs;
		flow.reset                      = reset;
		flow.backbufferTransferFunction = TransferFunction();
		flow.minMaxLuminance            = {0.0f, MaxLuminance()};
		KYTY_FG_CHECK(ffxOpticalflowContextDispatch(&optical_flow, &flow));

		FfxFrameInterpolationDispatchDescription d {};
		d.commandList                     = list;
		d.displaySize                     = {display.width, display.height};
		d.renderSize                      = {f.depth.width, f.depth.height};
		d.currentBackBuffer               = color;
		if (hudless_valid) { // FSR interpolates this and takes the UI from the real frame where they differ
			d.currentBackBuffer_HUDLess = ToResource(Hudless().image.image, Hudless().info, L"KytyFgHudless", false, true);
		}
		d.output                          = out;
		d.interpolationRect               = {0, 0, static_cast<int32_t>(display.width), static_cast<int32_t>(display.height)};
		d.opticalFlowVector               = fv;
		d.opticalFlowSceneChangeDetection = fs;
		d.opticalFlowBufferSize           = {fv.description.width, fv.description.height};
		d.opticalFlowScale                = {1.0f / static_cast<float>(flow_extent.width), 1.0f / static_cast<float>(flow_extent.height)};
		d.opticalFlowBlockSize            = 8;
		d.cameraNear                      = f.near_plane;
		d.cameraFar                       = f.far_plane;
		d.cameraFovAngleVertical          = f.fov_y;
		d.viewSpaceToMetersFactor         = 1.0f;
		d.frameTimeDelta                  = f.frame_ms;
		d.reset                           = reset;
		d.backBufferTransferFunction      = TransferFunction();
		d.minMaxLuminance[0]              = 0.0f;
		d.minMaxLuminance[1]              = MaxLuminance();
		d.frameID                         = frame_id;
		d.dilatedDepth                    = dd;
		d.dilatedMotionVectors            = dm;
		d.reconstructedPrevDepth          = pd;
		SetLocal(d);
		KYTY_FG_CHECK(ffxFrameInterpolationDispatch(&interpolation, &d));
		static unsigned logged = 0;
		if (logged++ < 4 || frame_id % 1800 == 0) {
			Report("frame %llu (boundary %llu): render %ux%u, guides %ux%u (1/%u), near %.6g far %.6g fov %.6g, %.3g ms, mv scale %.6g,%.6g%s\n",
			       static_cast<unsigned long long>(frame_id), static_cast<unsigned long long>(f.seq), f.render_w, f.render_h, f.depth.width,
			       f.depth.height, f.factor,
			       f.near_plane, f.far_plane, f.fov_y, f.frame_ms, f.mv_scale[0], f.mv_scale[1], reset ? " (history reset)" : "");
		}
		frame_id++;
		const bool shown = !reset;
		g_made_frame     = g_made_frame || shown;
		reset            = false;
		return shown;
	}
#undef KYTY_FG_CHECK

	// ---- Diagnostic dump: KYTY_FRAMEGEN_DUMP=dir, KYTY_FRAMEGEN_DUMP_AT=seconds[,seconds...] (since start, default 90),
	// KYTY_FRAMEGEN_DUMP_FRAMES=n (consecutive, default 3). Each frame: the real frame, the generated one shown before
	// it, and the guides interpolation read, as raw files and a JSON line (tools: fg_dump_view.py).
	struct DumpState {
		bool                    init = false, on = false, pending = false;
		std::string             dir;
		std::vector<double>     at;
		size_t                  next = 0;
		int                     frames = 3, left = 0, n = 0;
		vk::Buffer              buf  = nullptr;
		vk::DeviceMemory        mem  = nullptr;
		uint64_t                size = 0;
		uint64_t                off[5] {}, bytes[5] {};
		bool                    hudless = false;
		uint32_t                w = 0, h = 0, gw = 0, gh = 0;
		vk::Format              fmt = vk::Format::eUndefined;
		uint64_t                want = 0;
		NativeUpscaler::FgFrame f {};
		double                  t = 0;
	} dump;

	static double SinceStart() { // (since the emulator started: g_fg_process_start is set at load)
		return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_fg_process_start).count();
	}
	void DumpFree() {
		if (dump.buf) g.device.destroyBuffer(dump.buf);
		if (dump.mem) g.device.freeMemory(dump.mem);
		dump.buf  = nullptr;
		dump.mem  = nullptr;
		dump.size = 0;
	}
	bool DumpAlloc(uint64_t size) {
		vk::BufferCreateInfo info {};
		info.size        = size;
		info.usage       = vk::BufferUsageFlagBits::eTransferDst;
		info.sharingMode = vk::SharingMode::eExclusive;
		const auto created_buffer = g.device.createBuffer(info);
		if (created_buffer.result != vk::Result::eSuccess) return false;
		const auto  req   = g.device.getBufferMemoryRequirements(created_buffer.value);
		const auto& props = g.physical_device_memory_properties;
		int         type  = -1;
		for (const auto want: {vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent |
		                           vk::MemoryPropertyFlagBits::eHostCached,
		                       vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent}) {
			for (uint32_t i = 0; i < props.memoryTypeCount && type < 0; i++) {
				if ((req.memoryTypeBits & (1u << i)) != 0 && (props.memoryTypes[i].propertyFlags & want) == want) type = static_cast<int>(i);
			}
			if (type >= 0) break;
		}
		if (type < 0) {
			g.device.destroyBuffer(created_buffer.value);
			return false;
		}
		vk::MemoryAllocateInfo allocate {};
		allocate.allocationSize  = req.size;
		allocate.memoryTypeIndex = static_cast<uint32_t>(type);
		const auto allocated     = g.device.allocateMemory(allocate);
		if (allocated.result != vk::Result::eSuccess) {
			g.device.destroyBuffer(created_buffer.value);
			return false;
		}
		if (g.device.bindBufferMemory(created_buffer.value, allocated.value, 0) != vk::Result::eSuccess) {
			g.device.freeMemory(allocated.value);
			g.device.destroyBuffer(created_buffer.value);
			return false;
		}
		dump.buf  = created_buffer.value;
		dump.mem  = allocated.value;
		dump.size = size;
		return true;
	}
	// After Record, `real` in SHADER_READ_ONLY_OPTIMAL and `output` in GENERAL (both left so).
	bool DumpRecord(vk::CommandBuffer command, const Target& real, const Target& output) {
		auto& d = dump;
		if (!d.init) {
			d.init = true;
			if (const char* v = std::getenv("KYTY_FRAMEGEN_DUMP"); v != nullptr && *v != '\0') {
				d.dir = v;
				d.on  = true;
			}
			if (const char* v = std::getenv("KYTY_FRAMEGEN_DUMP_AT"); v != nullptr) {
				for (const char* p = v; *p != '\0';) {
					char*        end = nullptr;
					const double s   = std::strtod(p, &end);
					if (end == p) break;
					d.at.push_back(s);
					p = *end == ',' ? end + 1 : end;
				}
			}
			if (const char* v = std::getenv("KYTY_FRAMEGEN_DUMP_FRAMES"); v != nullptr) d.frames = std::clamp(std::atoi(v), 1, 12);
			if (d.at.empty()) d.at.push_back(90.0);
			std::sort(d.at.begin(), d.at.end());
		}
		if (!d.on || failed || !created || !Supported(real.format)) return false;
		const double now = SinceStart();
		if (d.left == 0) {
			while (d.next < d.at.size() && now > d.at[d.next] + 30.0) d.next++; // (a missed time: not much later)
			if (d.next >= d.at.size() || now < d.at[d.next]) return false;
			d.next++;
			d.left = d.frames;
		}
		const auto& f = frame;
		d.w           = real.extent.width;
		d.h           = real.extent.height;
		d.gw          = f.depth.width;
		d.gh          = f.depth.height;
		d.bytes[0] = d.bytes[1] = static_cast<uint64_t>(d.w) * d.h * 4u;
		d.bytes[2] = d.bytes[3] = static_cast<uint64_t>(d.gw) * d.gh * 4u;
		const vk::Image dump_hudless = hudless_full.image.image != nullptr ? hudless_full.image.image : Hudless().image.image;
		d.hudless  = hudless_valid && dump_hudless != nullptr;
		d.bytes[4] = d.hudless ? static_cast<uint64_t>(d.w) * d.h * 4u : 0u;
		uint64_t total = 0;
		for (int i = 0; i < 5; i++) {
			d.off[i] = total;
			total += (d.bytes[i] + 255u) & ~255ull;
		}
		if (d.buf && d.size < total) DumpFree();
		if (!d.buf && !DumpAlloc(total)) {
			Report("dump: no host-visible buffer of %llu MiB; dump off\n", static_cast<unsigned long long>(total >> 20u));
			d.on = false;
			return false;
		}
		using S = vk::PipelineStageFlagBits2;
		using A = vk::AccessFlagBits2;
		using L = vk::ImageLayout;
		Barrier(command, real.image, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, S::eComputeShader, A::eShaderRead, S::eTransfer,
		        A::eTransferRead);
		Barrier(command, output.image, L::eGeneral, L::eGeneral, S::eAllCommands, A::eMemoryWrite, S::eTransfer, A::eTransferRead);
		Barrier(command, depth.image.image, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, S::eComputeShader, A::eShaderRead,
		        S::eTransfer, A::eTransferRead);
		Barrier(command, motion.image.image, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, S::eComputeShader, A::eShaderRead,
		        S::eTransfer, A::eTransferRead);
		auto copy = [&](vk::Image image, L layout, uint32_t w, uint32_t h, uint64_t offset) {
			vk::BufferImageCopy region {};
			region.bufferOffset     = offset;
			region.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			region.imageExtent      = vk::Extent3D {w, h, 1};
			command.copyImageToBuffer(image, layout, d.buf, 1, &region);
		};
		copy(real.image, L::eTransferSrcOptimal, d.w, d.h, d.off[0]);
		copy(output.image, L::eGeneral, d.w, d.h, d.off[1]);
		copy(depth.image.image, L::eTransferSrcOptimal, d.gw, d.gh, d.off[2]);
		copy(motion.image.image, L::eTransferSrcOptimal, d.gw, d.gh, d.off[3]);
		if (d.hudless) {
			Barrier(command, dump_hudless, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, S::eComputeShader, A::eShaderRead,
			        S::eTransfer, A::eTransferRead);
			copy(dump_hudless, L::eTransferSrcOptimal, d.w, d.h, d.off[4]);
			Barrier(command, dump_hudless, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead,
			        S::eComputeShader, A::eShaderRead);
		}
		Barrier(command, real.image, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead,
		        S::eComputeShader | S::eFragmentShader, A::eShaderRead);
		Barrier(command, depth.image.image, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead,
		        S::eComputeShader, A::eShaderRead);
		Barrier(command, motion.image.image, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, S::eTransfer, A::eTransferRead,
		        S::eComputeShader, A::eShaderRead);
		vk::BufferMemoryBarrier2 bb {};
		bb.srcStageMask        = S::eTransfer;
		bb.srcAccessMask       = A::eTransferWrite;
		bb.dstStageMask        = S::eHost;
		bb.dstAccessMask       = A::eHostRead;
		bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		bb.buffer              = d.buf;
		bb.offset              = 0;
		bb.size                = VK_WHOLE_SIZE;
		vk::DependencyInfo dep {};
		dep.bufferMemoryBarrierCount = 1;
		dep.pBufferMemoryBarriers    = &bb;
		command.pipelineBarrier2(dep);
		d.pending = true;
		d.want    = real.guides;
		d.f       = f;
		d.t       = now;
		d.fmt     = real.format;
		return true;
	}
	// After the submission with DumpRecord's copies completed.
	void DumpWrite() {
		auto& d = dump;
		if (!d.pending) return;
		d.pending = false;
		void*      p  = nullptr;
		const auto rc = g.device.mapMemory(d.mem, 0, VK_WHOLE_SIZE, {}, &p);
		if (rc != vk::Result::eSuccess || p == nullptr) {
			d.on = false;
			return;
		}
		auto blob = std::make_shared<std::vector<uint8_t>>(d.hudless ? d.off[4] + d.bytes[4] : d.off[3] + d.bytes[3]);
		std::memcpy(blob->data(), p, blob->size());
		g.device.unmapMemory(d.mem);
		const int n = d.n++;
		if (--d.left == 0) DumpFree(); // (memory is scarce: only while dumping)
		char json[1024];
		std::snprintf(json, sizeof(json),
		              "{\"n\":%d,\"t\":%.3f,\"w\":%u,\"h\":%u,\"vk_format\":%d,\"gw\":%u,\"gh\":%u,\"seq\":%llu,\"want\":%llu,"
		              "\"frame_id\":%llu,\"jitter\":[%.6g,%.6g],\"mv_scale\":[%.6g,%.6g],\"render\":[%u,%u],\"factor\":%u,"
		              "\"frame_ms\":%.4g,\"near\":%.6g,\"far\":%.6g,\"fov\":%.6g,\"reset\":%d,\"off\":[%llu,%llu,%llu,%llu,%llu],"
		              "\"hudless\":%d}\n",
		              n, d.t, d.w, d.h, static_cast<int>(d.fmt), d.gw, d.gh, static_cast<unsigned long long>(d.f.seq),
		              static_cast<unsigned long long>(d.want), static_cast<unsigned long long>(frame_id), d.f.jitter[0], d.f.jitter[1],
		              d.f.mv_scale[0], d.f.mv_scale[1], d.f.render_w, d.f.render_h, d.f.factor, d.f.frame_ms, d.f.near_plane,
		              d.f.far_plane, d.f.fov_y, d.f.reset ? 1 : 0, static_cast<unsigned long long>(d.off[0]),
		              static_cast<unsigned long long>(d.off[1]), static_cast<unsigned long long>(d.off[2]),
		              static_cast<unsigned long long>(d.off[3]), static_cast<unsigned long long>(d.off[4]), d.hudless ? 1 : 0);
		const std::string dir = d.dir, line = json;
		std::thread([blob, dir, line, n] {
			char name[64];
			std::snprintf(name, sizeof(name), "/fg-%03d.bin", n);
			if (FILE* f = std::fopen((dir + name).c_str(), "wb"); f != nullptr) {
				std::fwrite(blob->data(), 1, blob->size(), f);
				std::fclose(f);
			}
			if (FILE* f = std::fopen((dir + "/fg-dump.jsonl").c_str(), "a"); f != nullptr) {
				std::fputs(line.c_str(), f);
				std::fclose(f);
			}
		}).detach();
		Report("dump %d: frame seq %llu (flip wanted %llu) at %.1f s\n", n, static_cast<unsigned long long>(d.f.seq),
		       static_cast<unsigned long long>(d.want), d.t);
	}
};

Generator::Generator(GraphicContext& graphics): m_impl(std::make_unique<Impl>(graphics)) {}
bool Generator::TakeGuides(NativeUpscaler::FgFrame* out, uint64_t boundary) {
	if (m_impl->failed) return false;
	NativeUpscaler::FgFrame f {};
	if (!NativeUpscaler::FgTake(m_impl->last_seq, &f, boundary)) return false;
	m_impl->last_seq = f.seq;
	*out             = f;
	return true;
}
void Generator::DropGuides(const NativeUpscaler::FgFrame& guides) {
	NativeUpscaler::FgRelease(guides.set);
}
bool Generator::Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const NativeUpscaler::FgFrame& guides,
                        bool reset) {
	if (!m_impl->UsesWorking(real)) return m_impl->Advance(command, prev, real, guides, reset);
	Target current {}, previous {};
	if (!m_impl->Downsample(command, real, m_impl->working_current, vk::ImageLayout::eTransferSrcOptimal,
	    vk::ImageLayout::eTransferSrcOptimal, &current) || (prev != nullptr && !m_impl->Downsample(command, *prev,
	    m_impl->working_previous, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eShaderReadOnlyOptimal, &previous))) {
		NativeUpscaler::FgRelease(guides.set); return false;
	}
	return m_impl->Advance(command, prev != nullptr ? &previous : nullptr, current, guides, reset);
}
bool Generator::Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase) {
	return m_impl->UsesWorking(real) ? m_impl->WorkingRecord(command, real, output, false, phase)
	                               : m_impl->Generate(command, real, output, phase);
}
Generator::~Generator() = default;

void Generator::SetHdr(bool pq) {
	m_impl->hdr_wanted = pq;
}

bool Generator::Begin(vk::CommandBuffer command, const Target& real) {
	if (!m_impl->UsesWorking(real)) return m_impl->Begin(command, real);
	Target small {};
	return m_impl->Downsample(command, real, m_impl->working_current, vk::ImageLayout::eTransferSrcOptimal,
	                         vk::ImageLayout::eTransferSrcOptimal, &small) && m_impl->Begin(command, small);
}
bool Generator::Record(vk::CommandBuffer command, const Target& real, const Target& output) {
	return m_impl->UsesWorking(real) ? m_impl->WorkingRecord(command, real, output, true)
	                               : m_impl->Record(command, real, output);
}
void Generator::Submitted(uint64_t tick) {
	if (m_impl->pending_set >= 0) {
		m_impl->held.emplace_back(tick, m_impl->pending_set);
		m_impl->pending_set = -1;
	}
}
void Generator::Retire(const std::function<bool(uint64_t)>& done) {
	auto& held = m_impl->held;
	while (!held.empty() && done(held.front().first)) {
		NativeUpscaler::FgRelease(held.front().second);
		held.pop_front();
	}
}
void Generator::Reset() {
	m_impl->reset = true;
}
bool Generator::DumpRecord(vk::CommandBuffer command, const Target& real, const Target& output) {
	return m_impl->DumpRecord(command, real, output);
}
void Generator::DumpWrite() {
	m_impl->DumpWrite();
}

} // namespace Libs::Graphics::FrameGen

#else // frame generation needs the native GPU path's guides

namespace Libs::Graphics::FrameGen {
bool Enabled() {
	return false;
}
bool Dynamic() {
	return false;
}
bool Mako() {
	return false;
}
bool Active() {
	return false;
}
struct Generator::Impl {};
Generator::Generator(GraphicContext&) {}
Generator::~Generator() = default;
void Generator::SetHdr(bool) {}
bool Generator::Begin(vk::CommandBuffer, const Target&) {
	return false;
}
bool Generator::Record(vk::CommandBuffer, const Target&, const Target&) {
	return false;
}
void Generator::Submitted(uint64_t) {}
bool Generator::TakeGuides(NativeUpscaler::FgFrame*, uint64_t) {
	return false;
}
void Generator::DropGuides(const NativeUpscaler::FgFrame&) {}
bool Generator::Advance(vk::CommandBuffer, const Target*, const Target&, const NativeUpscaler::FgFrame&, bool) {
	return false;
}
bool Generator::Generate(vk::CommandBuffer, const Target&, const Target&, float) {
	return false;
}
void Generator::Retire(const std::function<bool(uint64_t)>&) {}
void Generator::Reset() {}
bool Generator::DumpRecord(vk::CommandBuffer, const Target&, const Target&) {
	return false;
}
void Generator::DumpWrite() {}
} // namespace Libs::Graphics::FrameGen

#endif
