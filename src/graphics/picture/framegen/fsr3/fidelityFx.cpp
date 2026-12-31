#include "graphics/picture/framegen/fsr3/fidelityFx.h"

#include <cstring>

// Runs a FidelityFX call. One that fails ends the generator, with the call's text in the log, and the function it stands in returns false.
#define KYTY_FFX(call)                                                                                                                 \
	do {                                                                                                                                \
		if (const FfxErrorCode ffx_error = (call); ffx_error != FFX_OK) {                                                               \
			health.Fail("%s failed (0x%x)", #call, static_cast<unsigned>(ffx_error));                                                   \
			return false;                                                                                                               \
		}                                                                                                                               \
	} while (false)

FfxErrorCode GetDeviceCapabilitiesVK(FfxInterface* backendInterface, FfxDeviceCapabilities* deviceCapabilities); // the Vulkan backend's (ffx_vk.cpp), in no header

namespace Picture::FrameGen::Fsr3 {
namespace {

// PQ frames: FSR works on linear light scaled to this peak (it converts PQ to linear, interpolates and goes back with the same factor, so the
// value sets only the range its luminance-based steps see). A typical HDR TV's peak.
constexpr float kHdrPeakNits = 1000.0f;

FfxBackbufferTransferFunction TransferFunction(Encoding e) {
	if (e.pq) return FFX_BACKBUFFER_TRANSFER_FUNCTION_PQ;
	return e.linear ? FFX_BACKBUFFER_TRANSFER_FUNCTION_SCRGB : FFX_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
}

FfxResource Resource(vk::Image image, const VkImageCreateInfo& info, const wchar_t* name, FfxResourceUsage usage, FfxResourceStates state) {
	return ffxGetResourceVK(static_cast<VkImage>(image), ffxGetImageResourceDescriptionVK(static_cast<VkImage>(image), info, usage), name, state);
}

// FidelityFX takes 16-bit shaders where the device could have them; whether it is to use them is for Settings::half_precision to say.
FfxErrorCode CapabilitiesWithoutHalf(FfxInterface* backend, FfxDeviceCapabilities* out) {
	const FfxErrorCode error = GetDeviceCapabilitiesVK(backend, out);
	out->fp16Supported       = false;
	return error;
}

} // namespace

float MaxLuminance(Encoding e) {
	if (e.pq) return kHdrPeakNits;
	return e.linear ? 80.0f : 1.0f; // FidelityFX divides scRGB by (max - min) / 80: a range of 0 to 80 leaves linear SDR as it is
}

FfxResource ReadResource(const OwnedImage& image, const wchar_t* name, bool lasting) {
	auto r = Resource(image.Get(), image.info, name, FFX_RESOURCE_USAGE_READ_ONLY, FFX_RESOURCE_STATE_COMPUTE_READ);
	if (lasting) r.description.flags = static_cast<FfxResourceFlags>(r.description.flags | KYTY_FFX_RESOURCE_FLAG_STATIC_VIEW);
	return r;
}
FfxResource ReadResource(const Target& frame, const wchar_t* name) {
	return Resource(frame.image, InfoOf(frame.format, frame.extent, frame.usage), name, FFX_RESOURCE_USAGE_READ_ONLY, FFX_RESOURCE_STATE_COMPUTE_READ);
}
FfxResource WriteResource(const Target& frame, const wchar_t* name) {
	return Resource(frame.image, InfoOf(frame.format, frame.extent, frame.usage), name, FFX_RESOURCE_USAGE_UAV, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
}

bool FidelityFx::MakeBackend() {
	device_context.vkDevice         = static_cast<VkDevice>(g.device);
	device_context.vkPhysicalDevice = static_cast<VkPhysicalDevice>(g.physical_device);
	device_context.vkDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
	if (queues == Queues::Any && g.present_queue != nullptr) {
		device_context.kytySharedFamilies    = g.both_queue_families.data();
		device_context.kytySharedFamilyCount = static_cast<uint32_t>(g.both_queue_families.size());
	}
	const size_t size               = (ffxGetScratchMemorySizeVK(device_context.vkPhysicalDevice, 3) + 63u) & ~size_t {63};
	scratch.reset(static_cast<uint8_t*>(std::aligned_alloc(64, size)));
	if (!scratch) {
		health.Fail("no memory for FidelityFX's own %zu KiB", size >> 10u);
		return false;
	}
	std::memset(scratch.get(), 0, size);
	KYTY_FFX(ffxGetInterfaceVK(&backend, ffxGetDeviceVK(&device_context), scratch.get(), size, 3)); // (3 contexts: flow, interpolation, shared)
	if (!half) backend.fpGetDeviceCapabilities = CapabilitiesWithoutHalf;
	return true;
}

bool FidelityFx::MakeShared() {
	auto& b = backend;
	KYTY_FFX(b.fpCreateBackendContext(&b, FFX_EFFECT_SHAREDRESOURCES, nullptr, &shared));
	has_shared = true;
	FfxOpticalflowSharedResourceDescriptions flow_resources {};
	KYTY_FFX(ffxOpticalflowGetSharedResourceDescriptions(&optical_flow, &flow_resources));
	KYTY_FFX(b.fpCreateResource(&b, &flow_resources.opticalFlowVector, shared, &flow_vectors));
	KYTY_FFX(b.fpCreateResource(&b, &flow_resources.opticalFlowSCD, shared, &scene_change));
	FfxFrameInterpolationSharedResourceDescriptions resources {};
	KYTY_FFX(ffxFrameInterpolationGetSharedResourceDescriptions(&interpolation, &resources));
	KYTY_FFX(b.fpCreateResource(&b, &resources.dilatedDepth, shared, &dilated_depth));
	KYTY_FFX(b.fpCreateResource(&b, &resources.dilatedMotionVectors, shared, &dilated_motion));
	KYTY_FFX(b.fpCreateResource(&b, &resources.reconstructedPrevNearestDepth, shared, &previous_depth));
	return true;
}

bool FidelityFx::Make(const Sizes& sizes) {
	created = MakeBackend() && MakeContexts(sizes) && MakeShared();
	if (!created) Free();
	return created;
}

// (One that fails leaves nothing of its own.)
bool FidelityFx::MakeContexts(const Sizes& sizes) {
	FfxOpticalflowContextDescription flow {};
	flow.backendInterface = backend;
	flow.resolution       = {sizes.flow.width, sizes.flow.height};
	KYTY_FFX(ffxOpticalflowContextCreate(&optical_flow, &flow));
	has_flow = true;

	const bool fill_weights_apart = fill_image == Settings::FillImage::Always ||
	                                (fill_image == Settings::FillImage::TenBit && sizes.format == vk::Format::eA2B10G10R10UnormPack32);
	FfxFrameInterpolationContextDescription description {};
	description.flags = ((sizes.depth & 1u) != 0 ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INVERTED : 0u) |
	                    ((sizes.depth & 2u) != 0 ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INFINITE : 0u) |
	                    (sizes.pq ? FFX_FRAMEINTERPOLATION_ENABLE_HDR_COLOR_INPUT : 0u) |
	                    (filtered_reads ? KYTY_FFX_FRAMEINTERPOLATION_FILTERED_READS : 0u) | // (Interpolate always asks for the whole picture)
	                    (fill_weights_apart ? KYTY_FFX_FRAMEINTERPOLATION_FILL_IMAGE : 0u);
	description.maxRenderSize                     = {sizes.guides.width, sizes.guides.height};
	description.displaySize                       = {sizes.frame.width, sizes.frame.height};
	description.backBufferFormat                  = ffxGetSurfaceFormatVK(static_cast<VkFormat>(sizes.format));
	description.previousInterpolationSourceFormat = description.backBufferFormat;
	description.backendInterface                  = backend;
	KYTY_FFX(ffxFrameInterpolationContextCreate(&interpolation, &description));
	has_interpolation = true;
	made_for          = sizes;
	return true;
}

void FidelityFx::Free() {
	auto& b = backend;
	for (auto* r: {&flow_vectors, &scene_change, &dilated_depth, &dilated_motion, &previous_depth}) {
		if (r->internalIndex) b.fpDestroyResource(&b, *r, shared);
		*r = {};
	}
	if (has_shared) b.fpDestroyBackendContext(&b, shared);
	if (has_interpolation) ffxFrameInterpolationContextDestroy(&interpolation);
	if (has_flow) ffxOpticalflowContextDestroy(&optical_flow);
	has_shared = has_interpolation = has_flow = created = false;
	scratch.reset();
}

bool FidelityFx::StorePrevious(vk::CommandBuffer command, const FfxResource& pr) {
	const auto list = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
	KYTY_FFX(ffxFrameInterpolationKytyStorePrevious(&interpolation, list, &pr));
	return true;
}

bool FidelityFx::Prepare(vk::CommandBuffer command, const Guides& f, const FfxResource& depth, const FfxResource& motion, uint64_t id) {
	auto&                                   b = backend;
	FfxFrameInterpolationPrepareDescription prepare {};
	prepare.commandList             = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
	prepare.renderSize              = {f.depth.width, f.depth.height};
	prepare.jitterOffset            = {f.jitter[0], f.jitter[1]};
	prepare.motionVectorScale       = {f.mv_scale[0], f.mv_scale[1]}; // the game's own, as its upscaler takes them
	prepare.frameTimeDelta          = f.frame_ms;
	prepare.cameraNear              = f.near_plane;
	prepare.cameraFar               = f.far_plane;
	prepare.viewSpaceToMetersFactor = 1.0f;
	prepare.cameraFovAngleVertical  = f.fov_y;
	prepare.depth                   = depth;
	prepare.motionVectors           = motion;
	prepare.frameID                 = id;
	prepare.dilatedDepth            = b.fpGetResource(&b, dilated_depth);
	prepare.dilatedMotionVectors    = b.fpGetResource(&b, dilated_motion);
	prepare.reconstructedPrevDepth  = b.fpGetResource(&b, previous_depth);
	KYTY_FFX(ffxFrameInterpolationPrepare(&interpolation, &prepare));
	return true;
}

bool FidelityFx::Flow(vk::CommandBuffer command, const FfxResource& color, Encoding encoding, bool reset) {
	auto&                             b = backend;
	FfxOpticalflowDispatchDescription flow {};
	flow.commandList                = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
	flow.color                      = color;
	flow.opticalFlowVector          = b.fpGetResource(&b, flow_vectors);
	flow.opticalFlowSCD             = b.fpGetResource(&b, scene_change);
	flow.reset                      = reset;
	flow.backbufferTransferFunction = TransferFunction(encoding);
	flow.minMaxLuminance            = {0.0f, MaxLuminance(encoding)};
	KYTY_FFX(ffxOpticalflowContextDispatch(&optical_flow, &flow));
	return true;
}

bool FidelityFx::Interpolate(vk::CommandBuffer command, const Guides& f, const Frame& frame, Encoding encoding) {
	auto&                                    b  = backend;
	const auto                               fv = b.fpGetResource(&b, flow_vectors);
	FfxFrameInterpolationDispatchDescription d {};
	d.commandList                     = ffxGetCommandListVK(static_cast<VkCommandBuffer>(command));
	d.displaySize                     = {made_for.frame.width, made_for.frame.height};
	d.renderSize                      = {f.depth.width, f.depth.height};
	d.currentBackBuffer               = frame.real;
	d.currentBackBuffer_HUDLess       = frame.without_hud; // FSR interpolates this, and takes the HUD from the real frame where they differ
	d.output                          = frame.output;
	d.interpolationRect               = {0, 0, static_cast<int32_t>(made_for.frame.width), static_cast<int32_t>(made_for.frame.height)};
	d.opticalFlowVector               = fv;
	d.opticalFlowSceneChangeDetection = b.fpGetResource(&b, scene_change);
	d.opticalFlowBufferSize           = {fv.description.width, fv.description.height};
	d.opticalFlowScale                = {1.0f / static_cast<float>(made_for.flow.width), 1.0f / static_cast<float>(made_for.flow.height)};
	d.opticalFlowBlockSize            = 8;
	d.cameraNear                      = f.near_plane;
	d.cameraFar                       = f.far_plane;
	d.cameraFovAngleVertical          = f.fov_y;
	d.viewSpaceToMetersFactor         = 1.0f;
	d.frameTimeDelta                  = f.frame_ms;
	d.reset                           = frame.reset;
	d.backBufferTransferFunction      = TransferFunction(encoding);
	d.minMaxLuminance[0]              = 0.0f;
	d.minMaxLuminance[1]              = MaxLuminance(encoding);
	d.frameID                         = frame.id;
	d.dilatedDepth                    = b.fpGetResource(&b, dilated_depth);
	d.dilatedMotionVectors            = b.fpGetResource(&b, dilated_motion);
	d.reconstructedPrevDepth          = b.fpGetResource(&b, previous_depth);
	d.kytyPhase                       = frame.phase;
	d.kytyFlags                       = frame.keep_previous ? KYTY_FI_DISPATCH_NO_STORE : 0u;
	for (size_t i = 0; i < local.size(); i++) d.kytyLocal[i] = local[i];
	KYTY_FFX(ffxFrameInterpolationDispatch(&interpolation, &d));
	return true;
}

} // namespace Picture::FrameGen::Fsr3
