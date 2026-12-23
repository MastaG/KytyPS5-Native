#include "graphics/picture/framegen/mako/opticalFlow.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER)
#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_opticalflow.h>
#endif

namespace Picture::FrameGen::Mako {

bool OpticalFlow::Fail(const char* why) {
	std::fprintf(stderr, "[MAKO FG] motion: FSR 3 optical flow %s, running the title's motion vectors: %s\n",
	             m_asked ? "asked for (KYTY_MAKO_FG_VARIANT=flow)" : "is the default (KYTY_MAKO_FG_VARIANT=game turns it off)", why);
	m_failed = true;
	return false;
}

#if defined(KYTY_ENABLE_EXPERIMENTAL_NATIVE_UPSCALER)

namespace {

struct OwnImage {
	Libs::Graphics::VulkanImage image;
	VkImageCreateInfo           info {};

	bool Create(Libs::Graphics::GraphicContext& graphics, vk::Format format, Size size, vk::ImageUsageFlags usage) {
		vk::ImageCreateInfo ci {};
		ci.imageType     = vk::ImageType::e2D;
		ci.extent        = vk::Extent3D {size.w, size.h, 1};
		ci.mipLevels     = 1;
		ci.arrayLayers   = 1;
		ci.format        = format;
		ci.tiling        = vk::ImageTiling::eOptimal;
		ci.initialLayout = vk::ImageLayout::eUndefined;
		ci.usage         = usage;
		ci.sharingMode   = vk::SharingMode::eExclusive;
		ci.samples       = vk::SampleCountFlagBits::e1;
		info             = static_cast<const VkImageCreateInfo&>(ci);
		return graphics.CreateImage(ci, image);
	}
	// As a FidelityFX resource in the state it is in (read: SHADER_READ_ONLY_OPTIMAL; written: GENERAL).
	FfxResource Resource(const wchar_t* name, bool written) const {
		const auto handle      = static_cast<VkImage>(image.image);
		const auto description = ffxGetImageResourceDescriptionVK(handle, info, written ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY);
		return ffxGetResourceVK(handle, description, name, written ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
	}
};

void FullBarrier(vk::CommandBuffer command) {
	vk::MemoryBarrier all {};
	all.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
	all.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, all, {}, {});
}

vk::ImageMemoryBarrier Move(const OwnImage& image, vk::ImageLayout from, vk::ImageLayout to) {
	vk::ImageMemoryBarrier b {};
	b.srcAccessMask       = vk::AccessFlagBits::eMemoryWrite;
	b.dstAccessMask       = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
	b.oldLayout           = from;
	b.newLayout           = to;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image               = image.image.image;
	b.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	return b;
}

constexpr vk::ImageSubresourceLayers kWhole {vk::ImageAspectFlagBits::eColor, 0, 0, 1};

} // namespace

struct OpticalFlow::Context {
	VkDeviceContext                                device {};
	std::unique_ptr<uint8_t, decltype(&std::free)> scratch {nullptr, &std::free}; // the backend's own
	FfxInterface                                   backend {};
	alignas(64) FfxOpticalflowContext              flow {};
	bool                                           created = false; // `flow`
	bool                                           fresh   = true;  // the images are in no layout yet
	Size                                           measured, grid;
	vk::Format                                     format = vk::Format::eUndefined;
	OwnImage                                       color, vectors, scene_change; // the frame at half size; the result
};

bool OpticalFlow::Built() {
	return true;
}

OpticalFlow::OpticalFlow(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, bool asked)
    : m_graphics(graphics), m_scheduler(scheduler), m_asked(asked), m_context(std::make_unique<Context>()) {}

OpticalFlow::~OpticalFlow() = default;

bool OpticalFlow::Start() {
	auto& o                   = *m_context;
	o.device.vkDevice         = static_cast<VkDevice>(m_graphics.device);
	o.device.vkPhysicalDevice = static_cast<VkPhysicalDevice>(m_graphics.physical_device);
	o.device.vkDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
	const size_t size         = (ffxGetScratchMemorySizeVK(o.device.vkPhysicalDevice, 1) + 63u) & ~size_t {63};
	o.scratch.reset(static_cast<uint8_t*>(std::aligned_alloc(64, size)));
	if (!o.scratch) return Fail("no memory for the FidelityFX backend");
	std::memset(o.scratch.get(), 0, size);
	if (ffxGetInterfaceVK(&o.backend, ffxGetDeviceVK(&o.device), o.scratch.get(), size, 1) != FFX_OK) {
		o.scratch.reset();
		return Fail("the FidelityFX Vulkan backend did not start");
	}
	return true;
}

bool OpticalFlow::Ensure(const Frame& frame, uint64_t last_tick) {
	if (m_failed) return false;
	auto&      o        = *m_context;
	const Size measured = MeasuredSize({frame.extent.width, frame.extent.height});
	if (o.created && o.measured == measured && o.format == frame.format) return true;
	if (last_tick != 0) m_scheduler.Wait(last_tick);
	Destroy();
	if (!Start()) return false;
	FfxOpticalflowContextDescription description {};
	description.backendInterface = o.backend;
	description.resolution       = {measured.w, measured.h};
	if (ffxOpticalflowContextCreate(&o.flow, &description) != FFX_OK) {
		Destroy();
		return Fail("the optical-flow context could not be created");
	}
	o.created             = true;
	o.grid                = VectorGrid(measured);
	constexpr auto kInput = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	constexpr auto kOutput =
	    vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
	if (!o.color.Create(m_graphics, frame.format, measured, kInput) || !o.vectors.Create(m_graphics, vk::Format::eR16G16Sint, o.grid, kOutput) ||
	    !o.scene_change.Create(m_graphics, vk::Format::eR32Uint, {3, 1}, kOutput)) {
		Destroy();
		return Fail("its images could not be created");
	}
	o.measured  = measured;
	o.format    = frame.format;
	o.fresh     = true;
	m_has_frame = false;
	std::fprintf(stderr,
	             "[MAKO FG] motion: FSR 3 optical flow (KYTY_MAKO_FG_VARIANT=flow, the default; FidelityFX optical flow, AMD, MIT) at %ux%u, %ux%u vectors, "
	             "on the frame MAKO FG interpolates; the title's depth orders surfaces\n",
	             measured.w, measured.h, o.grid.w, o.grid.h);
	return true;
}

void OpticalFlow::Destroy() {
	auto& o = *m_context;
	if (o.created) ffxOpticalflowContextDestroy(&o.flow);
	o.created = false;
	for (auto* i: {&o.color, &o.vectors, &o.scene_change}) {
		if (i->image.image) m_graphics.DeleteImage(i->image);
	}
	o.scratch.reset();
}

// The frame, scaled to the measured size.
void OpticalFlow::TakeFrame(vk::CommandBuffer command, const Frame& frame) {
	constexpr auto kAll  = vk::PipelineStageFlagBits::eAllCommands;
	constexpr auto kNone = vk::ImageLayout::eUndefined, kRead = vk::ImageLayout::eShaderReadOnlyOptimal, kCopied = vk::ImageLayout::eTransferDstOptimal;
	auto&          o = *m_context;
	const std::array<vk::ImageMemoryBarrier, 3> before {Move(o.color, o.fresh ? kNone : kRead, kCopied), Move(o.vectors, kNone, vk::ImageLayout::eGeneral),
	                                                    Move(o.scene_change, kNone, vk::ImageLayout::eGeneral)};
	command.pipelineBarrier(kAll, kAll, {}, {}, {}, vk::ArrayProxy<const vk::ImageMemoryBarrier>(o.fresh ? 3 : 1, before.data()));
	vk::ImageBlit scale {};
	scale.srcSubresource = kWhole;
	scale.srcOffsets[1]  = vk::Offset3D {static_cast<int32_t>(frame.extent.width), static_cast<int32_t>(frame.extent.height), 1};
	scale.dstSubresource = kWhole;
	scale.dstOffsets[1]  = vk::Offset3D {static_cast<int32_t>(o.measured.w), static_cast<int32_t>(o.measured.h), 1};
	command.blitImage(frame.image, vk::ImageLayout::eGeneral, o.color.image.image, kCopied, scale, vk::Filter::eLinear);
	command.pipelineBarrier(kAll, kAll, {}, {}, {}, Move(o.color, kCopied, kRead));
	o.fresh = false;
}

bool OpticalFlow::Measure(vk::CommandBuffer command, bool hdr) {
	auto&                             o = *m_context;
	FfxOpticalflowDispatchDescription d {};
	d.commandList                = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
	d.color                      = o.color.Resource(L"KytyMakoOfColor", false);
	d.opticalFlowVector          = o.vectors.Resource(L"KytyMakoOfVectors", true);
	d.opticalFlowSCD             = o.scene_change.Resource(L"KytyMakoOfScd", true);
	d.reset                      = !m_has_frame;
	d.backbufferTransferFunction = hdr ? FFX_BACKBUFFER_TRANSFER_FUNCTION_PQ : FFX_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
	d.minMaxLuminance            = {0.0f, hdr ? 1000.0f : 1.0f}; // (as FSR 3 frame generation: HDR10 peak 1000 nits)
	return ffxOpticalflowContextDispatch(&o.flow, &d) == FFX_OK;
}

bool OpticalFlow::Record(vk::CommandBuffer command, const Frame& frame, uint64_t last_tick, vk::Buffer tensor, FlowConstants* flow) {
	if (!Ensure(frame, last_tick)) return false;
	FullBarrier(command); // the frame: written by the copy or the HUD-less pass
	TakeFrame(command, frame);
	if (!Measure(command, frame.format == vk::Format::eA2B10G10R10UnormPack32)) return Fail("the optical-flow dispatch failed");
	const bool first = !m_has_frame;
	m_has_frame      = true;
	if (first) return false; // no previous frame yet: this pair keeps the title's motion
	const auto& o = *m_context;
	UseMeasuredMotion(flow, o.measured, o.grid);
	FullBarrier(command);
	vk::BufferImageCopy vectors {};
	vectors.bufferOffset     = vk::DeviceSize(flow->of_offset) * 4;
	vectors.imageSubresource = kWhole;
	vectors.imageExtent      = vk::Extent3D {o.grid.w, o.grid.h, 1};
	command.copyImageToBuffer(o.vectors.image.image, vk::ImageLayout::eGeneral, tensor, vectors);
	FullBarrier(command);
	return true;
}

#else

struct OpticalFlow::Context {};

bool OpticalFlow::Built() {
	return false;
}
OpticalFlow::OpticalFlow(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, bool asked)
    : m_graphics(graphics), m_scheduler(scheduler), m_asked(asked) {}
OpticalFlow::~OpticalFlow() = default;
bool OpticalFlow::Record(vk::CommandBuffer /*command*/, const Frame& /*frame*/, uint64_t /*last_tick*/, vk::Buffer /*tensor*/, FlowConstants* /*flow*/) {
	return Fail("this build has no FidelityFX SDK (KYTY_NATIVE_UPSCALER off)");
}
void OpticalFlow::Destroy() {}

#endif

} // namespace Picture::FrameGen::Mako
