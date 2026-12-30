#include "graphics/picture/framegen/mako/opticalFlow.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/madeAside.h"

#include <array>
#include <atomic>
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

	bool Create(Libs::Graphics::GraphicContext& graphics, vk::Format format, Size size, vk::ImageUsageFlags usage, bool both_queues) {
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
		info             = static_cast<const VkImageCreateInfo&>(ci); // (for FidelityFX, which does not ask who shares it)
		if (both_queues) graphics.ShareWithPresentQueue(ci);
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
	struct Wanted {
		Size       measured;
		vk::Format format = vk::Format::eUndefined;
	};
	Context(Libs::Graphics::GraphicContext& g, bool both_queues): graphics(g), both_queues(both_queues) {}
	~Context();
	Context(const Context&)            = delete;
	Context& operator=(const Context&) = delete;

	[[nodiscard]] const char* Make(const Wanted& wanted); // null: made; else what could not be
	[[nodiscard]] bool        MakeColorView();
	[[nodiscard]] bool        Serves(const Wanted& w) const { return w.measured == measured && w.format == format; }

	Libs::Graphics::GraphicContext&                graphics;
	const bool                                     both_queues;
	VkDeviceContext                                device {};
	std::unique_ptr<uint8_t, decltype(&std::free)> scratch {nullptr, &std::free}; // the backend's own
	FfxInterface                                   backend {};
	alignas(64) FfxOpticalflowContext              flow {};
	bool                                           created = false; // `flow`
	bool                                           fresh   = true;  // the images are in no layout yet
	Size                                           measured, grid;
	vk::Format                                     format = vk::Format::eUndefined;
	OwnImage                                       color, vectors, scene_change; // the frame at half size; the result
	vk::ImageView                                  color_view = nullptr;        // both queues: for the pass that scales
};

OpticalFlow::Context::~Context() {
	if (created) ffxOpticalflowContextDestroy(&flow);
	if (color_view) graphics.device.destroyImageView(color_view);
	for (auto* i: {&color, &vectors, &scene_change}) {
		if (i->image.image) graphics.DeleteImage(i->image);
	}
}

bool OpticalFlow::Context::MakeColorView() {
	vk::ImageViewCreateInfo view {};
	view.image            = color.image.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = format;
	view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	const auto made       = graphics.device.createImageView(view);
	if (made.result == vk::Result::eSuccess) color_view = made.value;
	return made.result == vk::Result::eSuccess;
}

const char* OpticalFlow::Context::Make(const Wanted& wanted) {
	const double began      = MonoSec();
	device.vkDevice         = static_cast<VkDevice>(graphics.device);
	device.vkPhysicalDevice = static_cast<VkPhysicalDevice>(graphics.physical_device);
	device.vkDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
	if (both_queues && graphics.present_queue != nullptr) {
		device.kytySharedFamilies    = graphics.both_queue_families.data();
		device.kytySharedFamilyCount = static_cast<uint32_t>(graphics.both_queue_families.size());
	}
	const size_t size       = (ffxGetScratchMemorySizeVK(device.vkPhysicalDevice, 1) + 63u) & ~size_t {63};
	scratch.reset(static_cast<uint8_t*>(std::aligned_alloc(64, size)));
	if (!scratch) return "no memory for the FidelityFX backend";
	std::memset(scratch.get(), 0, size);
	if (ffxGetInterfaceVK(&backend, ffxGetDeviceVK(&device), scratch.get(), size, 1) != FFX_OK) return "the FidelityFX Vulkan backend did not start";
	FfxOpticalflowContextDescription description {};
	description.backendInterface = backend;
	description.resolution       = {wanted.measured.w, wanted.measured.h};
	if (ffxOpticalflowContextCreate(&flow, &description) != FFX_OK) return "the optical-flow context could not be created";
	created               = true;
	measured              = wanted.measured;
	format                = wanted.format;
	grid                  = VectorGrid(measured);
	const auto input      = vk::ImageUsageFlagBits::eSampled | (both_queues ? vk::ImageUsageFlagBits::eStorage : vk::ImageUsageFlagBits::eTransferDst);
	constexpr auto kOutput =
	    vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
	if (!color.Create(graphics, format, measured, input, both_queues) || (both_queues && !MakeColorView()) || !vectors.Create(graphics, vk::Format::eR16G16Sint, grid, kOutput, both_queues) ||
	    !scene_change.Create(graphics, vk::Format::eR32Uint, {3, 1}, kOutput, both_queues)) {
		return "its images could not be created";
	}
	std::fprintf(stderr,
	             "[MAKO FG] motion: FSR 3 optical flow (KYTY_MAKO_FG_VARIANT=flow, the default; FidelityFX optical flow, AMD, MIT) at %ux%u, %ux%u vectors, "
	             "on the frame MAKO FG interpolates; the title's depth orders surfaces; made in %.0f ms\n",
	             measured.w, measured.h, grid.w, grid.h, (MonoSec() - began) * 1e3);
	return nullptr;
}

struct OpticalFlow::Making {
	Making(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, bool both_queues)
	    : context(errands, [&scheduler](uint64_t tick) { return scheduler.IsFree(tick); }, [&graphics, both_queues, why = why](const Context::Wanted& wanted) {
		      auto        made   = std::make_unique<Context>(graphics, both_queues);
		      const char* failed = made->Make(wanted);
		      why->store(failed);
		      return failed == nullptr ? std::move(made) : nullptr;
	      }) {}

	const std::shared_ptr<std::atomic<const char*>> why = std::make_shared<std::atomic<const char*>>(nullptr); // the last one could not be made
	MadeAside<Context>                              context;
};

bool OpticalFlow::Built() {
	return true;
}

OpticalFlow::OpticalFlow(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, bool asked, bool both_queues)
    : m_asked(asked), m_both_queues(both_queues), m_making(std::make_unique<Making>(graphics, scheduler, errands, both_queues)) {}

OpticalFlow::~OpticalFlow() = default;

OpticalFlow::Context& OpticalFlow::Now() {
	return *m_making->context.Now();
}

bool OpticalFlow::Ensure(const Frame& frame, uint64_t last_tick) {
	if (m_failed) return false;
	using Is     = MadeAside<Context>::Is;
	const Is now = m_making->context.For({MeasuredSize({frame.extent.width, frame.extent.height}), frame.format}, last_tick);
	if (now != Is::There) m_has_frame = false;
	if (now == Is::Failed) return Fail(m_making->why->load());
	return now != Is::Coming;
}

void OpticalFlow::Destroy() {
	m_making->context.Free();
}

// The frame, scaled to the measured size.
void OpticalFlow::TakeFrame(vk::CommandBuffer command, const Passes& passes, const Passes::Sets& sets, const Frame& frame) {
	constexpr auto kAll  = vk::PipelineStageFlagBits::eAllCommands;
	constexpr auto kNone = vk::ImageLayout::eUndefined, kRead = vk::ImageLayout::eShaderReadOnlyOptimal, kCopied = vk::ImageLayout::eTransferDstOptimal;
	const auto     written = m_both_queues ? vk::ImageLayout::eGeneral : kCopied;
	auto&          o       = Now();
	const std::array<vk::ImageMemoryBarrier, 3> before {Move(o.color, o.fresh ? kNone : kRead, written), Move(o.vectors, kNone, vk::ImageLayout::eGeneral),
	                                                    Move(o.scene_change, kNone, vk::ImageLayout::eGeneral)};
	command.pipelineBarrier(kAll, kAll, {}, {}, {}, vk::ArrayProxy<const vk::ImageMemoryBarrier>(o.fresh ? 3 : 1, before.data()));
	const vk::Offset3D measured {static_cast<int32_t>(o.measured.w), static_cast<int32_t>(o.measured.h), 1};
	if (m_both_queues) {
		const std::array<int32_t, 2> constants {measured.x, measured.y};
		passes.Record(command, sets, Pass::Scale, {passes.Filtered(frame.view), Passes::Storage(o.color_view)}, constants, Passes::Tiles8(o.measured.w, o.measured.h));
	} else {
		vk::ImageBlit scale {};
		scale.srcSubresource = scale.dstSubresource = kWhole;
		scale.srcOffsets[1]                         = vk::Offset3D {static_cast<int32_t>(frame.extent.width), static_cast<int32_t>(frame.extent.height), 1};
		scale.dstOffsets[1]                         = measured;
		command.blitImage(frame.image, vk::ImageLayout::eGeneral, o.color.image.image, kCopied, scale, vk::Filter::eLinear);
	}
	command.pipelineBarrier(kAll, kAll, {}, {}, {}, Move(o.color, written, kRead));
	o.fresh = false;
}

bool OpticalFlow::Measure(vk::CommandBuffer command, bool hdr) {
	auto&                             o = Now();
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

bool OpticalFlow::Record(vk::CommandBuffer command, const Passes& passes, const Passes::Sets& sets, const Frame& frame, uint64_t last_tick, vk::Buffer tensor, FlowConstants* flow) {
	if (!Ensure(frame, last_tick)) return false;
	FullBarrier(command); // the frame: written by the copy or the HUD-less pass
	TakeFrame(command, passes, sets, frame);
	if (!Measure(command, frame.format == vk::Format::eA2B10G10R10UnormPack32)) return Fail("the optical-flow dispatch failed");
	const bool first = !m_has_frame;
	m_has_frame      = true;
	if (first) return false; // no previous frame yet: this pair keeps the title's motion
	const auto& o = Now();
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
struct OpticalFlow::Making {};

bool OpticalFlow::Built() {
	return false;
}
OpticalFlow::OpticalFlow(Libs::Graphics::GraphicContext& /*graphics*/, Libs::Graphics::CommandScheduler& /*scheduler*/, Errands& /*errands*/, bool asked, bool both_queues)
    : m_asked(asked), m_both_queues(both_queues) {}
OpticalFlow::~OpticalFlow() = default;
bool OpticalFlow::Record(vk::CommandBuffer /*command*/, const Passes& /*passes*/, const Passes::Sets& /*sets*/, const Frame& /*frame*/, uint64_t /*last_tick*/, vk::Buffer /*tensor*/, FlowConstants* /*flow*/) {
	return Fail("this build has no FidelityFX SDK (KYTY_NATIVE_UPSCALER off)");
}
void OpticalFlow::Destroy() {}

#endif

} // namespace Picture::FrameGen::Mako
