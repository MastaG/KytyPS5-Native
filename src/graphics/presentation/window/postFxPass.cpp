#include "graphics/presentation/window/postFxPass.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "gpu_blit_shaders/gpu_postfx_spv.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/postFx.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace Libs::Graphics {

namespace {

// Matches gpu_postfx.frag's push constants.
struct Push {
	float    lut_min[4];
	float    lut_max[4];
	uint32_t flags;
	float    cas, saturation, vibrance, contrast, gamma, brightness, dither, deband_threshold, deband_range;
	uint32_t frame;
};
static_assert(sizeof(Push) == 76);
constexpr uint32_t kCas = 1u, kColour = 2u, kLut = 4u, kDither = 8u, kHdr = 16u, kDeband = 32u;

constexpr vk::Format kCopyFormat = vk::Format::eR16G16B16A16Sfloat;
constexpr vk::Format kLutFormat  = vk::Format::eR16G16B16A16Unorm;
constexpr uint32_t   kLutMaxSize = 65; // 65^3 texels of 8 bytes: 2.2 MiB
constexpr uint32_t   kStatSlots  = 8;  // frames in flight the timestamps may still be pending for

// A .cube file (Adobe/Resolve 3D LUT): LUT_3D_SIZE, DOMAIN_MIN/MAX (or LUT_3D_INPUT_RANGE), then N^3 "r g b" rows,
// red fastest. A 1D LUT is not taken.
struct Cube {
	uint32_t              n = 0;
	float                 min[3] {0.0f, 0.0f, 0.0f};
	float                 max[3] {1.0f, 1.0f, 1.0f};
	std::vector<uint16_t> rgba;
	std::string           error;
};
Cube ReadCube(const std::string& path) {
	Cube          c;
	std::ifstream in(path);
	if (!in) {
		c.error = "cannot open";
		return c;
	}
	std::string line;
	size_t      rows = 0;
	while (std::getline(in, line)) {
		const auto first = line.find_first_not_of(" \t\r");
		if (first == std::string::npos || line[first] == '#') {
			continue;
		}
		std::istringstream s(line.substr(first));
		const char         k = line[first];
		if ((k >= '0' && k <= '9') || k == '-' || k == '+' || k == '.') {
			float r = 0, g = 0, b = 0;
			if (!(s >> r >> g >> b)) {
				c.error = "bad row: " + line;
				return c;
			}
			if (c.n == 0 || rows >= static_cast<size_t>(c.n) * c.n * c.n) {
				c.error = c.n == 0 ? "row before LUT_3D_SIZE" : "more rows than LUT_3D_SIZE^3";
				return c;
			}
			const float v[3] {r, g, b};
			for (int i = 0; i < 3; i++) {
				c.rgba[rows * 4 + i] = static_cast<uint16_t>(std::lround(std::clamp(v[i], 0.0f, 1.0f) * 65535.0f));
			}
			c.rgba[rows * 4 + 3] = 65535;
			rows++;
			continue;
		}
		std::string key;
		s >> key;
		if (key == "LUT_3D_SIZE") {
			uint32_t n = 0;
			s >> n;
			if (n < 2 || n > kLutMaxSize) {
				c.error = "LUT_3D_SIZE " + std::to_string(n) + " (2.." + std::to_string(kLutMaxSize) + ")";
				return c;
			}
			c.n = n;
			c.rgba.assign(static_cast<size_t>(n) * n * n * 4, 0);
		} else if (key == "LUT_1D_SIZE") {
			c.error = "a 1D LUT (only 3D LUTs are used)";
			return c;
		} else if (key == "DOMAIN_MIN") {
			s >> c.min[0] >> c.min[1] >> c.min[2];
		} else if (key == "DOMAIN_MAX") {
			s >> c.max[0] >> c.max[1] >> c.max[2];
		} else if (key == "LUT_3D_INPUT_RANGE") {
			float lo = 0, hi = 1;
			s >> lo >> hi;
			c.min[0] = c.min[1] = c.min[2] = lo;
			c.max[0] = c.max[1] = c.max[2] = hi;
		} // TITLE and other keywords: ignored
	}
	if (c.n == 0 || rows != static_cast<size_t>(c.n) * c.n * c.n) {
		c.error = c.n == 0 ? "no LUT_3D_SIZE" : "rows " + std::to_string(rows) + " of " + std::to_string(c.n * c.n * c.n);
	}
	return c;
}

void ImageBarrier(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to,
                  vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst_stage,
                  vk::AccessFlags2 dst_access) {
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = src_stage;
	barrier.srcAccessMask       = src_access;
	barrier.dstStageMask        = dst_stage;
	barrier.dstAccessMask       = dst_access;
	barrier.oldLayout           = from;
	barrier.newLayout           = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image               = image;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
}

bool Stats() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_POSTFX_STATS");
		return e != nullptr && e[0] == '1';
	}();
	return on;
}

} // namespace

PostFxPass::PostFxPass(GraphicContext& graphics): m_graphics(graphics) {
	auto device = graphics.device;
	vk::SamplerCreateInfo sampler {};
	sampler.magFilter    = vk::Filter::eLinear;
	sampler.minFilter    = vk::Filter::eLinear;
	sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	if (device.createSampler(&sampler, nullptr, &m_sampler) != vk::Result::eSuccess) {
		return;
	}
	const std::array<vk::DescriptorSetLayoutBinding, 2> bindings {
	    vk::DescriptorSetLayoutBinding {0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment},
	    vk::DescriptorSetLayoutBinding {1, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment}};
	vk::DescriptorSetLayoutCreateInfo descriptors {};
	descriptors.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	descriptors.bindingCount = static_cast<uint32_t>(bindings.size());
	descriptors.pBindings    = bindings.data();
	if (device.createDescriptorSetLayout(&descriptors, nullptr, &m_set_layout) != vk::Result::eSuccess) {
		return;
	}
	const vk::PushConstantRange  push {vk::ShaderStageFlagBits::eFragment, 0, sizeof(Push)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &m_set_layout;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &push;
	if (device.createPipelineLayout(&layout, nullptr, &m_layout) != vk::Result::eSuccess) {
		return;
	}
	m_copy_pipe = PipelineFor(kCopyFormat);
	m_right     = m_copy_pipe != nullptr;
	if (Stats()) {
		vk::QueryPoolCreateInfo queries {};
		queries.queryType  = vk::QueryType::eTimestamp;
		queries.queryCount = kStatSlots * 2;
		RequireVulkanSuccess(device.createQueryPool(&queries, nullptr, &m_queries), "create post-processing query pool");
	}
}

PostFxPass::~PostFxPass() {
	// (The swapchain destroys the pass after its queue went idle.)
	auto device = m_graphics.device;
	device.destroyQueryPool(m_queries, nullptr);
	device.destroyImageView(m_copy_view, nullptr);
	if (m_copy.image != nullptr) {
		m_graphics.DeleteImage(m_copy);
	}
	device.destroyImageView(m_lut_view, nullptr);
	if (m_lut.image != nullptr) {
		m_graphics.DeleteImage(m_lut);
	}
	device.destroyBuffer(m_staging, nullptr);
	device.freeMemory(m_staging_memory, nullptr);
	device.destroyPipeline(m_target_pipe, nullptr);
	device.destroyPipeline(m_copy_pipe, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_set_layout, nullptr);
	device.destroySampler(m_sampler, nullptr);
}

void PostFxPass::WaitIdle() {
	Common::LockGuard queue_lock(m_graphics.queue_mutex);
	RequireVulkanSuccess(m_graphics.queue.waitIdle(), "wait for the post-processing queue");
}

vk::Pipeline PostFxPass::PipelineFor(vk::Format format) {
	auto       device   = m_graphics.device;
	const auto vertex   = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, device);
	const auto fragment = CompileSPV(GPU_POSTFX_SPV, device);
	std::array<vk::PipelineShaderStageCreateInfo, 2> stages {};
	stages[0].stage  = vk::ShaderStageFlagBits::eVertex;
	stages[0].module = vertex;
	stages[0].pName  = "main";
	stages[1].stage  = vk::ShaderStageFlagBits::eFragment;
	stages[1].module = fragment;
	stages[1].pName  = "main";
	vk::PipelineVertexInputStateCreateInfo   vertex_input {};
	vk::PipelineInputAssemblyStateCreateInfo assembly {};
	assembly.topology = vk::PrimitiveTopology::eTriangleList;
	vk::PipelineViewportStateCreateInfo viewport {};
	viewport.viewportCount = 1;
	viewport.scissorCount  = 1;
	vk::PipelineRasterizationStateCreateInfo rasterization {};
	rasterization.lineWidth = 1.0f;
	vk::PipelineMultisampleStateCreateInfo multisample {};
	multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
	vk::PipelineColorBlendAttachmentState attachment {};
	attachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB |
	                            vk::ColorComponentFlagBits::eA;
	vk::PipelineColorBlendStateCreateInfo blend {};
	blend.attachmentCount = 1;
	blend.pAttachments    = &attachment;
	const std::array                   dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
	vk::PipelineDynamicStateCreateInfo dynamic {};
	dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
	dynamic.pDynamicStates    = dynamic_states.data();
	vk::PipelineRenderingCreateInfo rendering {};
	rendering.colorAttachmentCount    = 1;
	rendering.pColorAttachmentFormats = &format;
	vk::GraphicsPipelineCreateInfo create {};
	create.pNext               = &rendering;
	create.stageCount          = static_cast<uint32_t>(stages.size());
	create.pStages             = stages.data();
	create.pVertexInputState   = &vertex_input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState      = &viewport;
	create.pRasterizationState = &rasterization;
	create.pMultisampleState   = &multisample;
	create.pColorBlendState    = &blend;
	create.pDynamicState       = &dynamic;
	create.layout              = m_layout;
	vk::Pipeline pipeline      = nullptr;
	if (device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &pipeline) != vk::Result::eSuccess) {
		pipeline = nullptr;
	}
	device.destroyShaderModule(fragment, nullptr);
	device.destroyShaderModule(vertex, nullptr);
	return pipeline;
}

bool PostFxPass::EnsureCopy(vk::Extent2D extent) {
	if (m_copy_view != nullptr && m_copy.extent.width == extent.width && m_copy.extent.height == extent.height) {
		return true;
	}
	if (m_copy.image != nullptr) { // the frame size changed: the last frames may still read the old copy
		WaitIdle();
		m_graphics.device.destroyImageView(m_copy_view, nullptr);
		m_copy_view = nullptr;
		m_graphics.DeleteImage(m_copy);
	}
	vk::ImageCreateInfo create {};
	create.imageType     = vk::ImageType::e2D;
	create.extent        = vk::Extent3D {extent.width, extent.height, 1};
	create.mipLevels     = 1;
	create.arrayLayers   = 1;
	create.format        = kCopyFormat;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage         = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled;
	create.sharingMode   = vk::SharingMode::eExclusive;
	create.samples       = vk::SampleCountFlagBits::e1;
	if (!m_graphics.CreateImage(create, m_copy)) {
		m_copy.image = nullptr;
		return false;
	}
	vk::ImageViewCreateInfo view {};
	view.image            = m_copy.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = kCopyFormat;
	view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	return m_graphics.device.createImageView(&view, nullptr, &m_copy_view) == vk::Result::eSuccess;
}

// The LUT, once: the .cube file when one is named and readable, else a 1^3 stand-in (the shader always has an image to
// bind). The staging buffer stays until the pass goes.
bool PostFxPass::MakeLut() {
	if (m_lut_state != Lut::No) {
		return true;
	}
	if (m_lut.image != nullptr) {
		return false; // (it could not be completed before)
	}
	Cube cube;
	if (const auto& path = PostFx::LutPath(); !path.empty()) {
		const auto start = std::chrono::steady_clock::now();
		cube             = ReadCube(path);
		const auto ms    = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		const auto need  = vk::FormatFeatureFlagBits::eSampledImageFilterLinear | vk::FormatFeatureFlagBits::eTransferDst;
		if (cube.error.empty() && (m_graphics.GetFormatProperties(kLutFormat).optimalTilingFeatures & need) != need) {
			cube.error = "the GPU cannot filter its format";
		}
		if (cube.error.empty()) {
			std::fprintf(stderr, "PostFx: LUT %s: %u^3, domain %.3g..%.3g, read in %.1f ms\n", path.c_str(), cube.n, cube.min[0], cube.max[0], ms);
		} else {
			std::fprintf(stderr, "PostFx: LUT %s not used: %s\n", path.c_str(), cube.error.c_str());
		}
	}
	m_have_lut = cube.error.empty() && cube.n != 0;
	m_lut_n    = m_have_lut ? cube.n : 1u;
	for (int i = 0; i < 3; i++) {
		m_lut_min[i] = cube.min[i];
		m_lut_max[i] = cube.max[i];
	}
	vk::ImageCreateInfo create {};
	create.imageType     = vk::ImageType::e3D;
	create.extent        = vk::Extent3D {m_lut_n, m_lut_n, m_lut_n};
	create.mipLevels     = 1;
	create.arrayLayers   = 1;
	create.format        = kLutFormat;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage         = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	create.sharingMode   = vk::SharingMode::eExclusive;
	create.samples       = vk::SampleCountFlagBits::e1;
	if (!m_graphics.CreateImage(create, m_lut)) {
		m_lut.image = nullptr;
		return false;
	}
	vk::ImageViewCreateInfo view {};
	view.image            = m_lut.image;
	view.viewType         = vk::ImageViewType::e3D;
	view.format           = kLutFormat;
	view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	if (m_graphics.device.createImageView(&view, nullptr, &m_lut_view) != vk::Result::eSuccess) {
		return false;
	}
	if (m_have_lut) {
		auto                 device = m_graphics.device;
		const vk::DeviceSize size   = cube.rgba.size() * sizeof(uint16_t);
		vk::BufferCreateInfo buffer {};
		buffer.size        = size;
		buffer.usage       = vk::BufferUsageFlagBits::eTransferSrc;
		buffer.sharingMode = vk::SharingMode::eExclusive;
		if (device.createBuffer(&buffer, nullptr, &m_staging) != vk::Result::eSuccess) {
			return false;
		}
		vk::MemoryRequirements req {};
		device.getBufferMemoryRequirements(m_staging, &req);
		const auto&    props = m_graphics.physical_device_memory_properties;
		const auto     want  = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
		uint32_t       type  = UINT32_MAX;
		for (uint32_t i = 0; i < props.memoryTypeCount && type == UINT32_MAX; i++) {
			if ((req.memoryTypeBits & (1u << i)) != 0 && (props.memoryTypes[i].propertyFlags & want) == want) {
				type = i;
			}
		}
		EXIT_IF(type == UINT32_MAX);
		vk::MemoryAllocateInfo allocate {};
		allocate.allocationSize  = req.size;
		allocate.memoryTypeIndex = type;
		void* mapped             = nullptr;
		if (device.allocateMemory(&allocate, nullptr, &m_staging_memory) != vk::Result::eSuccess ||
		    device.bindBufferMemory(m_staging, m_staging_memory, 0) != vk::Result::eSuccess ||
		    device.mapMemory(m_staging_memory, 0, size, {}, &mapped) != vk::Result::eSuccess) {
			return false;
		}
		std::memcpy(mapped, cube.rgba.data(), size);
		device.unmapMemory(m_staging_memory);
	}
	m_lut_state = Lut::Made;
	return true;
}

void PostFxPass::UploadLut(vk::CommandBuffer command) {
	if (m_lut_state == Lut::There) {
		return;
	}
	ImageBarrier(command, m_lut.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
	             vk::PipelineStageFlagBits2::eNone, vk::AccessFlagBits2::eNone, vk::PipelineStageFlagBits2::eTransfer,
	             vk::AccessFlagBits2::eTransferWrite);
	if (m_have_lut) {
		vk::BufferImageCopy copy {};
		copy.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		copy.imageExtent      = vk::Extent3D {m_lut_n, m_lut_n, m_lut_n};
		command.copyBufferToImage(m_staging, m_lut.image, vk::ImageLayout::eTransferDstOptimal, 1, &copy);
	} else {
		const vk::ClearColorValue       black {};
		const vk::ImageSubresourceRange range {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		command.clearColorImage(m_lut.image, vk::ImageLayout::eTransferDstOptimal, &black, 1, &range);
	}
	ImageBarrier(command, m_lut.image, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
	             vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite,
	             vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderSampledRead);
	m_lut_state = Lut::There;
}

// The timestamps of the slot this frame reuses, written kStatSlots frames ago (skipped while not available yet).
void PostFxPass::ReadStats() {
	const uint32_t slot = m_frame % kStatSlots;
	if ((m_written & (1u << slot)) != 0) {
		std::array<uint64_t, 4> r {}; // two timestamps, each with its availability
		const auto result = m_graphics.device.getQueryPoolResults(
		    m_queries, slot * 2, 2, sizeof(r), r.data(), 2 * sizeof(uint64_t),
		    vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);
		if (result == vk::Result::eSuccess && r[1] != 0 && r[3] != 0 && r[2] >= r[0]) {
			const double ms = static_cast<double>(r[2] - r[0]) * m_graphics.physical_device_properties.limits.timestampPeriod * 1e-6;
			m_sum_ms += ms;
			m_max_ms = std::max(m_max_ms, ms);
			if (++m_samples == 600) {
				std::fprintf(stderr, "PostFx: GPU %.3f ms per frame (max %.3f) over %u frames\n", m_sum_ms / m_samples, m_max_ms, m_samples);
				m_sum_ms = m_max_ms = 0.0;
				m_samples           = 0;
			}
		}
	}
}

bool PostFxPass::Record(vk::CommandBuffer command, vk::ImageView source, vk::Extent2D source_extent, bool hdr, vk::ImageView target,
                        vk::Format target_format, vk::Extent2D target_extent, const vk::Rect2D& rect) {
	using PostFx::Get;
	using PostFx::Value;
	const int sharpen = Get(Value::Sharpen), deband = Get(Value::Deband);
	if (m_right && target_format != m_target_fmt) {
		if (m_target_pipe != nullptr) {
			WaitIdle();
			m_graphics.device.destroyPipeline(m_target_pipe, nullptr);
		}
		m_target_pipe = PipelineFor(target_format);
		m_target_fmt  = m_target_pipe != nullptr ? target_format : vk::Format::eUndefined;
	}
	if (!m_right || m_target_pipe == nullptr || !MakeLut() || (deband > 0 && sharpen > 0 && !EnsureCopy(source_extent))) {
		return false;
	}
	UploadLut(command);
	const uint32_t slot = m_frame % kStatSlots;
	if (m_queries != nullptr) {
		ReadStats();
		command.resetQueryPool(m_queries, slot * 2, 2);
		command.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, m_queries, slot * 2);
	}

	const int lut_mix = m_have_lut ? Get(Value::LutMix) : 0;
	const bool colour = Get(Value::Saturation) != 100 || Get(Value::Vibrance) != 0 || Get(Value::Contrast) != 100 ||
	                    Get(Value::Gamma) != 100 || Get(Value::Brightness) != 100;
	static constexpr float kDebandThreshold[] = {0.0f, 2.0f / 255.0f, 3.0f / 255.0f, 5.0f / 255.0f};
	static constexpr float kDebandRange[]     = {0.0f, 8.0f, 16.0f, 24.0f};
	Push push {};
	push.lut_min[0] = m_lut_min[0];
	push.lut_min[1] = m_lut_min[1];
	push.lut_min[2] = m_lut_min[2];
	push.lut_min[3] = static_cast<float>(m_lut_n);
	push.lut_max[0] = m_lut_max[0];
	push.lut_max[1] = m_lut_max[1];
	push.lut_max[2] = m_lut_max[2];
	push.lut_max[3] = static_cast<float>(lut_mix) / 100.0f;
	push.cas        = static_cast<float>(sharpen) / 100.0f;
	push.saturation = static_cast<float>(Get(Value::Saturation)) / 100.0f;
	push.vibrance   = static_cast<float>(Get(Value::Vibrance)) / 100.0f;
	push.contrast   = static_cast<float>(Get(Value::Contrast)) / 100.0f;
	push.gamma      = static_cast<float>(Get(Value::Gamma)) / 100.0f;
	push.brightness = static_cast<float>(Get(Value::Brightness)) / 100.0f;
	push.dither     = IsHdrSwapchainFormat(target_format) ? 1.0f / 1023.0f : 1.0f / 255.0f;
	push.deband_threshold = kDebandThreshold[std::clamp(deband, 0, 3)];
	push.deband_range     = kDebandRange[std::clamp(deband, 0, 3)];
	push.frame            = m_frame++;
	const uint32_t base   = hdr ? kHdr : 0u;

	const auto draw = [&](vk::Pipeline pipeline, vk::ImageView from, vk::ImageView to, vk::Extent2D to_extent, const vk::Rect2D& area,
	                      uint32_t flags) {
		const std::array<vk::DescriptorImageInfo, 2> images {
		    vk::DescriptorImageInfo {m_sampler, from, vk::ImageLayout::eShaderReadOnlyOptimal},
		    vk::DescriptorImageInfo {m_sampler, m_lut_view, vk::ImageLayout::eShaderReadOnlyOptimal}};
		std::array<vk::WriteDescriptorSet, 2> writes {};
		for (uint32_t i = 0; i < 2; i++) {
			writes[i].dstBinding      = i;
			writes[i].descriptorCount = 1;
			writes[i].descriptorType  = vk::DescriptorType::eCombinedImageSampler;
			writes[i].pImageInfo      = &images[i];
		}
		command.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, m_layout, 0, static_cast<uint32_t>(writes.size()), writes.data());
		push.flags = flags;
		command.pushConstants(m_layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(push), &push);
		command.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
		vk::RenderingAttachmentInfo attachment {};
		attachment.imageView   = to;
		attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
		attachment.loadOp      = to == m_copy_view ? vk::AttachmentLoadOp::eDontCare : vk::AttachmentLoadOp::eLoad;
		attachment.storeOp     = vk::AttachmentStoreOp::eStore;
		vk::RenderingInfo rendering {};
		rendering.renderArea.extent    = to_extent;
		rendering.layerCount           = 1;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachments    = &attachment;
		command.beginRendering(&rendering);
		const vk::Viewport viewport {static_cast<float>(area.offset.x),    static_cast<float>(area.offset.y),
		                             static_cast<float>(area.extent.width), static_cast<float>(area.extent.height), 0.0f, 1.0f};
		command.setViewport(0, 1, &viewport);
		command.setScissor(0, 1, &area);
		command.draw(3, 1, 0, 0);
		command.endRendering();
	};

	uint32_t      flags = base | (sharpen > 0 ? kCas : 0u) | (colour ? kColour : 0u) | (lut_mix > 0 ? kLut : 0u) |
	                 (deband > 0 || colour || lut_mix > 0 ? kDither : 0u);
	vk::ImageView from  = source;
	if (deband > 0 && sharpen > 0) { // debanding first, into the copy: sharpening reads its neighbours from there
		ImageBarrier(command, m_copy.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal,
		             vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eNone,
		             vk::PipelineStageFlagBits2::eColorAttachmentOutput, vk::AccessFlagBits2::eColorAttachmentWrite);
		draw(m_copy_pipe, source, m_copy_view, source_extent, vk::Rect2D {{0, 0}, source_extent}, base | kDeband);
		ImageBarrier(command, m_copy.image, vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eShaderReadOnlyOptimal,
		             vk::PipelineStageFlagBits2::eColorAttachmentOutput, vk::AccessFlagBits2::eColorAttachmentWrite,
		             vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderSampledRead);
		from = m_copy_view;
	} else if (deband > 0) {
		flags |= kDeband;
	}
	draw(m_target_pipe, from, target, target_extent, rect, flags);

	if (m_queries != nullptr) {
		command.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_queries, slot * 2 + 1);
		m_written |= 1u << slot;
	}
	return true;
}

} // namespace Libs::Graphics
