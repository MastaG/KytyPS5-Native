#include "link_steam/screenCoder.h"

#include "common/logging/log.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <unistd.h>
#include <utility>

namespace Libs::LinkSteam {

using Link::Coder;
using Link::Size;

namespace {

// What images from another program need, and what the drawing (picturePass.cpp) and the coder's images do.
constexpr std::array EXTENSIONS = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME};
// By this one an image is told how its rows lie. Some cards do not have it (AMD's before 2017, and Mesa's for the processor): there a linear image has to lie as gamescope's by itself.
constexpr const char* LAYOUTS = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;

bool Has(vk::PhysicalDevice device, const char* name) {
	const auto has = device.enumerateDeviceExtensionProperties();
	return std::ranges::any_of(has.value, [name](const auto& e) { return std::strcmp(e.extensionName.data(), name) == 0; });
}

// The shader's flags (graphics/presentation/link/picturePass.h).
constexpr uint32_t IS_PQ = 4, IS_OPAQUE = 16;
constexpr bool FINE = false; // an SDR picture of gamescope's has 8 bits a colour

vk::Format FormatOf(bool hdr) {
	return hdr ? vk::Format::eA2B10G10R10UnormPack32 : vk::Format::eB8G8R8A8Unorm;
}

vk::ImageMemoryBarrier2 Turn(vk::Image image, vk::ImageLayout from, vk::ImageLayout to, uint32_t from_family, uint32_t to_family) {
	vk::ImageMemoryBarrier2 b {};
	b.srcStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
	b.srcAccessMask       = vk::AccessFlagBits2::eMemoryWrite;
	b.dstStageMask        = vk::PipelineStageFlagBits2::eAllCommands;
	b.dstAccessMask       = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	b.oldLayout           = from;
	b.newLayout           = to;
	b.srcQueueFamilyIndex = from_family;
	b.dstQueueFamilyIndex = to_family;
	b.image               = image;
	b.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	return b;
}

} // namespace

bool ScreenCoder::MakeDevice(std::string& why) {
	why = "No graphics";
	static vk::detail::DynamicLoader loader;
	if (!loader.success()) {
		return false;
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"));
	vk::ApplicationInfo app {};
	app.pApplicationName = "KytyLinkSteam";
	app.apiVersion       = Graphics::VULKAN_TARGET_API_VERSION;
	vk::InstanceCreateInfo instance {};
	instance.pApplicationInfo = &app;
	if (vk::createInstance(&instance, nullptr, &m_graphics.instance) != vk::Result::eSuccess) {
		m_graphics.instance = nullptr;
		return false;
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(m_graphics.instance);
	const auto devices = m_graphics.instance.enumeratePhysicalDevices();
	int        best    = -1;
	for (const auto& device: devices.value) { // a real card before one of software
		const bool right = std::ranges::all_of(EXTENSIONS, [&](const char* name) { return Has(device, name); });
		vk::PhysicalDeviceProperties what {};
		device.getProperties(&what);
		if (const int good = what.deviceType == vk::PhysicalDeviceType::eCpu ? 0 : 1; right && good > best) {
			best                                  = good;
			m_graphics.physical_device            = device;
			m_graphics.physical_device_properties = what;
		}
	}
	if (best < 0) {
		return false;
	}
	m_graphics.physical_device.getMemoryProperties(&m_graphics.physical_device_memory_properties);
	const auto families = m_graphics.physical_device.getQueueFamilyProperties();
	const auto family   = std::ranges::find_if(families, [](const auto& f) { return static_cast<bool>(f.queueFlags & vk::QueueFlagBits::eGraphics); });
	if (family == families.end()) {
		return false;
	}
	m_graphics.queue_family = static_cast<uint32_t>(family - families.begin());
	vk::PhysicalDeviceVulkan13Features features {.synchronization2 = true, .dynamicRendering = true};
	const float                        priority = 1.0f;
	vk::DeviceQueueCreateInfo          queue {};
	queue.queueFamilyIndex = m_graphics.queue_family;
	queue.queueCount       = 1;
	queue.pQueuePriorities = &priority;
	std::vector<const char*> extensions(EXTENSIONS.begin(), EXTENSIONS.end());
	if (m_layouts = Has(m_graphics.physical_device, LAYOUTS); m_layouts) {
		extensions.push_back(LAYOUTS);
	}
	vk::DeviceCreateInfo create {.pNext = &features};
	create.queueCreateInfoCount    = 1;
	create.pQueueCreateInfos       = &queue;
	create.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
	create.ppEnabledExtensionNames = extensions.data();
	if (m_graphics.physical_device.createDevice(&create, nullptr, &m_graphics.device) != vk::Result::eSuccess) {
		m_graphics.device = nullptr;
		return false;
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(m_graphics.device);
	const auto device = m_graphics.device;
	device.getQueue(m_graphics.queue_family, 0, &m_graphics.queue);
	const vk::CommandPoolCreateInfo pool {.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer, .queueFamilyIndex = m_graphics.queue_family};
	const vk::FenceCreateInfo       fence {};
	bool                            good = device.createCommandPool(&pool, nullptr, &m_pool) == vk::Result::eSuccess;
	const vk::CommandBufferAllocateInfo command {.commandPool = m_pool, .level = vk::CommandBufferLevel::ePrimary, .commandBufferCount = 1};
	good = good && device.allocateCommandBuffers(&command, &m_command) == vk::Result::eSuccess && device.createFence(&fence, nullptr, &m_fence) == vk::Result::eSuccess;
	return good;
}

bool ScreenCoder::Begin(std::string& why) {
	End();
	if (!Coder::IsThere(why)) {
		why = "No PyroWave";
		return false;
	}
	if (!MakeDevice(why)) {
		End();
		return false;
	}
	m_coder.emplace(m_graphics);
	return true;
}

void ScreenCoder::End() {
	const auto device = m_graphics.device;
	if (device != nullptr) {
		(void)device.waitIdle();
		m_drawing.reset();
		m_forgotten.clear();
		for (auto& [number, buffer]: m_buffers) {
			Free(buffer);
		}
		m_buffers.clear();
		FreeTarget();
		m_coder.reset();
		m_pass.reset();
		device.destroyFence(m_fence, nullptr);
		device.destroyCommandPool(m_pool, nullptr);
		device.destroy(nullptr);
	}
	if (m_graphics.instance != nullptr) {
		m_graphics.instance.destroy(nullptr);
	}
	m_graphics.device   = nullptr;
	m_graphics.instance = nullptr;
	m_pool              = nullptr;
	m_fence             = nullptr;
}

void ScreenCoder::FreeTarget() {
	m_graphics.device.destroyImageView(m_view, nullptr);
	m_view = nullptr;
	if (m_coder) {
		m_coder->Close({&m_image});
	}
	m_made = {};
}

void ScreenCoder::Free(Buffer& buffer) {
	m_graphics.device.destroyImageView(buffer.view, nullptr);
	m_graphics.device.destroyImage(buffer.image, nullptr);
	m_graphics.device.freeMemory(buffer.memory, nullptr);
	buffer = {};
}

void ScreenCoder::Forget(const std::vector<uint32_t>& buffers) {
	m_forgotten.insert(m_forgotten.end(), buffers.begin(), buffers.end());
	if (m_drawing) {
		return;
	}
	for (const uint32_t number: std::exchange(m_forgotten, {})) {
		if (const auto at = m_buffers.find(number); at != m_buffers.end()) {
			Free(at->second);
			m_buffers.erase(at);
		}
	}
}

// Its memory stays gamescope's: this is one more view of it, for as long as gamescope keeps the buffer.
ScreenCoder::Buffer* ScreenCoder::Import(const Capture::Picture& picture) {
	if (const auto at = m_buffers.find(picture.buffer); at != m_buffers.end()) {
		return &at->second;
	}
	const auto                                       device = m_graphics.device;
	Buffer                                           made;
	const vk::SubresourceLayout                      plane {.offset = picture.offset, .rowPitch = picture.stride};
	vk::ImageDrmFormatModifierExplicitCreateInfoEXT  linear {.drmFormatModifier = 0, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &plane};
	const vk::ExternalMemoryImageCreateInfo          external {.pNext = m_layouts ? &linear : nullptr, .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT};
	vk::ImageCreateInfo                              info {.pNext = &external};
	info.imageType   = vk::ImageType::e2D;
	info.format      = FormatOf(picture.hdr);
	info.extent      = vk::Extent3D {picture.width, picture.height, 1};
	info.mipLevels   = 1;
	info.arrayLayers = 1;
	info.samples     = vk::SampleCountFlagBits::e1;
	info.tiling      = m_layouts ? vk::ImageTiling::eDrmFormatModifierEXT : vk::ImageTiling::eLinear;
	info.usage       = vk::ImageUsageFlagBits::eSampled;
	if (device.createImage(&info, nullptr, &made.image) != vk::Result::eSuccess) {
		return nullptr;
	}
	if (!m_layouts) {
		const auto lies = device.getImageSubresourceLayout(made.image, {vk::ImageAspectFlagBits::eColor, 0, 0});
		if (lies.rowPitch != picture.stride || lies.offset != picture.offset) {
			Free(made);
			return nullptr;
		}
	}
	const auto                 need = device.getImageMemoryRequirements(made.image);
	vk::MemoryFdPropertiesKHR  can {};
	bool                       good = device.getMemoryFdPropertiesKHR(vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, picture.fd, &can) == vk::Result::eSuccess && (can.memoryTypeBits & need.memoryTypeBits) != 0;
	const int                  fd   = good ? dup(picture.fd) : -1; // Vulkan takes it with success
	const vk::MemoryDedicatedAllocateInfo dedicated {.image = made.image};
	const vk::ImportMemoryFdInfoKHR       import {.pNext = &dedicated, .handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT, .fd = fd};
	const vk::MemoryAllocateInfo          allocate {.pNext           = &import,
	                                                .allocationSize  = std::max<vk::DeviceSize>(need.size, picture.bytes),
	                                                .memoryTypeIndex = static_cast<uint32_t>(std::countr_zero(can.memoryTypeBits & need.memoryTypeBits))};
	if (good = good && fd >= 0 && device.allocateMemory(&allocate, nullptr, &made.memory) == vk::Result::eSuccess; !good && fd >= 0) {
		close(fd);
	}
	good = good && device.bindImageMemory(made.image, made.memory, 0) == vk::Result::eSuccess;
	const vk::ImageViewCreateInfo view {.image = made.image, .viewType = vk::ImageViewType::e2D, .format = info.format, .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
	if (good = good && device.createImageView(&view, nullptr, &made.view) == vk::Result::eSuccess; !good) {
		Free(made);
		return nullptr;
	}
	return &(m_buffers[picture.buffer] = made);
}

ScreenCoder::Done ScreenCoder::MakeTarget(const Kind& kind, std::string& why) {
	if (m_made == kind) {
		return Done::Yes;
	}
	FreeTarget();
	if (m_pass == nullptr || m_pass->Hdr() != kind.hdr) {
		m_pass = std::make_unique<Link::PicturePass>(m_graphics, kind.hdr, FINE);
	}
	if (!m_pass->IsRight()) {
		m_pass.reset();
		why = "No memory";
		return Done::NoRoom;
	}
	if (const auto made = m_coder->Make(kind.width, kind.height, kind.hdr, FINE, kind.full, {&m_image}, why); made != Coder::Made::Yes) {
		return made == Coder::Made::NoRoom ? Done::NoRoom : Done::Cannot;
	}
	const vk::ImageViewCreateInfo view {.image = m_image.image, .viewType = vk::ImageViewType::e2D, .format = Coder::Format(kind.hdr, FINE), .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1}};
	if (m_graphics.device.createImageView(&view, nullptr, &m_view) != vk::Result::eSuccess) {
		m_view = nullptr;
		FreeTarget();
		why = "No memory";
		return Done::NoRoom;
	}
	m_made = kind;
	return Done::Yes;
}

bool ScreenCoder::Draw(const Buffer& from, const Capture::Picture& picture, const KytyLink::PictureWanted& wanted, Size shown) {
	const auto                       device = m_graphics.device;
	const uint32_t                   ours   = m_graphics.queue_family;
	const vk::CommandBufferBeginInfo begin {.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit};
	if (m_command.begin(&begin) != vk::Result::eSuccess) {
		return false;
	}
	const std::array before = {Turn(from.image, vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal, VK_QUEUE_FAMILY_EXTERNAL, ours),
	                           Turn(m_image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED)};
	const std::array after  = {Turn(from.image, vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral, ours, VK_QUEUE_FAMILY_EXTERNAL),
	                           Turn(m_image.image, vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eGeneral, ours, VK_QUEUE_FAMILY_EXTERNAL)};
	m_command.pipelineBarrier2(vk::DependencyInfo {.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = before.data()});
	const Link::PicturePass::Source source {from.view, {picture.width, picture.height}, IS_OPAQUE | (picture.hdr ? IS_PQ : 0u), wanted.look};
	m_pass->Draw(m_command, &source, m_view, {m_made.width, m_made.height}, shown, true);
	m_command.pipelineBarrier2(vk::DependencyInfo {.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = after.data()});
	if (m_command.end() != vk::Result::eSuccess) {
		return false;
	}
	const vk::SubmitInfo submit {.commandBufferCount = 1, .pCommandBuffers = &m_command};
	if (device.resetFences(1, &m_fence) != vk::Result::eSuccess || m_graphics.queue.submit(1, &submit, m_fence) != vk::Result::eSuccess) {
		return false;
	}
	m_drawing = Drawing {wanted, shown};
	return true;
}

vk::Result ScreenCoder::Wait(int wait_ms) const {
	return m_graphics.device.waitForFences(1, &m_fence, VK_TRUE, static_cast<uint64_t>(wait_ms) * 1000000);
}

bool ScreenCoder::IsFree(int wait_ms) {
	if (m_drawing) {
		if (Wait(wait_ms) == vk::Result::eTimeout) {
			return false;
		}
		m_drawing.reset();
		Forget({});
	}
	return true;
}

ScreenCoder::Done ScreenCoder::Code(const Capture::Picture& picture, const KytyLink::PictureWanted& wanted, int wait_ms, KytyLink::PictureFacts& facts, KytyLink::CoderOutput& coded, std::string& why) {
	if (m_drawing) {
		return Done::Late;
	}
	if (const auto made = MakeTarget({wanted.width, wanted.height, wanted.colour == KytyLink::Colour::Hdr10, KytyLink::IsFullColour(wanted.codec)}, why); made != Done::Yes) {
		return made;
	}
	const auto* from = Import(picture);
	if (from == nullptr) {
		Log::WriteToConsoleAndLog("KytyLink: Steam: gamescope's pictures cannot be read\n");
		why = "No pictures";
		return Done::Cannot;
	}
	(void)Draw(*from, picture, wanted, Link::FitInside({picture.width, picture.height}, {m_made.width, m_made.height}, false));
	return Finish(wait_ms, facts, coded, why);
}

ScreenCoder::Done ScreenCoder::Finish(int wait_ms, KytyLink::PictureFacts& facts, KytyLink::CoderOutput& coded, std::string& why) {
	const auto drawn = m_drawing ? Wait(wait_ms) : vk::Result::eErrorUnknown;
	if (drawn == vk::Result::eTimeout) {
		return Done::Late;
	}
	const auto one = std::exchange(m_drawing, std::nullopt);
	Forget({});
	if (drawn != vk::Result::eSuccess || !m_coder->Code(0, one->wanted.bytes, one->wanted.most_packet, coded)) {
		Log::WriteToConsoleAndLog("KytyLink: Steam: the pictures cannot be coded\n");
		why = "No pictures";
		return Done::Cannot;
	}
	facts              = {};
	facts.codec        = one->wanted.codec;
	facts.colour       = one->wanted.colour;
	facts.coded_width  = m_made.width;
	facts.coded_height = m_made.height;
	facts.flat_width   = one->shown.width;
	facts.flat_height  = one->shown.height;
	return Done::Yes;
}

} // namespace Libs::LinkSteam
