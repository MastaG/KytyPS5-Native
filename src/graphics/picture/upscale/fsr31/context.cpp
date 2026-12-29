#include "graphics/picture/upscale/fsr31/context.h"

#include <cstring>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/fsr31/frameRules.h"

FfxErrorCode GetDeviceCapabilitiesVK(FfxInterface* backendInterface, FfxDeviceCapabilities* deviceCapabilities); // the Vulkan backend's (ffx_vk.cpp), in no header

namespace Picture::Upscale::Fsr31 {
namespace {

// FidelityFX takes 16-bit shaders where the device has them; whether it is to is for Settings::half_precision to say.
FfxErrorCode CapabilitiesWithoutHalf(FfxInterface* backend, FfxDeviceCapabilities* out) {
	const FfxErrorCode error = GetDeviceCapabilitiesVK(backend, out);
	out->fp16Supported       = false;
	return error;
}

double MiB(uint64_t bytes) {
	return static_cast<double>(bytes) / static_cast<double>(kMiB);
}

// FidelityFX's own messages: the first few of this process. It hands on no pointer of ours, so no object can count them.
void OnMessage(FfxMsgType type, const wchar_t* message) {
	static FirstFew few(16);
	if (!few()) return;
	char text[512] {};
	std::wcstombs(text, message != nullptr ? message : L"", sizeof(text) - 1);
	for (char& c: text) {
		if (c == '"' || c == '\\' || (c != 0 && c < 0x20)) c = '\'';
	}
	LogJson("{\"event\":\"fsr3_message\",\"type\":\"%s\",\"text\":\"%s\"}", type == FFX_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
}

VkFormat FormatOf(FfxSurfaceFormat format) { // of the images it leaves to its caller
	switch (format) {
		case FFX_SURFACE_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
		case FFX_SURFACE_FORMAT_R16G16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
		case FFX_SURFACE_FORMAT_R32_UINT: return VK_FORMAT_R32_UINT;
		default: return VK_FORMAT_UNDEFINED;
	}
}

FfxResource Resource(const Image& i, const wchar_t* name, FfxResourceUsage usage) {
	return ffxGetResourceVK(reinterpret_cast<void*>(i.image), ffxGetImageResourceDescriptionVK(i.image, i.info, usage), name,
	                        FFX_RESOURCE_STATE_UNORDERED_ACCESS);
}
FfxResource Reads(const Image& i, const wchar_t* name) {
	return Resource(i, name, FFX_RESOURCE_USAGE_READ_ONLY);
}
FfxResource Writes(const Image& i, const wchar_t* name) {
	return Resource(i, name, FFX_RESOURCE_USAGE_UAV);
}

} // namespace

bool Context::Did(FfxErrorCode e) {
	if (e == static_cast<FfxErrorCode>(FFX_ERROR_OUT_OF_MEMORY) || e == static_cast<FfxErrorCode>(FFX_ERROR_INSUFFICIENT_MEMORY)) device_.Short().Note();
	return e == FFX_OK;
}

void Context::Free() {
	if (made_) ffxFsr3UpscalerContextDestroy(&context_);
	made_ = false;
}

bool Context::Make(const Wire::WireLayout& layout) {
	if (!MakeBackend() || !Create(layout)) return false;
	if (MakeWorkingImages()) return true;
	Free();
	return false;
}

bool Context::MakeBackend() {
	const size_t bytes = ffxGetScratchMemorySizeVK(device_.Physical(), FFX_FSR3UPSCALER_CONTEXT_COUNT);
	scratch_.reset(std::aligned_alloc(64, (bytes + 63) & ~size_t {63}));
	if (!scratch_) {
		device_.Short().Note();
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"no memory for FidelityFX\",\"bytes\":%zu}", bytes);
		return false;
	}
	std::memset(scratch_.get(), 0, bytes);
	ffx_device_ = {device_.Get(), device_.Physical(), device_.Loader()};
	if (Did(ffxGetInterfaceVK(&backend_, ffxGetDeviceVK(&ffx_device_), scratch_.get(), bytes, FFX_FSR3UPSCALER_CONTEXT_COUNT))) {
		if (!half_) backend_.fpGetDeviceCapabilities = CapabilitiesWithoutHalf;
		return true;
	}
	LogJson("{\"event\":\"fsr3_error\",\"what\":\"ffxGetInterfaceVK\"}");
	return false;
}

bool Context::Create(const Wire::WireLayout& layout) {
	FfxFsr3UpscalerContextDescription d {};
	// The layout's flags are the FidelityFX API's (FFX_UPSCALE_ENABLE_*). Bits 0 to 6 are FSR 3's own too: HDR, display-size vectors, jitter
	// cancellation, inverted depth, infinite depth, auto exposure, dynamic resolution.
	d.flags            = layout.flags & 0x7fu;
	d.maxRenderSize    = {layout.r[Wire::kColor].w, layout.r[Wire::kColor].h};
	d.maxUpscaleSize   = {layout.r[Wire::kOutput].w, layout.r[Wire::kOutput].h};
	d.fpMessage        = OnMessage;
	d.backendInterface = backend_;
	const double         began = MonoSec();
	const FfxErrorCode   e     = ffxFsr3UpscalerContextCreate(&context_, &d);
	FfxEffectMemoryUsage memory {};
	made_ = Did(e);
	if (made_) ffxFsr3UpscalerContextGetGpuMemoryUsage(&context_, &memory);
	LogJson("{\"event\":\"fsr3_context\",\"status\":%d,\"version\":\"%d.%d.%d\",\"flags\":\"0x%x\",\"fp16\":%d,\"max_render\":[%u,%u],\"output\":[%u,%u],"
	        "\"memory_mib\":%.1f,\"aliasable_mib\":%.1f,\"ms\":%.1f}",
	        static_cast<int>(e), FFX_FSR3UPSCALER_VERSION_MAJOR, FFX_FSR3UPSCALER_VERSION_MINOR, FFX_FSR3UPSCALER_VERSION_PATCH, d.flags, half_ ? 1 : 0,
	        d.maxRenderSize.width, d.maxRenderSize.height, d.maxUpscaleSize.width, d.maxUpscaleSize.height, MiB(memory.totalUsageInBytes),
	        MiB(memory.aliasableUsageInBytes), (MonoSec() - began) * 1e3);
	return made_;
}

// FidelityFX calls them shared, as other effects of a frame could read them too. Nobody else does here.
bool Context::MakeWorkingImages() {
	FfxFsr3UpscalerSharedResourceDescriptions d {};
	if (ffxFsr3UpscalerGetSharedResourceDescriptions(&context_, &d) != FFX_OK) {
		LogJson("{\"event\":\"fsr3_error\",\"what\":\"shared resource descriptions\"}");
		return false;
	}
	const auto wanted = [](const FfxCreateResourceDescription& r) {
		const FfxResourceDescription& i = r.resourceDescription;
		return Images::Wanted {FormatOf(i.format), 1000 + static_cast<uint32_t>(i.format), {i.width, i.height}}; // (1000: not a T#'s number)
	};
	std::array<Images::Wanted, Images::kWorking> all;
	all[Images::kDilatedDepth]  = wanted(d.dilatedDepth);
	all[Images::kDilatedMotion] = wanted(d.dilatedMotionVectors);
	all[Images::kPreviousDepth] = wanted(d.reconstructedPrevNearestDepth);
	if (!images_.MakeWorking(all)) return false;
	LogJson("{\"event\":\"fsr3_shared\",\"mib\":%.1f}", MiB(images_.WorkingBytes()));
	return true;
}

bool Context::Record(VkCommandBuffer command, const Wire::WireFrame& f) {
	const Camera                       camera  = CameraOf(f);
	const Sharpening                   sharpen = SharpeningOf(f);
	FfxFsr3UpscalerDispatchDescription d {};
	d.commandList                   = ffxGetCommandListVK(command);
	d.color                         = Reads(images_.Shared(Wire::kColor), L"FSR3_InputColor");
	d.depth                         = Reads(images_.Shared(Wire::kDepth), L"FSR3_InputDepth");
	d.motionVectors                 = Reads(images_.Shared(Wire::kMotion), L"FSR3_InputMotionVectors");
	d.reactive                      = Reads(images_.Shared(Wire::kReactive), L"FSR3_InputReactiveMap");
	d.transparencyAndComposition    = Reads(images_.Shared(Wire::kComposition), L"FSR3_TransparencyAndCompositionMap");
	d.output                        = Writes(images_.Shared(Wire::kOutput), L"FSR3_UpscaledOutput");
	d.dilatedDepth                  = Writes(images_.Own(Images::kDilatedDepth), L"FSR3_DilatedDepth");
	d.dilatedMotionVectors          = Writes(images_.Own(Images::kDilatedMotion), L"FSR3_DilatedMotionVectors");
	d.reconstructedPrevNearestDepth = Writes(images_.Own(Images::kPreviousDepth), L"FSR3_ReconstructedPrevNearestDepth");
	// (No exposure image, as with the helper: FSR 3's default, with the game's pre-exposure.)
	d.jitterOffset            = {f.jitter[0], f.jitter[1]};
	d.motionVectorScale       = {f.mv_scale[0], f.mv_scale[1]};
	d.renderSize              = {f.rw, f.rh};
	d.upscaleSize             = {f.ow, f.oh};
	d.frameTimeDelta          = f.frame_ms;
	d.preExposure             = PreExposureOf(f);
	d.reset                   = f.reset != 0;
	d.cameraNear              = camera.near_plane;
	d.cameraFar               = camera.far_plane;
	d.cameraFovAngleVertical  = camera.fov_y;
	d.viewSpaceToMetersFactor = camera.metres_per_unit;
	d.enableSharpening        = sharpen.on;
	d.sharpness               = sharpen.amount;
	if (!told_) {
		told_ = true;
		LogJson("{\"event\":\"fsr3_camera\",\"camera\":\"%s\",\"near\":%g,\"far\":%g,\"fov\":%g,\"meters\":%g,\"sharpen\":%d,\"sharpness\":%g}",
		        camera.from_game ? "title" : "default", static_cast<double>(camera.near_plane), static_cast<double>(camera.far_plane),
		        static_cast<double>(camera.fov_y), static_cast<double>(camera.metres_per_unit), sharpen.on ? 1 : 0,
		        static_cast<double>(sharpen.amount));
	}
	const FfxErrorCode e = ffxFsr3UpscalerContextDispatch(&context_, &d);
	if (Did(e)) return true;
	LogJson("{\"event\":\"fsr3_error\",\"what\":\"dispatch\",\"status\":%d,\"invocation\":%llu}", static_cast<int>(e),
	        static_cast<unsigned long long>(f.id));
	return false;
}

} // namespace Picture::Upscale::Fsr31
