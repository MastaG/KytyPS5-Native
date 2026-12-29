// fg_bench: replays dumps of the FSR 3 frame generator's inputs (KYTY_FRAMEGEN_DUMP) through the FidelityFX build of this tree, without a game:
// the GPU time of each pass, 32-bit shaders against half precision in turns in one process, and the generated pictures on disk (compare.py).
//
// fg_bench <dump dir> <first n> <count> [--loops N] [--hdr 0|1] [--depth FLAGS] [--out DIR] [--divisor D] [--same] [--a SIDE] [--b SIDE] [--stats [--code DIR]]
//   --a, --b: what each side runs: "32-bit", "half", "reads" (the main pass reads through the texture filter) or "half+reads". Its pictures are
//   full-*.raw (a) and half-*.raw (b).
//   --local-a, --local-b: a side's fallbacks to the current frame (Side::local; default 15, all of them).
//   --bare-b: side b gets the frame without HUD alone, so its pictures have none.
//   --hud-b still|moves: that, and the emulator's own HUD step (hud_put.h) puts the HUD on, as with KYTY_FRAMEGEN_HUD_MOVES=1; still: as if every frame were the
//   first. Its time is in that of the whole picture. (hud_paste.py)
//   --same: both sides alike (how far two equal sides differ: the noise).
#include "hud_put.h"

#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <FidelityFX/host/ffx_frameinterpolation.h>
#include <FidelityFX/host/ffx_opticalflow.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#define CHECK(x)                                                                    \
	do {                                                                            \
		if (const auto r_ = (x); r_ != 0) {                                         \
			std::fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, (int)r_); \
			std::exit(1);                                                           \
		}                                                                           \
	} while (0)

extern "C" { // (what ffxVulkanCalls.cpp is to the emulator)
void kyty_ffx_vkGetPhysicalDeviceFeatures(VkPhysicalDevice d, VkPhysicalDeviceFeatures* f) { vkGetPhysicalDeviceFeatures(d, f); }
void kyty_ffx_vkGetPhysicalDeviceFeatures2(VkPhysicalDevice d, VkPhysicalDeviceFeatures2* f) { vkGetPhysicalDeviceFeatures2(d, f); }
void kyty_ffx_vkGetPhysicalDeviceProperties(VkPhysicalDevice d, VkPhysicalDeviceProperties* p) { vkGetPhysicalDeviceProperties(d, p); }
void kyty_ffx_vkGetPhysicalDeviceProperties2(VkPhysicalDevice d, VkPhysicalDeviceProperties2* p) { vkGetPhysicalDeviceProperties2(d, p); }
void kyty_ffx_vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice d, VkPhysicalDeviceMemoryProperties* p) {
	vkGetPhysicalDeviceMemoryProperties(d, p);
	// (The backend wants device memory the host cannot see. A software device has one type for all: it is shown twice, the second time as such;
	// Requirements and Allocate below know.)
	if (p->memoryTypeCount == 1) {
		p->memoryTypes[1] = p->memoryTypes[0];
		p->memoryTypes[1].propertyFlags &= ~VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
		p->memoryTypeCount = 2;
	}
}
VkResult kyty_ffx_vkEnumerateDeviceExtensionProperties(VkPhysicalDevice d, const char* l, uint32_t* n, VkExtensionProperties* p) {
	return vkEnumerateDeviceExtensionProperties(d, l, n, p);
}
PFN_vkVoidFunction kyty_ffx_vkGetDeviceProcAddr(VkDevice d, const char* n) { return vkGetDeviceProcAddr(d, n); }
}

namespace {

VkDevice         dev;
VkPhysicalDevice phys;
VkQueue          queue;
VkQueryPool      queries;
float            tick_ns;

// ---- Timestamps around every dispatch of the backend, by the name of its pipeline.
constexpr uint32_t                kQueries = 256;
bool                              isolate  = false; // a full barrier after each dispatch, so that a pass is timed alone
uint32_t                          used     = 0;
std::vector<std::string>          names; // of the dispatches of this command buffer
std::map<VkPipeline, std::string> pipelines;
std::string                       bound;
FfxCreatePipelineFunc             real_create_pipeline;
FfxGetDeviceCapabilitiesFunc      real_capabilities;
bool                              half_now = false; // for the contexts being made

void FullBarrier(VkCommandBuffer c) {
	VkMemoryBarrier b {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
	                   VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
	vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}
void VKAPI_CALL BindPipeline(VkCommandBuffer c, VkPipelineBindPoint p, VkPipeline pipe) {
	bound = pipelines[pipe];
	vkCmdBindPipeline(c, p, pipe);
}
void VKAPI_CALL Dispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) {
	if (!isolate) return vkCmdDispatch(c, x, y, z);
	FullBarrier(c);
	vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, used++);
	vkCmdDispatch(c, x, y, z);
	FullBarrier(c);
	vkCmdWriteTimestamp(c, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, used++);
	names.push_back(bound);
}
bool OneMemoryType() {
	VkPhysicalDeviceMemoryProperties p;
	vkGetPhysicalDeviceMemoryProperties(phys, &p);
	return p.memoryTypeCount == 1;
}
void VKAPI_CALL ImageRequirements(VkDevice d, VkImage i, VkMemoryRequirements* r) {
	vkGetImageMemoryRequirements(d, i, r);
	r->memoryTypeBits = 3;
}
void VKAPI_CALL BufferRequirements(VkDevice d, VkBuffer i, VkMemoryRequirements* r) {
	vkGetBufferMemoryRequirements(d, i, r);
	r->memoryTypeBits = 3;
}
VkResult VKAPI_CALL Allocate(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* c, VkDeviceMemory* m) {
	auto info            = *i;
	info.memoryTypeIndex = 0;
	return vkAllocateMemory(d, &info, c, m);
}
extern bool stats; // (below)
VkResult VKAPI_CALL CreatePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline*);
PFN_vkVoidFunction VKAPI_CALL ProcAddr(VkDevice d, const char* name) {
	if (static const bool one = OneMemoryType(); one) {
		if (!std::strcmp(name, "vkGetImageMemoryRequirements")) return reinterpret_cast<PFN_vkVoidFunction>(&ImageRequirements);
		if (!std::strcmp(name, "vkGetBufferMemoryRequirements")) return reinterpret_cast<PFN_vkVoidFunction>(&BufferRequirements);
		if (!std::strcmp(name, "vkAllocateMemory")) return reinterpret_cast<PFN_vkVoidFunction>(&Allocate);
	}
	if (stats && !std::strcmp(name, "vkCreateComputePipelines")) return reinterpret_cast<PFN_vkVoidFunction>(&CreatePipelines);
	if (!std::strcmp(name, "vkCmdDispatch")) return reinterpret_cast<PFN_vkVoidFunction>(&Dispatch);
	if (!std::strcmp(name, "vkCmdBindPipeline")) return reinterpret_cast<PFN_vkVoidFunction>(&BindPipeline);
	return vkGetDeviceProcAddr(d, name);
}
// --stats: what the compiler made of each pass (ACO's own numbers), and its code into a folder; needs no GPU.
bool        stats = false;
std::string code_dir;
VkResult VKAPI_CALL CreatePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* i, const VkAllocationCallbacks* a, VkPipeline* p) {
	auto info = *i;
	info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
	return vkCreateComputePipelines(d, c, n, &info, a, p);
}
std::map<std::string, std::map<std::string, uint64_t>> Stats(const char* side) {
	const auto get_stats = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR"));
	const auto get_code =
	    reinterpret_cast<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableInternalRepresentationsKHR"));
	std::map<std::string, std::map<std::string, uint64_t>> all;
	for (const auto& [pipe, name]: pipelines) {
		VkPipelineExecutableInfoKHR               e {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, pipe, 0};
		uint32_t                                  n = 64;
		std::vector<VkPipelineExecutableStatisticKHR> v(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
		get_stats(dev, &e, &n, v.data());
		for (uint32_t k = 0; k < n; k++) all[name][v[k].name] = v[k].value.u64;
		if (code_dir.empty()) continue;
		n = 0;
		get_code(dev, &e, &n, nullptr);
		std::vector<VkPipelineExecutableInternalRepresentationKHR> r(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR});
		get_code(dev, &e, &n, r.data());
		std::vector<std::string> text(n);
		for (uint32_t k = 0; k < n; k++) text[k].resize(r[k].dataSize), r[k].pData = text[k].data();
		get_code(dev, &e, &n, r.data());
		for (uint32_t k = 0; k < n; k++) {
			std::string kind = r[k].name;
			for (char& ch: kind)
				if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
			std::ofstream(code_dir + "/" + side + "-" + name + "-" + kind + ".txt") << text[k].c_str();
		}
	}
	return all;
}
FfxErrorCode CreatePipeline(FfxInterface* i, FfxEffect e, FfxPass p, uint32_t o, const FfxPipelineDescription* d, FfxUInt32 id, FfxPipelineState* out) {
	const auto r = real_create_pipeline(i, e, p, o, d, id, out);
	std::string s;
	for (const wchar_t* w = d->name; *w; w++) s += static_cast<char>(*w);
	pipelines[reinterpret_cast<VkPipeline>(out->pipeline)] = s;
	return r;
}
FfxErrorCode Capabilities(FfxInterface* i, FfxDeviceCapabilities* c) {
	const auto r     = real_capabilities(i, c);
	c->fp16Supported = half_now;
	return r;
}

// ---- Images and buffers
uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags want) {
	VkPhysicalDeviceMemoryProperties p;
	vkGetPhysicalDeviceMemoryProperties(phys, &p);
	for (uint32_t i = 0; i < p.memoryTypeCount; i++)
		if ((bits >> i & 1u) && (p.memoryTypes[i].propertyFlags & want) == want) return i;
	std::fprintf(stderr, "no memory type\n");
	std::exit(1);
}
struct Image {
	VkImage           image = VK_NULL_HANDLE;
	VkImageCreateInfo info {};
};
Image MakeImage(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
	Image i;
	i.info               = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	i.info.imageType     = VK_IMAGE_TYPE_2D;
	i.info.format        = f;
	i.info.extent        = {w, h, 1};
	i.info.mipLevels     = 1;
	i.info.arrayLayers   = 1;
	i.info.samples       = VK_SAMPLE_COUNT_1_BIT;
	i.info.tiling        = VK_IMAGE_TILING_OPTIMAL;
	i.info.usage         = usage;
	CHECK(vkCreateImage(dev, &i.info, nullptr, &i.image));
	VkMemoryRequirements m;
	vkGetImageMemoryRequirements(dev, i.image, &m);
	VkMemoryAllocateInfo a {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, m.size, MemoryType(m.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
	VkDeviceMemory       mem;
	CHECK(vkAllocateMemory(dev, &a, nullptr, &mem));
	CHECK(vkBindImageMemory(dev, i.image, mem, 0));
	return i;
}
struct Buffer {
	VkBuffer buffer;
	uint8_t* data;
};
Buffer MakeBuffer(VkDeviceSize size) {
	Buffer             b;
	VkBufferCreateInfo i {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	i.size  = size;
	i.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
	CHECK(vkCreateBuffer(dev, &i, nullptr, &b.buffer));
	VkMemoryRequirements m;
	vkGetBufferMemoryRequirements(dev, b.buffer, &m);
	VkMemoryAllocateInfo a {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, m.size,
	                        MemoryType(m.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)};
	VkDeviceMemory       mem;
	CHECK(vkAllocateMemory(dev, &a, nullptr, &mem));
	CHECK(vkBindBufferMemory(dev, b.buffer, mem, 0));
	CHECK(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&b.data)));
	return b;
}
void Move(VkCommandBuffer c, const Image& i, VkImageLayout from, VkImageLayout to) {
	VkImageMemoryBarrier b {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	b.oldLayout = from, b.newLayout = to;
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image            = i.image;
	b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}
VkBufferImageCopy Whole(const Image& i, VkDeviceSize offset) {
	VkBufferImageCopy r {};
	r.bufferOffset     = offset;
	r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	r.imageExtent      = i.info.extent;
	return r;
}
VkCommandBuffer command;
VkFence         fence;
void            Start() {
    VkCommandBufferBeginInfo b {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(command, &b));
}
void Finish() {
	CHECK(vkEndCommandBuffer(command));
	VkSubmitInfo s {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	s.commandBufferCount = 1;
	s.pCommandBuffers    = &command;
	CHECK(vkQueueSubmit(queue, 1, &s, fence));
	CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, ~0ull));
	CHECK(vkResetFences(dev, 1, &fence));
}

// ---- A frame of the dump, and one FidelityFX with its history
struct Frame {
	Image          real, depth, motion, hudless;
	HudPut::Frame  hud;
	nlohmann::json j;
};
FfxResource Res(const Image& i, const wchar_t* name, bool write = false) {
	return ffxGetResourceVK(i.image, ffxGetImageResourceDescriptionVK(i.image, i.info, write ? FFX_RESOURCE_USAGE_UAV : FFX_RESOURCE_USAGE_READ_ONLY), name,
	                        write ? FFX_RESOURCE_STATE_UNORDERED_ACCESS : FFX_RESOURCE_STATE_COMPUTE_READ);
}
struct Side {
	VkDeviceContext                          dc {};
	void*                                    scratch = nullptr;
	FfxInterface                             b {};
	alignas(64) FfxOpticalflowContext        of {};
	alignas(64) FfxFrameInterpolationContext fi {};
	uint32_t                                 shared = 0;
	FfxResourceInternal                      flow {}, scd {}, ddepth {}, dmotion {}, pdepth {};
	uint64_t                                 id = 0;
	uint32_t                                 w, h, fw, fh;
	bool                                     hdr = false;

	void Make(bool half, bool reads, uint32_t w_, uint32_t h_, uint32_t gw, uint32_t gh, uint32_t divisor, VkFormat format, bool hdr_, uint32_t depth) {
		w = w_, h = h_, fw = w / divisor, fh = h / divisor, hdr = hdr_;
		half_now            = half;
		dc.vkDevice         = dev;
		dc.vkPhysicalDevice = phys;
		dc.vkDeviceProcAddr = &ProcAddr;
		const size_t size   = (ffxGetScratchMemorySizeVK(phys, 3) + 63u) & ~size_t {63};
		scratch             = std::aligned_alloc(64, size);
		std::memset(scratch, 0, size);
		CHECK(ffxGetInterfaceVK(&b, ffxGetDeviceVK(&dc), scratch, size, 3));
		real_create_pipeline      = b.fpCreatePipeline;
		real_capabilities         = b.fpGetDeviceCapabilities;
		b.fpCreatePipeline        = &CreatePipeline;
		b.fpGetDeviceCapabilities = &Capabilities;
		FfxOpticalflowContextDescription od {};
		od.backendInterface = b;
		od.resolution       = {fw, fh};
		CHECK(ffxOpticalflowContextCreate(&of, &od));
		FfxFrameInterpolationContextDescription d {};
		d.flags = ((depth & 1u) ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INVERTED : 0u) | ((depth & 2u) ? FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INFINITE : 0u) |
		          (hdr ? FFX_FRAMEINTERPOLATION_ENABLE_HDR_COLOR_INPUT : 0u) | (reads ? KYTY_FFX_FRAMEINTERPOLATION_FILTERED_READS : 0u);
		d.maxRenderSize    = {gw, gh};
		d.displaySize      = {w, h};
		d.backBufferFormat = d.previousInterpolationSourceFormat = ffxGetSurfaceFormatVK(format);
		d.backendInterface                                       = b;
		CHECK(ffxFrameInterpolationContextCreate(&fi, &d));
		CHECK(b.fpCreateBackendContext(&b, FFX_EFFECT_SHAREDRESOURCES, nullptr, &shared));
		FfxOpticalflowSharedResourceDescriptions o {};
		CHECK(ffxOpticalflowGetSharedResourceDescriptions(&of, &o));
		CHECK(b.fpCreateResource(&b, &o.opticalFlowVector, shared, &flow));
		CHECK(b.fpCreateResource(&b, &o.opticalFlowSCD, shared, &scd));
		FfxFrameInterpolationSharedResourceDescriptions r {};
		CHECK(ffxFrameInterpolationGetSharedResourceDescriptions(&fi, &r));
		CHECK(b.fpCreateResource(&b, &r.dilatedDepth, shared, &ddepth));
		CHECK(b.fpCreateResource(&b, &r.dilatedMotionVectors, shared, &dmotion));
		CHECK(b.fpCreateResource(&b, &r.reconstructedPrevNearestDepth, shared, &pdepth));
	}
	bool  bare  = false; // --bare-b
	float local = 15.0f; // the fallbacks to the current frame: 1 where the frames differ, + 2 at the border, + 4 at a still occluder, + 8 the steadier mask
	// As fsr3/generator.cpp's Record: fixed 2x, optical flow on the frame itself.
	void Run(const Frame& f, const Image& output, bool reset) {
		const auto  list = ffxGetCommandListVK(command);
		const auto& j    = f.j;
		const auto  tf   = hdr ? FFX_BACKBUFFER_TRANSFER_FUNCTION_PQ : FFX_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
		const float peak = hdr ? 1000.0f : 1.0f;
		const uint32_t gw = j["gw"], gh = j["gh"];
		FfxFrameInterpolationPrepareDescription p {};
		p.commandList             = list;
		p.renderSize              = {gw, gh};
		p.jitterOffset            = {j["jitter"][0], j["jitter"][1]};
		p.motionVectorScale       = {j["mv_scale"][0], j["mv_scale"][1]};
		p.frameTimeDelta          = j["frame_ms"];
		p.cameraNear              = j["near"];
		p.cameraFar               = j["far"];
		p.viewSpaceToMetersFactor = 1.0f;
		p.cameraFovAngleVertical  = j["fov"];
		p.depth                   = Res(f.depth, L"depth");
		p.motionVectors           = Res(f.motion, L"motion");
		p.frameID                 = id;
		p.dilatedDepth            = b.fpGetResource(&b, ddepth);
		p.dilatedMotionVectors    = b.fpGetResource(&b, dmotion);
		p.reconstructedPrevDepth  = b.fpGetResource(&b, pdepth);
		CHECK(ffxFrameInterpolationPrepare(&fi, &p));
		const FfxResource real = Res(f.real, L"real"), without_hud = f.hudless.image ? Res(f.hudless, L"hudless") : FfxResource {};
		FfxOpticalflowDispatchDescription o {};
		o.commandList                = list;
		o.color                      = f.hudless.image ? without_hud : real;
		o.opticalFlowVector          = b.fpGetResource(&b, flow);
		o.opticalFlowSCD             = b.fpGetResource(&b, scd);
		o.reset                      = reset;
		o.backbufferTransferFunction = tf;
		o.minMaxLuminance            = {0.0f, peak};
		CHECK(ffxOpticalflowContextDispatch(&of, &o));
		const auto fv = b.fpGetResource(&b, flow);
		FfxFrameInterpolationDispatchDescription d {};
		d.commandList                     = list;
		d.displaySize                     = {w, h};
		d.renderSize                      = {gw, gh};
		d.currentBackBuffer               = bare ? without_hud : real;
		d.currentBackBuffer_HUDLess       = bare ? FfxResource {} : without_hud;
		d.output                          = Res(output, L"output", true);
		d.interpolationRect               = {0, 0, (int)w, (int)h};
		d.opticalFlowVector               = fv;
		d.opticalFlowSceneChangeDetection = b.fpGetResource(&b, scd);
		d.opticalFlowBufferSize           = {fv.description.width, fv.description.height};
		d.opticalFlowScale                = {1.0f / fw, 1.0f / fh};
		d.opticalFlowBlockSize            = 8;
		d.cameraNear                      = j["near"];
		d.cameraFar                       = j["far"];
		d.cameraFovAngleVertical          = j["fov"];
		d.viewSpaceToMetersFactor         = 1.0f;
		d.frameTimeDelta                  = j["frame_ms"];
		d.reset                           = reset;
		d.backBufferTransferFunction      = tf;
		d.minMaxLuminance[1]              = peak;
		d.frameID                         = id;
		d.dilatedDepth                    = b.fpGetResource(&b, ddepth);
		d.dilatedMotionVectors            = b.fpGetResource(&b, dmotion);
		d.reconstructedPrevDepth          = b.fpGetResource(&b, pdepth);
		d.kytyLocal[0] = local, d.kytyLocal[1] = 0.10f, d.kytyLocal[2] = 0.30f;
		CHECK(ffxFrameInterpolationDispatch(&fi, &d));
		id++;
	}
};

double Quantile(std::vector<double> v, double q) {
	std::sort(v.begin(), v.end());
	return v.empty() ? 0 : v[static_cast<size_t>(q * (v.size() - 1) + 0.5)];
}
std::string Clock() {
	std::string best;
	for (int h = 0; h < 12; h++) {
		std::ifstream f("/sys/class/drm/card" + std::to_string(h / 6) + "/device/hwmon/hwmon" + std::to_string(h % 6) + "/freq1_input");
		if (std::string s; f >> s) best = s;
	}
	return best;
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 4) return std::fprintf(stderr, "fg_bench <dump dir> <first n> <count> [options]\n"), 2;
	const std::string dir   = argv[1];
	const int         first = std::atoi(argv[2]), count = std::atoi(argv[3]);
	int               loops = 40;
	bool              hdr = true;
	std::string       of[2] = {"32-bit", "half"}; // what each side runs
	float             local[2] = {15.0f, 15.0f};
	bool              bare_b   = false;
	std::string       hud_b;
	uint32_t          depth = 3, divisor = 2;
	std::string       out;
	for (int i = 4; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--same") of[1] = of[0];
		else if (i + 1 < argc && (a == "--a" || a == "--b")) of[a == "--b"] = argv[++i];
		else if (i + 1 < argc && (a == "--local-a" || a == "--local-b")) local[a == "--local-b"] = std::strtof(argv[++i], nullptr);
		else if (a == "--bare-b") bare_b = true;
		else if (i + 1 < argc && a == "--hud-b") hud_b = argv[++i], bare_b = true;
		else if (a == "--stats") stats = true;
		else if (i + 1 < argc && a == "--code") code_dir = argv[++i];
		else if (i + 1 < argc && a == "--loops") loops = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--hdr") hdr = std::atoi(argv[++i]) != 0;
		else if (i + 1 < argc && a == "--depth") depth = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--divisor") divisor = std::atoi(argv[++i]);
		else if (i + 1 < argc && a == "--out") out = argv[++i];
		else return std::fprintf(stderr, "unknown option %s\n", argv[i]), 2;
	}

	if (!hud_b.empty() && hud_b != "still" && hud_b != "moves") return std::fprintf(stderr, "--hud-b still or moves\n"), 2;
	const auto half  = [&](int s) { return of[s].find("half") != std::string::npos; };
	const auto reads = [&](int s) { return of[s].find("reads") != std::string::npos; };
	// The device as vulkanWindow.cpp makes it, as far as shaders notice, with 16-bit floats.
	VkApplicationInfo    app {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "fg_bench", 1, nullptr, 0, VK_API_VERSION_1_3};
	VkInstanceCreateInfo ici {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	ici.pApplicationInfo = &app;
	VkInstance instance;
	CHECK(vkCreateInstance(&ici, nullptr, &instance));
	uint32_t n = 1;
	vkEnumeratePhysicalDevices(instance, &n, &phys);
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(phys, &props);
	tick_ns = props.limits.timestampPeriod;
	std::printf("device %s\n", props.deviceName);
	VkPhysicalDeviceRobustness2FeaturesEXT rob {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
	VkPhysicalDeviceVulkan13Features       f13 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &rob};
	VkPhysicalDeviceVulkan12Features       f12 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
	VkPhysicalDeviceVulkan11Features       f11 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
	VkPhysicalDeviceFeatures2              f2 {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
	vkGetPhysicalDeviceFeatures2(phys, &f2);
	const auto rob_has = rob;
	f2.features        = {};
	f2.features.fragmentStoresAndAtomics = f2.features.samplerAnisotropy = f2.features.robustBufferAccess = f2.features.shaderInt64 = VK_TRUE;
	f2.features.shaderStorageImageWriteWithoutFormat = f2.features.shaderImageGatherExtended = f2.features.shaderInt16 = VK_TRUE;
	f11       = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
	f12       = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
	f13       = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &rob};
	rob       = rob_has;
	rob.pNext = nullptr;
	f11.storageBuffer16BitAccess = f12.shaderFloat16 = f12.timelineSemaphore = f12.bufferDeviceAddress = VK_TRUE;
	f12.shaderSampledImageArrayNonUniformIndexing = f12.shaderStorageBufferArrayNonUniformIndexing = f12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
	f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingUpdateUnusedWhilePending = f12.descriptorBindingPartiallyBound = VK_TRUE;
	f13.synchronization2 = f13.dynamicRendering = f13.robustImageAccess = f13.subgroupSizeControl = VK_TRUE;
	const float             prio = 1.0f;
	VkDeviceQueueCreateInfo q {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &prio};
	const char*             ext[] = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
	VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, &f2,
	                                                                     VK_TRUE};
	const char*        ext_stats[] = {VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME};
	VkDeviceCreateInfo dci {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, stats ? static_cast<void*>(&executables) : &f2, 0, 1, &q, 0, nullptr, 2u,
	                        stats ? ext_stats : ext};
	CHECK(vkCreateDevice(phys, &dci, nullptr, &dev));
	vkGetDeviceQueue(dev, 0, 0, &queue);
	VkQueryPoolCreateInfo qp {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, kQueries};
	CHECK(vkCreateQueryPool(dev, &qp, nullptr, &queries));
	VkCommandPoolCreateInfo cp {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
	VkCommandPool           pool;
	CHECK(vkCreateCommandPool(dev, &cp, nullptr, &pool));
	VkCommandBufferAllocateInfo ca {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
	CHECK(vkAllocateCommandBuffers(dev, &ca, &command));
	VkFenceCreateInfo fc {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	CHECK(vkCreateFence(dev, &fc, nullptr, &fence));

	if (stats) {
		std::map<std::string, std::map<std::string, uint64_t>> of_side[2];
		for (int s = 0; s < 2; s++) {
			static Side side[2];
			pipelines.clear();
			side[s].Make(half(s), reads(s), 2560, 1440, 1280, 720, divisor, VK_FORMAT_A2B10G10R10_UNORM_PACK32, hdr, depth);
			of_side[s] = Stats(s == 0 ? "full" : "half");
		}
		const char* shown[] = {"Code Size", "Instructions", "Latency", "Inverse Throughput", "VGPRs", "VMEM Clause"};
		std::printf("%-40s", "pass (32-bit / half)");
		for (const char* k: shown) std::printf(" %19s", k);
		std::printf("\n");
		for (auto& [name, a]: of_side[0]) {
			auto& b = of_side[1][name];
			std::printf("%-40s", name.c_str());
			for (const char* k: shown) std::printf(" %9llu/%9llu", static_cast<unsigned long long>(a[k]), static_cast<unsigned long long>(b[k]));
			std::printf("\n");
		}
		return 0;
	}

	// The frames
	std::vector<Frame> frames;
	{
		std::map<int, nlohmann::json> lines;
		std::ifstream                 in(dir + "/fg-dump.jsonl");
		for (std::string l; std::getline(in, l);)
			if (auto j = nlohmann::json::parse(l, nullptr, false); !j.is_discarded()) lines[j["n"]] = j;
		Buffer up {};
		for (int k = first; k < first + count; k++) {
			if (!lines.count(k)) return std::fprintf(stderr, "no dump %d\n", k), 1;
			char name[32];
			std::snprintf(name, sizeof(name), "/fg-%03d.bin", k);
			std::ifstream     bin(dir + name, std::ios::binary);
			std::vector<char> bytes((std::istreambuf_iterator<char>(bin)), {});
			if (!up.data) up = MakeBuffer(bytes.size() + 4096);
			std::memcpy(up.data, bytes.data(), bytes.size());
			Frame f;
			f.j                 = lines[k];
			const uint32_t w = f.j["w"], h = f.j["h"], gw = f.j["gw"], gh = f.j["gh"];
			const auto     format = static_cast<VkFormat>(static_cast<int>(f.j["vk_format"]));
			const auto     usage  = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
			f.real                = MakeImage(format, w, h, usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
			f.depth               = MakeImage(VK_FORMAT_R32_SFLOAT, gw, gh, usage);
			f.motion              = MakeImage(VK_FORMAT_R16G16_SFLOAT, gw, gh, usage);
			if (f.j["hudless"] == 1) f.hudless = MakeImage(format, w, h, usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
			Start();
			for (auto [img, part]: {std::pair {&f.real, 0}, {&f.depth, 2}, {&f.motion, 3}, {&f.hudless, 4}}) {
				if (!img->image) continue;
				Move(command, *img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
				const auto r = Whole(*img, f.j["off"][part]);
				vkCmdCopyBufferToImage(command, up.buffer, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
				Move(command, *img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
			}
			Finish();
			if (!hud_b.empty()) {
				if (!f.hudless.image) return std::fprintf(stderr, "dump %d has no picture without HUD\n", k), 1;
				const auto vectors = MakeBuffer(static_cast<VkDeviceSize>(gw) * gh * 4);
				std::memcpy(vectors.data, bytes.data() + static_cast<size_t>(f.j["off"][3]), static_cast<size_t>(gw) * gh * 4);
				f.hud = {f.real.image, f.hudless.image, vectors.buffer, gw, gh, {f.j["mv_scale"][0], f.j["mv_scale"][1]}};
			}
			frames.push_back(f);
		}
	}
	const uint32_t w = frames[0].j["w"], h = frames[0].j["h"], gw = frames[0].j["gw"], gh = frames[0].j["gh"];
	const auto     format = static_cast<VkFormat>(static_cast<int>(frames[0].j["vk_format"]));
	std::printf("frames %ux%u, format %d, guides %ux%u, hudless %d, optical flow %ux%u, %s\n", w, h, format, gw, gh, frames[0].hudless.image ? 1 : 0, w / divisor,
	            h / divisor, hdr ? "PQ" : "SDR");
	Image output = MakeImage(format, w, h, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
	Start();
	Move(command, output, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
	Finish();
	Buffer back = MakeBuffer(static_cast<VkDeviceSize>(w) * h * 4);

	static Side side[2];
	for (int s = 0; s < 2; s++) side[s].Make(half(s), reads(s), w, h, gw, gh, divisor, format, hdr, depth), side[s].local = local[s], side[s].bare = s == 1 && bare_b;
	const char* label[2] = {of[0].c_str(), of[1].c_str()};
	std::unique_ptr<HudPut> hud;
	if (!hud_b.empty()) hud = std::make_unique<HudPut>(instance, phys, dev, w, h, format, hdr);

	// In turns: a run through the frames alone (whole time) and one pass by pass, of each side. The history goes on over the seam between the last
	// frame and the first; that frame is not counted. The first four runs warm up (FSR leaves optical flow out of its first ten frames).
	std::map<std::string, std::vector<double>> pass[2];
	std::vector<std::string>                   order;
	std::vector<double>                        whole[2];
	for (int loop = 0; loop < loops + 4; loop++) {
		for (int m = 0; m < 4; m++) {
			const int s = (m + loop) & 1;
			isolate     = m >= 2;
			for (int k = 0; k < count; k++) {
				Start();
				vkCmdResetQueryPool(command, queries, 0, kQueries);
				used = 0;
				names.clear();
				const uint32_t begin = used++;
				FullBarrier(command);
				vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, begin);
				side[s].Run(frames[k], output, side[s].id == 0);
				if (s == 1 && hud) {
					FullBarrier(command);
					hud->Look(command, frames[k].hud, hud_b == "moves" && k > 0);
					hud->Put(command, frames[k].hud, output.image, 0.5f);
				}
				FullBarrier(command);
				const uint32_t end = used++;
				vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, end);
				const bool write = !out.empty() && loop == loops + 3 && !isolate && k > 0;
				if (write) {
					const auto r = Whole(output, 0);
					vkCmdCopyImageToBuffer(command, output.image, VK_IMAGE_LAYOUT_GENERAL, back.buffer, 1, &r);
				}
				Finish();
				if (write) {
					char name[64];
					std::snprintf(name, sizeof(name), "/%s-%03d.raw", s == 0 ? "full" : "half", first + k);
					std::ofstream(out + name, std::ios::binary).write(reinterpret_cast<char*>(back.data), static_cast<std::streamsize>(w) * h * 4);
				}
				if (loop < 4 || k == 0) continue;
				std::vector<uint64_t> t(used);
				CHECK(vkGetQueryPoolResults(dev, queries, 0, used, used * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
				const auto ms = [&](uint32_t a, uint32_t b) { return static_cast<double>(t[b] - t[a]) * tick_ns * 1e-6; };
				if (!isolate) {
					whole[s].push_back(ms(begin, end));
				} else {
					std::map<std::string, double> sum; // (optical flow runs three of its passes on every level)
					for (size_t i = 0; i < names.size(); i++) {
						if (!pass[0].count(names[i]) && !pass[1].count(names[i]) && !sum.count(names[i])) order.push_back(names[i]);
						sum[names[i]] += ms(1 + 2 * static_cast<uint32_t>(i), 2 + 2 * static_cast<uint32_t>(i));
					}
					for (auto& [name, v]: sum) pass[s][name].push_back(v);
				}
			}
		}
		if (loop % 20 == 5) std::fprintf(stderr, "clock %s Hz\n", Clock().c_str());
	}
	if (hud) std::printf("the HUD step: %s\n", hud->Counted().c_str());
	std::printf("%-40s %10s %10s %8s   ms, median (p10-p90), n %zu\n", "pass, alone between barriers", label[0], label[1], "change", whole[0].size());
	double total[2] {};
	for (const auto& name: order) {
		const double a = Quantile(pass[0][name], 0.5), b = Quantile(pass[1][name], 0.5);
		total[0] += a, total[1] += b;
		std::printf("%-40s %10.3f %10.3f %+7.1f%%   (%.3f-%.3f, %.3f-%.3f)\n", name.c_str(), a, b, 100 * (b / a - 1), Quantile(pass[0][name], 0.1),
		            Quantile(pass[0][name], 0.9), Quantile(pass[1][name], 0.1), Quantile(pass[1][name], 0.9));
	}
	std::printf("%-40s %10.3f %10.3f %+7.1f%%\n", "sum", total[0], total[1], 100 * (total[1] / total[0] - 1));
	const double a = Quantile(whole[0], 0.5), b = Quantile(whole[1], 0.5);
	std::printf("%-40s %10.3f %10.3f %+7.1f%%   (%.3f-%.3f, %.3f-%.3f)\n", "a whole generated picture", a, b, 100 * (b / a - 1), Quantile(whole[0], 0.1),
	            Quantile(whole[0], 0.9), Quantile(whole[1], 0.1), Quantile(whole[1], 0.9));
	return 0;
}
