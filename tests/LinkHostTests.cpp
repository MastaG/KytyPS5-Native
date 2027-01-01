// KytyLink's end as the emulator has it (graphics/presentation/link), without a title: made-up frames go the way that a title's go, on any Vulkan device, also one
// made of software, and the library's own app is on the other side of this machine's loopback. What it is shown is unpacked again and looked at.
// PyroWave's coder does not run on a device made of software, so a stand-in lies beside this test (LinkStandInCodec.cpp). With PyroWave's own library in its place, on a
// graphics card, the same is tried with that. Without a device that shares its memory it says that it is skipped, and does not pass.
//
// "link_host_tests serve [seconds]" is a title of four coloured fields for any app of KytyLink's, on this or another machine, with the switches of the environment and the
// secret file (docs/KYTYLINK.md): it says where it listens and waits. It wants PyroWave's own library beside it. "watch" is
// the other end of a real title: Watch, below.
#include "LinkStandInCodec.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/subsystems.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/picture/control/cadenceSwitches.h"
#include "graphics/picture/base/base.h"
#include "graphics/presentation/vrr.h"
#include "graphics/presentation/fkat.h"
#include "graphics/presentation/gameMenu.h"
#include "graphics/presentation/headset.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/link/coder.h"
#include "graphics/presentation/link/control.h"
#include "graphics/presentation/link/host.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "graphics/presentation/link/pads.h"
#include "graphics/presentation/link/pairing.h"
#include "graphics/presentation/link/pictureCompute.h"
#include "graphics/presentation/link/picturePass.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/linkFigures.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/menuPause.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/overlayLayout.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/vrInput.h"
#include "graphics/presentation/window/hostInput.h"
#include "graphics/presentation/window/frameGenDriver.h"
#include "graphics/presentation/window/markPass.h"
#include "graphics/presentation/window/presentQueue.h"
#include "graphics/presentation/window/presenterFrames.h"
#include "libs/audio.h"
#include "libs/audioSurround.h"
#include "libs/audio_internal.h"
#include "libs/controller.h"
#include "libs/dialog.h"
#include "libs/headsetPad.h"
#include "libs/dualSenseHaptics.h"
#include "libs/farPad.h"
#include "libs/hdrCalibrationStore.h"
#include "libs/hmd2Picture.h"
#include "libs/padData.h"
#include "libs/padPorts.h"
#include "libs/padProfiles.h"
#include "loader/symbolDatabase.h"
#include "session/appPairing.h"
#include "session/appSession.h"
#include "session/finder.h"
#include "session/line.h"
#include "session/linkService.h"
#include "session/fkatFile.h"
#include "sideBySide.h"
#include "transport/sleeper.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <fstream>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <pyrowave/pyrowave.h>
#include <set>
#include <span>
#include <string>
#include <sys/socket.h>
#include <netinet/in.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace Libs {
void InitSystemService_1(Loader::SymbolDatabase* symbols);
} // namespace Libs

using namespace Libs;
using namespace Libs::Graphics;
using KytyLink::NowUs;

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("LinkHostTests.cpp:%d: failed: %s\n", __LINE__, #x);                                           \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

// So long is waited for something that has to come: only what hangs takes that.
constexpr int COMES = 30000;

bool Within(int ms, const std::function<bool()>& is) {
	for (const auto end = NowUs() + static_cast<uint64_t>(ms) * 1000; NowUs() < end;) {
		if (is()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return is();
}

int Threads() {
	int count = 0;
	for ([[maybe_unused]] const auto& one: std::filesystem::directory_iterator("/proc/self/task")) {
		count++;
	}
	return count;
}

// When those that are ending have ended.
int SettledThreads() {
	int count = Threads();
	for (int same = 0; same < 50; same++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		if (const int now = Threads(); now != count) {
			count = now;
			same  = 0;
		}
	}
	return count;
}

// The build script and ctest know a test without a device by this (~/kyty-build.sh, SKIP_RETURN_CODE): it is no pass.
void NothingToTest(const char* why) {
	std::printf("LinkHostTests: skipped: %s: no Vulkan graphics+compute device meeting the test requirements\n", why);
	std::fflush(stdout);
	std::_Exit(134);
}

// A device as the window makes one, as far as this needs it.
struct Gpu {
	GraphicContext                 graphics;
	std::unique_ptr<RenderContext> renderer;
	bool                           writes_without_format = false; // by a compute shader
	bool                           own_queue             = false; // the driver has a family that computes and does not draw: the presenter's, as in Kyty (not the one for the processor)

	Gpu() {
		static vk::detail::DynamicLoader loader;
		VULKAN_HPP_DEFAULT_DISPATCHER.init(loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"));
		vk::ApplicationInfo app {};
		app.apiVersion = VK_API_VERSION_1_3;
		vk::InstanceCreateInfo instance {};
		instance.pApplicationInfo = &app;
		// (the window's overlay looks up what it could need of a surface too)
		const char* surface = VK_KHR_SURFACE_EXTENSION_NAME;
		const auto  offers  = vk::enumerateInstanceExtensionProperties();
		if (std::ranges::any_of(offers.value, [surface](const auto& e) { return std::strcmp(e.extensionName.data(), surface) == 0; })) {
			instance.enabledExtensionCount   = 1;
			instance.ppEnabledExtensionNames = &surface;
		}
		CHECK(vk::createInstance(&instance, nullptr, &graphics.instance) == vk::Result::eSuccess);
		VULKAN_HPP_DEFAULT_DISPATCHER.init(graphics.instance);
		const auto  devices    = graphics.instance.enumeratePhysicalDevices();
		const char* wanted[]   = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME};
		for (const auto& device: devices.value) {
			const auto has = device.enumerateDeviceExtensionProperties();
			if (std::ranges::all_of(wanted, [&](const char* name) { return std::ranges::any_of(has.value, [name](const auto& e) { return std::strcmp(e.extensionName.data(), name) == 0; }); })) {
				graphics.physical_device = device;
				break;
			}
		}
		if (graphics.physical_device == nullptr) {
			NothingToTest("no Vulkan device that shares its memory");
		}
		graphics.physical_device.getProperties(&graphics.physical_device_properties);
		graphics.physical_device.getMemoryProperties(&graphics.physical_device_memory_properties);
		graphics.queue_family = 0; // (graphics and compute, on every driver there is)
		vk::PhysicalDeviceVulkan13Features features13 {.synchronization2 = true, .dynamicRendering = true};
		vk::PhysicalDeviceVulkan12Features features12 {.pNext = &features13, .timelineSemaphore = true, .bufferDeviceAddress = true};
		float                              priority = 1.0f;
		vk::DeviceQueueCreateInfo          queue {};
		queue.queueCount       = 1;
		queue.pQueuePriorities = &priority;
		vk::PhysicalDeviceFeatures supported {}, features {};
		graphics.physical_device.getFeatures(&supported);
		features.shaderStorageImageWriteWithoutFormat = supported.shaderStorageImageWriteWithoutFormat;
		writes_without_format                         = supported.shaderStorageImageWriteWithoutFormat == VK_TRUE;
		vk::DeviceCreateInfo create {.pNext = &features12};
		create.pEnabledFeatures = &features;
		uint32_t families = 0;
		graphics.physical_device.getQueueFamilyProperties(&families, nullptr);
		std::vector<vk::QueueFamilyProperties> about(families);
		graphics.physical_device.getQueueFamilyProperties(&families, about.data());
		const uint32_t second = PresentQueueFamily(std::span<const vk::QueueFamilyProperties>(about), [](uint32_t) { return true; });
		own_queue             = second != kNoQueueFamily && std::getenv("KYTY_TEST_ONE_QUEUE") == nullptr; // (to tell a fault of the pass from one between the queues)
		std::array queues {queue, queue};
		queues[1].queueFamilyIndex     = second;
		create.queueCreateInfoCount    = own_queue ? 2 : 1;
		create.pQueueCreateInfos       = queues.data();
		create.enabledExtensionCount   = 2;
		create.ppEnabledExtensionNames = wanted;
		CHECK(graphics.physical_device.createDevice(&create, nullptr, &graphics.device) == vk::Result::eSuccess);
		VULKAN_HPP_DEFAULT_DISPATCHER.init(graphics.device);
		graphics.device.getQueue(0, 0, &graphics.queue);
		if (own_queue) {
			graphics.device.getQueue(second, 0, &graphics.present_queue);
			graphics.present_queue_family = second;
			graphics.both_queue_families  = {0, second};
		}
		VmaVulkanFunctions functions {};
		functions.vkGetInstanceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr;
		functions.vkGetDeviceProcAddr   = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
		VmaAllocatorCreateInfo allocator {};
		allocator.instance         = graphics.instance;
		allocator.physicalDevice   = graphics.physical_device;
		allocator.device           = graphics.device;
		allocator.pVulkanFunctions = &functions;
		allocator.vulkanApiVersion = VK_API_VERSION_1_3;
		CHECK(vmaCreateAllocator(&allocator, &graphics.allocator) == VK_SUCCESS);
		renderer = std::make_unique<RenderContext>(graphics);
	}
};

using Colour = std::array<float, 4>;

// Frames as the presenter has them: four fields of one colour each, the upper left one first, which change places when it is turned.
class Title {
public:
	explicit Title(Gpu& gpu): m_gpu(gpu) {}

	std::atomic_bool generates {false}; // two pictures for each frame of the title's
	std::atomic_bool fine_screen {false}; // the picture for a screen is, too
	std::atomic_bool fine_eyes {false}; // drawn with 10 bits a colour: four dark greys that 8 bits cannot tell apart
	std::atomic_bool screen {true}, eyes {false}, flat_eyes {false}, over {false}, hdr {false}, still {false}; // still: the last frame is only drawn when it is asked for
	std::atomic<const std::array<Colour, 4>*> fields {nullptr}; // others, for HDR
	std::atomic_bool lines {false}, blank {false}; // in HDR: one bright row in three over the whole picture; or black, as while a title loads
	std::atomic<uint32_t> width {1920}, height {1080};
	std::shared_ptr<const Hmd2::SpreadTables> tables;
	std::atomic<uint64_t> longest_us {0}, drawn {0};
	std::atomic<uint32_t> rate {60};
	std::atomic<uint64_t> shown_us[256] = {}; // when a picture went to the display, by its number (NowUs)

	// For a case that is not about the size: a ninth of the pixels to paint, on a processor that has no graphics card to do it.
	void Small() {
		width  = 640;
		height = 360;
	}
	void Begin() {
		m_run    = true;
		m_thread = std::thread([this] { Main(); });
	}
	void End() {
		m_run = false;
		m_thread.join();
		m_present->Wait(m_last);
		for (auto* frames: {&m_frames, &m_pairs}) {
			for (auto& f: *frames) {
				Free(f);
			}
		}
		Free(m_over);
		m_present.reset();
	}

private:
	// What was painted goes ahead on the graphics queue, and what follows is recorded for the presenter's own, if there is one: as the presenter does it for a picture that needs no draws.
	CommandBuffer& Apart(CommandBuffer& command) {
		if (!m_present->OwnQueue() || !Link::TakesByPass() || over || PostFx::Active()) { // (the effects are drawn: the presenter's NeedsOf)
			return command;
		}
		m_last = m_present->Submit();
		return m_present->BeginCommand();
	}
	void Free(Presenter::Frame& f) {
		m_gpu.graphics.device.destroyImageView(f.view, nullptr);
		f.view = nullptr;
		if (f.image.image != nullptr) {
			m_gpu.graphics.DeleteImage(f.image);
		}
	}
	void Paint(CommandBuffer& command, Presenter::Frame& f, uint32_t w, uint32_t h, vk::Format format, const std::array<Colour, 4>& colours) {
		if (f.image.image != nullptr && (f.image.extent.width != w || f.image.extent.height != h || f.image.format != format)) {
			m_present->Wait(m_last);
		}
		f.Configure(m_gpu.graphics, {w, h}, format);
		f.Transit(command.Handle(), vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
		// (a small picture of four pixels, made larger)
		vk::ImageCreateInfo info {};
		if (m_small.image == nullptr) {
			info.imageType   = vk::ImageType::e2D;
			info.format      = vk::Format::eR32G32B32A32Sfloat;
			info.extent      = vk::Extent3D {1, 1, 1};
			info.mipLevels   = 1;
			info.arrayLayers = 1;
			info.samples     = vk::SampleCountFlagBits::e1;
			info.usage       = vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eTransferSrc;
			CHECK(m_gpu.graphics.CreateImage(info, m_small));
		}
		const auto cmd  = command.Handle();
		const auto turn = [&](vk::ImageLayout from, vk::ImageLayout to) {
			vk::ImageMemoryBarrier2 b {};
			b.srcStageMask = b.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
			b.srcAccessMask = b.dstAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eTransferRead;
			b.oldLayout                       = from;
			b.newLayout                       = to;
			b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.image                                       = m_small.image;
			b.subresourceRange                            = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			vk::DependencyInfo d {};
			d.imageMemoryBarrierCount = 1;
			d.pImageMemoryBarriers    = &b;
			cmd.pipelineBarrier2(d);
		};
		for (int i = 0; i < 4; i++) {
			const auto&               c = colours[static_cast<size_t>(i)];
			vk::ClearColorValue       clear {};
			vk::ImageSubresourceRange all {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			std::copy(c.begin(), c.end(), clear.float32.begin());
			turn(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal);
			cmd.clearColorImage(m_small.image, vk::ImageLayout::eTransferDstOptimal, &clear, 1, &all);
			turn(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eTransferSrcOptimal);
			vk::ImageBlit blit {};
			blit.srcSubresource = blit.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			blit.srcOffsets[1]                        = vk::Offset3D {1, 1, 1};
			const auto x = static_cast<int32_t>(w / 2), y = static_cast<int32_t>(h / 2);
			blit.dstOffsets[0] = vk::Offset3D {i % 2 * x, i / 2 * y, 0};
			blit.dstOffsets[1] = vk::Offset3D {i % 2 == 0 ? x : static_cast<int32_t>(w), i / 2 == 0 ? y : static_cast<int32_t>(h), 1};
			cmd.blitImage(m_small.image, vk::ImageLayout::eTransferSrcOptimal, f.image.image, vk::ImageLayout::eTransferDstOptimal, 1, &blit, vk::Filter::eNearest);
		}
	}
	// The first of each three in the one colour, the others in the other.
	void Rows(CommandBuffer& command, Presenter::Frame& f, const Colour& first, const Colour& others) {
		const auto                cmd = command.Handle();
		vk::ImageSubresourceRange all {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		std::vector<vk::ImageBlit> rows;
		for (uint32_t y = 0; y < f.image.extent.height; y += 3) {
			vk::ImageBlit blit {};
			blit.srcSubresource = blit.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			blit.srcOffsets[1]                        = vk::Offset3D {1, 1, 1};
			blit.dstOffsets[0]                        = vk::Offset3D {0, static_cast<int32_t>(y), 0};
			blit.dstOffsets[1]                        = vk::Offset3D {static_cast<int32_t>(f.image.extent.width), static_cast<int32_t>(y + 1), 1};
			rows.push_back(blit);
		}
		const auto wait = [&](vk::Image image, vk::ImageLayout from, vk::ImageLayout to) {
			vk::ImageMemoryBarrier2 b {};
			b.srcStageMask = b.dstStageMask = vk::PipelineStageFlagBits2::eTransfer;
			b.srcAccessMask = b.dstAccessMask = vk::AccessFlagBits2::eTransferWrite | vk::AccessFlagBits2::eTransferRead;
			b.oldLayout                       = from;
			b.newLayout                       = to;
			b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			b.image                                       = image;
			b.subresourceRange                            = all;
			vk::DependencyInfo d {};
			d.imageMemoryBarrierCount = 1;
			d.pImageMemoryBarriers    = &b;
			cmd.pipelineBarrier2(d);
		};
		constexpr auto      TO = vk::ImageLayout::eTransferDstOptimal;
		vk::ClearColorValue clear {};
		wait(f.image.image, TO, TO);
		std::copy(others.begin(), others.end(), clear.float32.begin());
		cmd.clearColorImage(f.image.image, TO, &clear, 1, &all);
		wait(f.image.image, TO, TO);
		std::copy(first.begin(), first.end(), clear.float32.begin());
		wait(m_small.image, vk::ImageLayout::eUndefined, TO);
		cmd.clearColorImage(m_small.image, TO, &clear, 1, &all);
		wait(m_small.image, TO, vk::ImageLayout::eTransferSrcOptimal);
		cmd.blitImage(m_small.image, vk::ImageLayout::eTransferSrcOptimal, f.image.image, TO, static_cast<uint32_t>(rows.size()), rows.data(), vk::Filter::eNearest);
	}
	void Show(const Presenter::Frame& f) {
		const double at = Picture::MonoSec();
		shown_us[f.serial % std::size(shown_us)] = Picture::ToUs(at);
		Link::Shown(f.serial, at);
	}
	// As frame generation at 2x does it: the picture between two frames goes to the display, the title's frame after it is drawn now, too, and shown half an interval
	// later. That frame has the lower number.
	void Two(uint64_t& serial, uint64_t at, KytyLink::Sleeper& sleeper, const std::array<Colour, 4>& colours) {
		auto& real = m_frames[serial % m_frames.size()];
		auto& made = m_frames[(serial + 1) % m_frames.size()];
		real.serial = ++serial;
		made.serial = ++serial;
		auto&                  command = m_present->BeginCommand(true);
		const Presenter::Layer none {nullptr, 1, true};
		for (auto* f: {&made, &real}) {
			f->source_flags = 0;
			f->blank        = false;
			Paint(command, *f, width, height, vk::Format::eR8G8B8A8Unorm, colours);
		}
		auto& stream = Apart(command);
		for (auto* f: {&made, &real}) {
			Link::Screen(stream, *m_present, *f, none, f == &made ? Link::Comes::Next : Link::Comes::Later);
		}
		m_last = real.present_tick = made.present_tick = m_present->Submit();
		Show(made);
		sleeper.Until(at + 500000 / rate);
		// Drawn once more at its time, as when the overlay has changed: the app has it already, if it was there by then.
		Link::Screen(m_present->BeginCommand(!Link::TakesByPass()), *m_present, real, none, Link::Comes::Next);
		m_last = real.present_tick = m_present->Submit();
		Show(real);
		drawn += 2;
		m_present->Wait(m_last);
	}
	void Main() {
		static constexpr std::array<Colour, 4> SDR {Colour {0.8f, 0.2f, 0.2f, 1}, Colour {0.2f, 0.7f, 0.2f, 1}, Colour {0.2f, 0.2f, 0.8f, 1}, Colour {0.5f, 0.5f, 0.5f, 1}};
		static constexpr std::array<Colour, 4> PQ {Colour {0.5f, 0.5f, 0.5f, 1}, Colour {0.0f, 0.0f, 0.0f, 1}, Colour {0.4f, 0.4f, 0.4f, 1}, Colour {0.3f, 0.3f, 0.3f, 1}};
		static constexpr std::array<Colour, 4> DARK {Colour {101 / 1023.0f, 101 / 1023.0f, 101 / 1023.0f, 1}, Colour {102 / 1023.0f, 102 / 1023.0f, 102 / 1023.0f, 1}, Colour {103 / 1023.0f, 103 / 1023.0f, 103 / 1023.0f, 1}, Colour {104 / 1023.0f, 104 / 1023.0f, 104 / 1023.0f, 1}};
		// (premultiplied: half of white over the lower right quarter)
		static constexpr std::array<Colour, 4> OVER {Colour {}, Colour {}, Colour {}, Colour {0.5f, 0.5f, 0.5f, 0.5f}};
		KytyLink::Sleeper                      sleeper;
		uint64_t                               serial = 0;
		for (uint64_t at = NowUs(); m_run; at += 1000000 / rate) {
			sleeper.Until(at);
			at = std::max(at, NowUs() - 1000000 / rate); // (held up, it goes on from there, as a title does, and does not make up for it by more pictures than its rate)
			if (still && !Link::AsksForScreen()) {
				continue;
			}
			if (generates) {
				Two(serial, at, sleeper, SDR);
				continue;
			}
			const bool wide = eyes && !flat_eyes;
			auto&      f    = m_frames[serial % m_frames.size()];
			if (!still) {
				f.serial = ++serial;
			}
			f.source_flags = hdr ? 4u : 0u;
			f.mark         = {.frame = static_cast<uint32_t>(serial), .shown = serial};
			const auto format = hdr || fine_screen ? vk::Format::eA2B10G10R10UnormPack32 : vk::Format::eR8G8B8A8Unorm;
			uint64_t   took   = 0;
			if (eyes) { // by the commands that copy the title's pictures
				auto& scheduler = m_gpu.renderer->GetCommandScheduler();
				auto& command   = scheduler.BeginCommand();
				auto& pair      = m_pairs[serial % m_pairs.size()];
				Paint(command, pair, wide ? 2 * width : width.load(), height, fine_eyes ? vk::Format::eA2B10G10R10UnormPack32 : vk::Format::eR8G8B8A8Unorm, fine_eyes ? DARK : SDR);
				const auto before = NowUs();
				Vr::PictureHead(Vr::ReadHead(), std::nullopt, wide ? tables : nullptr);
				Vr::ShowInHeadset(command, &pair, flat_eyes);
				took = NowUs() - before;
				scheduler.Wait(scheduler.Submit());
			}
			auto& command = m_present->BeginCommand(true);
			const auto* const own = fields.load();
			Paint(command, f, width, height, format, !hdr ? SDR : own != nullptr ? *own : PQ);
			f.blank = blank;
			if (blank) {
				f.source_flags = 0;
			}
			if (lines) {
				Rows(command, f, {0.75f, 0.75f, 0.75f, 1}, {0.2f, 0.2f, 0.2f, 1});
			}
			const auto before = NowUs();
			if (screen) {
				Presenter::Layer layer {nullptr, 1, true};
				if (over) {
					Paint(command, m_over, 64, 64, vk::Format::eR8G8B8A8Unorm, OVER);
					layer.frame = &m_over;
				}
				auto& stream = layer.frame != nullptr ? command : Apart(command);
				Link::Screen(stream, *m_present, f, layer);
				if (serial % 10 == 0) { // drawn twice, as when the overlay changed: the app gets it once
					Link::Screen(stream, *m_present, f, layer);
				}
			}
			longest_us = std::max(longest_us.load(), NowUs() - before + took);
			m_last = f.present_tick = m_present->Submit();
			Show(f);
			drawn++;
			m_present->Wait(f.present_tick > 2 ? f.present_tick - 2 : 0); // (a frame is painted again after three)
		}
	}

	Gpu&                              m_gpu;
	std::unique_ptr<CommandScheduler> m_present = std::make_unique<CommandScheduler>(*m_gpu.renderer, m_gpu.graphics, CommandScheduler::Work::Presents);
	std::array<Presenter::Frame, 4>   m_frames, m_pairs;
	Presenter::Frame                  m_over;
	VulkanImage                       m_small;
	uint64_t                          m_last = 0; // tick
	std::atomic_bool                  m_run {false};
	std::thread                       m_thread;
};

// KYTY_FKAT's marks as Kyty draws them into each kind of picture, and read again from the pixels: without a stream.
void Marks(Gpu& gpu) {
	CommandScheduler  scheduler(*gpu.renderer, gpu.graphics);
	constexpr uint32_t W = 1920, H = 1080;
	const auto             device = gpu.graphics.device;
	vk::BufferCreateInfo   buffer {};
	vk::MemoryAllocateInfo allocate {};
	vk::Buffer             seen;
	vk::DeviceMemory       memory;
	buffer.size  = vk::DeviceSize {W} * H * 4;
	buffer.usage = vk::BufferUsageFlagBits::eTransferDst;
	CHECK(device.createBuffer(&buffer, nullptr, &seen) == vk::Result::eSuccess);
	const auto     need = device.getBufferMemoryRequirements(seen);
	constexpr auto LIKE = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
	while ((need.memoryTypeBits >> allocate.memoryTypeIndex & 1u) == 0 || (gpu.graphics.physical_device_memory_properties.memoryTypes[allocate.memoryTypeIndex].propertyFlags & LIKE) != LIKE) {
		CHECK(++allocate.memoryTypeIndex < gpu.graphics.physical_device_memory_properties.memoryTypeCount);
	}
	allocate.allocationSize = need.size;
	void* data              = nullptr;
	CHECK(device.allocateMemory(&allocate, nullptr, &memory) == vk::Result::eSuccess && device.bindBufferMemory(seen, memory, 0) == vk::Result::eSuccess);
	CHECK(device.mapMemory(memory, 0, VK_WHOLE_SIZE, {}, &data) == vk::Result::eSuccess);
	for (const auto& [format, flags]: {std::pair {vk::Format::eR8G8B8A8Unorm, 0u}, {vk::Format::eB8G8R8A8Unorm, 0u}, {vk::Format::eA2B10G10R10UnormPack32, 4u}}) {
		Presenter::Frame f;
		f.source_flags = flags;
		f.Configure(gpu.graphics, {W, H}, format);
		CHECK(f.image.usage & vk::ImageUsageFlagBits::eColorAttachment);
		f.mark       = Fkat::OfTitle({W, H});
		f.mark.shown = 300;
		const FkatMark made {.frame = f.mark.frame + 1, .before = 1, .phase = 0.5f, .at_us = f.mark.at_us, .shown = 301};
		std::vector<uint8_t> before;
		for (const bool generated: {false, true}) { // the second over the first, as over what a generator made of it
			auto&      command = scheduler.BeginCommand();
			const auto cmd     = command.Handle();
			if (!generated) {
				f.Clear(command, vk::ClearColorValue {std::array {0.4f, 0.4f, 0.4f, 1.0f}});
			}
			f.EnsureView(gpu.graphics);
			f.Transit(cmd, vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
			if (!generated) {
				Fkat::Draw(cmd, f.view, {{0, 0}, {W, H}}, flags, f.mark, Fkat::Part::Ground);
			}
			Fkat::Draw(cmd, f.view, {{0, 0}, {W, H}}, flags, generated ? made : f.mark, Fkat::Part::Blocks);
			f.Transit(cmd, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
			vk::BufferImageCopy all {};
			all.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			all.imageExtent      = vk::Extent3D {W, H, 1};
			cmd.copyImageToBuffer(f.image.image, vk::ImageLayout::eTransferSrcOptimal, seen, 1, &all);
			scheduler.Wait(scheduler.Submit());
			std::vector<uint8_t> green; // (in all of them in the middle)
			for (uint32_t i = 0; i < W * H; i++) {
				uint32_t one = 0;
				std::memcpy(&one, static_cast<const uint8_t*>(data) + size_t {i} * 4, 4);
				green.push_back(static_cast<uint8_t>(flags == 0 ? one >> 8u : one >> 12u));
			}
			const KytyLink::FkatPlace place {.width = W, .height = H};
			const auto                s = KytyLink::ReadFkat(place, {.bytes = green.data() + place.Whole().x, .stride = W});
			CHECK(s.what == KytyLink::FkatSeen::What::Read && s.mark.generated == generated && s.mark.frame == f.mark.frame + (generated ? 1 : 0) && s.mark.before == (generated ? 1 : 0));
			CHECK(s.mark.phase == (generated ? 128 : 0) && s.mark.shown == (generated ? 45 : 44) && s.mark.at_us == static_cast<uint32_t>(f.mark.at_us) && s.black < 0.01f);
			CHECK(std::abs(s.white - (flags == 0 ? 1.0f : 0.579f)) < 0.01f); // 200 nits
			CHECK(s.bar && std::abs(s.bar_at - KytyLink::FkatBarAt(s.mark.at_us)) < 0.1f);
			CHECK(std::abs(static_cast<int>(green[size_t {200} * W + 900]) - 102) <= 1); // nothing beside it
			// The bar at the edge, and beside it the stripe in the picture's colour, violet for 300 and cyan for 301.
			const auto edge   = KytyLink::ReadFkatEdge(place, {.bytes = green.data(), .stride = W}, s);
			const auto stripe = place.EdgeColour();
			const auto light  = KytyLink::FkatColour(generated ? 301 : 300)[1];
			CHECK(edge.what == KytyLink::FkatEdge::What::Whole && edge.read == KytyLink::FKAT_SEGMENTS && edge.parts[0].generated == generated && edge.parts[0].shown == (generated ? 13 : 12));
			for (const uint32_t y: {2u, H / 2, H - 2}) {
				const int there = green[size_t {y} * W + stripe.x + stripe.width / 2];
				CHECK(light == 0.0f ? there == 0 : flags == 0 ? std::abs(there - static_cast<int>(light * 255)) <= 1 : there > 64 && there < 150);
				CHECK(std::abs(static_cast<int>(green[size_t {y} * W + stripe.x + stripe.width + 2]) - 102) <= 1);
			}
			if (generated) { // the lower part of the real one in it: torn, right there
				std::copy(before.begin() + W * 700, before.end(), green.begin() + W * 700);
				const auto torn = KytyLink::ReadFkatEdge(place, {.bytes = green.data(), .stride = W}, s);
				CHECK(torn.what == KytyLink::FkatEdge::What::Torn && torn.count == 2 && torn.parts[0].generated && !torn.parts[1].generated && torn.parts[1].shown == 12);
				CHECK(std::abs(torn.parts[1].from - 700.0f / H) < 0.022f);
			}
			before = green;
		}
		gpu.graphics.device.destroyImageView(f.view, nullptr);
		gpu.graphics.DeleteImage(f.image);
	}
	device.destroyBuffer(seen, nullptr);
	device.freeMemory(memory, nullptr);
}

// Pictures as the processor reads and writes them, a few beside each other: each in a place of its own of one buffer.
class Pixels {
public:
	Pixels(Gpu& gpu, vk::DeviceSize each, uint32_t count): m_gpu(gpu), m_each(each) {
		const auto             device = gpu.graphics.device;
		vk::BufferCreateInfo   buffer {};
		vk::MemoryAllocateInfo allocate {};
		buffer.size  = each * count;
		buffer.usage = vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eTransferSrc;
		gpu.graphics.ShareWithPresentQueue(buffer);
		CHECK(device.createBuffer(&buffer, nullptr, &m_buffer) == vk::Result::eSuccess);
		const auto     need = device.getBufferMemoryRequirements(m_buffer);
		const auto&    has  = gpu.graphics.physical_device_memory_properties;
		constexpr auto LIKE = vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
		uint32_t       best = has.memoryTypeCount;
		for (uint32_t i = 0; i < has.memoryTypeCount; i++) { // (cached where there is such: the processor reads all of it)
			const auto flags = has.memoryTypes[i].propertyFlags;
			if ((need.memoryTypeBits >> i & 1u) != 0 && (flags & LIKE) == LIKE && (best == has.memoryTypeCount || (flags & vk::MemoryPropertyFlagBits::eHostCached))) {
				best = i;
			}
		}
		CHECK(best < has.memoryTypeCount);
		allocate.memoryTypeIndex = best;
		allocate.allocationSize  = need.size;
		void* data               = nullptr;
		CHECK(device.allocateMemory(&allocate, nullptr, &m_memory) == vk::Result::eSuccess && device.bindBufferMemory(m_buffer, m_memory, 0) == vk::Result::eSuccess);
		CHECK(device.mapMemory(m_memory, 0, VK_WHOLE_SIZE, {}, &data) == vk::Result::eSuccess);
		m_data = static_cast<uint8_t*>(data);
	}
	~Pixels() {
		m_gpu.graphics.device.destroyBuffer(m_buffer, nullptr);
		m_gpu.graphics.device.freeMemory(m_memory, nullptr);
	}
	KYTY_CLASS_NO_COPY(Pixels);

	// From an image in eTransferSrcOptimal, or in eGeneral.
	void Take(vk::CommandBuffer command, vk::Image image, vk::ImageLayout layout, uint32_t width, uint32_t height, uint32_t place) const {
		vk::BufferImageCopy all {};
		all.bufferOffset     = place * m_each;
		all.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		all.imageExtent      = vk::Extent3D {width, height, 1};
		command.copyImageToBuffer(image, layout, m_buffer, 1, &all);
	}
	// Into an image in eTransferDstOptimal.
	void Put(vk::CommandBuffer command, vk::Image image, uint32_t width, uint32_t height, uint32_t place) const {
		vk::BufferImageCopy all {};
		all.bufferOffset     = place * m_each;
		all.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		all.imageExtent      = vk::Extent3D {width, height, 1};
		command.copyBufferToImage(m_buffer, image, vk::ImageLayout::eTransferDstOptimal, 1, &all);
	}
	[[nodiscard]] uint8_t* Of(uint32_t place) const { return m_data + place * m_each; }

private:
	Gpu&             m_gpu;
	vk::DeviceSize   m_each;
	vk::Buffer       m_buffer;
	vk::DeviceMemory m_memory;
	uint8_t*         m_data = nullptr;
};

// KYTY_FKAT's marks by the compute pass (KYTY_FKAT_PASS) against the draws: every bit of the picture is the same, in each format that a frame has, for each of the stripe's colours.
void MarksByPass(Gpu& gpu) {
	setenv("KYTY_FKAT_PASS", "1", 1); // (before it is asked for: this case is a process of its own)
	CHECK(MarkPass::Wanted());
	const MarkPass   pass(gpu.graphics);
	CommandScheduler scheduler(*gpu.renderer, gpu.graphics), presents(*gpu.renderer, gpu.graphics, CommandScheduler::Work::Presents); // (the pass on a queue that draws nothing, where there is one)
	const Pixels     pixels(gpu, vk::DeviceSize {3840} * 2160 * 8, 2);
	using Format = vk::Format;
	struct Kind {
		Format   format;
		uint32_t flags, bytes;
	};
	int pictures = 0;
	for (const Kind& kind: {Kind {Format::eR8G8B8A8Unorm, 0, 4}, {Format::eB8G8R8A8Unorm, 0, 4}, {Format::eA2B10G10R10UnormPack32, 4, 4}, {Format::eA2B10G10R10UnormPack32, 0, 4},
	                        {Format::eA2R10G10B10UnormPack32, 4, 4}, {Format::eR16G16B16A16Sfloat, 12, 8}, {Format::eR16G16B16A16Sfloat, 0, 8}}) {
		if (!gpu.writes_without_format || !MarkPass::Takes(gpu.graphics, kind.format)) {
			std::printf("format %d: no compute pass writes it here\n", static_cast<int>(kind.format));
			continue;
		}
		const std::pair<uint32_t, uint32_t> sizes[] = {{1920, 1080}, {1366, 768}, {3840, 2160}, {490, 270}, {320, 180}};
		for (size_t n = 0; n < (kind.format == Format::eR8G8B8A8Unorm ? std::size(sizes) : 2); n++) {
			const auto [w, h] = sizes[n];
			for (uint32_t colour = 0; colour < (n == 0 ? 16u : 1u); colour++) {
				std::array<Presenter::Frame, 2> f;
				FkatMark                        mark = Fkat::OfTitle({w, h});
				mark.shown                           = 0x5a0 + colour;
				if (colour % 2 != 0) {
					mark.before = 1, mark.phase = 0.37f;
				}
				// (as in a letterbox too: some of the picture lies outside)
				const vk::Rect2D where = colour % 4 == 3 ? vk::Rect2D {{0, 60}, {w, h - 120}} : vk::Rect2D {{0, 0}, {w, h}};
				for (size_t i = 0; i < 2; i++) {
					auto&      queue   = i == 0 ? scheduler : presents;
					auto&      command = queue.BeginCommand();
					const auto cmd     = command.Handle();
					f[i].source_flags = kind.flags;
					f[i].Configure(gpu.graphics, {w, h}, kind.format);
					CHECK((f[i].image.usage & vk::ImageUsageFlagBits::eColorAttachment) && (f[i].image.usage & vk::ImageUsageFlagBits::eStorage));
					// (values that no rounding is in doubt about: 0.3 is 76.5 of 255, which one queue of the BC-250 clears to 76 and the other to 77)
					f[i].Clear(command, vk::ClearColorValue {std::array {0.4f, 0.6f, 0.2f, 1.0f}});
					f[i].EnsureView(gpu.graphics);
					for (const auto part: {Fkat::Part::Ground, Fkat::Part::Blocks}) {
						if (i == 0) {
							f[i].Transit(cmd, vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
							Fkat::Draw(cmd, f[i].view, where, kind.flags, mark, part);
						} else {
							f[i].Transit(cmd, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
							pass.Record(cmd, f[i].view, Fkat::FillsOf(where, kind.flags, mark, part));
						}
					}
					f[i].Transit(cmd, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
					pixels.Take(cmd, f[i].image.image, vk::ImageLayout::eTransferSrcOptimal, w, h, static_cast<uint32_t>(i));
					queue.Wait(queue.Submit());
				}
				const size_t size = size_t {w} * h * kind.bytes;
				if (std::memcmp(pixels.Of(0), pixels.Of(1), size) != 0) {
					size_t at = 0, others = 0;
					for (size_t i = size; i-- > 0;) {
						if (pixels.Of(0)[i] != pixels.Of(1)[i]) {
							at = i, others++;
						}
					}
					std::printf("format %d, flags %u, %ux%u, stripe %u: %zu bytes differ, the first at %zu,%zu: drawn %u, by the pass %u\n", static_cast<int>(kind.format), kind.flags, w, h, colour, others,
					            at / kind.bytes % w, at / kind.bytes / w, pixels.Of(0)[at], pixels.Of(1)[at]);
					CHECK(!"the marks are the same");
				}
				// (and there are some, but in a picture too small for them)
				const auto fills = Fkat::FillsOf(where, kind.flags, mark, Fkat::Part::Blocks);
				CHECK((fills.step_count == 3) == (w >= 480));
				pictures++;
				for (auto& one: f) {
					gpu.graphics.device.destroyImageView(one.view, nullptr);
					gpu.graphics.DeleteImage(one.image);
				}
			}
		}
	}
	std::printf("marks: %d pictures, drawn and by the pass%s: the same\n", pictures, presents.OwnQueue() ? " on a queue of its own" : "");
}

// Half a float, of a number from 0 to 65504: rounded down.
uint16_t HalfOf(float v) {
	if (v < 6.103515625e-5f) {
		return static_cast<uint16_t>(v * 16777216.0f);
	}
	uint32_t bits = 0;
	std::memcpy(&bits, &v, 4);
	return static_cast<uint16_t>((bits >> 13u) - (112u << 10u));
}

// The app's picture by the compute pass (KYTY_KYTYLINK_PASS) against the draws: of a picture in which each pixel is another colour, in each of the title's formats and for each kind of picture an
// app gets, as large as the title's, smaller and beside a black edge. Both have the same shader and the same values; that of 4:2:0 or 4:4:4 PyroWave makes of either.
// 8 bits: every value is the same. 10 bits: one step at most. The driver for the processor makes 16 bits of a drawn colour first and cuts them to 10: below the middle that comes out up to one step
// too low, above it too high. What a shader stores it rounds to the nearest.
void PictureByPass(Gpu& gpu) {
	CommandScheduler scheduler(*gpu.renderer, gpu.graphics), presents(*gpu.renderer, gpu.graphics, CommandScheduler::Work::Presents); // (as in MarksByPass)
	const Pixels     pixels(gpu, vk::DeviceSize {1920} * 1080 * 8, 3);
	using Format = vk::Format;
	using KytyLink::ToneMapping;
	struct Source {
		Format      format;
		uint32_t    flags;
		const char* name;
	};
	struct Target {
		Link::Size whole, shown;
	};
	if (!gpu.writes_without_format || !Link::PictureCompute::Takes(gpu.graphics, Link::Coder::Format(false, false)) || !Link::PictureCompute::Takes(gpu.graphics, Link::Coder::Format(true, false))) {
		std::printf("no compute pass writes the app's pictures here\n");
		return;
	}
	const Link::PictureCompute compute(gpu.graphics);
	CHECK(compute.IsRight());
	constexpr uint32_t W = 1920, H = 1080;
	uint64_t           values = 0, others = 0;
	int                most[2] = {}, pictures = 0; // [10 bits]
	uint64_t           other_side = 0; // (differences that this does not explain)
	uint64_t           higher     = 0; // drawn: with a draw's colour cut to 16-bit floats on its way to the image, as AMD's GPUs have it, there is none
	uint32_t           seed = 1;
	for (const bool hdr: {false, true}) {
		Link::PicturePass draws(gpu.graphics, hdr, false);
		CHECK(draws.IsRight());
		for (const Source& source: {Source {Format::eR8G8B8A8Unorm, 0, "SDR"}, {Format::eB8G8R8A8Unorm, 0, "SDR, blue first"}, {Format::eA2B10G10R10UnormPack32, 4, "PQ"},
		                            {Format::eR16G16B16A16Sfloat, 12, "linear HDR"}, {Format::eR16G16B16A16Sfloat, 8, "linear SDR"}}) {
			Presenter::Frame frame;
			frame.source_flags = source.flags;
			frame.Configure(gpu.graphics, {W, H}, source.format);
			frame.EnsureView(gpu.graphics);
			// Every pixel of its own, but neighbours are alike as in a picture; and FKAT's marks in it.
			const bool half = source.format == Format::eR16G16B16A16Sfloat;
			for (size_t i = 0; i < size_t {W} * H; i++) {
				seed                 = seed * 1664525 + 1013904223;
				const uint32_t x     = static_cast<uint32_t>(i % W), y = static_cast<uint32_t>(i / W), noise = seed >> 24u;
				const uint32_t c[3] = {std::min(x * 960 / W + noise / 4, 1023u), std::min(y * 960 / H + noise / 4, 1023u), std::min((x + y) * 960 / (W + H) + noise / 4, 1023u)};
				if (half) {
					uint16_t* const out = reinterpret_cast<uint16_t*>(pixels.Of(0)) + i * 4;
					for (int k = 0; k < 3; k++) { // up to 1, or to 1000 nits
						out[k] = HalfOf(static_cast<float>(c[k]) / 1023.0f * (source.flags == 12 ? 1000.0f : 1.0f));
					}
					out[3] = HalfOf(1.0f);
				} else {
					const uint32_t one = source.flags == 4 ? c[0] | c[1] << 10u | c[2] << 20u | 3u << 30u : c[0] >> 2u | c[1] >> 2u << 8u | c[2] >> 2u << 16u | 255u << 24u;
					std::memcpy(pixels.Of(0) + i * 4, &one, 4);
				}
			}
			bool first = true;
			for (const Target& target: {Target {{W, H}, {W, H}}, {{1280, 800}, {1280, 720}}, {{640, 360}, {640, 360}}, {{1366, 768}, {1364, 768}}}) {
				for (const auto tone: {ToneMapping::Natural, ToneMapping::Highlights, ToneMapping::Contrast}) {
					if (tone != ToneMapping::Natural && (hdr || (source.flags & 4u) == 0 || target.whole.width != 640)) {
						continue; // (it is for SDR made of PQ)
					}
					auto&      command = scheduler.BeginCommand();
					auto       cmd     = command.Handle();
					if (std::exchange(first, false)) {
						frame.Transit(cmd, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
						pixels.Put(cmd, frame.image.image, W, H, 0);
						const FkatMark mark {.frame = 5, .at_us = 123456, .shown = 7};
						for (const auto part: {Fkat::Part::Ground, Fkat::Part::Blocks}) {
							frame.Transit(cmd, vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite);
							Fkat::Draw(cmd, frame.view, {{0, 0}, {W, H}}, source.flags, mark, part);
						}
					}
					frame.Transit(cmd, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
					const Link::PictureToMake picture {frame.view, {W, H}, source.flags | 16u, {203, tone}};
					std::array<VulkanImage, 2>   images;
					std::array<vk::ImageView, 2> views;
					for (size_t i = 0; i < 2; i++) { // drawn, by the pass
						if (i == 1) {
							scheduler.Wait(scheduler.Submit());
							cmd = presents.BeginCommand().Handle();
						}
						vk::ImageCreateInfo info {};
						info.imageType   = vk::ImageType::e2D;
						info.format      = Link::Coder::Format(hdr, false);
						info.extent      = vk::Extent3D {target.whole.width, target.whole.height, 1};
						info.mipLevels   = 1;
						info.arrayLayers = 1;
						info.samples     = vk::SampleCountFlagBits::e1;
						info.usage       = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc;
						CHECK(gpu.graphics.CreateImage(info, images[i]));
						vk::ImageViewCreateInfo view {};
						view.image            = images[i].image;
						view.viewType         = vk::ImageViewType::e2D;
						view.format           = info.format;
						view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
						CHECK(gpu.graphics.device.createImageView(&view, nullptr, &views[i]) == vk::Result::eSuccess);
						const auto turn = [&](vk::ImageLayout from, vk::ImageLayout to) {
							vk::ImageMemoryBarrier2 b {};
							b.srcStageMask = b.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
							b.srcAccessMask                 = vk::AccessFlagBits2::eMemoryWrite;
							b.dstAccessMask                 = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
							b.oldLayout                     = from;
							b.newLayout                     = to;
							b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
							b.image                                       = images[i].image;
							b.subresourceRange                            = view.subresourceRange;
							vk::DependencyInfo d {};
							d.imageMemoryBarrierCount = 1;
							d.pImageMemoryBarriers    = &b;
							cmd.pipelineBarrier2(d);
						};
						const auto works = i == 0 ? vk::ImageLayout::eColorAttachmentOptimal : vk::ImageLayout::eGeneral;
						turn(vk::ImageLayout::eUndefined, works);
						if (i == 0) {
							draws.Draw(cmd, &picture, views[i], target.whole, target.shown, true);
						} else {
							compute.Record(cmd, picture, views[i], target.whole, target.shown, hdr);
						}
						turn(works, vk::ImageLayout::eTransferSrcOptimal);
						pixels.Take(cmd, images[i].image, vk::ImageLayout::eTransferSrcOptimal, target.whole.width, target.whole.height, static_cast<uint32_t>(i + 1));
					}
					presents.Wait(presents.Submit());
					int    here = 0;
					size_t at = 0, differ = 0;
					for (size_t i = 0; i < size_t {target.whole.width} * target.whole.height; i++) {
						uint32_t a = 0, b = 0;
						std::memcpy(&a, pixels.Of(1) + i * 4, 4);
						std::memcpy(&b, pixels.Of(2) + i * 4, 4);
						if (const bool outside = i % target.whole.width >= target.shown.width || i / target.whole.width >= target.shown.height; outside) {
							CHECK(a == b && b == (hdr ? 3u << 30u : 255u << 24u)); // black
							continue;
						}
						values += 3;
						for (uint32_t k = 0; a != b && k < 4; k++) {
							const uint32_t bits = hdr ? (k == 3 ? 2u : 10u) : 8u, by = k * (hdr ? 10u : 8u);
							const int      d    = std::abs(static_cast<int>(a >> by & ((1u << bits) - 1u)) - static_cast<int>(b >> by & ((1u << bits) - 1u)));
							differ += d != 0 ? 1 : 0;
							other_side += d != 0 && hdr && (b >> by & 1023u) >= 512u != (a >> by & 1023u) > (b >> by & 1023u) ? 1 : 0;
							higher += (a >> by & ((1u << bits) - 1u)) > (b >> by & ((1u << bits) - 1u)) ? 1 : 0;
							if (d > here) {
								here = d;
								at   = i;
							}
						}
					}
					others += differ;
					most[hdr] = std::max(most[hdr], here);
					pictures++;
					if (here > (hdr ? 1 : 0)) {
						std::printf("%s to %s, %ux%u of %ux%u, tone %d: %zu values differ, by %d at most (at %zu,%zu)\n", source.name, hdr ? "HDR, 10 bits" : "SDR, 8 bits", target.shown.width, target.shown.height,
						            target.whole.width, target.whole.height, static_cast<int>(tone), differ, here, at % target.whole.width, at / target.whole.width);
					}
					for (size_t i = 0; i < 2; i++) {
						gpu.graphics.device.destroyImageView(views[i], nullptr);
						gpu.graphics.DeleteImage(images[i]);
					}
				}
			}
			gpu.graphics.device.destroyImageView(frame.view, nullptr);
			gpu.graphics.DeleteImage(frame.image);
		}
	}
	std::printf("the app's picture: %d pictures, drawn and by the pass%s: of 8 bits they differ by %d at most, of 10 bits by %d (%llu of %llu values, %llu not by the driver's rounding, %llu higher when drawn)\n", pictures, presents.OwnQueue() ? " on a queue of its own" : "", most[0], most[1],
	            static_cast<unsigned long long>(others), static_cast<unsigned long long>(values), static_cast<unsigned long long>(other_side), static_cast<unsigned long long>(higher));
	// Mesa's driver for the processor cuts 10 bits only; a GPU that has 16-bit floats between shader and image, both: then what is drawn is lower or the same, and the pass has the right value.
	CHECK((most[0] == 0 && most[1] <= 1 && other_side == 0) || (gpu.own_queue && most[0] <= 1 && most[1] <= 1 && higher == 0));
}

// The app: the library's own session, and PyroWave to unpack what comes.
class App {
public:
	KytyLink::AppSession    session {"Test app"};
	KytyLink::SessionSecret secret;
	KytyLink::PlayerCan     can {.width = 1280, .height = 800};

	App() {
		std::string why;
		CHECK(Link::ReadSecret(Link::Asked(), secret, why) && secret.Is());
		void* library = dlopen((std::filesystem::read_symlink("/proc/self/exe").parent_path() / "libpyrowave-shared.so.1").c_str(), RTLD_NOW | RTLD_LOCAL);
		CHECK(library != nullptr);
		if (dlsym(library, "pyrowave_stand_in") != nullptr) {
			room = static_cast<uint64_t*>(dlsym(library, "pyrowave_stand_in_room"));
			takes_ms = static_cast<std::atomic<uint32_t>*>(dlsym(library, "pyrowave_stand_in_takes_ms"));
			refuses  = static_cast<std::atomic<int>*>(dlsym(library, "pyrowave_stand_in_refuses"));
			opened   = static_cast<std::atomic<int>*>(dlsym(library, "pyrowave_stand_in_opened"));
			fails_full = static_cast<std::atomic<bool>*>(dlsym(library, "pyrowave_stand_in_fails_full"));
			fails_fine = static_cast<std::atomic<bool>*>(dlsym(library, "pyrowave_stand_in_fails_fine"));
			encoders = static_cast<std::atomic<int>*>(dlsym(library, "pyrowave_stand_in_encoders"));
			full_coders = static_cast<std::atomic<int>*>(dlsym(library, "pyrowave_stand_in_full"));
			CHECK(room != nullptr && takes_ms != nullptr && refuses != nullptr && opened != nullptr && fails_full != nullptr && full_coders != nullptr && fails_fine != nullptr && encoders != nullptr);
			return;
		}
#define FIND(name)                                                                                                     \
	name = reinterpret_cast<decltype(name)>(dlsym(library, "pyrowave_" #name));                                         \
	CHECK(name != nullptr)
		FIND(create_default_device);
		FIND(decoder_create);
		FIND(decoder_clear);
		FIND(decoder_push_packet);
		FIND(decoder_decode_is_ready);
		FIND(decoder_decode_cpu_buffer_synchronous);
		FIND(decoder_destroy);
#undef FIND
		// (KYTY_TEST_DECODER_DRIVER: a Vulkan driver's file for unpacking alone. The BC-250 packs right and unpacks wrong, so there it is Mesa's driver for the processor.)
		const char*       driver = std::getenv("KYTY_TEST_DECODER_DRIVER");
		const char*       had    = std::getenv("VK_DRIVER_FILES");
		const std::string before = had != nullptr ? had : "";
		if (driver != nullptr) {
			setenv("VK_DRIVER_FILES", driver, 1);
		}
		CHECK(create_default_device(&m_device) == PYROWAVE_SUCCESS);
		if (driver != nullptr) {
			had != nullptr ? setenv("VK_DRIVER_FILES", before.c_str(), 1) : unsetenv("VK_DRIVER_FILES");
		}
	}
	void Connect() {
		KytyLink::Address at = KytyLink::Address::Loopback(KytyLink::Family::V4, Link::Asked().port);
		session.Connect(at, secret, can);
	}
	[[nodiscard]] bool HasDecoder() const { return m_device != nullptr; } // PyroWave's own, not the stand-in
	// The stand-in's: it has memory for pictures of so many pixels, and takes so long for each.
	uint64_t*              room     = nullptr;
	std::atomic<uint32_t>* takes_ms = nullptr;
	std::atomic<int>*      refuses  = nullptr; // LinkStandInCodec.cpp
	std::atomic<int>*      opened   = nullptr;
	std::atomic<bool>*     fails_full = nullptr;
	std::atomic<bool>*     fails_fine = nullptr;
	std::atomic<int>*      encoders = nullptr;
	std::atomic<int>*      full_coders = nullptr;
	bool IsConnected() { return session.Status().link == KytyLink::LinkStep::Connected; }

	KytyLink::PictureFacts facts; // of the last one
	std::vector<uint16_t>  tables;
	int                    pictures = 0, holes = 0;
	uint32_t               missing = 0; // pieces, of the last one
	size_t                 bytes = 0, packets = 0;

	// The next picture, unpacked. False: none came within that time.
	bool Next(int ms = COMES) {
		for (const auto until = NowUs() + static_cast<uint64_t>(ms) * 1000; NowUs() < until;) {
			session.Player().Wait(NowUs() + 5000);
			const auto* p = session.Player().TakePicture(NowUs(), NowUs() + 16000);
			if (p == nullptr) {
				continue;
			}
			pictures++;
			missing = p->missing;
			holes += missing != 0;
			facts   = p->facts;
			bytes   = 0;
			packets = p->packets.size();
			tables.clear();
			for (size_t i = 0; i < facts.Tables(); i++) {
				tables.push_back(KytyLink::TablePlace(p->tables, i));
			}
			for (const auto& packet: p->packets) {
				bytes += packet.size();
			}
			CHECK(Unpack(*p));
			return true;
		}
		return false;
	}
	// Unpacked, and its marks read (KYTY_FKAT). Not by the stand-in, which has one pixel of many. One that cannot be unpacked is Broken.
	KytyLink::FkatSeen Mark(const KytyLink::PictureToShow& p, KytyLink::FkatEdge& edge) {
		facts = p.facts;
		const KytyLink::FkatPlace place {.width = facts.flat_width, .height = facts.flat_height};
		if (m_device == nullptr || !place.Fits()) {
			return {};
		}
		if (!Unpack(p)) {
			return {.what = KytyLink::FkatSeen::What::Broken};
		}
		const size_t one = facts.colour == KytyLink::Colour::Hdr10 ? 2 : 1;
		const auto   seen = KytyLink::ReadFkat(place, {.bytes = m_y.data() + place.Whole().x * one, .stride = facts.coded_width * one, .wide = one == 2});
		edge              = KytyLink::ReadFkatEdge(place, {.bytes = m_y.data(), .stride = facts.coded_width * one, .wide = one == 2}, seen);
		return seen;
	}
	// Unpacked, into a file that every viewer reads.
	void Save(const KytyLink::PictureToShow& p, const std::string& file) {
		facts = p.facts;
		CHECK(Unpack(p));
		std::vector<uint8_t> rgb;
		rgb.reserve(size_t {facts.coded_width} * facts.coded_height * 3);
		for (uint32_t y = 0; y < facts.coded_height; y++) {
			for (uint32_t x = 0; x < facts.coded_width; x++) {
				const auto c = At(x, y);
				for (size_t i = 0; i < 3; i++) {
					rgb.push_back(static_cast<uint8_t>(std::clamp(c[i], 0.0f, 1.0f) * 255.0f + 0.5f));
				}
			}
		}
		if (std::FILE* to = std::fopen(file.c_str(), "wb"); to != nullptr) {
			std::fprintf(to, "P6 %u %u 255\n", facts.coded_width, facts.coded_height);
			(void)std::fwrite(rgb.data(), 1, rgb.size(), to);
			std::fclose(to);
		}
		// Where each pixel of an even picture lies in it, 65535 being its far edge: the left eye's columns and rows, then the right one's.
		if (std::FILE* to = facts.Tables() != 0 ? std::fopen((file + ".tables").c_str(), "wb") : nullptr; to != nullptr) {
			std::fprintf(to, "%u %u\n", facts.columns, facts.rows);
			for (size_t i = 0; i < facts.Tables(); i++) {
				std::fprintf(to, "%u\n", KytyLink::TablePlace(p.tables, i));
			}
			std::fclose(to);
		}
	}
	// Until one is as it should be.
	bool Until(const std::function<bool()>& is, int ms = COMES) {
		for (const auto until = NowUs() + static_cast<uint64_t>(ms) * 1000; NowUs() < until;) {
			if (Next(1000) && is()) {
				return true;
			}
		}
		std::printf("the last one: %ux%u coded, %ux%u flat, %ux%u an eye, colours", facts.coded_width, facts.coded_height, facts.flat_width, facts.flat_height, facts.eye_width, facts.eye_height);
		for (int i = 0; i < 4; i++) {
			const auto c = At(i);
			std::printf(" (%.2f %.2f %.2f)", c[0], c[1], c[2]);
		}
		std::printf(", %d pictures\n", pictures);
		Say();
		return false;
	}
	// All that is known of the last one, for a case that fails.
	void Say() const {
		std::printf("frame %llu, codec %d, colour %d, %zu bytes in %zu packets, %u pieces missing\n", static_cast<unsigned long long>(facts.frame), static_cast<int>(facts.codec), static_cast<int>(facts.colour), bytes,
		            packets, missing);
		const uint32_t w = facts.flat_width != 0 ? facts.flat_width : 2 * facts.eye_width, h = facts.flat_height != 0 ? facts.flat_height : facts.eye_height;
		for (uint32_t y = 0; y < 6; y++) {
			for (uint32_t x = 0; x < 8; x++) {
				const auto c = At(w * (2 * x + 1) / 16, h * (2 * y + 1) / 12);
				std::printf(" %4.0f/%4.0f/%4.0f", c[0] * 1000, c[1] * 1000, c[2] * 1000);
			}
			std::printf("\n");
		}
	}
	// In the middle of each of the four fields.
	[[nodiscard]] Colour At(int field) const {
		const uint32_t w = facts.flat_width != 0 ? facts.flat_width : 2 * facts.eye_width, h = facts.flat_height != 0 ? facts.flat_height : facts.eye_height;
		return At(w * static_cast<uint32_t>(1 + field % 2 * 2) / 4, h * static_cast<uint32_t>(1 + field / 2 * 2) / 4);
	}
	[[nodiscard]] bool IsWide() const { return facts.colour == KytyLink::Colour::Hdr10 || facts.bits > KytyLink::USUAL_BITS; } // its planes have 16 bits
	[[nodiscard]] Colour At(uint32_t x, uint32_t y) const {
		if (x >= facts.coded_width || y >= facts.coded_height || m_y.empty()) {
			return {};
		}
		if (m_device == nullptr) {
			const size_t at = (size_t {y / m_step} * ((facts.coded_width + m_step - 1) / m_step) + x / m_step) * 4;
			if (IsWide()) {
				uint32_t all = 0;
				std::memcpy(&all, &m_y[at], sizeof(all));
				return {static_cast<float>(all & 0x3ffu) / 1023.0f, static_cast<float>(all >> 10u & 0x3ffu) / 1023.0f, static_cast<float>(all >> 20u & 0x3ffu) / 1023.0f, 1.0f};
			}
			return {static_cast<float>(m_y[at]) / 255.0f, static_cast<float>(m_y[at + 1]) / 255.0f, static_cast<float>(m_y[at + 2]) / 255.0f, 1.0f};
		}
		const size_t less = KytyLink::IsFullColour(facts.codec) ? 1 : 2, in_colour = size_t {y / less} * (facts.coded_width / less) + x / less;
		const auto   wide = [](const std::vector<uint8_t>& plane, size_t i) { return static_cast<float>(plane[i * 2] | plane[i * 2 + 1] << 8u) / 65535.0f; };
		if (facts.colour == KytyLink::Colour::Sdr709 && IsWide()) {
			const float n = wide(m_y, size_t {y} * facts.coded_width + x), cb = wide(m_cb, in_colour) - 0.5f, cr = wide(m_cr, in_colour) - 0.5f, r = n + 1.5748f * cr, b = n + 1.8556f * cb;
			return {r, (n - 0.2126f * r - 0.0722f * b) / 0.7152f, b, 1.0f};
		}
		if (facts.colour == KytyLink::Colour::Hdr10) {
			const float n = wide(m_y, size_t {y} * facts.coded_width + x), cb = wide(m_cb, in_colour) - 0.5f, cr = wide(m_cr, in_colour) - 0.5f, r = n + 1.4746f * cr, b = n + 1.8814f * cb;
			return {r, (n - 0.2627f * r - 0.0593f * b) / 0.678f, b, 1.0f};
		}
		const float l = static_cast<float>(m_y[size_t {y} * facts.coded_width + x]) / 255.0f;
		const auto  c = [&](const std::vector<uint8_t>& plane) { return (static_cast<float>(plane[in_colour]) - 127.5f) / 255.0f; };
		const float cb = c(m_cb), cr = c(m_cr), r = l + 1.5748f * cr, b = l + 1.8556f * cb;
		return {r, (l - 0.2126f * r - 0.0722f * b) / 0.7152f, b, 1.0f};
	}

private:
	// False: PyroWave does not take it for a whole picture.
	bool Unpack(const KytyLink::PictureToShow& p) {
		if (facts.coded_width == 0) {
			return true;
		}
		if (m_device == nullptr) {
			for (const auto& packet: p.packets) {
				StandIn::Place place;
				if (packet.empty()) {
					continue; // (a hole: what was there before stays)
				}
				CHECK(packet.size() >= sizeof(place));
				std::memcpy(&place, packet.data(), sizeof(place));
				CHECK(place.magic == StandIn::MAGIC && (place.full & 1u) == (KytyLink::IsFullColour(facts.codec) ? 1u : 0u) &&
				      (place.full & 2u) == (facts.colour == KytyLink::Colour::Hdr10 ? 2u : 0u) && packet.size() == sizeof(place) + size_t {place.count} * 4);
				m_step         = place.step;
				const auto all = StandIn::Count(facts.coded_width, facts.coded_height, m_step);
				CHECK(place.first + place.count <= all);
				m_y.resize(size_t {all} * 4);
				std::memcpy(m_y.data() + size_t {place.first} * 4, packet.data() + sizeof(place), size_t {place.count} * 4);
			}
			return true;
		}
		const bool full = KytyLink::IsFullColour(facts.codec);
		if (m_decoder == nullptr || m_unpacks.coded_width != facts.coded_width || m_unpacks.coded_height != facts.coded_height || m_unpacks.codec != facts.codec || m_unpacks.colour != facts.colour) { // (the library's decoder keeps what it made for the first picture's kind of numbers, of 8 bits or 16)
			if (m_decoder != nullptr) {
				decoder_destroy(std::exchange(m_decoder, nullptr));
			}
			const pyrowave_decoder_create_info info {m_device, static_cast<int>(facts.coded_width), static_cast<int>(facts.coded_height), full ? PYROWAVE_CHROMA_SUBSAMPLING_444 : PYROWAVE_CHROMA_SUBSAMPLING_420, false};
			CHECK(decoder_create(&info, &m_decoder) == PYROWAVE_SUCCESS);
			m_unpacks = facts;
		}
		decoder_clear(m_decoder);
		for (const auto& packet: p.packets) {
			CHECK(packet.empty() || decoder_push_packet(m_decoder, packet.data(), packet.size()) == PYROWAVE_SUCCESS);
		}
		if (!decoder_decode_is_ready(m_decoder, true)) {
			return false;
		}
		const bool   hdr = IsWide(); // two bytes each
		const size_t w = facts.coded_width, h = facts.coded_height, one = hdr ? 2 : 1, less = full ? 1 : 2;
		m_y.resize(w * h * one);
		m_cb.resize(w / less * (h / less) * one);
		m_cr.resize(w / less * (h / less) * one);
		pyrowave_cpu_buffer to {};
		to.data[0] = m_y.data();
		to.data[1] = m_cb.data();
		to.data[2] = m_cr.data();
		for (size_t i = 0; i < 3; i++) {
			to.row_stride_in_bytes[i] = (i == 0 ? w : w / less) * one;
			to.plane_size_in_bytes[i] = (i == 0 ? w * h : w / less * (h / less)) * one;
		}
		to.width  = static_cast<int>(w);
		to.height = static_cast<int>(h);
		to.format = full ? (hdr ? PYROWAVE_CPU_BUFFER_FORMAT_YUV444P16 : PYROWAVE_CPU_BUFFER_FORMAT_YUV444P) : (hdr ? PYROWAVE_CPU_BUFFER_FORMAT_YUV420P16 : PYROWAVE_CPU_BUFFER_FORMAT_YUV420P);
		CHECK(decoder_decode_cpu_buffer_synchronous(m_decoder, &to) == PYROWAVE_SUCCESS);
		return true;
	}

	decltype(&::pyrowave_create_default_device)                 create_default_device                 = nullptr;
	decltype(&::pyrowave_decoder_create)                        decoder_create                        = nullptr;
	decltype(&::pyrowave_decoder_clear)                         decoder_clear                         = nullptr;
	decltype(&::pyrowave_decoder_push_packet)                   decoder_push_packet                   = nullptr;
	decltype(&::pyrowave_decoder_decode_is_ready)               decoder_decode_is_ready               = nullptr;
	decltype(&::pyrowave_decoder_decode_cpu_buffer_synchronous) decoder_decode_cpu_buffer_synchronous = nullptr;
	decltype(&::pyrowave_decoder_destroy)                       decoder_destroy                       = nullptr;
	pyrowave_decoder       m_decoder = nullptr; // for pictures as
	KytyLink::PictureFacts m_unpacks;
	pyrowave_device      m_device = nullptr; // null: the stand-in, whose places are in m_y
	uint32_t             m_step   = 8;
	std::vector<uint8_t> m_y, m_cb, m_cr;
};

bool Near(const Colour& a, const Colour& b, float by = 0.05f) {
	return std::abs(a[0] - b[0]) < by && std::abs(a[1] - b[1]) < by && std::abs(a[2] - b[2]) < by;
}

bool FourColours(const App& app) {
	return Near(app.At(0), {0.8f, 0.2f, 0.2f}) && Near(app.At(1), {0.2f, 0.7f, 0.2f}) && Near(app.At(2), {0.2f, 0.2f, 0.8f}) && Near(app.At(3), {0.5f, 0.5f, 0.5f});
}

// PQ and light, reckoned here once more.
double PqOf(double nits) {
	const double p = std::pow(std::clamp(nits / 10000, 0.0, 1.0), 2610.0 / 16384);
	return std::pow((3424.0 / 4096 + 2413.0 / 128 * p) / (1 + 2392.0 / 128 * p), 2523.0 / 32);
}
double NitsOf(double pq) {
	const double p = std::pow(std::clamp(pq, 0.0, 1.0), 32.0 / 2523);
	return 10000 * std::pow(std::max(p - 3424.0 / 4096, 0.0) / (2413.0 / 128 - 2392.0 / 128 * p), 16384.0 / 2610);
}
Colour Grey(double v) {
	return {static_cast<float>(v), static_cast<float>(v), static_cast<float>(v), 1.0f};
}
// The title's four greys in PQ as they are, or as an SDR screen gets them; and its SDR colours on an HDR screen, of which the grey is enough to know them.
bool FourInPq(const App& app) {
	return app.facts.colour == KytyLink::Colour::Hdr10 && Near(app.At(0), Grey(0.5), 0.003f) && Near(app.At(1), Grey(0), 0.003f) && Near(app.At(2), Grey(0.4), 0.003f) && Near(app.At(3), Grey(0.3), 0.003f);
}
bool FourMadeSdr(const App& app) {
	const auto of = [](double pq) { return Grey(std::pow(NitsOf(pq) / 203, 1 / 2.2)); };
	return app.facts.colour == KytyLink::Colour::Sdr709 && Near(app.At(0), of(0.5), 0.02f) && Near(app.At(1), Grey(0), 0.02f) && Near(app.At(2), of(0.4), 0.02f) && Near(app.At(3), of(0.3), 0.02f);
}
bool SdrMadePq(const App& app) {
	return app.facts.colour == KytyLink::Colour::Hdr10 && Near(app.At(3), Grey(PqOf(250 * std::pow((0.5 + 0.055) / 1.055, 2.4))), 0.006f);
}

// An app whose screen shows HDR gets an HDR title as it is, and SDR when the title or its screen has only that. Whatever changes, no picture says another colour than it has.
void InHdr(Gpu& gpu) {
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.hdr = true;
	title.Begin();
	App app;
	app.can.hdr = true;
	app.Connect();
	const auto right = [&] {
		const bool is = FourInPq(app) || FourMadeSdr(app) || SdrMadePq(app) || (app.facts.colour == KytyLink::Colour::Sdr709 && FourColours(app));
		if (!is) {
			std::printf("a picture that says %s:", app.facts.colour == KytyLink::Colour::Hdr10 ? "HDR" : "SDR");
			for (int i = 0; i < 4; i++) {
				std::printf(" (%.3f %.3f %.3f)", app.At(i)[0], app.At(i)[1], app.At(i)[2]);
			}
			std::printf("\n");
			app.Say();
		}
		return is;
	};
	const auto until = [&](const std::function<bool()>& is) {
		return app.Until([&] { // (where pieces are missing the stand-in keeps the picture before, whose colours are others)
			CHECK(app.missing != 0 || right());
			return app.missing == 0 && is();
		});
	};
	CHECK(until([&] { return FourInPq(app); }));
	CHECK(app.facts.flat_width == 1280 && app.facts.flat_height == 720 && app.session.Status().agreed.colour == KytyLink::Colour::Hdr10);
	CHECK(app.session.Status().agreed.picture_bytes == 1280 * 720 / 8 * 5 / 4);
	title.Small();
	for (int i = 0; i < 30; i++) {
		CHECK(app.Next() && (app.missing != 0 || FourInPq(app)));
	}
	title.over = true; // half of white over it: SDR's white has 250 nits, as on an HDR TV
	CHECK(app.Until([&] { return Near(app.At(3), Grey(0.5 * PqOf(250) + 0.5 * 0.3), 0.004f) && Near(app.At(0), Grey(0.5), 0.003f); }));
	title.over = false;
	CHECK(app.Until([&] { return FourInPq(app); }));

	for (int i = 0; i < 5; i++) { // the title changes, and then the app's screen
		title.hdr = false;
		CHECK(until([&] { return app.facts.colour == KytyLink::Colour::Sdr709 && FourColours(app); }));
		title.hdr = true;
		CHECK(until([&] { return FourInPq(app); }));
		app.session.Wish({.hdr = false});
		CHECK(until([&] { return FourMadeSdr(app); }));
		app.session.Wish({.hdr = true});
		CHECK(until([&] { return FourInPq(app); }));
	}
	CHECK(app.IsConnected() && Link::Status().kind == Vr::LinkStatus::Kind::Connected);
	title.blank = true; // black while something loads is no other colour
	for (int i = 0; i < 40; i++) {
		CHECK(app.Next() && app.facts.colour == KytyLink::Colour::Hdr10);
	}
	title.blank = false;
	CHECK(app.Until([&] { return FourInPq(app); }));

	PostFx::Set(PostFx::Value::Brightness, 50); // the Picture tab's effects are for PQ here
	CHECK(app.Until([&] { return app.facts.colour == KytyLink::Colour::Hdr10 && app.At(0)[0] < 0.48f && app.At(0)[0] > app.At(2)[0] + 0.03f && app.At(2)[0] > app.At(3)[0] + 0.03f; }));
	PostFx::Reset();
	CHECK(app.Until([&] { return FourInPq(app); }));

	// Smaller: fine bright lines keep their light.
	title.width  = 960;
	title.height = 540;
	title.lines  = true;
	app.can      = {.width = 320, .height = 180, .hdr = true};
	app.Connect();
	const auto mean = Grey(PqOf((NitsOf(0.75) + 2 * NitsOf(0.2)) / 3));
	CHECK(app.Until([&] { return app.facts.flat_width == 320 && Near(app.At(0), mean, 0.005f) && Near(app.At(1), mean, 0.005f) && Near(app.At(2), mean, 0.005f) && Near(app.At(3), mean, 0.005f); }));
	title.lines = false;

	// Eyes are SDR, whatever the TV gets meanwhile.
	Config::SetVrEnabled(true);
	title.width  = 960;
	title.height = 1000;
	title.eyes   = true;
	app.session.HasHeadset(false);
	app.can = {.hdr = true, .two_eyes = true};
	app.Connect();
	CHECK(app.Until([&] { return app.facts.eye_width == 960 && app.facts.colour == KytyLink::Colour::Sdr709 && FourColours(app); }));
	app.session.Disconnect();
	Link::Stop();
	title.End();
	Config::SetVrEnabled(false);
}

// How brightness gives way, reckoned here once more: 1 is white.
double Shoulder(double x, double knee, double most) {
	const double over = (x - knee) / (1 - knee), white = (most - knee) / (1 - knee);
	return x <= knee ? x : knee + (1 - knee) * over * (1 + over / (white * white)) / (1 + over);
}
double Tone(double x, const KytyLink::SdrLook& look) {
	const double white = look.white_nits;
	if (look.tone == KytyLink::ToneMapping::Contrast) {
		const auto more = [](double v) { return v <= 0 ? 0 : 0.18 * std::pow(v / 0.18, 1.1); };
		return Shoulder(more(x), 0.9, more(10000 / white));
	}
	if (look.tone == KytyLink::ToneMapping::Highlights) { // ITU-R BT.2390, 5.4.1, from 4000 nits
		const double top = PqOf(4000), most = PqOf(white) / top, knee = 1.5 * most - 0.5, e = std::min(PqOf(x * white) / top, 1.0), t = (e - knee) / (1 - knee);
		return e < knee ? x : NitsOf(((2 * t * t * t - 3 * t * t + 1) * knee + (t * t * t - 2 * t * t + t) * (1 - knee) + (3 * t * t - 2 * t * t * t) * most) * top) / white;
	}
	return Shoulder(x, 0.75, 10000 / white);
}
Colour MadeSdr(const Colour& pq, const KytyLink::SdrLook& look) {
	const double          r = NitsOf(pq[0]) / look.white_nits, g = NitsOf(pq[1]) / look.white_nits, b = NitsOf(pq[2]) / look.white_nits;
	std::array<double, 3> c {1.660491 * r - 0.587641 * g - 0.072850 * b, -0.124550 * r + 1.132900 * g - 0.008349 * b, -0.018151 * r - 0.100579 * g + 1.118730 * b};
	for (double& one: c) {
		one = std::max(one, 0.0);
	}
	// Natural goes by luminance, the others by the strongest of the three, so that a bright colour stays what it is.
	const double by = look.tone == KytyLink::ToneMapping::Natural ? 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2] : std::max({c[0], c[1], c[2]});
	Colour       out {0, 0, 0, 1};
	for (size_t i = 0; i < 3; i++) {
		out[i] = static_cast<float>(std::pow(std::clamp(by > 0 ? c[i] * Tone(by, look) / by : 0, 0.0, 1.0), 1 / 2.2));
	}
	return out;
}

// What the player at the app sets: from the next picture on, in the same connection, and also when the title stands still.
void ByThePlayersWish(Gpu& gpu) {
	using KytyLink::SdrLook;
	using KytyLink::ToneMapping;
	const auto                                       grey   = [](double nits) { return Grey(std::round(PqOf(nits) * 1023) / 1023); };
	const auto                                       colour = [](float r, float g, float b) { return Colour {std::round(r * 1023) / 1023, std::round(g * 1023) / 1023, std::round(b * 1023) / 1023, 1}; }; // (as the title's image has it)
	const std::array<const std::array<Colour, 4>, 3> scenes = {std::array {grey(0), grey(0.1), grey(1), grey(10)}, std::array {grey(100), grey(203), grey(1000), grey(4000)},
	                                                           std::array {colour(0.75f, 0.6f, 0.45f), colour(0.68f, 0.2f, 0.15f), colour(0.25f, 0.63f, 0.3f), colour(0.4f, 0.45f, 0.8f)}};
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.hdr = true;
	title.Small();
	title.Begin();
	App app;
	app.can.look = {250, ToneMapping::Highlights}; // said at once when it connects
	app.Connect();
	const auto is = [&](const std::array<Colour, 4>& scene, const SdrLook& look) {
		for (int i = 0; i < 4; i++) {
			if (!Near(app.At(i), MadeSdr(scene[static_cast<size_t>(i)], look), 1.6f / 255)) {
				return false;
			}
		}
		return app.facts.colour == KytyLink::Colour::Sdr709;
	};
	title.fields = &scenes[1];
	CHECK(app.Until([&] { return is(scenes[1], app.can.look); }) && app.session.Status().agreed.title_hdr == true);
	for (const auto& scene: scenes) {
		title.fields = &scene;
		for (const uint32_t white: {203u, 100u, 300u, 143u}) {
			for (const auto tone: {ToneMapping::Natural, ToneMapping::Highlights, ToneMapping::Contrast}) {
				const SdrLook look {white, tone};
				app.session.Wish({.look = look});
				if (!app.Until([&] { return is(scene, look); })) {
					for (const auto& c: scene) {
						const auto want = MadeSdr(c, look);
						std::printf(" wanted (%.3f %.3f %.3f)", want[0], want[1], want[2]);
					}
					std::printf(" with white at %u nits, tone %d\n", white, static_cast<int>(tone));
					CHECK(!"what was wished");
				}
			}
		}
	}
	// The three do not differ in the middle, and in what is bright they do.
	const auto bright = [&](double nits, ToneMapping tone) { return MadeSdr(grey(nits), {203, tone})[0] * 255; };
	CHECK(std::abs(bright(36.5, ToneMapping::Highlights) - bright(36.5, ToneMapping::Natural)) < 1 && std::abs(bright(36.5, ToneMapping::Contrast) - bright(36.5, ToneMapping::Natural)) < 1);
	CHECK(bright(203, ToneMapping::Highlights) < bright(203, ToneMapping::Natural) - 20 && bright(203, ToneMapping::Contrast) > bright(203, ToneMapping::Natural) + 8);

	// It stands still: seen at once all the same, and not only when the last picture goes out again.
	title.still = true;
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	const auto before = NowUs();
	app.session.Wish({.look = {120, ToneMapping::Contrast}});
	CHECK(app.Until([&] { return is(scenes[2], {120, ToneMapping::Contrast}); }) && NowUs() - before < 700000);
	title.still = false;
	// The ceiling: fewer bytes, and here also only every second picture.
	title.width  = 1920;
	title.height = 1080;
	CHECK(app.Until([&] { return app.facts.flat_width == 1280; }));
	app.session.Wish({.ceiling_kbit = 5000, .look = {120, ToneMapping::Contrast}});
	CHECK(app.Until([&] { return app.bytes <= 5000000 / 8 / 30; }) && app.session.Status().agreed.rate == 30000 && is(scenes[2], {120, ToneMapping::Contrast}));
	title.hdr = false; // its own colours, whatever is set
	CHECK(app.Until([&] { return FourColours(app); }) && Within(COMES, [&] { return app.session.Status().agreed.title_hdr == false; }));
	Link::Stop();
	title.End();
}

// The title keeps to the app's screen while it is seen there in HDR, and the app is told what the title was given.
void TheAppsScreen(Gpu& gpu) {
	namespace Store = SystemService::HdrCalibration::Store;
	using Store::From;
	const SystemService::HdrCalibration::Luminance here {.peak = 1500.0f, .frame = 800.0f, .min = 0.01f, .set = true};
	const auto                                     asks = [&] { // as sceSystemServiceGetHdrToneMapLuminance does it
		const auto answer = Store::AnswerNow(here);
		(void)Store::Give(answer.l);
		return answer;
	};
	const auto is = [&](From from, float peak) {
		return Within(COMES, [&] {
			const auto answer = Store::AnswerNow(here);
			return answer.from == from && answer.l.peak == peak;
		});
	};
	const auto told = [](App& app, float peak) { return Within(COMES, [&] { return app.session.Status().agreed.title_light && app.session.Status().agreed.title_light->Peak() == peak; }); };
	Link::Start(gpu.graphics);
	CHECK(is(From::Start, 1500));
	App app;
	app.can.hdr   = true;
	app.can.light = KytyLink::LightOfNits(600, 300, 0.05f);
	app.Connect(); // before the title's first picture: it asks when it starts
	CHECK(is(From::App, 600) && !app.session.Status().agreed.title_light);
	CHECK(asks().l.frame == 300 && told(app, 600));
	Title title(gpu);
	title.hdr = true;
	title.Small();
	title.Begin();
	CHECK(app.Until([&] { return FourInPq(app); }) && is(From::App, 600));
	app.session.Wish({.hdr = true, .light = KytyLink::LightOfNits(800, 400, 0.05f)}); // the window goes to another screen
	CHECK(is(From::App, 800) && asks().l.min == 0.05f && told(app, 800));
	title.hdr = false; // SDR runs, and then HDR again
	CHECK(is(From::Start, 1500));
	title.hdr = true;
	CHECK(is(From::App, 800));
	app.session.Wish({.hdr = true, .light = KytyLink::ScreenLight {.peak = 5, .frame = 6, .least = 7}}); // nonsense: nothing is said
	CHECK(is(From::Start, 1500));
	app.session.Wish({.hdr = true, .light = app.can.light});
	CHECK(is(From::App, 600));
	app.session.Wish({.light = app.can.light}); // no HDR for this app any more
	CHECK(is(From::Start, 1500) && asks().from == From::Start && told(app, 1500));
	app.session.Wish({.hdr = true, .light = app.can.light});
	CHECK(is(From::App, 600));
	// How many pictures a second it wants is a limit for the title while it is there.
	CHECK(VideoOut::Vrr::g_app_hz == (app.can.rate + 500) / 1000);
	auto slower = app.can;
	slower.rate = 40000;
	app.session.Wish(slower);
	CHECK(Within(COMES, [] { return VideoOut::Vrr::g_app_hz == 40; }));
	// But for one who only watches: this machine's TV is the one that is played at.
	slower.player = 0;
	app.session.Wish(slower);
	CHECK(is(From::Start, 1500) && Within(COMES, [] { return VideoOut::Vrr::g_app_hz == 0; }));
	slower.player = 1;
	app.session.Wish(slower);
	CHECK(is(From::App, 600) && Within(COMES, [] { return VideoOut::Vrr::g_app_hz == 40; }));
	app.session.Disconnect();
	CHECK(is(From::Start, 1500) && VideoOut::Vrr::g_app_hz == 0);
	// One that has HDR and says nothing of its screen, as on Linux.
	app.can.light.reset();
	app.Connect();
	CHECK(app.Until([&] { return FourInPq(app); }) && Store::AnswerNow(here).from == From::Start);
	app.session.Disconnect();
	Link::Stop();
	title.End();
	CHECK(is(From::Start, 1500));
}

// Somebody has the port, as the title before may still have it: said, and tried again.
void ThePortIsTaken(Gpu& gpu) {
	const int         fd = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in       at {};
	at.sin_family      = AF_INET;
	at.sin_port        = htons(Link::Asked().port);
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(bind(fd, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0 && listen(fd, 1) == 0);
	Link::Start(gpu.graphics);
	const auto status = Link::Status();
	CHECK(status.kind == Vr::LinkStatus::Kind::NotRunning && status.text == "Port " + std::to_string(Link::Asked().port));
	close(fd);
	CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
	Link::Stop();
	Link::Start(gpu.graphics); // and an end while it waits to try again
	Link::Stop();
}

// What cannot get better while the title runs is said by its name, and nothing waits for it.
void NeverWorks(Gpu& gpu) {
	using Kind       = Vr::LinkStatus::Kind;
	const int alone  = SettledThreads();
	auto      broken = Link::Asked();
	broken.service   = false; // (else a thread looks for one)
	broken.wrong     = "KYTY_KYTYLINK_PORT=80x: no port from 1024 to 65535";
	{
		Link::Host host(gpu.graphics, broken);
		CHECK(host.Status().kind == Kind::NotRunning && host.Status().text == "Wrong KYTY_KYTYLINK_PORT" && Threads() == alone);
	}
	broken         = Link::Asked();
	broken.service = false;
	broken.at      = "home";
	{
		Link::Host host(gpu.graphics, broken);
		CHECK(host.Status().kind == Kind::NotRunning && host.Status().text == "Wrong KYTY_KYTYLINK_AT" && Threads() == alone);
	}
	broken            = Link::Asked();
	broken.service    = false;
	namespace fs      = std::filesystem;
	const auto beside = fs::read_symlink("/proc/self/exe").parent_path() / "libpyrowave-shared.so.1", away = beside.parent_path() / "away";
	std::string why;
	fs::rename(beside, away);
	if (!Link::Coder::IsThere(why)) { // (else the system has one)
		Link::Host host(gpu.graphics, broken);
		CHECK(host.Status().kind == Kind::NotRunning && host.Status().text == "No PyroWave" && Threads() == alone);
	}
	fs::rename(away, beside);
}

void Flat(Gpu& gpu) {
	const int alone = SettledThreads();
	Link::Start(gpu.graphics);
	CHECK(Link::Status().kind == Vr::LinkStatus::Kind::Ready);
	if (const int more = SettledThreads() - alone; more != 4) { // one listens, one says where, one has the devices, one looks for the service
		std::printf("%d threads more while nobody is there\n", more);
		CHECK(!"four");
	}
	Title title(gpu);
	title.Begin();
	CHECK(Within(COMES, [&] { return title.drawn > 60; }));
	int nobody = SettledThreads();
	CHECK(!Link::TakesScreen() && !Link::AsksForScreen() && Link::Overlay() == nullptr && title.longest_us < 5000);

	App app;
	app.Connect();
	CHECK(app.Until([&] { return app.facts.flat_width == 1280 && FourColours(app); }));
	CHECK(app.facts.flat_height == 720 && app.facts.eye_width == 0 && app.facts.colour == KytyLink::Colour::Sdr709); // smaller, in its own shape
	CHECK(app.packets > 10 && app.bytes <= 1280 * 720 / 8 + 4096); // many packets, and no more than one bit a pixel
	CHECK(Link::TakesScreen() && Link::Status().kind == Vr::LinkStatus::Kind::Connected && Link::Status().text == "Test app" && Link::Overlay() != nullptr);
	const auto version = Link::Status().version; // the library's own
	CHECK(std::ranges::count(version, '.') == 2 && version.find_first_not_of("0123456789.") == std::string::npos && version.front() != '.' && version.back() != '.');
	CHECK(Link::TakesByPass() == Link::Asked().by_pass);
	uint64_t last = app.facts.frame;
	for (int i = 0; i < 60; i++) { // each one once, in order
		CHECK(app.Next() && app.facts.frame > last);
		last = app.facts.frame;
	}
	title.over = true; // the title's second port
	CHECK(app.Until([&] { return Near(app.At(3), {0.75f, 0.75f, 0.75f}) && Near(app.At(0), {0.8f, 0.2f, 0.2f}); }));
	title.over = false;
	title.width = 3840; // another size of the title's
	title.height = 2160;
	CHECK(app.Until([&] { return app.facts.flat_width == 1280 && app.facts.flat_height == 720 && FourColours(app); }));
	title.width  = 960;
	title.height = 540;
	CHECK(app.Until([&] { return app.facts.flat_width == 960 && app.facts.flat_height == 540 && FourColours(app); })); // never larger than it is
	title.width  = 1920;
	title.height = 1080;
	title.hdr    = true; // PQ: half of its values is 92 nits, and an SDR screen has that brighter than half
	CHECK(app.Until([&] {
		const auto a = app.At(0), b = app.At(1), c = app.At(2), d = app.At(3);
		return app.facts.flat_width == 1280 && Near(b, {0, 0, 0}) && a[0] > c[0] + 0.05f && c[0] > d[0] + 0.05f && a[0] > 0.55f && a[0] < 1.0f && std::abs(a[0] - a[2]) < 0.03f;
	}));
	title.hdr = false;
	CHECK(app.Until([&] { return FourColours(app); }));
	const int coders = app.encoders != nullptr ? app.encoders->load() : 0;
	title.fine_screen = true; // an SDR picture with 10 bits a colour: a screen gets it with 8, as ever, and by the same coder
	for (int i = 0; i < 60; i++) {
		CHECK(app.Next() && app.facts.bits == 8 && app.facts.colour == KytyLink::Colour::Sdr709 && FourColours(app));
	}
	CHECK(app.encoders == nullptr || *app.encoders == coders);
	title.fine_screen = false;

	// The title stands still: an app that comes then is shown the picture that is there.
	title.still = true;
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
	if (app.HasDecoder()) { // (its device keeps threads of its own from the first picture on: here only what comes and goes after that counts)
		nobody = std::max(nobody, SettledThreads() - 2);
	}
	CHECK(Within(COMES, [&] { return Threads() <= nobody + 2; })); // (two are the app's own, that wait for its end)
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }));
	title.still = false;

	// It comes and goes, and nothing is left of it.
	for (int i = 0; i < 8; i++) {
		app.session.Disconnect();
		CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
		app.can.width = i % 2 == 0 ? 640 : 1920;
		app.Connect();
		CHECK(app.Until([&] { return app.facts.flat_width == (i % 2 == 0 ? 640u : 1422u) && FourColours(app); }));
	}
	// Another one is told that it is taken, and the first goes on.
	{
		App second;
		second.Connect();
		CHECK(Within(COMES, [&] { return second.session.Status().problem != KytyLink::Problem::None; }));
		CHECK(app.Next() && app.IsConnected());
	}
	CHECK(title.longest_us < 100000);
	std::printf("LinkHostTests: the longest that a frame of the title's took more: %.2f ms (on this device)\n", static_cast<double>(title.longest_us) / 1000.0);

	// The title goes on with its next program, and the app is there again by itself.
	CHECK(Link::StopWithin(COMES, Link::Ends::GoesOn));
	Link::Start(gpu.graphics);
	CHECK(app.Until([&] { return FourColours(app); }) && app.IsConnected());
	// The title ends while all of it runs; the app hears why. Then it starts again.
	CHECK(Link::StopWithin(COMES, Link::Ends::Quit));
	CHECK(Within(COMES, [&] { return !app.IsConnected(); }) && app.session.Status().problem == KytyLink::Problem::Ended);
	CHECK(!Link::TakesScreen() && !Link::TakesByPass() && Link::Overlay() == nullptr);
	const uint64_t before = title.drawn; // (its threads may come to their end later)
	CHECK(Within(COMES, [&] { return title.drawn > before + 5; }));
	title.End();
	Link::Stop();
}

// A device that is new here: it finds this machine, gets in by a code on the TV and then by its key, until the menu unpairs it.
// How the title is seen at the app, as the performance overlay is told (linkFigures.h): there while the app is, right in what was arranged, and gone with it.
// Of the pictures that did not come to the app nearly all are counted by one cause: a quarter more or fewer, for some are on their way when it begins and when it ends, seven more were
// seen on a busy machine. That one draws fewer, and then fewer are missing: what is counted is held against that, and not against a number.
bool IsNearlyAll(int64_t counted, int64_t missed) {
	return counted * 4 >= missed * 3 && counted * 4 <= missed * 5;
}

// Frame generation: the app gets the picture that is made and the title's frame, in the order and at the time in which the display does.
void MadeOnes(Gpu& gpu) {
	Link::Start(gpu.graphics);
	Title painter(gpu);
	painter.rate      = 10; // (with two pictures each: a machine that has others to do gets on with that, too)
	painter.generates = true;
	painter.Small();
	painter.Begin();
	App app;
	app.can = {.width = 640, .height = 360};
	app.Connect();
	CHECK(app.Until([&] { return app.pictures > 20; }));
	int            close = 0, count = 0;
	uint64_t       last  = 0;
	const uint64_t begin = NowUs();
	const int      drawn = painter.drawn;
	while (NowUs() < begin + 3000000) {
		if (app.Next(100)) {
			const auto now = NowUs();
			close += last != 0 && now - last < 6000 ? 1 : 0;
			last = now;
			count++;
		}
	}
	const int all = painter.drawn - drawn;
	std::printf("frame generation: %d of %d pictures came, %d right behind another one\n", count, all, close);
	CHECK(count * 10 >= all * 9 && close * 10 <= count);
	// When it is due, for an app that asks: the moment at which it went to the display here. Both ends have the same clock in this test.
	CHECK(!app.facts.due_us);
	app.can.due_times = true;
	app.session.Wish(app.can);
	CHECK(app.Until([&] { return app.facts.due_us.has_value(); }));
	const auto look = [&](const char* what) {
		int without = 0;
		for (uint32_t i = 0, before = *app.facts.due_us; i < 40; i++) {
			CHECK(app.Next());
			if (!app.facts.due_us) {
				without++;
				continue;
			}
			const uint32_t due = *app.facts.due_us;
			CHECK(static_cast<int32_t>(due - before) > 0 && static_cast<int32_t>(static_cast<uint32_t>(NowUs()) - due) >= 0);
			CHECK(std::ranges::any_of(painter.shown_us, [&](const auto& at) { return static_cast<uint32_t>(at.load()) == due; }));
			before = due;
		}
		std::printf("when they are due, %s: %d of 40 did not say it\n", what, without);
		CHECK(without <= 4); // (coded before the painter's thread got on)
	};
	look("with frame generation");
	painter.generates = false;
	CHECK(app.Until([&, before = app.pictures] { return app.pictures > before + 10 && app.facts.due_us.has_value(); }));
	look("without");
	painter.generates = true;
	app.can.due_times = false;
	app.session.Wish(app.can);
	CHECK(app.Until([&] { return !app.facts.due_us; }));
	if (app.takes_ms != nullptr) { // sixty a second, and a coder that takes nine pictures' time for each (also when this machine draws only ten): what it does not get to is left out and counted, and the others come in their order
		painter.rate      = 30;
		*app.takes_ms     = 150;
		const auto before = Link::GetFigures().value_or(Link::Figures {}).dropped_in_all.uncoded;
		const auto open   = [&] { return static_cast<int64_t>(painter.drawn) - app.pictures; };
		int64_t    missed = -open();
		uint64_t   number = app.facts.frame;
		bool       rises  = true;
		CHECK(app.Until([&, from = missed] {
			rises  = rises && app.facts.frame > number;
			number = app.facts.frame;
			missed = from + open();
			return missed >= 60;
		}));
		const auto counted = static_cast<int64_t>(Link::GetFigures().value_or(Link::Figures {}).dropped_in_all.uncoded - before);
		std::printf("frame generation with a busy coder: %lld pictures did not come, %lld are counted as not coded\n", static_cast<long long>(missed), static_cast<long long>(counted));
		CHECK(rises && IsNearlyAll(counted, missed));
		*app.takes_ms = 0;
	}
	painter.generates = false;
	CHECK(app.Until([&, before = app.pictures] { return app.pictures > before + 10; })); // and the title's frames alone go on
	app.session.Disconnect();
	Link::Stop();
	painter.End();
}

void AsItIsSeen(Gpu& gpu) {
	CHECK(!Link::GetFigures());
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.Small();
	title.Begin();
	CHECK(Within(COMES, [&] { return title.drawn > 30; }) && !Link::GetFigures());
	App app;
	app.can = {.width = 640, .height = 360};
	app.session.Player().Refreshes(16667);
	app.Connect();
	CHECK(app.Until([&] { return app.facts.flat_width == 640; }));
	CHECK(Link::GetFigures());
	int64_t    came = 0;
	const auto open = [&] { return static_cast<int64_t>(title.drawn) - came; }; // so many the title has drawn that did not come (yet)
	// Shown a moment after each came.
	const auto shows = [&](const std::function<bool(const Link::Figures&)>& is) {
		for (const auto until = NowUs() + uint64_t {COMES} * 1000; NowUs() < until;) {
			app.session.Player().Wait(NowUs() + 5000);
			if (const auto* p = app.session.Player().TakePicture(NowUs(), NowUs() + 16667); p != nullptr) {
				came++;
				std::this_thread::sleep_for(std::chrono::milliseconds(3));
				app.session.Player().Shown(p->number, NowUs());
			}
			if (const auto f = Link::GetFigures(); f && is(*f)) {
				return true;
			}
		}
		return false;
	};
	Link::Figures seen;
	const auto    all = [&](const Link::Figures& f) {
        seen = f;
        return f.app_says && f.encode && f.network && f.display && f.total && f.shown > 10 && f.quality != 0;
	};
	CHECK(shows(all));
	std::printf("LinkHostTests: encode %.1f ms, network %.1f, display %.1f, total %.1f; %u kbit/s, quality %u %%, %u shown, not coded %llu, left out %llu, lost %llu, late %llu (on this device)\n",
	            seen.encode->middle_us / 1000.0, seen.network->middle_us / 1000.0, seen.display->middle_us / 1000.0, seen.total->middle_us / 1000.0, seen.kbit, seen.quality, seen.shown,
	            static_cast<unsigned long long>(seen.dropped.uncoded), static_cast<unsigned long long>(seen.dropped.left_out), static_cast<unsigned long long>(seen.dropped.lost),
	            static_cast<unsigned long long>(seen.dropped.late));
	CHECK(seen.display->middle_us >= 3000 && seen.display->middle_us < 30000 && seen.encode->worst_us >= seen.encode->middle_us && seen.width == 640 && seen.height == 360 && !seen.headset && !seen.input);
	CHECK(seen.total->middle_us > seen.network->middle_us && seen.total->worst_us >= seen.encode->middle_us + 3000);
	if (app.takes_ms != nullptr) { // a coder that takes six pictures' time: what it does not get to is counted, and as its fault
		const auto before = Link::GetFigures().value_or(Link::Figures {}).dropped_in_all.uncoded;
		const auto from   = open();
		int64_t    missed = 0;
		*app.takes_ms     = 100;
		CHECK(shows([&](const Link::Figures& f) {
			seen   = f;
			missed = open() - from;
			return missed >= 60 && f.dropped.uncoded != 0 && f.encode && f.encode->middle_us >= 100000;
		}));
		const auto counted = static_cast<int64_t>(seen.dropped_in_all.uncoded - before);
		std::printf("a slow coder: %lld pictures did not come, %lld are counted as not coded\n", static_cast<long long>(missed), static_cast<long long>(counted));
		CHECK(IsNearlyAll(counted, missed) && seen.dropped_in_all.uncoded >= seen.dropped.uncoded);
		*app.takes_ms = 0;
	}
	// An app that shows ten in a second, of a title that makes more: no fault.
	const auto usual  = app.can.rate;
	const auto before = Link::GetFigures().value_or(Link::Figures {}).spare_in_all;
	const auto from   = open();
	app.can.rate      = 10000;
	app.session.Wish(app.can);
	CHECK(shows([&](const Link::Figures& f) { return open() - from >= 60 && f.spare != 0 && f.spare_in_all >= f.spare && f.spare > f.dropped.All(); }));
	app.can.rate = usual;
	app.session.Wish(app.can);
	title.still = true; // the picture that stands still goes out now and then, and none is missed
	CHECK(shows([&](const Link::Figures& f) { return f.shown <= 2 && f.dropped.All() == 0 && f.spare == 0 && f.longest_gap_us > 500000; }));
	// (by now the app has said what it left out itself, which it does once a second)
	const auto missed = open() - from, spare = static_cast<int64_t>(Link::GetFigures().value_or(Link::Figures {}).spare_in_all - before);
	std::printf("ten in a second: %lld pictures did not come, %lld are counted as more than it shows\n", static_cast<long long>(missed), static_cast<long long>(spare));
	CHECK(IsNearlyAll(spare, missed));
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return !Link::GetFigures(); }));
	Link::Stop();
	CHECK(!Link::GetFigures());
	title.End();
}

void ByACode(Gpu& gpu) {
	using May = Link::NewDevices::May;
	App                 app;
	KytyLink::DeviceKey own;
	KytyLink::Error     error;
	const auto          key = [] {
        SDL_Event e {};
        e.type    = SDL_EVENT_KEY_DOWN;
        e.key.key = SDLK_F10;
        return e;
	};
	KytyLink::AppPairing asks("Test app");
	KytyLink::Finder     finder;
	const int            alone = SettledThreads();
	CHECK(own.Make(error) && Link::LinkedDevices().empty());
	Link::Start(gpu.graphics);
	KytyLink::FinderSettings where;
	CHECK(KytyLink::ReadAddress(Link::Asked().tells_at.c_str(), where.only) && finder.Begin(where, error));
	CHECK(Within(COMES, [&] { return finder.Found().size() == 1; }));
	const auto found = finder.Found()[0];
	finder.End();
	std::array<char, 64> name {};
	(void)gethostname(name.data(), name.size() - 1);
	const auto at = found.at;
	CHECK(found.name == name && at.port == Link::Asked().port);

	// (The door hears of the switch a moment later, on a busy machine a long one: until then it may let one ask. After that nobody gets a code.)
	const auto refused = [&] {
		for (int i = 0; i < 10; i++) {
			asks.Ask(at, own);
			if (Within(1500, [&] { return asks.Status().problem == KytyLink::Problem::NotStarted; })) {
				asks.Ask(at, own);
				return Within(COMES, [&] { return asks.Status().problem == KytyLink::Problem::NotStarted; }) && Link::GetNewDevices().code.empty() && !GetSystemOverlayVisualState().active;
			}
		}
		return false;
	};
	const auto shown = [&] { // over the game, with the menu closed
		asks.Ask(at, own);
		return Within(COMES, [&] { return asks.Status().code_shown && Link::GetNewDevices().code.size() == 6; }) && GetSystemOverlayVisualState().active && !GameMenuOpen();
	};
	const auto let = [](bool on) {
		Link::LetAsk(on);
		const bool done = Within(COMES, [on] { return Link::GetNewDevices().may == (on ? May::Allowed : May::Blocked); });
		std::this_thread::sleep_for(std::chrono::milliseconds(250)); // until the door knows it
		return done;
	};
	// The app asks, and nobody has done anything here before.
	CHECK(shown() && Link::GetNewDevices().may == May::Allowed && Link::GetNewDevices().device == "Test app");
	auto wrong = Link::GetNewDevices().code;
	wrong[0]   = wrong[0] == '9' ? '0' : static_cast<char>(wrong[0] + 1);
	asks.Send(wrong);
	CHECK(Within(COMES, [&] { return asks.Status().wrong_codes == 1 && asks.Status().code_shown && !Link::GetNewDevices().code.empty(); }) && Link::LinkedDevices().empty());
	asks.Send(Link::GetNewDevices().code);
	CHECK(Within(COMES, [&] { return asks.Status().paired; }) && Within(COMES, [&] { return !GetSystemOverlayVisualState().active && Link::GetNewDevices().may == May::Allowed; }));

	Title title(gpu);
	title.Begin();
	const auto connect = [&] { app.session.Connect(at, {own, asks.Status().host}, app.can); };
	connect();
	CHECK(app.Until([&] { return FourColours(app); }));
	auto list = Link::LinkedDevices();
	CHECK(list.size() == 1 && list[0].name == "Test app" && list[0].connected && !list[0].id.empty());
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return !Link::LinkedDevices()[0].connected; }) && Link::LinkedDevices()[0].days == 0);
	Link::Stop(); // the next title knows it
	Link::Start(gpu.graphics);
	connect();
	CHECK(app.Until([&] { return FourColours(app); }) && Link::LinkedDevices()[0].connected);
	// When it may not start and close titles it has no say in who gets in: it does not see the code of a new one either.
	for (const bool may: {false, true}) {
		CHECK(Link::Overlay()->End().SeesCodes() == !may);
		const auto  said = "starts " + list[0].id + (may ? " allowed" : " blocked");
		std::string answer(4096, '\0');
		const int   asks_it = Link::Control::Call(Link::Asked().folder);
		CHECK(asks_it >= 0 && send(asks_it, said.data(), said.size(), 0) > 0 && recv(asks_it, answer.data(), answer.size(), 0) > 0);
		(void)close(asks_it);
		CHECK(Link::Overlay()->End().SeesCodes() == may);
	}
	Link::Unpair(list[0].id);
	CHECK(Link::LinkedDevices().empty()); // (at once)
	CHECK(Within(COMES, [&] { return app.session.Status().problem == KytyLink::Problem::Unpaired; }));
	connect();
	CHECK(Within(COMES, [&] { return app.session.Status().problem == KytyLink::Problem::OtherKey; }));

	// Blocked while its code is over the running game: that goes, and so it stays with the next title.
	CHECK(shown() && let(false));
	CHECK(Within(COMES, [] { return Link::GetNewDevices().code.empty() && !GetSystemOverlayVisualState().active; }));
	CHECK(refused());
	Link::Stop();
	Link::Start(gpu.graphics);
	CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }) && Link::GetNewDevices().may == May::Blocked && refused());

	// The button that opens the menu: with a code on the TV it is about that.
	CHECK(let(true) && shown() && ProcessGameMenuInput(key()) && GameMenuOpen());
	SDL_Event cross {};
	cross.type           = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
	cross.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
	cross.gbutton.down   = true;
	CHECK(ProcessGameMenuInput(cross) && !GameMenuOpen());
	CHECK(Within(COMES, [&] { return Link::GetNewDevices().code.empty(); }) && Within(COMES, [&] { return std::strcmp(asks.Status().note, "Turned away") == 0; }));

	// One with the secret is on the list while it is there, and cannot be unpaired.
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }) && Link::GetNewDevices().secret);
	list = Link::LinkedDevices();
	CHECK(list.size() == 1 && list[0].name == "Test app" && list[0].id.empty() && list[0].connected);
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return Link::LinkedDevices().empty(); }));
	Link::Stop();
	title.End();
	asks.Stop();
	CHECK(Within(COMES, [&] { return Threads() <= alone + 3; })); // (the app's own wait for its end)
}

// KytyLink's service, in this program: the door is there, and what an app wants of the library.
class Service final: public KytyLink::TitlesHere {
public:
	KytyLink::LinkService service;
	Link::Pairing         pairing {Link::Asked(), Link::Pairing::For::Service};

	uint64_t Revision() override { return 1; }
	bool     Titles(std::vector<KytyLink::TitleFacts>& titles) override {
        titles.clear();
        return true;
	}
	KytyLink::ArtLack    Art(const KytyLink::TitleId&, KytyLink::ArtKind, KytyLink::ArtSize, bool, bool, ArtCopy&) override { return KytyLink::ArtLack::NoArt; }
	KytyLink::RunAnswer  Start(const KytyLink::TitleId&, KytyLink::PlayOn, const KytyLink::TitleId&, KytyLink::LibraryText&) override { return KytyLink::RunAnswer::Failed; }
	std::optional<Ended> HasEnded(const KytyLink::TitleId&) override { return Ended {.why = KytyLink::RunEnd::NotStarted}; } // (which no title says of itself)
	void                 EndFromOutside(const KytyLink::TitleId&, int) override {}
	bool                 MayStart(const KytyLink::PublicKey& device) override { return pairing.MayStart(device); }
	void                 Log(const char*) override {}

	// In the order of the real one (link_service/service.cpp).
	void Begin() {
		KytyLink::ServiceSettings settings {.titles = this, .socket = std::filesystem::path(Link::Asked().folder) / "title"};
		std::string               why;
		KytyLink::Error           error;
		CHECK(Link::ReadSecret(Link::Asked(), settings.secret, why) && service.Begin(settings, error));
		CHECK(Within(COMES, [&] { // as soon as the title has let go of them
			return pairing.Begin("Kyty", why) && service.Listen({KytyLink::Address::Loopback(KytyLink::Family::V4, Link::Asked().port), {}}, &pairing.Library(), error);
		}));
	}
	void End(bool off) {
		service.End(off);
		pairing.End();
	}
};

// Closes the title over the library, as a device in another room does.
void CloseFromAfar(uint32_t run) {
	App                                          any;
	KytyLink::Line                               line;
	KytyLink::Error                              error;
	KytyLink::TcpSocket                          socket;
	std::array<uint8_t, KytyLink::MAX_CONTROL>   out {};
	const auto                                   say = [&](size_t size) { return line.Say(std::span<const uint8_t>(out).first(size)); };
	CHECK(socket.Connect(KytyLink::Address::Loopback(KytyLink::Family::V4, Link::Asked().port), NowUs() + 2000000, error) && line.Begin(std::move(socket), KytyLink::Introduction {any.secret}, NowUs() + 2000000, error));
	CHECK(say(KytyLink::WriteEnter({.instance = {7}}, out)) && say(KytyLink::WriteCloseAsk({.number = 1, .run = run}, out)));
	KytyLink::RunReply reply;
	CHECK(Within(COMES, [&] {
		std::span<const uint8_t> message;
		return line.Hear(NowUs() + 50000, message) == KytyLink::Line::Got::Message && KytyLink::ReadRunReply(message, reply);
	}));
	CHECK(reply.what == KytyLink::RunAnswer::Accepted);
	line.Finish({});
}

// The service comes, goes, comes back and is switched off, while an app sees the title and without one.
void AtTheService(Gpu& gpu) {
	using Kind      = Vr::LinkStatus::Kind;
	using May       = Link::NewDevices::May;
	const int alone = SettledThreads();
	App       app;
	Title     title(gpu);
	Link::Start(gpu.graphics);
	title.Small();
	title.Begin();
	app.Connect(); // by the title's own door
	CHECK(app.Until([&] { return FourColours(app); }));
	{
		Service service;
		service.Begin(); // the title has let go of the port and the files, and the app sees nothing of it
		CHECK(app.Until([&] { return service.service.Status().now.takes_app && FourColours(app); }) && app.IsConnected() && Link::Status().kind == Kind::Connected);
		CHECK(app.session.Status().connection == 1);
		CHECK(Within(COMES, [&] { return Link::LinkedDevices().size() == 1 && Link::LinkedDevices()[0].name == "Test app" && Link::GetNewDevices().may == May::Allowed; }));
		app.session.Disconnect();
		CHECK(Within(COMES, [] { return Link::Status().kind == Kind::Ready; }));
		app.Connect(); // by the service's: handed on
		CHECK(app.Until([&] { return FourColours(app); }) && Link::Status().kind == Kind::Connected);
		CHECK(service.service.Status().now.second == KytyLink::PlaceTwo::Free); // (Taken: TheChosenPlayer has the pads for it)
		Link::LetAsk(false);
		CHECK(Within(COMES, [&] { return service.pairing.New().may == May::Blocked && Link::GetNewDevices().may == May::Blocked; }));
		Link::LetAsk(true);
		CHECK(Within(COMES, [&] { return service.pairing.New().may == May::Allowed; }));

		service.End(false); // gone for a moment: the pictures go on
		CHECK(Within(COMES, [] { return Link::GetNewDevices().may == May::Allowed; }));
		uint64_t frames = 0;
		for (const auto end = NowUs() + 2000000; NowUs() < end;) {
			CHECK(app.Next());
			frames++;
		}
		CHECK(frames > 20);
		service.Begin();
		CHECK(app.Until([&] { return service.service.Status().now.takes_app; }) && app.IsConnected());
	}
	app.session.Disconnect();
	Link::Stop();
	title.End();
	CHECK(Within(COMES, [&] { return Threads() <= alone + 3; }));
}

// It is gone and does not come back: after ten seconds (the library's) the title has its own door again, and the app is still there.
void TheServiceStaysAway(Gpu& gpu) {
	using Kind      = Vr::LinkStatus::Kind;
	const int alone = SettledThreads();
	App       app;
	Title     title(gpu);
	Service   service;
	service.Begin();
	Link::Start(gpu.graphics);
	title.Small();
	title.Begin();
	app.Connect();
	CHECK(app.Until([&] { return service.service.Status().now.takes_app && FourColours(app); }));
	service.End(false);
	CHECK(app.Until([&] {
		const int there = Link::Control::Call(Link::Asked().folder); // whoever has the files answers there
		(void)close(there);
		return there >= 0;
	}));
	CHECK(app.IsConnected() && FourColours(app));
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return Link::Status().kind == Kind::Ready; }));
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }));
	app.session.Disconnect();
	// And there it is after all: the title gives the door and the files back.
	service.Begin();
	CHECK(Within(COMES, [&] { return service.service.Status().now.takes_app; }));
	Link::Stop();
	service.End(false);
	title.End();
	CHECK(Within(COMES, [&] { return Threads() <= alone + 3; }));
}

// Closed from afar: the TV says so, and then the title gets what the menu's Exit game gives it. And the service is switched off while an app is there.
void ClosedFromAfar(Gpu& gpu) {
	using Kind      = Vr::LinkStatus::Kind;
	const int alone = SettledThreads();
	App       app;
	Title     title(gpu);
	title.Small();
	title.Begin();
	Service service;
	service.Begin();
	Link::Start(gpu.graphics);
	CHECK(Within(COMES, [&] { return service.service.Status().now.takes_app; }) && service.service.Status().now.step == KytyLink::RunStep::Loading);
	Vr::g_title_draws = true;
	CHECK(Within(COMES, [&] { return service.service.Status().now.step == KytyLink::RunStep::Running; }));
	CHECK(SDL_InitSubSystem(SDL_INIT_EVENTS));
	const auto quits = [] {
		bool quit = false;
		for (SDL_Event e; SDL_PollEvent(&e);) {
			quit = quit || e.type == SDL_EVENT_QUIT;
		}
		return quit;
	};
	(void)quits();
	const auto asked = NowUs();
	CloseFromAfar(service.service.Status().now.run);
	CHECK(Within(COMES, [&] { return service.service.Status().now.step == KytyLink::RunStep::Closing; }) && Within(COMES, [] { return GetSystemOverlayVisualState().active; }));
	CHECK(Within(COMES, quits) && NowUs() - asked > 1500000);
	Link::Stop();
	CHECK(Within(COMES, [&] { return service.service.Status().now.step == KytyLink::RunStep::Nothing; }) && service.service.Status().now.last->why == KytyLink::RunEnd::Asked);
	Vr::g_title_draws = false;

	// How it ends is what the service hears, and only its player's own end is a quit.
	for (const auto& [how, why]: {std::pair {Link::Ends::Quit, KytyLink::RunEnd::Quit}, {Link::Ends::Outside, KytyLink::RunEnd::Stopped}, {Link::Ends::Failed, KytyLink::RunEnd::Crashed}, {Link::Ends::NotKnown, KytyLink::RunEnd::Unknown}}) {
		Link::Start(gpu.graphics);
		CHECK(Within(COMES, [&] { return service.service.Status().now.takes_app; }));
		const uint32_t run = service.service.Status().now.run;
		CHECK(Link::StopWithin(COMES, how) && Within(COMES, [&] { return service.service.Status().now.step == KytyLink::RunStep::Nothing; }));
		const auto last = service.service.Status().now.last;
		CHECK(last && last->run == run && last->why == why);
	}

	// Switched off while an app is there.
	Link::Start(gpu.graphics);
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }));
	service.End(true);
	CHECK(Within(COMES, [&] { return !app.IsConnected(); }) && Within(COMES, [] { return Link::Status().kind == Kind::NotRunning && Link::Status().text == "Switched off"; }));
	Link::Stop();
	title.End();
	SDL_QuitSubSystem(SDL_INIT_EVENTS);
	CHECK(Within(COMES, [&] { return Threads() <= alone + 3; }));
}

// There is no memory for the pictures that an app wants, much smaller ones than the title's: it gets still smaller ones, or it goes.
void NoRoom(Gpu& gpu) {
	App app;
	if (app.room == nullptr) {
		return; // (PyroWave's own has room)
	}
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.Small();
	title.Begin();
	*app.room = 150 * 150;
	app.can   = {.width = 320, .height = 180};
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }) && app.facts.flat_width >= 120 && app.facts.flat_width <= 180);
	CHECK(app.IsConnected());
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
	*app.room         = UINT64_MAX; // that one got its pictures, so the next one does not wait as after one that was sent away
	const auto before = NowUs();
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }) && NowUs() - before < 3500000);
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
	*app.room = 0;
	app.Connect();
	CHECK(Within(COMES, [&] { return app.session.Status().problem != KytyLink::Problem::None; }));
	CHECK(Within(COMES, [&] { return !Link::TakesScreen() && !Link::AsksForScreen(); }) && app.session.Status().problem == KytyLink::Problem::NoMemory);
	app.session.Disconnect();
	*app.room = UINT64_MAX;
	Link::Stop();
	title.End();
}

bool IsFull(const App& app, bool full, bool hdr = false) { // (what a picture says and what was coded are looked at with each one that is unpacked)
	return KytyLink::IsFullColour(app.facts.codec) == full && (hdr ? FourInPq(app) : FourColours(app)) && app.facts.flat_width == 960 && app.facts.flat_height == 540;
}

// What is to come in full colour, done over when it does not. That is a way round a fault of the library (G513) and goes when that is mended: it takes an app whose own thread is late, as
// here beside others that want the processors, for a slow network, and does not try again for a minute; asked anew it tries at once. Only MOST times in a case: with a fault that keeps full
// colour away each second time, or at one place always, the case fails. How often it was, and each time that the library calls the network slow, with what it says of that second, stands in
// the log in any case. (How many pictures waited, by which it judges, it does not say.)
class FullColour {
public:
	static constexpr int MOST = 2;

	bool Comes(const std::function<bool(bool again)>& step) {
		for (bool again = false;; again = true) {
			std::atomic_bool over {false};
			m_asks++;
			std::thread watch([&, from = NowUs()] {
				bool slow = Link::GetFigures().value_or(Link::Figures {}).slow_for_full; // (still that of the ask before)
				for (; !over; std::this_thread::sleep_for(std::chrono::milliseconds(20))) {
					const auto f = Link::GetFigures().value_or(Link::Figures {});
					if (f.slow_for_full && !slow) {
						const auto way = f.network.value_or(Link::Times {});
						m_slow++;
						std::printf("full colour: the network is called slow %.1f s after ask %d: %s; quality %u %%, on the way %.1f ms, %.1f at worst, left out %llu, lost %llu\n",
						            static_cast<double>(NowUs() - from) / 1000000.0, m_asks, f.reason.data(), f.quality, way.middle_us / 1000.0, way.worst_us / 1000.0,
						            static_cast<unsigned long long>(f.dropped.left_out), static_cast<unsigned long long>(f.dropped.lost));
					}
					slow = f.slow_for_full;
				}
			});
			const bool comes = step(again);
			over             = true;
			watch.join();
			if (comes) {
				return true;
			}
			std::printf("full colour: not there after ask %d\n", m_asks);
			if (++m_not_there > MOST) {
				Say();
				return false;
			}
		}
	}
	void Say() const { std::printf("full colour: called slow %d times in %d asks, and %d times not there (%d are allowed)\n", m_slow, m_asks, m_not_there, MOST); }

private:
	int m_asks = 0, m_slow = 0, m_not_there = 0;
};

// Colour at every pixel, for an app that asks for it: SDR and HDR, and at any time. Without memory for it 4:2:0, at the size that was asked for.
void InFullColour(Gpu& gpu) {
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.width  = 960; // (smaller ones the stand-in makes so few bytes of that the library learns nothing about the network by them)
	title.height = 540;
	title.Begin();
	App app;
	app.Connect();
	const auto is = [&](bool full, bool hdr = false) { return IsFull(app, full, hdr); };
	CHECK(app.Until([&] { return is(false); }) && app.session.Status().agreed.codec == KytyLink::Codec::PyroWave1);
	FullColour colour;
	const auto full = [&](bool again, bool hdr) {
		if (again) {
			app.session.Wish({.hdr = hdr});
			CHECK(app.Until([&] { return is(false, hdr); }));
		}
		app.session.Wish({.hdr = hdr, .full_colour = true});
		return app.Until([&] { return is(true, hdr); }, 5000);
	};
	for (int i = 0; i < 3; i++) {
		CHECK(colour.Comes([&](bool again) { return full(again, false); }) && app.session.Status().agreed.codec == KytyLink::Codec::PyroWave1Full);
		CHECK(app.session.Status().agreed.picture_bytes == 960 * 540 / 8 * 3 / 2);
		app.session.Wish({});
		CHECK(app.Until([&] { return is(false); }));
	}
	// In HDR, and when the title goes to SDR from there it stays in full colour without a picture in 4:2:0, and without being asked anew: else all of this is done over.
	CHECK(colour.Comes([&](bool again) {
		title.hdr = true;
		if (!full(again, true)) {
			return false;
		}
		CHECK(app.session.Status().agreed.picture_bytes == 960 * 540 / 8 * 5 / 4 * 3 / 2);
		for (int i = 0; i < 30; i++) {
			CHECK(app.Next());
			if (!is(true, true)) {
				return false;
			}
		}
		title.hdr = false;
		bool half = false;
		return app.Until([&] {
			half = half || !KytyLink::IsFullColour(app.facts.codec);
			return half || is(true);
		}, 5000) && !half;
	}));
	CHECK(app.IsConnected());
	app.can.full_colour = true;
	const auto anew = [&](bool) {
		app.Connect();
		return app.Until([&] { return is(true); }, 5000);
	};
	CHECK(colour.Comes(anew));
	colour.Say();
	app.session.Disconnect();
	Link::Stop();
	title.End();
}

// There is no memory for it, and then PyroWave cannot do it.
void NoFullColour(Gpu& gpu) {
	App app;
	if (app.room == nullptr) {
		return; // (PyroWave's own can)
	}
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.width  = 960; // (smaller ones the stand-in makes so few bytes of that the library learns nothing about the network by them)
	title.height = 540;
	title.Begin();
	app.Connect();
	FullColour colour;
	const auto is = [&](bool full) { return IsFull(app, full); };
	CHECK(app.Until([&] { return is(false); }));
	*app.room = 960 * 540; // enough for 4:2:0
	app.session.Wish({.full_colour = true});
	for (const auto until = NowUs() + 3000000; NowUs() < until;) { // (after a second or so it is agreed on, tried and taken back)
		CHECK(app.Next() && is(false));
	}
	CHECK(app.IsConnected() && app.session.Status().agreed.codec == KytyLink::Codec::PyroWave1);
	*app.room = UINT64_MAX; // the next connection tries again; and there PyroWave cannot do it only when the first picture comes
	*app.fails_full     = true;
	app.can.full_colour = true;
	CHECK(colour.Comes([&](bool) {
		app.Connect();
		return Within(5000, [&] { return app.session.Status().agreed.codec == KytyLink::Codec::PyroWave1Full; });
	}));
	CHECK(Within(COMES, [&] { return app.session.Status().agreed.codec == KytyLink::Codec::PyroWave1; }) && app.Until([&] { return is(false); }));
	// It could again from here on, and stays as it is. Only when the coder for 4:4:4 is gone: pictures that were drawn for it before the two agreed anew still go to it, and may come
	// (feed.h: what was right before stays so, for what is on its way). The one in 4:2:0 above may be from before all that.
	CHECK(Within(COMES, [&] { return *app.full_coders == 0; }));
	*app.fails_full = false;
	CHECK(app.Next() && is(false) && app.IsConnected());
	CHECK(colour.Comes([&](bool) {
		app.Connect();
		return app.Until([&] { return is(true); }, 5000);
	}));
	colour.Say();
	app.session.Disconnect();
	Link::Stop();
	title.End();
}

// PyroWave takes no image: that is not said to be the memory, no descriptor is left open, and none is closed that is another's by now.
void TakesNone(Gpu& gpu) {
	App app;
	if (app.refuses == nullptr) {
		return;
	}
	const auto files = [] { return std::distance(std::filesystem::directory_iterator("/proc/self/fd"), std::filesystem::directory_iterator()); };
	Link::Coder               coder(gpu.graphics);
	VulkanImage               images[Link::Coder::SLOTS];
	const Link::Coder::Images all {&images[0], &images[1], &images[2], &images[3]};
	std::string               why;
	*app.refuses = 1;
	CHECK(coder.Make(256, 256, false, false, false, all, why) == Link::Coder::Made::Cannot); // (its device is there from now on)
	const auto before = files();
	for (int i = 0; i < 4; i++) {
		*app.refuses = 1;
		why.clear();
		CHECK(coder.Make(256, 256, false, false, false, all, why) == Link::Coder::Made::Cannot && why == "No pictures" && files() == before);
		*app.refuses = 2;
		CHECK(coder.Make(256, 256, false, false, false, all, why) == Link::Coder::Made::Cannot);
		CHECK(fcntl(*app.opened, F_GETFD) >= 0 && files() == before + 1);
		::close(*app.opened);
	}
	*app.refuses = 0;
	CHECK(coder.Make(256, 256, false, false, false, all, why) == Link::Coder::Made::Yes);
	coder.Close(all);
}

// What the effects of the Picture tab hold on the GPU, by the formats that only they have here; and there may be no memory for it.
std::atomic_int            g_effect_views {0};
std::atomic_bool           g_no_effect_views {false};
PFN_vkCreateImageView      g_create_view  = nullptr;
PFN_vkDestroyImageView     g_destroy_view = nullptr;
std::mutex                 g_views_mutex;
std::vector<VkImageView>   g_views;
VKAPI_ATTR VkResult VKAPI_CALL CreateView(VkDevice device, const VkImageViewCreateInfo* info, const VkAllocationCallbacks* with, VkImageView* view) {
	const bool effects = info->format == VK_FORMAT_R16G16B16A16_SFLOAT || info->format == VK_FORMAT_R16G16B16A16_UNORM;
	if (effects && g_no_effect_views) {
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}
	const VkResult result = g_create_view(device, info, with, view);
	if (effects && result == VK_SUCCESS) {
		std::lock_guard lock(g_views_mutex);
		g_views.push_back(*view);
		g_effect_views++;
	}
	return result;
}
VKAPI_ATTR void VKAPI_CALL DestroyView(VkDevice device, VkImageView view, const VkAllocationCallbacks* with) {
	{
		std::lock_guard lock(g_views_mutex);
		g_effect_views -= static_cast<int>(std::erase(g_views, view));
	}
	g_destroy_view(device, view, with);
}

// The Picture tab's effects are in the app's picture, too, and go with the app. Without memory for them it gets the picture as it is, and the title goes on.
void Effects(Gpu& gpu) {
	using PostFx::Value;
	auto& d        = VULKAN_HPP_DEFAULT_DISPATCHER;
	g_create_view  = std::exchange(d.vkCreateImageView, CreateView);
	g_destroy_view = std::exchange(d.vkDestroyImageView, DestroyView);
	PostFx::Set(Value::Deband, 2);
	PostFx::Set(Value::Sharpen, 50);
	PostFx::Set(Value::Saturation, 0);
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.Small();
	title.Begin();
	App        app;
	const auto grey = [&] {
		const auto red = app.At(0);
		return std::abs(red[0] - red[1]) < 0.05f && std::abs(red[1] - red[2]) < 0.05f && red[0] > 0.2f;
	};
	for (const bool memory: {true, false, true}) {
		g_no_effect_views = !memory;
		app.Connect();
		CHECK(app.Until([&] { return memory ? grey() : FourColours(app); }));
		CHECK((g_effect_views > 0) == memory);
		app.session.Disconnect();
		CHECK(Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }) && Within(COMES, [] { return g_effect_views == 0; }));
	}
	Link::Stop();
	title.End();
	PostFx::Reset();
	d.vkCreateImageView  = g_create_view;
	d.vkDestroyImageView = g_destroy_view;
}

void InTheHeadset(Gpu& gpu) {
	Config::SetVrEnabled(true);
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.Begin();
	App app;
	app.session.HasHeadset(true);
	app.can = {.two_eyes = true};
	app.Connect();
	CHECK(app.Until([&] { return app.facts.flat_width == 1920 && FourColours(app); })); // before VR: the TV's picture, hung in the room
	CHECK(Vr::HeadsetThere() && Vr::HeadsetNow() == Vr::HeadsetState::NotWorn && Vr::HeadsetVibrates() && Vr::HeadsetSpreadsOut() && Vr::HeadsetName() == "Test app");

	KytyLink::HeadsetState state {.number = 41, .worn = true, .head = KytyLink::Pose {.position = {0.1f, 0.2f, 0.3f}}, .gaze = std::array {0.0f, 0.6f, -0.8f},
	                              .lenses = KytyLink::Lenses {1.2f, 0.9f, 1.0f, 1.1f, 0.032f}};
	state.hands[0] = state.hands[1] = KytyLink::Pose {};
	KytyLink::PadDescription about {.pad = 3, .can = KytyLink::PAD_HAPTICS};
	std::strcpy(about.profile.data(), "/interaction_profiles/oculus/touch_controller");
	app.session.Pads().Describe(about);
	KytyLink::PadState pad;
	pad.Set(KytyLink::PadButton::East, true);
	const auto say = [&] {
		state.number++;
		app.session.Headset(state);
		app.session.Pads().State(3, pad);
	};
	say();
	CHECK(Within(COMES, [&] { return Vr::HeadsetNow() == Vr::HeadsetState::Worn && Vr::ReadController(0).connected && Vr::ReadController(1).connected; }));
	CHECK(Vr::ReadController(1).buttons == 0); // it was held before anybody saw it
	pad.Set(KytyLink::PadButton::East, false);
	say();
	CHECK(Within(COMES, [&] { return Vr::ReadHead().state == state.number; }));
	pad.Set(KytyLink::PadButton::East, true);
	say();
	CHECK(Within(COMES, [&] { return Vr::ReadController(1).secondary; }));
	const auto head = Vr::ReadHead();
	CHECK(head.pose.valid && head.pose.position[1] == 0.2f && std::abs(head.optics.out - 1.2f) < 1e-4f && std::abs(Vr::ReadGaze().direction[1] - 0.6f) < 1e-4f);

	// Both eyes, squeezed, with the head they were drawn for.
	auto tables = std::make_shared<Hmd2::SpreadTables>();
	for (size_t eye = 0; eye < 2; eye++) {
		for (int i = 0; i < 1000; i++) {
			tables->columns[eye].push_back(static_cast<float>(i) / 1000.0f);
		}
		tables->rows[eye].assign(900, eye == 0 ? 0.25f : 1.0f);
	}
	title.tables = tables;
	title.width  = 960;
	title.height = 1000;
	title.eyes   = true;
	std::atomic_bool talks {true};
	std::thread      talker([&] { // as the headset shows its pictures
        while (talks) {
            say();
            std::this_thread::sleep_for(std::chrono::milliseconds(11));
        }
	});
	CHECK(app.Until([&] { return app.facts.eye_width == 960 && app.facts.eye_height == 1000 && FourColours(app); }));
	CHECK(app.facts.columns == 1000 && app.facts.rows == 900 && app.tables.size() == 3800 && app.tables[500] == 32768 && app.tables[1000] == 16384 && app.tables[2900] == 65535);
	CHECK(app.facts.head && app.facts.head->position[1] == 0.2f && app.facts.headset_state > 41 && app.facts.lenses && std::abs(app.facts.lenses->in - 0.9f) < 1e-4f);
	CHECK(!Link::TakesScreen()); // the TV's picture is nobody's concern now
	for (int i = 0; i < 30; i++) {
		CHECK(app.Next() && app.facts.eye_width == 960); // none of them
	}
	Link::Figures vr; // the headset's own pictures, and how old the head was in the title's
	CHECK(Within(COMES, [&] {
		if (const auto* p = app.session.Player().TakePicture(NowUs(), NowUs() + 11000); p != nullptr) {
			app.session.Player().Shown(p->number, NowUs());
		}
		vr = Link::GetFigures().value_or(Link::Figures {});
		return vr.headset && vr.headset->pose && vr.headset->per_second > 30;
	}));
	CHECK(vr.headset->per_second < 100 && vr.headset->pose->middle_us > 1000 && vr.headset->pose->middle_us < 1000000 && vr.width == 1920 && vr.height == 1000);
	title.flat_eyes = true; // a menu of the title's in the headset: one picture for both
	CHECK(app.Until([&] { return app.facts.flat_width == 960 && app.facts.flat_height == 1000 && app.facts.columns == 0; }));
	title.flat_eyes = false;
	CHECK(app.Until([&] { return app.facts.eye_width == 960; }));

	// A title that draws its eyes with 10 bits a colour: the app gets four greys apart of which 8 bits would make two. A coder that cannot do it goes on with 8.
	const auto greys = [&] {
		bool all = app.facts.bits == 10 && app.facts.colour == KytyLink::Colour::Sdr709 && app.facts.eye_width == 960;
		for (int i = 0; i < 4; i++) {
			all = all && Near(app.At(i), Grey((101 + i) / 1023.0), 0.4f / 1023.0f);
		}
		return all;
	};
	// But for an app that has not said that it can take them, which gets 8, and for a screen.
	const auto dark = [&] { return app.facts.eye_width == 960 && std::abs(app.At(0)[1] - 25 / 255.0f) < 1e-3f && std::abs(app.At(3)[1] - 26 / 255.0f) < 1e-3f; };
	const int  made = app.encoders != nullptr ? app.encoders->load() : 0;
	title.fine_eyes = true;
	CHECK(app.Until(dark));
	for (int i = 0; i < 30; i++) {
		CHECK(app.Next() && app.facts.bits == 8 && dark());
	}
	CHECK(app.encoders == nullptr || *app.encoders == made);
	app.can.fine = true;
	app.session.Wish(app.can);
	CHECK(app.Until(greys));
	title.flat_eyes = true;
	CHECK(app.Until([&] { return app.facts.flat_width == 960 && app.facts.bits == 10; }));
	title.flat_eyes = false;
	CHECK(app.Until(greys));
	// It goes and comes again, with 10 bits and with 8: a coder is made for what is agreed on first, a screen's picture, and one for the eyes. 10 bits cost no third one.
	for (const bool fine: {true, false}) {
		title.fine_eyes = fine;
		CHECK(app.Until([&] { return fine ? greys() : app.facts.eye_width == 960 && app.facts.bits == 8 && FourColours(app); }));
		if (app.encoders == nullptr) {
			continue;
		}
		app.session.Disconnect();
		CHECK(Within(5000, [&] { return !app.IsConnected() && !Vr::HeadsetThere(); }));
		const int before = *app.encoders;
		app.Connect();
		CHECK(app.Until([&] { return fine ? greys() : app.facts.eye_width == 960 && app.facts.bits == 8 && FourColours(app); }));
		std::printf("%d coders made for a connection of a title with %d bits\n", *app.encoders - before, fine ? 10 : 8);
		CHECK(*app.encoders - before == 2);
		app.session.Pads().Describe(about); // (an app tells it with each connection)
	}
	if (app.fails_fine != nullptr) {
		*app.fails_fine = true;
		title.fine_eyes = true;
		CHECK(app.Until([&] { return app.facts.bits == 8 && std::abs(app.At(0)[1] - 25 / 255.0f) < 1e-3f; }) && app.IsConnected());
		*app.fails_fine = false;
		title.fine_eyes = false;
		CHECK(app.Until([&] { return FourColours(app); }));
		// PyroWave takes no image with 10 bits from the start: the app gets 8, and is not sent away.
		app.session.Disconnect();
		CHECK(Within(5000, [&] { return !app.IsConnected() && !Vr::HeadsetThere(); }));
		*app.refuses    = 3;
		title.fine_eyes = true;
		app.Connect();
		CHECK(app.Until([&] { return app.facts.bits == 8 && app.facts.eye_width == 960 && std::abs(app.At(0)[1] - 25 / 255.0f) < 1e-3f; }) && app.IsConnected());
		app.session.Pads().Describe(about);
		*app.refuses    = 0;
		title.fine_eyes = false;
		CHECK(app.Until([&] { return FourColours(app); }));
	}

	// The controllers shake, and stop with the headset taken off.
	Vr::VibrateSound({0.5f, 160.0f}, {0.25f, 80.0f});
	KytyLink::PadEffects effects;
	CHECK(Within(COMES, [&] {
		Vr::VibrateSound({0.5f, 160.0f}, {0.25f, 80.0f});
		return app.session.Pads().TakeEffects(3, effects) && effects.haptics[0].strength == 0.5f && effects.haptics[0].hz == 160.0f && effects.haptics[1].strength == 0.25f;
	}));
	CHECK(Within(COMES, [&] { return app.session.Pads().TakeEffects(3, effects) && effects.haptics[0].strength == 0.0f; }));

	const uint32_t before = Vr::Recentred();
	app.session.Recentre();
	CHECK(Within(COMES, [&] { return Vr::Recentred() == before + 1; }));
	// And the title's player asks the app for it.
	CHECK(!app.session.TakeWantsRecentre() && Within(COMES, [] { return Vr::AskToRecentre(); }));
	CHECK(Within(COMES, [&] { return app.session.TakeWantsRecentre(); }) && !app.session.TakeWantsRecentre() && Vr::Recentred() == before + 1);

	// The headset is switched off in the menu, then on.
	Vr::SwitchHeadset(false);
	CHECK(app.Until([&] { return app.facts.flat_width == 960; }) && Vr::HeadsetNow() == Vr::HeadsetState::Absent);
	Vr::SwitchHeadset(true);
	CHECK(app.Until([&] { return app.facts.eye_width == 960; }));

	// The title leaves VR.
	title.eyes = false;
	Vr::HeadsetShowsNothing();
	CHECK(app.Until([&] { return app.facts.flat_width == 960 && app.facts.eye_width == 0; }));
	title.eyes = true;
	CHECK(app.Until([&] { return app.facts.eye_width == 960; }));

	// The headset sleeps, and nothing comes from it any more.
	talks = false;
	talker.join();
	CHECK(Within(COMES, [&] { return Vr::HeadsetNow() == Vr::HeadsetState::NotWorn && !Vr::ReadController(1).connected; }));
	app.session.Disconnect();
	CHECK(Within(COMES, [&] { return !Vr::HeadsetThere() && Vr::HeadsetNow() == Vr::HeadsetState::Absent && Vr::HeadsetName().empty(); }));
	// The title goes on in VR while nobody is there, and ends.
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	Link::Stop();
	title.End();
	Config::SetVrEnabled(false);
}

// The window's part (window/window.cpp): SDL's events, first to Kyty's menu.
int  g_quits       = 0; // so often was the title to end
int  g_dialog_took = 0; // presses that a dialog of the title's got
void PumpAxis(int id, SDL_GamepadAxis a, Sint16 value) {
	if (a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
		HostInputPadTrigger(id, a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER, Controller::controller_get_trigger(value));
	} else {
		Controller::SetAxis(id, static_cast<Controller::Axis>(a), Controller::controller_get_axis(SDL_JOYSTICK_AXIS_MIN, SDL_JOYSTICK_AXIS_MAX, value));
	}
}
void Pump() {
	for (SDL_Event e; SDL_PollEvent(&e);) {
		const bool took = ProcessGameMenuInput(e);
		if (const int sync = TakeGameMenuPadSync(); sync == 1) { // (SyncPadsForMenu)
			Controller::ResetInputState();
		} else if (sync != 0) {
			int             n   = 0;
			SDL_JoystickID* ids = SDL_GetGamepads(&n);
			for (int i = 0; i < n; i++) {
				for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; a++) {
					if (auto* pad = SDL_GetGamepadFromID(ids[i]); pad != nullptr) {
						PumpAxis(static_cast<int>(ids[i]), static_cast<SDL_GamepadAxis>(a), SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(a)));
					}
				}
			}
			SDL_free(ids);
		}
		if (took) {
			continue;
		}
		if (ProcessSystemOverlayInput(e)) {
			g_dialog_took += e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? 1 : 0;
			continue;
		}
		switch (e.type) {
			case SDL_EVENT_QUIT: g_quits++; break;
			case SDL_EVENT_GAMEPAD_ADDED:
				if (SDL_OpenGamepad(e.gdevice.which) != nullptr) {
					Controller::Connect(static_cast<int>(e.gdevice.which));
				}
				break;
			case SDL_EVENT_GAMEPAD_REMOVED:
				HostInputDisconnectGamepad(static_cast<int>(e.gdevice.which));
				Controller::Disconnect(static_cast<int>(e.gdevice.which));
				SDL_CloseGamepad(SDL_GetGamepadFromID(e.gdevice.which));
				break;
			case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
			case SDL_EVENT_GAMEPAD_BUTTON_UP: HostInputPadButton(static_cast<int>(e.gbutton.which), e.gbutton.button, e.gbutton.down); break;
			case SDL_EVENT_GAMEPAD_AXIS_MOTION: PumpAxis(static_cast<int>(e.gaxis.which), static_cast<SDL_GamepadAxis>(e.gaxis.axis), e.gaxis.value); break;
			case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
			case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
			case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
				Controller::SetGamepadTouchPad(static_cast<int>(e.gtouchpad.which), 1, e.gtouchpad.touchpad, e.gtouchpad.finger, e.type != SDL_EVENT_GAMEPAD_TOUCHPAD_UP, e.gtouchpad.x, e.gtouchpad.y);
				break;
			case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
				Controller::SetSensor(static_cast<int>(e.gsensor.which), e.gsensor.sensor == SDL_SENSOR_ACCEL ? Controller::Sensor::Accel : Controller::Sensor::Gyro, e.gsensor.data,
				                      e.gsensor.sensor_timestamp / 1000);
				break;
			default: break;
		}
	}
}

Controller::PadData Pad(int handle) {
	Controller::PadData data {};
	CHECK(Controller::PadReadState(handle, &data) == 0);
	return data;
}

// The app's pads as a title has them, with the real controllers' part of Kyty and its menu, and no title.
void ThePads(Gpu& gpu) {
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	CHECK(SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_AUDIO));
	setenv("KYTY_PAD_PROFILES", (std::filesystem::temp_directory_path() / ("link-host-pads-" + std::to_string(getpid()))).c_str(), 1);
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	options.vr_enabled       = true;
	options.keyboard_player  = 2; // (else player 1 is connected without a pad)
	Config::Load(options);
	Controller::Initialize();
	const int user = Config::GetUserId();
	CHECK(Controller::PadInit() == 0 && Controller::PadOpen(user, 0, 0, nullptr) == 1);
	const auto until = [](const std::function<bool()>& is, int ms = COMES) {
		return Within(ms, [&] {
			Pump();
			return is();
		});
	};
	Link::Start(gpu.graphics);
	App   app;
	auto& pads = app.session.Pads();
	app.Connect();
	CHECK(until([&] { return app.IsConnected(); }) && !Pad(1).connected);

	using namespace KytyLink;
	PadDescription sense {.pad = 0, .maker = 0x054c, .product = 0x0ce6, .type = SDL_GAMEPAD_TYPE_PS5,
	                      .can = PAD_TOUCHPAD | PAD_GYRO | PAD_TRIGGER_EFFECTS | PAD_HAPTICS | PAD_LIGHT_BAR | PAD_BATTERY | PAD_MOTORS | PAD_WAVEFORM | PAD_SPEAKER};
	std::strcpy(sense.name.data(), "DualSense");
	PadDescription xbox {.pad = 1, .maker = 0x045e, .product = 0x0b12, .type = SDL_GAMEPAD_TYPE_XBOXONE, .can = PAD_HAPTICS | PAD_MOTORS};
	std::strcpy(xbox.name.data(), "Xbox pad");
	PadState first, second;
	// The press with which a pad comes, over before Kyty has looked: Kyty's menu opens by it, and the next one closes it.
	pads.Describe(sense);
	const auto tap = [&](PadButton button) {
		first.Set(button, true);
		pads.State(0, first);
		first.Set(button, false);
		pads.State(0, first);
	};
	tap(PadButton::Guide);
	CHECK(until([] { return GameMenuOpen(); }) && !until([] { return !GameMenuOpen(); }, 300));
	tap(PadButton::Guide);
	CHECK(until([] { return !GameMenuOpen(); }));
	pads.Describe(xbox);
	first.battery = PadState::Battery {.percent = 55};
	pads.State(0, first);
	pads.State(1, second);
	Controller::PadEntry list[8];
	CHECK(until([&] { return Controller::PadList(list, 8) == 2 && Pad(1).connected && list[0].battery + list[1].battery == 54; }));
	const auto& his = std::strcmp(list[0].name, "DualSense") == 0 ? list[0] : list[1];
	const auto& her = &his == &list[0] ? list[1] : list[0];
	const int   ds = his.id, xb = her.id;
	CHECK(his.way == Controller::PadEntry::Way::App && std::strcmp(her.name, "Xbox pad") == 0 && Controller::PadProfiles::PadKind(ds) == "dualsense" && Controller::PadProfiles::PadKind(xb) == "xbox");
	// Whichever is pressed first is player 1; the other one joins.
	first.Set(PadButton::South, true);
	pads.State(0, first);
	CHECK(until([&] { return Pad(1).buttons == Controller::PAD_BUTTON_CROSS && Controller::PadPlayer(ds) == 0; }));
	CHECK(Controller::ActiveControllerHasPadSpeakerPort() && Controller::ActiveControllerHasVibrationPort());
	// How long a press takes to the title: only while the overlay asks for it.
	const auto pressed = [&](bool down) {
		first.Set(PadButton::South, down);
		pads.State(0, first);
		CHECK(until([&] { return (Pad(1).buttons == Controller::PAD_BUTTON_CROSS) == down; }));
	};
	CHECK(!until([] { return Link::GetFigures()->input.has_value(); }, 1500));
	Common::DebugCounters::SetEnabled(true);
	pressed(false);
	pressed(true);
	CHECK(until([] { return Link::GetFigures()->input.has_value(); }));
	std::printf("LinkHostTests: a press is with the title after %.1f ms, %.1f at worst\n", Link::GetFigures()->input->middle_us / 1000.0, Link::GetFigures()->input->worst_us / 1000.0);
	CHECK(Link::GetFigures()->input->worst_us < 200000);
	Common::DebugCounters::SetEnabled(false);
	const int player3 = Config::GetPlayerUserId(2);
	CHECK(Controller::PadJoin(xb, 2) && Controller::PadOpen(player3, 0, 0, nullptr) == 3);
	first.Set(PadButton::South, false);
	first.SetTouch(1, true, 32768, 65535);
	first.triggers[1] = 32767;
	second.Set(PadButton::East, true);
	second.sticks[0] = 32767;
	pads.State(0, first);
	pads.State(1, second);
	CHECK(until([&] { return Pad(1).analog_buttons_r2 == 255 && Pad(1).touch_data.touch_num == 1 && Pad(1).buttons == Controller::PAD_BUTTON_R2; }));
	CHECK(Pad(1).touch_data.touch[0].x == 960 && Pad(1).touch_data.touch[0].y == 1080);
	CHECK(until([&] { return Pad(3).buttons == Controller::PAD_BUTTON_CIRCLE && Pad(3).left_stick_x == 255 && Pad(3).connected; }) && Pad(1).left_stick_x < 130);
	// What a title sets goes to the pad that it belongs to.
	struct Two {
		uint8_t large, small;
	};
	const Two     one {255, 0}, three {0, 255};
	const uint8_t light[4] {10, 20, 30, 0};
	CHECK(Controller::PadSetVibration(1, reinterpret_cast<const Controller::PadVibrationParam*>(&one)) == 0 && Controller::PadSetVibration(3, reinterpret_cast<const Controller::PadVibrationParam*>(&three)) == 0);
	CHECK(Controller::PadSetLightBar(1, reinterpret_cast<const Controller::PadLightBarParam*>(light)) == 0);
	std::array<uint8_t, 120> trigger {}; // PadTriggerEffectParam: both of them, resistance from the first place on
	trigger[0] = 3;
	trigger[8] = trigger[64] = 1;
	trigger[17] = trigger[73] = 8;
	CHECK(Controller::PadSetTriggerEffect(1, reinterpret_cast<const Controller::PadTriggerEffectParam*>(trigger.data())) == 0);
	PadEffects does[2];
	const auto back = [&](const std::function<bool()>& is) {
		return until([&] {
			while (pads.TakeEffects(0, does[0]) || pads.TakeEffects(1, does[1])) {}
			return is();
		});
	};
	CHECK(back([&] { return does[0].low_motor == 65535 && does[0].high_motor == 0 && does[1].low_motor == 0 && does[1].high_motor == 65535 && does[0].light && (*does[0].light)[1] == 20; }));
	CHECK(back([&] { return does[0].triggers[0].bytes[0] == 0x21 && does[0].triggers[1].bytes[0] == 0x21 && !does[1].light && does[1].triggers[0].size == 0; }));
	auto*              port = Controller::DualSenseHaptics::Open(48000, false);
	std::vector<float> tone(512, 0.5f);
	const int          full[2] {32768, 32768};
	size_t             waves = 0;
	for (int i = 0; i < 60; i++) {
		CHECK(Controller::DualSenseHaptics::Queue(port, ds, tone.data(), 256, 2, true, full) == 5333);
		for (const auto end = NowUs() + 5333; NowUs() < end;) {
			PadSoundPiece piece;
			waves += pads.TakeSound(0, PadSound::Waveform, NowUs(), piece) ? 1 : 0;
			CHECK(!pads.TakeSound(1, PadSound::Waveform, NowUs(), piece));
			Pump();
			std::this_thread::sleep_for(std::chrono::microseconds(500));
		}
	}
	CHECK(waves > 30);
	Controller::DualSenseHaptics::Close(port);
	// Its speaker goes; the title is told.
	sense.can &= ~PAD_SPEAKER;
	pads.Describe(sense);
	CHECK(until([] { return !Controller::ActiveControllerHasPadSpeakerPort(); }) && Controller::PadPlayer(ds) == 0);
	// Share and Options: Kyty's menu, and none of what is pressed there gets to the title.
	first         = {.presses = first.presses};
	second.Set(PadButton::East, false);
	second.sticks = {};
	pads.State(0, first);
	pads.State(1, second);
	CHECK(until([&] { return Pad(1).buttons == 0 && Pad(3).buttons == 0; }));
	first.Set(PadButton::Guide, true);
	pads.State(0, first);
	CHECK(until([] { return GameMenuOpen(); }));
	first.Set(PadButton::Guide, false);
	first.Set(PadButton::Down, true);
	first.Set(PadButton::LeftShoulder, true);
	second.Set(PadButton::West, true);
	pads.State(0, first);
	pads.State(1, second);
	uint32_t   leaked = 0;
	const auto look   = [&](int ms) {
        (void)until([&] {
            leaked |= Pad(1).buttons | Pad(3).buttons;
            return false;
        }, ms);
	};
	look(100);
	first.Set(PadButton::East, true); // it closes the menu
	pads.State(0, first);
	(void)until([&] {
		leaked |= Pad(1).buttons | Pad(3).buttons;
		return !GameMenuOpen();
	});
	look(100);
	CHECK(!GameMenuOpen() && leaked == 0);
	first.Set(PadButton::East, false);
	first.Set(PadButton::Down, false);
	first.Set(PadButton::LeftShoulder, false);
	second.Set(PadButton::West, false);
	pads.State(0, first);
	pads.State(1, second);
	look(100);
	// Exit game, by the pad of a device that may not start and close titles: nothing. By the keyboard: yes.
	const auto press = [&](PadButton button) {
		for (const bool down: {true, false}) {
			first.Set(button, down);
			pads.State(0, first);
			look(80);
		}
	};
	const auto type = [](SDL_Keycode which) {
		SDL_Event e {};
		e.type    = SDL_EVENT_KEY_DOWN;
		e.key.key = which;
		return ProcessGameMenuInput(e);
	};
	const auto usual = Vr::g_app_may_leave.load();
	CHECK(usual != nullptr && usual()); // (this app knows the secret)
	for (const bool may: {false, true}) {
		Vr::g_app_may_leave = may ? +[] { return true; } : +[] { return false; };
		press(PadButton::Guide);
		CHECK(GameMenuOpen());
		press(PadButton::Up);    // the last row
		press(PadButton::South); // asks
		press(PadButton::South); // yes
		CHECK(g_quits == (may ? 1 : 0) && GameMenuOpen() == !may);
		if (!may) { // somebody at the TV has opened the question: that pad cannot answer it either
			CHECK(type(SDLK_RETURN));
			press(PadButton::South);
			CHECK(g_quits == 0 && GameMenuOpen() && type(SDLK_RETURN) && !GameMenuOpen());
			look(50);
			CHECK(std::exchange(g_quits, 0) == 1);
		}
	}
	Vr::g_app_may_leave = usual;
	// The app goes, and its pads with it.
	app.session.Disconnect();
	CHECK(until([&] { return Controller::PadList(nullptr, 0) == 0 && !Pad(1).connected; }) && Controller::FarPads::g_pads.empty());

	// A headset's controllers, in a title that has them as an ordinary pad.
	app.session.HasHeadset(false);
	app.Connect();
	CHECK(until([&] { return app.IsConnected(); }));
	HeadsetState headset {.number = 1, .worn = true, .head = Pose {}, .hands = {Pose {}, Pose {}}};
	PadDescription touch {.pad = 4, .can = PAD_HAPTICS};
	std::strcpy(touch.profile.data(), "/interaction_profiles/valve/frame_controller_valve");
	pads.Describe(touch);
	PadState   hands;
	uint64_t   said = 0;
	const auto with = [&](const std::function<bool()>& is, int ms = COMES) { // (it talks all the time, as a headset does)
		return until([&] {
			if (NowUs() - said > 10000) {
				said = NowUs();
				headset.number++;
				app.session.Headset(headset);
				pads.State(4, hands);
			}
			return is();
		}, ms);
	};
	CHECK(with([] { return Pad(1).connected && Controller::HeadsetPadId() > 0; }) && Controller::PadProfiles::PadKind(Controller::HeadsetPadId()) == "headset-frame_controller_valve");
	Common::DebugCounters::SetEnabled(true);
	CHECK(!Link::GetFigures()->input);
	hands.Set(PadButton::South, true);
	hands.sticks[3] = -32768;
	CHECK(with([] { return Pad(1).buttons == Controller::PAD_BUTTON_CROSS && Pad(1).right_stick_y == 0; }));
	CHECK(Controller::PadSetVibration(1, reinterpret_cast<const Controller::PadVibrationParam*>(&one)) == 0);
	CHECK(with([] { (void)Pad(1); return Link::GetFigures()->input.has_value(); }) && Link::GetFigures()->input->worst_us < 200000);
	Common::DebugCounters::SetEnabled(false);
	PadEffects shakes;
	CHECK(with([&] {
		while (pads.TakeEffects(4, shakes)) {}
		return shakes.haptics[0].strength == 1.0f && shakes.haptics[1].strength == 0.0f;
	}));
	hands.Set(PadButton::South, false);
	hands.sticks = {};
	CHECK(with([] { return Pad(1).buttons == 0; }));
	// View and Menu, one a moment after the other: the menu, and the title gets neither.
	leaked            = 0;
	const auto listen = [&](const std::function<bool()>& is, int ms) {
		return with([&] {
			leaked |= Pad(1).buttons;
			return is();
		}, ms);
	};
	hands.Set(PadButton::Back, true);
	(void)listen([] { return false; }, 30);
	hands.Set(PadButton::Start, true);
	CHECK(listen([] { return GameMenuOpen(); }, COMES));
	hands.Set(PadButton::Start, false);
	hands.Set(PadButton::South, false);
	(void)listen([] { return false; }, 100);
	hands.Set(PadButton::Back, false);
	hands.Set(PadButton::East, true);
	CHECK(listen([] { return !GameMenuOpen(); }, COMES));
	(void)listen([] { return false; }, 150);
	CHECK(leaked == 0);
	hands.Set(PadButton::East, false);
	(void)listen([] { return false; }, 50);
	hands.Set(PadButton::East, true);
	CHECK(with([] { return Pad(1).buttons == Controller::PAD_BUTTON_CIRCLE; })); // pressed anew it counts
	// The title opens the Sense controllers: they are those, and nobody's ordinary pad.
	CHECK(Controller::PadOpen(user, 3, 0, nullptr) > 0 && Controller::PadOpen(user, 4, 0, nullptr) > 0);
	hands.Set(PadButton::North, true);
	CHECK(with([] { return Vr::ReadController(0).secondary || Vr::ReadController(1).secondary; }));
	// What a newer app says of each hand comes to the title: buttons by the hand that has them, a finger, the grip and its second stage, and that they point.
	hands.Set(PadButton::North, false);
	touch.hand_buttons  = {1u << static_cast<uint32_t>(PadButton::LeftShoulder), 1u << static_cast<uint32_t>(PadButton::South) | 1u << static_cast<uint32_t>(PadButton::West)};
	touch.hand_feels    = {PART_STICK, PART_A};
	touch.hand_grips    = {GripKind::TwoStages, GripKind::Value};
	hands.felt          = {PART_STICK, 0};
	hands.grips         = {9830, 0};
	hands.second_stages = {32767, 0};
	headset.aims[0]     = Pose {.orientation = {-0.6f, 0, 0, 0.8f}};
	pads.Describe(touch);
	CHECK(with([] {
		const auto left = Vr::ReadController(0), right = Vr::ReadController(1);
		return left.felt == Vr::VR_PART_STICK && left.stages && left.second == 1.0f && std::abs(left.squeeze - 0.3f) < 0.001f && left.points && left.has == Vr::VR_BUTTON_BUMPER &&
		       right.has == (Vr::VR_BUTTON_A | Vr::VR_BUTTON_X) && !right.stages && !right.points && std::abs(left.pose.orientation[0] + 0.6f) < 0.001f && std::abs(left.pose.orientation[3] - 0.8f) < 0.001f; // (turned to where it points)
	}));
	const auto senses = [] { return Controller::HeadsetControllers(); };
	CHECK(with([&] { return senses().fingers[0].touch == (Controller::PAD_BUTTON_L3 | Controller::PAD_BUTTON_L1) && !senses().hand[0].shoulder; })); // (pulled, and not far enough for L1)
	hands.felt = {};
	hands.grips = {};
	hands.second_stages = {};
	CHECK(with([&] { return senses().fingers[0].touch == 0 && Vr::ReadController(0).felt == 0; }));
	// Others in the middle of it, on the same pad, and the first ones again: each kind has its own settings.
	{
		using namespace Controller::PadProfiles;
		const int  id    = Controller::HeadsetPadId();
		const auto other = [&](const char* profile, const char* kind) {
			touch.profile = {};
			std::strcpy(touch.profile.data(), profile);
			pads.Describe(touch);
			return with([&] { return PadKind(id) == kind; }) && Controller::HeadsetPadId() == id;
		};
		SetStrengthPercent(id, Strength::Grip, 2);
		CHECK(other("/interaction_profiles/oculus/touch_controller", "headset-touch_controller") && StrengthPercent(id, Strength::Grip) == -1);
		CHECK(other("/interaction_profiles/valve/frame_controller_valve", "headset-frame_controller_valve") && StrengthPercent(id, Strength::Grip) == 2);
	}
	CHECK(!with([] { return Pad(1).connected || Pad(1).buttons != 0; }, 100));
	CHECK(Controller::PadPlayer(Controller::HeadsetPadId()) == 0);
	app.session.Disconnect();
	CHECK(until([] { return Controller::HeadsetPadId() == -1 && Controller::PadList(nullptr, 0) == 0; }));
	Link::Stop();
	Pump();
	Controller::Shutdown();
	SDL_Quit();
	Config::SetVrEnabled(false);
}

// A pad of this machine, but for its cable.
struct Here final: Controller::FarPad {
	std::mutex              mutex;
	Controller::FarPadState state;
	Controller::VirtualPad  plug;

	Controller::FarPadState Look() override {
		std::lock_guard lock(mutex);
		return state;
	}
	void Motors(uint16_t, uint16_t) override {}
	void Hold(SDL_GamepadButton button, bool down) {
		std::lock_guard lock(mutex);
		state.held = down ? state.held | 1u << button : state.held & ~(1u << button);
		state.presses[button] += down ? 1 : 0;
	}
};

// The app's end of its connection to that port breaks off, as when a network goes: neither end has said a word.
bool CutAt(uint16_t port) {
	bool cut = false;
	for (const auto& entry: std::filesystem::directory_iterator("/proc/self/fd")) {
		const int        fd = std::atoi(entry.path().filename().c_str());
		sockaddr_storage to {};
		socklen_t        size = sizeof(to);
		if (getpeername(fd, reinterpret_cast<sockaddr*>(&to), &size) != 0) {
			continue;
		}
		const uint16_t at = to.ss_family == AF_INET ? reinterpret_cast<const sockaddr_in&>(to).sin_port : to.ss_family == AF_INET6 ? reinterpret_cast<const sockaddr_in6&>(to).sin6_port : uint16_t {0};
		cut               = (ntohs(at) == port && shutdown(fd, SHUT_RDWR) == 0) || cut;
	}
	return cut;
}

// Which player the one at the app is: as he has chosen there, in a title that is not in VR, with somebody at this machine.
void TheChosenPlayer(Gpu& gpu) {
	using namespace KytyLink;
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	CHECK(SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_AUDIO));
	setenv("KYTY_PAD_PROFILES", (std::filesystem::temp_directory_path() / ("link-host-pads-" + std::to_string(getpid()))).c_str(), 1);
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	options.keyboard_player  = 4; // (else player 1 is connected without a pad)
	Config::Load(options);
	Controller::Initialize();
	const int user = Config::GetUserId();
	CHECK(Controller::PadInit() == 0 && Controller::PadOpen(user, 0, 0, nullptr) == 1);
	const auto until = [](const std::function<bool()>& is, int ms = COMES) {
		return Within(ms, [&] {
			Pump();
			return is();
		});
	};
	auto  here = std::make_shared<Here>(), other = std::make_shared<Here>();
	Controller::VirtualPadKind kind {.name = "Here"};
	kind.buttons = (1u << SDL_GAMEPAD_BUTTON_MISC1) - 1;
	CHECK(here->plug.Plug(kind, here) && until([&] { return Controller::PadPlayer(here->plug.Id()) == 0; }));
	{
		std::lock_guard lock(here->mutex);
		here->state.sticks[0] = -32768; // it is played
	}
	CHECK(until([] { return Pad(1).left_stick_x == 0; }));

	Link::Start(gpu.graphics);
	App            app;
	auto&          pads = app.session.Pads();
	PadDescription xbox {.pad = 1, .maker = 0x045e, .product = 0x0b12, .type = SDL_GAMEPAD_TYPE_XBOXONE, .can = PAD_MOTORS};
	std::strcpy(xbox.name.data(), "Xbox pad");
	PadState   state;
	int        id   = -1; // of the app's pad
	const auto plug = [&] { // (as the app does it: with each connection, and each time that it is plugged in, the presses are counted from 0)
		state.presses = {};
		pads.Describe(xbox);
		pads.State(1, state);
	};
	const auto come = [&](uint8_t player) {
		app.can.player = player;
		app.Connect();
		CHECK(until([&] { return app.IsConnected(); }));
		plug();
	};
	const auto there = [&](int player) {
		return until([&] {
			Controller::PadEntry list[8];
			const int            n = Controller::PadList(list, 8);
			for (int i = 0; i < n; i++) {
				id = std::strcmp(list[i].name, "Xbox pad") == 0 ? list[i].id : id;
			}
			return id >= 0 && Controller::PadPlayer(id) == player;
		});
	};
	const auto gone = [&] {
		app.session.Disconnect();
		CHECK(until([&] { return Controller::PadPlayer(id) == -1 && Link::Status().kind == Vr::LinkStatus::Kind::Ready && Controller::PadPlayer(here->plug.Id()) == 0; }));
		id = -1;
	};
	const int one = here->plug.Id();
	// "Play", which is also what an app says that knows no other: nothing has to be pressed. (A stick is held when it comes.)
	state.sticks[0] = 32767;
	come(1);
	CHECK(there(0) && Controller::PadPlayer(one) == -1 && until([] { return Pad(1).left_stick_x == 255; }));
	here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, true);
	CHECK(!until([] { return Pad(1).buttons != 0; }, 150));
	// Another choice while it is there.
	app.session.Wish({.width = app.can.width, .height = app.can.height, .player = 2});
	CHECK(there(1) && Controller::PadPlayer(one) == 0 && Pad(1).buttons == Controller::PAD_BUTTON_CROSS && Pad(1).left_stick_x == 0); // as it is held
	app.session.Wish(app.can);
	CHECK(there(0) && Controller::PadPlayer(one) == -1 && !Controller::HasPlayerJoined(1));
	// He only watches from now on: the pad of this machine has what it had, and hears nothing of the stick and the presses there. Then he plays again.
	CHECK(app.session.Status().problem == Problem::None);
	const auto pressed = [&](PadButton button, bool down) {
		state.Set(button, down);
		pads.State(1, state);
	};
	app.session.Wish({.width = app.can.width, .height = app.can.height, .player = 0});
	CHECK(there(-1) && Controller::PadPlayer(one) == 0 && Controller::PadWatches(id) && !Controller::HasPlayerJoined(1));
	pressed(PadButton::East, true);
	CHECK(!until([&] { return Pad(1).buttons != Controller::PAD_BUTTON_CROSS || Pad(1).left_stick_x != 0 || Controller::PadPlayer(id) != -1; }, 200));
	pressed(PadButton::East, false);
	app.session.Wish(app.can);
	CHECK(there(0) && Controller::PadPlayer(one) == -1 && !Controller::PadWatches(id));
	// The menu closes with the app's pad held: the stick is with the title again, and the button that closed it is not.
	const auto press = [&](PadButton button, bool down) {
		state.Set(button, down);
		pads.State(1, state);
	};
	press(PadButton::Guide, true);
	CHECK(until([] { return GameMenuOpen() && Pad(1).left_stick_x == 128; }));
	press(PadButton::Guide, false);
	press(PadButton::East, true);
	CHECK(until([] { return !GameMenuOpen() && Pad(1).left_stick_x == 255; }) && !until([] { return Pad(1).buttons != 0; }, 150));
	press(PadButton::East, false);
	CHECK(!until([] { return Pad(1).buttons != 0; }, 100));
	press(PadButton::East, true);
	CHECK(until([] { return Pad(1).buttons == Controller::PAD_BUTTON_CIRCLE; }));
	press(PadButton::East, false);
	gone();
	CHECK(Controller::PadPlayer(one) == 0 && Pad(1).left_stick_x == 0 && Pad(1).buttons == 0); // (its button was held through the menu)
	here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, false);
	CHECK(!until([] { return Pad(1).buttons != 0; }, 100));
	here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, true);
	CHECK(until([] { return Pad(1).buttons == Controller::PAD_BUTTON_CROSS; }));
	here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, false);
	// "Watch" from the start: whoever plays here goes on.
	come(0);
	CHECK(there(-1) && Controller::PadPlayer(one) == 0 && Pad(1).left_stick_x == 0);
	{ // A dialog of the title's is for whoever plays it.
		CHECK(SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy") && SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1") && SDL_InitSubSystem(SDL_INIT_VIDEO)); // (its window has no focus)
		SDL_Window* const window = SDL_CreateWindow("LinkHostTests", 64, 64, SDL_WINDOW_HIDDEN);
		CHECK(window != nullptr);
		InitializeSystemOverlayInput(window);
		namespace Shown = Dialog::SystemDialog;
		Shown::HostNotice("A title", "says something");
		Pump();
		pressed(PadButton::South, true);
		CHECK(!until([] { return g_dialog_took != 0; }, 200));
		pressed(PadButton::South, false);
		here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, true);
		CHECK(until([] { return g_dialog_took == 1; }));
		here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, false);
		CHECK(!until([] { return g_dialog_took != 1; }, 50));
		Shown::HostSnapshot notice;
		CHECK(Shown::GetHostSnapshot(&notice) && Shown::HostClose(notice.generation));
		ShutdownSystemOverlayInput();
		SDL_DestroyWindow(window);
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}
	// The connection is lost without a word, and the app is back by itself: he still watches, and once he has joined he still plays.
	const auto lost = [&] {
		const auto was = std::exchange(id, -1);
		const auto old = app.session.Status().connection;
		CHECK(CutAt(Link::Asked().port));
		CHECK(until([&] {
			const auto now = app.session.Status().connection; // (0 for a moment while the old one ends, and what is said of the pad then goes nowhere)
			return app.IsConnected() && now != 0 && now != old && Controller::PadPlayer(was) == -1;
		}));
		plug();
	};
	lost();
	CHECK(there(-1) && Controller::PadWatches(id) && Controller::PadPlayer(one) == 0);
	CHECK(Controller::PadJoin(id, 0) && Controller::PadPlayer(one) == -1);
	lost();
	CHECK(there(0) && !Controller::PadWatches(id) && Controller::PadPlayer(one) == -1);
	// The app is told what he has become, and he watches again by choosing that once more. With his pad off, too: then the place that it had is free at once.
	const auto is    = [&](uint8_t player) { return until([&] { return app.session.Status().player == player; }); };
	const auto watch = [&](uint32_t choice) { app.session.Wish({.width = app.can.width, .height = app.can.height, .player = 0, .choice = choice}); };
	CHECK(is(1));
	watch(1);
	CHECK(there(-1) && Controller::PadPlayer(one) == 0 && is(0));
	CHECK(Controller::PadJoin(id, 1) && is(2));
	Controller::PlayerLeave(1);
	CHECK(is(0) && Controller::PadJoin(id, 1) && is(2));
	pads.Gone(1);
	CHECK(until([&] { return Controller::PadList(nullptr, 0) == 1; }) && Controller::HasPlayerJoined(1) && is(2));
	watch(2);
	CHECK(until([] { return !Controller::HasPlayerJoined(1); }) && is(0) && Controller::PadPlayer(one) == 0);
	plug();
	id = -1;
	CHECK(there(-1) && Controller::PadWatches(id));
	gone();
	// Player 1 takes his place back while the app is there, and keeps it when that goes. "Play" once more is the newer word.
	come(1);
	CHECK(there(0) && Controller::PadJoin(one, 0) && Controller::PadPlayer(id) == -1);
	gone();
	CHECK(Controller::PadPlayer(one) == 0);
	come(1);
	CHECK(there(0) && Controller::PadPlayer(one) == -1);
	gone();
	// Its pad goes and comes while the app stays, as with an empty battery: the place waits for it.
	come(1);
	CHECK(there(0));
	pads.Gone(1);
	CHECK(until([&] { return Controller::PadPlayer(id) == -1 && !Pad(1).buttons; }) && !until([&] { return Controller::PadPlayer(one) != -1; }, 300));
	plug();
	id = -1;
	CHECK(there(0) && Controller::PadPlayer(one) == -1);
	pads.Gone(1); // and the app goes without it
	CHECK(until([&] { return Controller::PadPlayer(id) == -1; }));
	gone();
	// He was player 2, his pad is off, and he leaves. Whoever comes next, at once, is player 1; player 2's place waits, for it was not that one's to give up.
	for (int i = 0; i < 5; i++) {
		come(2);
		CHECK(there(1) && is(2));
		pads.Gone(1);
		CHECK(until([&] { return Controller::PadList(nullptr, 0) == 1; }));
		app.session.Disconnect();
		app.can.player = 1;
		app.Connect();
		CHECK(until([&] { return app.IsConnected(); }) && is(1) && Controller::HasPlayerJoined(1));
		app.session.Disconnect();
		CHECK(until([] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }) && Controller::HasPlayerJoined(1));
		id = -1;
	}
	// As player 2, and then somebody else is that: the app hears it.
	come(2);
	CHECK(there(1) && Controller::PadPlayer(one) == 0);
	gone();
	CHECK(other->plug.Plug(kind, other) && until([&] { return Controller::PadPlayer(other->plug.Id()) == 1; })); // (it takes the place whose pad is off)
	come(2);
	CHECK(until([&] { return app.session.Status().problem == Problem::Busy; }) && std::strcmp(app.session.Status().note.data(), "Player 2 taken") == 0);
	CHECK(until([&] { return Controller::PadList(nullptr, 0) == 2; }) && Controller::PadPlayer(one) == 0 && Controller::PadPlayer(other->plug.Id()) == 1);
	// In VR there is no player 2.
	CHECK(until([] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
	Config::SetVrEnabled(true);
	other->plug.Unplug();
	come(2);
	CHECK(until([&] { return app.session.Status().problem == Problem::Busy; }) && std::strcmp(app.session.Status().note.data(), "VR game") == 0);
	CHECK(until([] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; })); // nor anything to watch: the picture follows a head
	come(0);
	CHECK(until([&] { return app.session.Status().problem == Problem::Busy; }) && std::strcmp(app.session.Status().note.data(), "VR game") == 0);
	for (const uint8_t player: {uint8_t {0}, uint8_t {2}}) { // nor later, and until he has gone he is who he was
		CHECK(until([] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }));
		id = -1;
		come(1);
		CHECK(there(0));
		app.session.Wish({.width = app.can.width, .height = app.can.height, .player = player});
		CHECK(until([&] {
			CHECK(!Controller::PadWatches(id) && Controller::PadPlayer(id) <= 0);
			return app.session.Status().problem == Problem::Busy;
		}) && std::strcmp(app.session.Status().note.data(), "VR game") == 0);
	}
	Config::SetVrEnabled(false);
	Link::Stop();
	{ // For a moment the next app is there and the one before has not ended: that one leaves the next one's choice alone.
		Link::PlayerChoice chosen;
		KytyLink::HostPads none;
		std::atomic<int>   first {-1}, looks {0};
		chosen.Is(2, true, 1);
		Link::Pads before(none, nullptr, "Test app", true, 1, chosen, [] {}, [&](int player) { first = player; });
		CHECK(until([&] { return first == 2; }));
		chosen.Is(1, true, 2);
		Link::Pads next(none, nullptr, "Test app", true, 2, chosen, [] {}, [&](int player) { looks += player == 1 ? 1 : 0; });
		CHECK(until([&] { return looks >= 4; }) && first == 2); // (each of them looks ten times a second)
	}
	here->plug.Unplug();
	Pump();
	Controller::Shutdown();
	SDL_Quit();
}

// Steam's menu, or another one of the system's there, lies over the title at the app: the title is told that the system covers it, as while Kyty's Home menu is open, and nothing else happens.
void TheirMenu(Gpu& gpu) {
	Loader::SymbolDatabase symbols;
	InitSystemService_1(&symbols);
	const auto* const found = symbols.FindByNid("rPo6tV8D9bM", Loader::SymbolType::Func);
	CHECK(found != nullptr);
	const auto covered = [status = reinterpret_cast<int(KYTY_SYSV_ABI*)(void*)>(found->vaddr)] { // as a title asks
		alignas(8) std::array<uint8_t, 136> is {};
		CHECK(status(is.data()) == 0);
		return is[4] != 0;
	};
	const auto stays = [&](bool is) { return !Within(200, [&] { return covered() != is; }); };
	const auto wish  = [](App& app, uint8_t player) { app.session.Wish({.width = app.can.width, .height = app.can.height, .player = player}); };
	const auto ready = [] { return Within(COMES, [] { return Link::Status().kind == Vr::LinkStatus::Kind::Ready; }); };
	Link::Start(gpu.graphics);
	App app;
	app.Connect();
	CHECK(Within(COMES, [&] { return app.IsConnected() && Link::Status().kind == Vr::LinkStatus::Kind::Connected; }) && stays(false));
	app.session.Covered(true);
	CHECK(Within(COMES, covered) && !GameMenuOpen() && !GetSystemOverlayVisualState().active);
	// The switch is the Home menu's, and counts at once.
	MenuPause::Set(false);
	CHECK(!covered());
	MenuPause::Set(true);
	CHECK(covered());
	app.session.Covered(false);
	CHECK(Within(COMES, [&] { return !covered(); }));
	// As player 2 as well. Not one that only watches, now or from the start.
	app.session.Covered(true);
	CHECK(Within(COMES, covered));
	wish(app, 2);
	CHECK(Within(COMES, [&] { return app.session.Status().player == uint8_t {2}; }) && covered());
	wish(app, 0);
	CHECK(Within(COMES, [&] { return !covered(); }) && stays(false));
	wish(app, 1);
	CHECK(Within(COMES, covered));
	// Its connection is lost while the menu is open, and the menu is closed when it is back: the title is not left as it was.
	CHECK(CutAt(Link::Asked().port));
	app.session.Covered(false);
	CHECK(Within(COMES, [&] { return !covered(); }) && Within(COMES, [&] { return app.IsConnected(); }) && stays(false));
	app.session.Covered(true);
	CHECK(Within(COMES, covered));
	// It leaves for good, and the next one has no menu open.
	app.session.Disconnect();
	CHECK(Within(COMES, [&] { return !covered(); }) && ready());
	{
		App next;
		next.can.player = 0;
		next.session.Covered(true);
		next.Connect();
		CHECK(Within(COMES, [&] { return next.IsConnected() && Link::Status().kind == Vr::LinkStatus::Kind::Connected; }) && stays(false));
		wish(next, 1);
		CHECK(Within(COMES, covered));
		// And the title's end takes it back too.
		Link::Stop();
		CHECK(!covered());
	}
}

// Kyty's overlay as the window draws it, and what of it the app has got.
class Drawn {
public:
	explicit Drawn(Gpu& gpu): m_gpu(gpu), m_overlay(gpu.graphics), m_present(*gpu.renderer, gpu.graphics) {}
	~Drawn() {
		m_present.Wait(m_last);
		m_overlay.ReleaseVulkan();
		m_gpu.graphics.device.destroyImageView(m_frame.view, nullptr);
		m_gpu.graphics.DeleteImage(m_frame.image);
	}
	// `another`: for that one in place of the app's own.
	void Once(App& app, const std::shared_ptr<Vr::HeadsetOverlay>& another = nullptr) {
		constexpr vk::Extent2D SIZE {1280, 720};
		constexpr vk::Format   FORMAT = vk::Format::eR8G8B8A8Unorm;
		if (m_overlay.PrepareFrame(SIZE, FORMAT, 2)) {
			auto&      command = m_present.BeginCommand();
			const auto far     = another != nullptr ? another : Link::Overlay();
			m_frame.Configure(m_gpu.graphics, SIZE, FORMAT);
			m_frame.EnsureView(m_gpu.graphics);
			m_frame.Transit(command.Handle(), vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits2::eColorAttachmentWrite);
			m_overlay.Record(command.Handle(), m_frame.view);
			const bool draws = far != nullptr && m_overlay.RecordForHeadset(command.Handle(), *far);
			m_last           = m_present.Submit();
			if (draws) {
				far->Submitted(m_present.GetMasterSemaphore(), m_last);
			}
			m_present.Wait(m_last);
		}
		std::vector<uint8_t> room(size_t {SIZE.width} * SIZE.height * 2 * 4); // (with the figures below it)
		for (KytyLink::OverlayChange c; app.session.Player().TakeOverlay(room, c); m_has = c) {
			m_seen.resize(size_t {c.width} * c.height * 4);
			for (uint32_t y = 0; y < c.part_height; y++) {
				std::memcpy(m_seen.data() + ((size_t {c.y} + y) * c.width + c.x) * 4, room.data() + size_t {y} * c.part_width * 4, size_t {c.part_width} * 4);
			}
		}
	}
	// Whether there is something in that part of the picture, in hundredths of it.
	[[nodiscard]] bool Has(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) const {
		for (uint32_t y = m_has.height * y0 / 100; y < m_has.height * y1 / 100; y++) {
			for (uint32_t x = m_has.width * x0 / 100; x < m_has.width * x1 / 100; x++) {
				if (m_seen[(size_t {y} * m_has.width + x) * 4 + 3] > 200) {
					return true;
				}
			}
		}
		return false;
	}
	// How many of its points have something, inside that part and outside it.
	[[nodiscard]] std::pair<size_t, size_t> Points(const KytyLink::OverlayArea& a) const {
		std::pair<size_t, size_t> n;
		for (uint32_t y = 0; y < m_has.height; y++) {
			for (uint32_t x = 0; x < m_has.width; x++) {
				if (m_seen[(size_t {y} * m_has.width + x) * 4 + 3] != 0) {
					(x >= a.x && x - a.x < a.width && y >= a.y && y - a.y < a.height ? n.first : n.second)++;
				}
			}
		}
		return n;
	}
	[[nodiscard]] const KytyLink::OverlayChange& Last() const { return m_has; }
	[[nodiscard]] bool TakesPads() const { return m_has.width != 0 && m_has.wants_input; }
	// Over one colour, into a file that every viewer reads.
	void Save(const char* folder, const char* name) const {
		if (folder == nullptr) {
			return;
		}
		std::FILE* to = std::fopen((std::filesystem::path(folder) / name).c_str(), "wb");
		CHECK(to != nullptr);
		std::fprintf(to, "P6 %u %u 255\n", m_has.width, m_has.height);
		constexpr std::array<uint32_t, 3> GROUND {70, 96, 120};
		for (size_t i = 0; i < m_seen.size(); i += 4) {
			for (size_t c = 0; c < 3; c++) {
				(void)std::fputc(static_cast<int>(std::min(255u, m_seen[i + c] + GROUND[c] * (255u - m_seen[i + 3]) / 255u)), to);
			}
		}
		std::fclose(to);
	}

private:
	Gpu&                    m_gpu;
	SystemOverlay           m_overlay;
	CommandScheduler        m_present;
	Presenter::Frame        m_frame;
	uint64_t                m_last = 0;
	KytyLink::OverlayChange m_has;
	std::vector<uint8_t>    m_seen;
};

// Whoever plays at the app is player 1, also while his pad is away, and somebody takes the pad of this machine: he is told how he gets to play, is asked, and does. Then the other one,
// with the same press on the app's pad, which is back. Both see it in the app's picture too.
// LINK_HOST_TESTS_PICTURES=FOLDER: the line and the question are kept there as the app got them.
void AnotherPlays(Gpu& gpu) {
	using namespace KytyLink;
	const char* const folder = std::getenv("LINK_HOST_TESTS_PICTURES");
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	setenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD", "1", 1); // as Steam does for what it starts
	CHECK(SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_AUDIO));
	setenv("KYTY_PAD_PROFILES", (std::filesystem::temp_directory_path() / ("link-host-pads-" + std::to_string(getpid()))).c_str(), 1);
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	Controller::Initialize();
	CHECK(Controller::PadInit() == 0 && Controller::PadOpen(Config::GetUserId(), 0, 0, nullptr) == 1);
	const auto until = [](const std::function<bool()>& is, int ms = COMES) {
		return Within(ms, [&] {
			Pump();
			return is();
		});
	};
	auto                       here = std::make_shared<Here>(), copy = std::make_shared<Here>();
	Controller::VirtualPadKind kind {.name = "DualSense Wireless Controller"};
	kind.vendor  = 0x054c;
	kind.product = 0x0ce6;
	kind.type    = SDL_GAMEPAD_TYPE_PS5;
	CHECK(here->plug.Plug(kind, here) && until([&] { return Controller::PadPlayer(here->plug.Id()) == 0; }));
	const int one = here->plug.Id();
	{ // one that Steam made, by SDL's own word for it
		kind.vendor  = 0x28de;
		kind.product = 0x11ff;
		CHECK(copy->plug.Plug(kind, copy) && until([] { return Controller::PadList(nullptr, 0) == 2; }));
		CHECK(Controller::PadIsSteams(copy->plug.Id()) && !Controller::PadIsSteams(one) && !Controller::PadIsSteams(9999));
		// Share and Options on a pad come from the one that Steam made of it as well, whichever is first: the menu opens once, closes once, and nobody is asked who plays.
		uint64_t   at    = SDL_GetTicksNS() + 10000000000ull; // (the pads have settled)
		const auto pairs = [&](int pad, bool down) {
			for (const auto button: {SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_START}) {
				SDL_Event e {};
				e.type             = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
				e.common.timestamp = at += 1000000;
				e.gbutton.which    = static_cast<SDL_JoystickID>(pad);
				e.gbutton.button   = button;
				e.gbutton.down     = down;
				(void)Graphics::ProcessGameMenuInput(e);
			}
		};
		for (const auto& [first, second]: {std::pair {one, copy->plug.Id()}, std::pair {copy->plug.Id(), one}}) {
			for (const bool opens: {true, false}) {
				pairs(first, true);
				CHECK(GameMenuOpen() == (first == one ? opens : !opens));
				at += 80000000;
				pairs(second, true);
				CHECK(GameMenuOpen() == opens);
				pairs(first, false);
				pairs(second, false);
				(void)until([] { return false; }, 200); // (the question would come after 100 ms)
				CHECK(GameMenuOpen() == opens);
				at += 1000000000;
			}
		}
		copy->plug.Unplug();
		CHECK(until([] { return Controller::PadList(nullptr, 0) == 1; }));
	}
	CHECK(Controller::PadMenuButtons(one).pair == "Share + Options");

	Link::Start(gpu.graphics);
	App            app;
	Drawn          drawn(gpu);
	CHECK(Within(60000, [&] { // (what the tests before had to say was never drawn)
		drawn.Once(app);
		return !GetSystemOverlayVisualState().active;
	}));
	auto&          pads = app.session.Pads();
	PadDescription steam {.pad = 1, .maker = 0x28de, .product = 0x1142, .type = SDL_GAMEPAD_TYPE_STANDARD};
	std::strcpy(steam.name.data(), "Steam Controller");
	PadState state;
	app.Connect();
	CHECK(until([&] { return app.IsConnected(); }));
	pads.Describe(steam);
	pads.State(1, state);
	CHECK(until([&] { return Controller::PadPlayer(one) == -1; }));
	Controller::PadEntry list[4];
	CHECK(Controller::PadList(list, 4) == 2 && list[1].player == 0);
	int id = list[1].id;
	CHECK(Controller::PadMenuButtons(id).pair == "View + Menu" && !GetSystemOverlayVisualState().active);
	pads.Gone(1);
	CHECK(until([] { return Controller::PadList(nullptr, 0) == 1; }) && Controller::PlayerOneIsApps());
	const auto sees = [&](const std::function<bool()>& is) {
		return until([&] {
			drawn.Once(app);
			return is();
		});
	};
	const auto press = [&](SDL_GamepadButton button) {
		for (const bool down: {true, false}) {
			here->Hold(button, down);
			(void)until([] { return false; }, 60);
		}
	};
	// The line, at the top on the right. (One a second after the pad has come counts.)
	CHECK(until([&] {
		press(SDL_GAMEPAD_BUTTON_SOUTH);
		return GetSystemOverlayVisualState().active;
	}));
	CHECK(sees([&] { return drawn.Has(60, 5, 95, 20); }) && !drawn.TakesPads() && !GameMenuOpen() && Controller::PadPlayer(one) == -1);
	(void)sees([from = NowUs()] { return NowUs() - from > 500000; }); // (it slides in)
	drawn.Save(folder, "line.ppm");
	// Share and Options on it, and Cross on "Player 1".
	here->Hold(SDL_GAMEPAD_BUTTON_BACK, true);
	here->Hold(SDL_GAMEPAD_BUTTON_START, true);
	CHECK(until([] { return GameMenuOpen(); }) && sees([&] { return drawn.TakesPads() && drawn.Has(40, 40, 60, 60); }));
	CHECK(!drawn.Has(60, 5, 95, 20)); // the line has said its word
	drawn.Save(folder, "question.ppm");
	here->Hold(SDL_GAMEPAD_BUTTON_BACK, false);
	here->Hold(SDL_GAMEPAD_BUTTON_START, false);
	(void)until([] { return false; }, 60);
	press(SDL_GAMEPAD_BUTTON_SOUTH);
	CHECK(!GameMenuOpen() && Controller::PadPlayer(one) == 0 && !Controller::PlayerOneIsApps());
	// The same from the app's room.
	pads.Describe(steam);
	pads.State(1, state);
	CHECK(until([] { return Controller::PadList(nullptr, 0) == 2; }) && Controller::PadList(list, 4) == 2 && list[0].player == 0 && list[1].player == -1);
	id = list[1].id;
	const auto hold = [&](PadButton button, bool down) {
		state.Set(button, down);
		pads.State(1, state);
	};
	hold(PadButton::Back, true);
	hold(PadButton::Start, true);
	CHECK(until([] { return GameMenuOpen(); }) && sees([&] { return drawn.TakesPads(); }));
	hold(PadButton::Back, false);
	hold(PadButton::Start, false);
	(void)until([] { return false; }, 60);
	hold(PadButton::South, true);
	CHECK(until([&] { return !GameMenuOpen() && Controller::PadPlayer(id) == 0 && Controller::PadPlayer(one) == -1; }));
	app.session.Disconnect();
	Link::Stop();
	here->plug.Unplug();
	Pump();
	Controller::Shutdown();
	SDL_Quit();
	unsetenv("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD");
}

// What an app of before gets, which cannot hang the performance overlay at a hand or a sleeve.
class OldApp: public Vr::OverlayEnd {
public:
	struct Got {
		Vr::OverlaySize    size;
		Vr::OverlayFigures figures;
		size_t             points = 0; // in the left upper quarter
	};
	OldApp(std::mutex& mutex, Got& got): m_mutex(mutex), m_got(got) {}
	bool Show(const uint8_t* pixels, Vr::OverlaySize size, bool /*wants_input*/, const Vr::OverlayFigures& figures, size_t& /*bytes*/) override {
		const std::lock_guard lock(m_mutex);
		m_got = {size, figures};
		for (uint32_t y = 0; y < size.height / 2; y++) {
			for (uint32_t x = 0; x < size.width / 2; x++) {
				m_got.points += pixels[(size_t {y} * size.width + x) * 4 + 3] != 0 ? 1 : 0;
			}
		}
		return true;
	}
	void Gone() override {}
	void Forget() override {}
	[[nodiscard]] bool PlacesFigures() const override { return true; }

private:
	std::mutex& m_mutex;
	Got&        m_got;
};

// In a headset the performance overlay has a position of its own, and the TV keeps its own: another corner, or a hand or a sleeve, where it comes below the rest and is not in front of the
// title as well. LINK_HOST_TESTS_PICTURES=FOLDER: what the app got is kept there.
void FiguresAtAHand(Gpu& gpu) {
	using At = OverlayRules::Position;
	const char* const folder = std::getenv("LINK_HOST_TESTS_PICTURES");
	Link::Start(gpu.graphics);
	CHECK(Vr::g_headset_app == Vr::HeadsetApp::None);
	App app;
	app.session.HasHeadset(true);
	app.can = {.two_eyes = true};
	app.Connect();
	CHECK(Within(COMES, [&] { return app.IsConnected() && Link::Overlay() != nullptr; }) && Vr::g_headset_app == Vr::HeadsetApp::ForArm);
	Drawn                               drawn(gpu);
	std::shared_ptr<Vr::HeadsetOverlay> another;
	const auto                          sees = [&](const std::function<bool()>& is) {
		return Within(COMES, [&] {
			PerformanceOverlayRecordFlip(1920, 1080);
			PerformanceOverlayRecordPresent(Picture::MonoSec(), OverlayRules::PictureKind::Real, false);
			drawn.Once(app, another);
			return is();
		});
	};
	const auto& last  = drawn.Last();
	const auto  front = [&](KytyLink::OverlayArea where) { // in that part of the picture, and nowhere else
		const auto [in, out] = drawn.Points(where);
		return last.width == 1280 && last.height == 720 && last.apart == KytyLink::OverlayArea {} && in > 1000 && out == 0;
	};
	const auto apart = [&](KytyLink::OverlayAt at) {
		const auto [in, out] = drawn.Points(last.apart);
		// (as large as its level is there, and the picture as high as it needs: 2/3 of the sizes of a display with 1080 lines)
		const auto  level = static_cast<OverlayRules::Level>(PerformanceOverlayMode());
		const float wide = (OverlayRules::DockSizeOf(level).width + 2 * OverlayRules::Arranged::DOCKED_AT) * OverlayRules::DOCK_SCALE * 2 / 3, high = OverlayRules::DockRoom(level) * 2 / 3;
		return last.width == 1280 && last.height == 720 + last.apart.height && last.apart.at == at && last.apart.x == 0 && last.apart.y == 720 && std::abs(static_cast<float>(last.apart.width) - wide) <= 2 &&
		       std::abs(static_cast<float>(last.apart.height) - high) <= 2 && last.apart.width_mm > 100 && in > 10000 && out == 0;
	};
	constexpr KytyLink::OverlayArea LEFT_TOP {0, 0, 640, 360}, RIGHT_BOTTOM {640, 360, 640, 360};
	SetPerformanceOverlayPosition(At::TopLeft);
	SetPerformanceOverlayMode(1);
	CHECK(sees([&] { return front(LEFT_TOP); }));
	drawn.Save(folder, "in-view.ppm");
	SetPerformanceOverlayVrPosition(At::BottomRight);
	CHECK(sees([&] { return front(RIGHT_BOTTOM); }) && PerformanceOverlayPosition() == At::TopLeft);
	drawn.Save(folder, "corner.ppm");
	// A title that has the controllers as a pad has no hand and no sleeve: where the TV has it, or in a corner of its own.
	SetPerformanceOverlayVrPosition(At::LeftSleeve);
	CHECK(sees([&] { return front(LEFT_TOP); }));
	SetPerformanceOverlayVrPosition(At::BottomRight, false);
	CHECK(sees([&] { return front(RIGHT_BOTTOM); }) && PerformanceOverlayVrPosition() == At::LeftSleeve);
	Controller::Initialize();
	CHECK(Controller::PadInit() == 0 && Controller::PadVrPort(Config::GetUserId(), 0, 0, true) > 0 && Controller::PadVrPortsOpen());
	if (!sees([&] { return apart(KytyLink::OverlayAt::LeftSleeve); })) {
		const auto [in, out] = drawn.Points(last.apart);
		std::printf("%ux%u, apart %u %u %ux%u, %zu points there and %zu elsewhere\n", last.width, last.height, last.apart.x, last.apart.y, last.apart.width, last.apart.height, in, out);
		CHECK(!"apart");
	}
	(void)sees([from = NowUs()] { return NowUs() - from > 1500000; }); // (until there is something to count)
	CHECK(apart(KytyLink::OverlayAt::LeftSleeve));
	drawn.Save(folder, "apart.ppm");
	{ // The menu over it, on that row: the figures stay at the sleeve.
		const auto key = [](SDL_Keycode which) {
			SDL_Event e {};
			e.type    = SDL_EVENT_KEY_DOWN;
			e.key.key = which;
			return ProcessGameMenuInput(e);
		};
		CHECK(key(SDLK_F10) && GameMenuOpen() && key(SDLK_DOWN) && key(SDLK_DOWN));
		CHECK(sees([&] { return last.apart.at == KytyLink::OverlayAt::LeftSleeve && drawn.Has(30, 20, 70, 60); }));
		(void)sees([from = NowUs()] { return NowUs() - from > 500000; }); // (it fades in)
		drawn.Save(folder, "menu.ppm");
		CHECK(key(SDLK_F10) && !GameMenuOpen() && sees([&] { return apart(KytyLink::OverlayAt::LeftSleeve); }));
	}
	SetPerformanceOverlayVrPosition(At::RightHand);
	CHECK(sees([&] { return apart(KytyLink::OverlayAt::RightHand); }));
	// Off, and on.
	SetPerformanceOverlayMode(0);
	CHECK(sees([&] { return last.apart == KytyLink::OverlayArea {} && drawn.Points({}).second == 0; }));
	SetPerformanceOverlayMode(PerformanceOverlayModes() - 1);
	CHECK(sees([&] { return apart(KytyLink::OverlayAt::RightHand); }));
	SetPerformanceOverlayMode(1);
	{ // An app of before: where the TV has it.
		std::mutex  mutex;
		OldApp::Got got;
		another        = std::make_shared<Vr::HeadsetOverlay>(gpu.graphics, std::make_unique<OldApp>(mutex, got));
		const auto has = [&] {
			const std::lock_guard lock(mutex);
			return got.size.width == 1280 && got.size.height == 720 && got.figures == Vr::OverlayFigures {} && got.points > 1000;
		};
		const bool was = Vr::HeadsetSwitchedOn();
		Vr::SwitchHeadset(true);
		CHECK(sees(has));
		Vr::SwitchHeadset(was);
		another->Stop();
		another = nullptr;
	}
	// None of its own again.
	CHECK(Controller::PadVrClose(Controller::PadVrPort(Config::GetUserId(), 0, 0, false)) == 0);
	SetPerformanceOverlayVrPosition(std::nullopt, false);
	SetPerformanceOverlayVrPosition(std::nullopt);
	CHECK(sees([&] { return front(LEFT_TOP); }));
	SetPerformanceOverlayMode(0);
	app.session.Disconnect();
	CHECK(Within(COMES, [] { return Vr::g_headset_app == Vr::HeadsetApp::None; }));
	Link::Stop();
}

// The title ends while the GPU does not get on with an app's picture: the app is told all the same, and Kyty does not wait for ever. The last of all, for that end is
// still under way then.
void EndWithoutTheGpu(Gpu& gpu) {
	App app;
	if (app.takes_ms == nullptr) {
		return;
	}
	Link::Start(gpu.graphics);
	static Title title(gpu); // (its images stay, too)
	title.Begin();
	app.Connect();
	CHECK(app.Until([&] { return FourColours(app); }));
	*app.takes_ms = 5000;
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	const auto before = NowUs();
	CHECK(!Link::StopWithin(1000, Link::Ends::Quit) && NowUs() - before < 2000000);
	CHECK(app.session.Status().problem == KytyLink::Problem::Ended);
}

// "link_host_tests serve SECONDS [eyes]": a made-up title for such an app, on the screen, or "eyes": drawn for both eyes with 10 bits a colour.
int Serve(Gpu& gpu, int seconds, bool eyes) {
	if (eyes) {
		Config::SetVrEnabled(true);
	}
	Link::Start(gpu.graphics);
	Title title(gpu);
	if (eyes) {
		title.width     = 960;
		title.height    = 1000;
		title.fine_eyes = true;
		title.eyes      = true;
	}
	title.Begin();
	for (int i = 0; seconds == 0 || i < seconds; i++) {
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
	Link::Stop();
	title.End();
	return 0;
}

// A port that no other case has: by this process's number, and below those that the system gives to whoever asks for any (from 32768 on). One that is free when it is looked for may be another
// case's a moment later.
uint16_t OwnPort(int which) {
	return static_cast<uint16_t>(10000 + (getpid() * 2 + which) % 22000);
}

// Coded pictures on the disk until there is time to unpack them: beside a title that runs that would take the processor from it. At most so many bytes.
class Kept {
public:
	static constexpr uint64_t MOST = 3ull << 30u;

	explicit Kept(std::string path, bool anew = true): m_path(std::move(path)), m_anew(anew), m_file(std::fopen(m_path.c_str(), anew ? "w+b" : "rb")) { CHECK(m_file != nullptr); }
	~Kept() {
		std::fclose(m_file);
		if (m_anew) {
			std::filesystem::remove(m_path);
		}
	}
	KYTY_CLASS_NO_COPY(Kept);

	void Put(const KytyLink::PictureToShow& p) {
		Head head {.number = p.number, .packets = static_cast<uint32_t>(p.packets.size()), .facts = p.facts};
		head.facts.columns = head.facts.rows = 0; // (without the tables)
		if (m_bytes > MOST) {
			return;
		}
		m_bytes += std::fwrite(&head, 1, sizeof(head), m_file);
		for (const auto& packet: p.packets) {
			const auto size = static_cast<uint32_t>(packet.size());
			m_bytes += std::fwrite(&size, 1, sizeof(size), m_file) + std::fwrite(packet.data(), 1, size, m_file);
		}
	}
	void Each(const std::function<void(const KytyLink::PictureToShow&)>& what) {
		std::rewind(m_file);
		for (Head head; std::fread(&head, sizeof(head), 1, m_file) == 1;) {
			std::vector<std::vector<uint8_t>>     bytes(head.packets);
			std::vector<std::span<const uint8_t>> packets;
			for (auto& packet: bytes) {
				uint32_t size = 0;
				if (std::fread(&size, sizeof(size), 1, m_file) != 1) {
					return;
				}
				packet.resize(size);
				if (std::fread(packet.data(), 1, size, m_file) != size) {
					return;
				}
				packets.emplace_back(packet);
			}
			what({.number = head.number, .facts = head.facts, .packets = packets});
		}
	}

private:
	struct Head {
		uint32_t               number = 0, packets = 0;
		KytyLink::PictureFacts facts;
	};
	static_assert(std::is_trivially_copyable_v<Head>);

	std::string m_path;
	const bool  m_anew;
	std::FILE*  m_file;
	uint64_t    m_bytes = 0;
};

// Reads their marks, for the lines of `marks`.
void ReadKept(App& app, Kept& kept, KytyLink::FkatFile& marks, const std::string& save = {}, uint32_t number = 0) {
	int        read = 0, count = 0, edges = 0, torn = 0;
	const auto from = NowUs();
	kept.Each([&](const KytyLink::PictureToShow& p) {
		KytyLink::FkatEdge edge;
		const auto         seen = app.Mark(p, edge);
		marks.Mark(p.number, seen, edge);
		torn += edge.what == KytyLink::FkatEdge::What::Torn ? 1 : 0;
		edges += edge.what == KytyLink::FkatEdge::What::Torn || edge.what == KytyLink::FkatEdge::What::Whole ? 1 : 0;
		read += seen.what == KytyLink::FkatSeen::What::Read ? 1 : 0;
		count++;
		if (p.number == number && seen.what == KytyLink::FkatSeen::What::Read) {
			app.Save(p, save);
		}
	});
	std::printf("strips: %d read of %d pictures, bars at the edge: %d, torn: %d, in %.1f s\n", read, count, edges, torn, static_cast<double>(NowUs() - from) * 1e-6);
}

// "link_host_tests watch SECONDS FOLDER [EVERY [eyes|eyes-without-gaze] [fine] [full] [hdr] [fkat] [still] [fingers] [pacing] [rate=N] [size=WxH] [kbit=N]]": an app for a title that runs on this machine with KYTY_KYTYLINK=1 and KYTY_KYTYLINK_AT=127.0.0.1. One line for every
// second, and with EVERY every so many seconds a picture as FOLDER/<second>.ppm. "eyes": it is a headset that is worn and turns its head a little, and that sees the eyes look
// straight ahead; "eyes-without-gaze": one without an eye tracker. "fine": it can show more than 8 bits a colour. "full": it asks for full colour, 4:4:4; "hdr": its screen shows HDR; "rate": which has so many
// refreshes a second, 60 if it is not said; "still": the head does not turn; "fingers": its controllers are a Steam Frame's and say all that those of a newer app say of each hand; "kbit": the player wants no more a second. "fkat": for a title with KYTY_FKAT=1, FOLDER/fkat.txt as the app writes it with --fkat
// (session/fkatFile.h): the pictures are kept in FOLDER until the time is over, and their marks read then. Each line says what came.
// "pacing": it asks when pictures are due, and has Frame pacing at Off, Automatic and Even in turn, ten seconds each; FOLDER/pacing.txt says from when each counted, by the clock of fkat.txt. No pictures are kept then.
struct WatchWish {
	bool     eyes = false, gaze = false, fine = false, full = false, hdr = false, fkat = false, still = false, fingers = false, pacing = false;
	uint32_t rate = 60, width = 1920, height = 1080, kbit = 0;
};
// Both hands at one height and distance (the right one's place; the left one's is its mirror image) and turned alike.
struct WatchHands {
	float    pitch = 0.0f, yaw = 0.0f, roll = 0.0f; // degrees; positive: up, to the left, the top to the left. Rolled first, then pitched, then turned
	float    x = 0.2f, y = -0.3f, z = -0.4f;
	uint64_t since = 0; // the first HeadsetState with them
	std::optional<float> aim; // so many degrees below that they point, about the hand's own side to side; none: not told

	[[nodiscard]] KytyLink::Pose Pose(bool right) const {
		const auto                 half = [](float degrees) { return std::array {std::sin(degrees * 0.00872664626f), std::cos(degrees * 0.00872664626f)}; };
		const auto [sp, cp]             = half(pitch);
		const auto [sy, cy]             = half(yaw);
		const auto [sr, cr]             = half(roll);
		return {.orientation = {cy * sp * cr + sy * cp * sr, sy * cp * cr - cy * sp * sr, cy * cp * sr - sy * sp * cr, cy * cp * cr + sy * sp * sr}, .position = {right ? x : -x, y, z}};
	}
	[[nodiscard]] std::optional<KytyLink::Pose> Aim(bool right) const {
		if (!aim) {
			return std::nullopt;
		}
		const auto  grip = Pose(right);
		const auto& [x1, y1, z1, w1] = grip.orientation;
		const float s = std::sin(-*aim * 0.00872664626f), c = std::cos(-*aim * 0.00872664626f);
		return KytyLink::Pose {.orientation = {x1 * c + w1 * s, y1 * c + z1 * s, z1 * c - y1 * s, w1 * c - x1 * s}, .position = grip.position};
	}
};
int Watch(int seconds, const std::string& folder, int every, const WatchWish& wish) {
	const bool eyes = wish.eyes, gaze = wish.gaze;
	App        app;
	app.can = {.width = eyes ? 0u : wish.width, .height = eyes ? 0u : wish.height, .rate = wish.rate * 1000, .hdr = wish.hdr, .full_colour = wish.full, .two_eyes = eyes, .fine = wish.fine, .due_times = wish.pacing, .ceiling_kbit = wish.kbit}; // (a headset takes the title's own size)
	const std::unique_ptr<std::FILE, int (*)(std::FILE*)> marks_to {wish.fkat ? std::fopen((folder + "/fkat.txt").c_str(), "wb") : nullptr, [](std::FILE* f) { return f != nullptr ? std::fclose(f) : 0; }};
	KytyLink::FkatFile                                   marks(marks_to.get());
	std::optional<Kept>                                   kept;
	if (wish.fkat) {
		CHECK(marks.Is());
		if (!wish.pacing) {
			kept.emplace(folder + "/pictures.bin");
		}
	}
	std::ofstream turns;
	if (wish.pacing) {
		turns.open(folder + "/pacing.txt");
		app.session.Player().Refreshes(1000000 / wish.rate);
	}
	if (eyes) {
		app.session.HasHeadset(gaze);
	}
	app.Connect();
	std::atomic_bool   talks {eyes}, looks {gaze}, worn {true};
	std::atomic<float> look_x {0.0f}, look_y {0.0f}; // tangents: to the right, up
	std::mutex         hold;
	WatchHands         held; // under hold
	std::atomic<float> turned {0.0f};                // the head, to the left
	std::thread      talker([&] {
        KytyLink::HeadsetState state {.worn = true, .head = KytyLink::Pose {}, .lenses = KytyLink::Lenses {1.2f, 0.9f, 1.1f, 1.1f, 0.032f}};
        while (talks) {
            const float turn    = turned + (wish.still ? 0.0f : 0.1f * std::sin(static_cast<float>(NowUs() % 10000000) * 6.2831853e-7f)); // to each side in ten seconds
            state.head          = KytyLink::Pose {};
            state.head->orientation[1] = std::sin(turn / 2);
            state.head->orientation[3] = std::cos(turn / 2);
            state.gaze.reset();
            if (looks) {
                const float x = look_x, y = look_y, length = std::sqrt(x * x + y * y + 1.0f);
                state.gaze = std::array {x / length, y / length, -1.0f / length};
            }
            state.worn = worn;
            state.number++;
            {
                const std::scoped_lock lock {hold};
                held.since  = held.since != 0 ? held.since : state.number;
                state.hands = {held.Pose(false), held.Pose(true)};
                state.aims  = {held.Aim(false), held.Aim(true)};
            }
            app.session.Headset(state);
            std::this_thread::sleep_for(std::chrono::microseconds(11111));
        }
    });
	// What is written into FOLDER/press while it runs, a line each: a button of a DualSense, or after "h:" of the headset's controllers, held for some ms; or "save"; or "gaze X Y",
	// where the eyes look (tangents to the right and up), and "gaze" alone when they are not seen; or "turn DEGREES", where the head looks, to the left;
	// or "hands PITCH YAW ROLL [X Y Z]" (WatchHands; the place stays if it is not said);
	// or "picture NAME": FOLDER/NAME.ppm, and FOLDER/NAME.ppm.facts with what it was drawn for. "h:l2" and "h:r2" are the triggers.
	// Of the headset's controllers alone, until the next such line: "aim DEGREES", how far below the grip they point, and "aim" when they do not tell; "felt LEFT RIGHT", the parts with
	// a finger on them (HandPart, 0x...); "grip LEFT RIGHT SECOND_LEFT SECOND_RIGHT", 0 to 1; "near L2 R2 L1 R1", 0 to 255.
	// or "worn 0" and "worn 1": the headset is taken off and put on again.
	auto&                 pads = app.session.Pads();
	std::atomic_bool      save {false};
	std::string           name; // of the next picture, under hold
	KytyLink::PadDescription sense {.pad = 0, .maker = 0x054c, .product = 0x0ce6, .type = SDL_GAMEPAD_TYPE_PS5, .can = KytyLink::PAD_TOUCHPAD | KytyLink::PAD_GYRO | KytyLink::PAD_HAPTICS};
	std::strcpy(sense.name.data(), "DualSense");
	KytyLink::PadDescription hands {.pad = 3, .can = KytyLink::PAD_HAPTICS};
	std::strcpy(hands.profile.data(), "/interaction_profiles/oculus/touch_controller");
	if (wish.fingers) {
		using enum KytyLink::PadButton;
		const auto bits = [](auto... of) { return ((1u << static_cast<uint32_t>(of)) | ...); };
		std::strcpy(hands.profile.data(), "/interaction_profiles/valve/frame_controller_valve");
		hands.hand_buttons = {bits(Up, Down, Left, Right, Back, LeftShoulder, LeftStick), bits(South, East, West, North, Start, RightShoulder, RightStick)};
		hands.hand_feels   = {0x2f0fu, 0x10ffu};
		hands.hand_grips   = {KytyLink::GripKind::TwoStages, KytyLink::GripKind::TwoStages};
	}
	std::atomic_bool presses {true};
	std::thread      presser([&] {
        static constexpr const char* NAMES[] = {"south", "east", "west", "north", "back", "guide", "start", "l3", "r3", "l1", "r1", "up", "down", "left", "right"};
        KytyLink::PadState           state[2];
        std::streamoff               read = 0;
        uint32_t                     connection = 0;
        while (presses) {
            if (const uint32_t now = pads.Connection(); now != connection) { // (a new one knows no pad)
                connection = now;
                state[0] = state[1] = {};
                pads.Describe(sense);
                if (eyes) {
                    pads.Describe(hands);
                }
            }
            for (int i = 0; i < 2; i++) {
                if (i == 0 || eyes) {
                    pads.State(static_cast<uint8_t>(i * 3), state[i]);
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            std::ifstream file(folder + "/press");
            file.seekg(read);
            std::string line;
            if (!file || !std::getline(file, line) || file.eof()) { // (a line that is not whole yet)
                continue;
            }
            read = file.tellg();
            std::istringstream words(line);
            std::string        word;
            int                ms = 100;
            words >> word >> ms;
            if (word == "save") {
                save = true;
                continue;
            }
            if (word == "gaze") { // two tangents, or nothing: the eyes are not seen
                float              x = 0.0f, y = 0.0f;
                std::istringstream where(line.substr(word.size()));
                looks  = static_cast<bool>(where >> x >> y);
                look_x = x;
                look_y = y;
                continue;
            }
            if (word == "hands") {
                const std::scoped_lock lock {hold};
                WatchHands             next = held;
                std::istringstream     what(line.substr(word.size()));
                if (what >> next.pitch >> next.yaw >> next.roll) {
                    if (float x = 0.0f, y = 0.0f, z = 0.0f; what >> x >> y >> z) {
                        next.x = x;
                        next.y = y;
                        next.z = z;
                    }
                    next.since = 0;
                    held       = next;
                }
                continue;
            }
            if (word == "worn") {
                worn = line != "worn 0";
                continue;
            }
            if (word == "turn") {
                float degrees = 0.0f;
                std::istringstream(line.substr(word.size())) >> degrees;
                turned = degrees * 0.017453293f;
                continue;
            }
            std::istringstream what(line.substr(word.size()));
            if (word == "aim") {
                const std::scoped_lock lock {hold};
                float                  below = 0.0f;
                held.aim   = what >> below ? std::optional(below) : std::nullopt;
                held.since = 0;
                continue;
            }
            if (word == "felt") {
                what >> std::setbase(0) >> state[1].felt[0] >> state[1].felt[1];
                continue;
            }
            if (word == "grip") {
                float v[4] {};
                what >> v[0] >> v[1] >> v[2] >> v[3];
                for (size_t i = 0; i < 4; i++) {
                    (i < 2 ? state[1].grips : state[1].second_stages)[i % 2] = static_cast<uint16_t>(std::clamp(v[i], 0.0f, 1.0f) * 32767.0f);
                }
                continue;
            }
            if (word == "near") {
                unsigned v[4] {};
                what >> v[0] >> v[1] >> v[2] >> v[3];
                state[1].nearness = std::array {static_cast<uint8_t>(v[0]), static_cast<uint8_t>(v[1]), static_cast<uint8_t>(v[2]), static_cast<uint8_t>(v[3])};
                continue;
            }
            if (word == "picture") {
                const std::scoped_lock lock {hold};
                std::istringstream(line.substr(word.size())) >> name;
                continue;
            }
            const size_t which = word.starts_with("h:") ? 1 : 0;
            word               = word.substr(which * 2);
            if (word == "l2" || word == "r2") {
                auto& trigger = state[which].triggers[word == "r2" ? 1 : 0];
                for (const uint16_t pulled: {uint16_t {32767}, uint16_t {0}}) {
                    trigger = pulled;
                    pads.State(static_cast<uint8_t>(which * 3), state[which]);
                    std::this_thread::sleep_for(std::chrono::milliseconds(pulled != 0 ? ms : 50));
                }
                continue;
            }
            for (size_t b = 0; b < std::size(NAMES); b++) {
                if (word == NAMES[b]) {
                    for (const bool down: {true, false}) {
                        state[which].Set(static_cast<KytyLink::PadButton>(b), down);
                        pads.State(static_cast<uint8_t>(which * 3), state[which]);
                        std::this_thread::sleep_for(std::chrono::milliseconds(down ? ms : 50));
                    }
                }
            }
        }
    });
	const auto start = NowUs();
	auto       draw  = start + static_cast<uint64_t>(every) * 1000000;
	int        all = 0, saved = 0;
	for (int second = 1; second <= seconds; second++) {
		int      pictures = 0, holes = 0, sounds = 0;
		size_t   bytes = 0;
		uint64_t code_us = 0, code_most = 0, last = 0, gap = 0;
		if (wish.pacing && second % 10 == 1) {
			using enum KytyLink::Pacing;
			const auto now = std::array {Off, Automatic, Even}[static_cast<size_t>(second / 10 % 3)];
			app.session.Paces(now);
			turns << NowUs() << (now == Off ? " off" : now == Automatic ? " automatic" : " even") << std::endl;
		}
		while (NowUs() < start + static_cast<uint64_t>(second) * 1000000) {
			app.session.Player().Wait(NowUs() + 2000);
			KytyLink::SoundToPlay piece;
			while (app.session.Player().TakeSound(NowUs(), piece)) {
				sounds++;
			}
			const auto* p = app.session.Player().TakePicture(NowUs(), NowUs() + 16000);
			if (p == nullptr) {
				continue;
			}
			const auto now = NowUs();
			app.session.Player().Shown(p->number, now);
			marks.Picture(*p, now, now);
			if (kept) {
				kept->Put(*p);
			}
			gap            = last != 0 ? std::max(gap, now - last) : gap;
			last           = now;
			pictures++;
			holes += p->missing != 0;
			code_us += p->facts.code_us;
			code_most = std::max<uint64_t>(code_most, p->facts.code_us);
			for (const auto& packet: p->packets) {
				bytes += packet.size();
			}
			app.facts = p->facts;
			std::string named;
			WatchHands  with;
			{
				const std::scoped_lock lock {hold};
				if (!name.empty() && held.since != 0 && (p->facts.eye_width == 0 || p->facts.headset_state >= held.since)) { // (drawn for the hands as they are now)
					named = std::exchange(name, {});
					with  = held;
				}
			}
			if (!named.empty()) {
				app.Save(*p, folder + "/" + named + ".ppm");
				std::ofstream to(folder + "/" + named + ".ppm.facts");
				const auto    head   = p->facts.head.value_or(KytyLink::Pose {});
				const auto    lenses = p->facts.lenses.value_or(KytyLink::Lenses {});
				to << "state " << p->facts.headset_state << " since " << with.since << "\nhead " << p->facts.head.has_value();
				for (const float v: head.orientation) {
					to << ' ' << v;
				}
				for (const float v: head.position) {
					to << ' ' << v;
				}
				to << "\nlenses " << lenses.out << ' ' << lenses.in << ' ' << lenses.top << ' ' << lenses.bottom << ' ' << lenses.eye_offset_m << "\neye " << p->facts.eye_width << ' ' << p->facts.eye_height
				   << " flat " << p->facts.flat_width << ' ' << p->facts.flat_height << "\nhands " << with.pitch << ' ' << with.yaw << ' ' << with.roll << ' ' << with.x << ' ' << with.y << ' ' << with.z << '\n';
				saved++;
				last = 0;
			}
			if ((every != 0 && now >= draw) || save.exchange(false)) {
				draw = now + static_cast<uint64_t>(every) * 1000000;
				app.Save(*p, folder + "/" + std::to_string(second) + ".ppm");
				saved++;
				last = 0; // (that took its time)
			}
		}
		all += pictures;
		const auto status = app.session.Status();
		const auto each   = static_cast<double>(std::max(pictures, 1));
		marks.Agreed(status.agreed, NowUs());
		std::printf("%d s: link %d problem %d, %d pictures (%d with holes) in %s%s, %ux%u flat %ux%u an eye %u+%u tables, %.1f Mbit/s, coding %.2f ms (most %.2f), longest gap %.1f ms, %d pieces of sound\n", second,
		            static_cast<int>(status.link), static_cast<int>(status.problem), pictures, holes, KytyLink::IsFullColour(app.facts.codec) ? "4:4:4" : "4:2:0",
		            app.facts.colour == KytyLink::Colour::Hdr10 ? " HDR" : app.facts.bits > KytyLink::USUAL_BITS ? " with 10 bits" : "", app.facts.flat_width, app.facts.flat_height, app.facts.eye_width, app.facts.eye_height, app.facts.columns,
		            app.facts.rows, static_cast<double>(bytes) * 8e-6, static_cast<double>(code_us) / each / 1000.0, static_cast<double>(code_most) / 1000.0, static_cast<double>(gap) / 1000.0, sounds);
		std::fflush(stdout);
		if (!app.IsConnected() && second % 15 == 0) { // (the title is still starting)
			app.Connect();
		}
	}
	talks = false;
	presses = false;
	presser.join();
	talker.join();
	std::printf("watched: %d pictures, %d saved\n", all, saved);
	std::fflush(stdout);
	app.session.Disconnect();
	if (kept) {
		std::fflush(marks_to.get()); // (what was seen of the title is not to depend on what follows)
		ReadKept(app, *kept, marks);
		kept.reset();
	}
	return all != 0 ? 0 : 1;
}

// "link_host_tests read FOLDER [NUMBER]": the marks once more, of the pictures that a watch which ended early has left there; FOLDER/strips.txt is to be put behind its fkat.txt. NUMBER: that picture
// goes to FOLDER/picture.ppm.
int ReadAgain(const std::string& folder, uint32_t number) {
	App        app;
	Kept       kept(folder + "/pictures.bin", false);
	std::FILE* to = std::fopen((folder + "/strips.txt").c_str(), "wb");
	CHECK(to != nullptr);
	KytyLink::FkatFile marks(to);
	ReadKept(app, kept, marks, folder + "/picture.ppm", number);
	return std::fclose(to);
}

// The lines of KYTY_FKAT for all cases, each in a file of its own: what was taken was coded and given to be sent, or it is said why not.
void TheLines(const std::filesystem::path& folder) {
	std::map<std::string, int> count;
	int                        open = 0;
	for (const auto& one: std::filesystem::directory_iterator(folder)) {
		std::ifstream         file(one.path());
		std::set<std::string> taken, over;
		for (std::string line; std::getline(file, line);) {
			std::istringstream words(line);
			std::string        kind, at, first, second, what;
			words >> kind >> at >> first >> second >> what;
			count[kind + (kind == "S" ? what : "")]++;
			if (kind == "S" && what == "taken") {
				taken.insert(second);
			} else if (kind == "K" || kind == "X") {
				over.insert(first);
			}
		}
		for (const auto& number: taken) {
			open += over.contains(number) ? 0 : 1;
		}
	}
	std::printf("lines of the marks: %d taken, %d spare, %d coded, %d not sent, %d without a word\n", count["Staken"], count["Sspare"], count["K"], count["X"], open);
	CHECK(count["Staken"] > 100 && count["K"] > 100 && count["H"] > 0);
	CHECK(open < 100); // (those that were under way when an app went)
}

// The same with the app's pictures by the compute pass: main turns KYTY_KYTYLINK_PASS on for a case with such a name, before anybody asks for the settings.
template <void (*CASE)(Gpu&)>
void ByPass(Gpu& gpu) {
	CHECK(Link::Asked().by_pass);
	CASE(gpu);
	const auto ways = Link::GetScreenWays();
	std::printf("the app's pictures: %llu by the pass%s, %llu drawn, %llu refused\n", (unsigned long long)ways.by_pass, gpu.own_queue ? " on a queue of its own" : "", (unsigned long long)ways.drawn, (unsigned long long)ways.refused);
	CHECK(ways.by_pass > 30 && ways.by_pass > ways.drawn && (gpu.own_queue || ways.refused == 0));
	CHECK(CASE != Flat || ways.drawn > 0); // (with the title's second port over it)
}
// A generator that needs the graphics queue, as FSR 3 and Kyty's MAKO do, beside the presenter's passes on its own queue: each made picture is the frame before on the left and the new one on
// the right. The passes put marks into both and read them, so the frame before has them by the time the generator reads it, in another layout than it was left in. With and without
// KYTY_PRESENT_DETOUR_NEEDS. On the driver for the processor the right pictures alone say little: this is a case for Vulkan's validation layer, too, with checks between submissions.
// KYTY_TEST_LEAVE_OUT_A_NEED=1: the generator does not say that it reads the frame before. The layer has to report that; if it does not, its silence means nothing.
void ByTurns(Gpu& gpu) {
	setenv("KYTY_FKAT_PASS", "1", 1);
	constexpr uint32_t W = 640, H = 360, N = 4;
	constexpr auto     FORMAT = vk::Format::eR8G8B8A8Unorm;
	if (!gpu.writes_without_format || !MarkPass::Takes(gpu.graphics, FORMAT)) {
		std::printf("no compute pass writes marks here\n");
		return;
	}
	struct Halves final: FrameGen::Driver {
		Halves(CommandScheduler& scheduler, bool all): Driver(scheduler), says_all(all) {}
		const bool says_all;
		void       Reset() override {}
		Between    Generate(Frame&) override { return {}; }
		bool       TakeGuides(Picture::FrameGen::GuideFrame*, uint64_t) override { return false; }
		bool       Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame&, bool) override {
			if (says_all) {
				Use(a);
			}
			Use(b);
			for (auto* f: {&a, &b}) {
				f->Transit(command, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
			}
			from = {&a, &b};
			return true;
		}
		bool GenerateAt(vk::CommandBuffer command, Frame&, Frame& generated, float) override {
			for (int32_t i = 0; i < 2; i++) {
				vk::ImageCopy half {};
				half.srcSubresource = half.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
				half.srcOffset = half.dstOffset = vk::Offset3D {i * static_cast<int32_t>(W / 2), 0, 0};
				half.extent                     = vk::Extent3D {W / 2, H, 1};
				command.copyImage(from[static_cast<size_t>(i)]->image.image, vk::ImageLayout::eTransferSrcOptimal, generated.image.image, vk::ImageLayout::eTransferDstOptimal, half);
			}
			return true;
		}
		[[nodiscard]] CommandScheduler::Behind Behind() const override { return CommandScheduler::Behind::Named; }
		void                                   Sent(uint64_t) override {}
		std::array<Frame*, 2>                  from {};
	};
	const MarkPass pass(gpu.graphics);
	const Pixels   pixels(gpu, vk::DeviceSize {W} * H * 4, 2 * N);
	const auto     colour = [](uint64_t n) { return std::array {static_cast<uint8_t>(n * 51 % 256), static_cast<uint8_t>(255 - n * 17 % 256), static_cast<uint8_t>(n % 5 * 51), uint8_t {255}}; };
	const auto     at     = [&](uint32_t place, uint32_t x, uint32_t y) {
        std::array<uint8_t, 4> is {};
        std::memcpy(is.data(), pixels.Of(place) + (size_t {y} * W + x) * 4, 4);
        return is;
	};
	for (const bool named: {false, true}) {
		CommandScheduler presents(*gpu.renderer, gpu.graphics, CommandScheduler::Work::Presents), maker(*gpu.renderer, gpu.graphics);
		presents.DetoursWaitForNamed(named);
		const bool                      whole = std::getenv("KYTY_TEST_LEAVE_OUT_A_NEED") == nullptr;
		Halves                          halves(presents, whole);
		std::array<Presenter::Frame, N> reals, mades;
		std::array<uint64_t, N>         filled {};
		uint64_t                        shown = 0;
		// (outside the marks: their strip is at the top, their bar at the left edge, the small bar of the title's own below the strip)
		const auto look = [&](uint64_t n) {
			const auto place = static_cast<uint32_t>(n % N);
			CHECK(at(place, W / 2 - 9, H - 9) == colour(n - 1) && at(place, W - 9, H - 9) == colour(n));
			CHECK(at(N + place, W / 2 - 9, H - 9) == colour(n) && at(N + place, W - 9, H - 9) == colour(n));
		};
		// By a pass: marks into it, and then it is read, as the display's pass and the app's do.
		const auto show = [&](Presenter::Frame& f, uint32_t place, uint64_t made) {
			auto&      command = presents.BeginCommand();
			const auto cmd     = command.Handle();
			f.EnsureView(gpu.graphics);
			f.Transit(cmd, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite);
			f.mark       = Fkat::OfTitle({W, H});
			f.mark.shown = ++shown;
			pass.Record(cmd, f.view, Fkat::FillsOf({{0, 0}, {W, H}}, 0, f.mark, Fkat::Part::Blocks));
			f.Transit(cmd, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eTransferRead);
			pixels.Take(cmd, f.image.image, vk::ImageLayout::eGeneral, W, H, place);
			f.Transit(cmd, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
			presents.After(maker, made); // (as Frame::WhenMade, which knows the title's scheduler only)
			f.present_tick = presents.Submit();
		};
		constexpr uint64_t PICTURES = 48;
		for (uint64_t n = 1; n <= PICTURES; n++) {
			const auto place = static_cast<uint32_t>(n % N);
			auto &     real = reals[place], &made = mades[place];
			// The pool's rule: what was in the frame before is over.
			presents.Wait(std::max(real.present_tick, made.present_tick));
			maker.Wait(filled[place]);
			if (n > N + 1) {
				look(n - N);
			}
			auto& fill = maker.BeginCommand();
			real.Configure(gpu.graphics, {W, H}, FORMAT);
			const auto c = colour(n);
			real.Clear(fill, vk::ClearColorValue {std::array {static_cast<float>(c[0]) / 255, static_cast<float>(c[1]) / 255, static_cast<float>(c[2]) / 255, 1.0f}});
			filled[place] = maker.Submit();
			if (n == 1) {
				show(real, N + place, filled[place]);
				continue;
			}
			auto&      command = presents.BeginCommand(true, halves.Behind());
			const auto cmd     = command.Handle();
			made.Configure(gpu.graphics, {W, H}, FORMAT);
			halves.Use(made);
			made.Transit(cmd, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
			auto& before = reals[(n - 1) % N];
			CHECK(halves.Give(cmd, before, real, {}, true) && halves.GenerateAt(cmd, real, made, 0.5f));
			halves.Submitted(presents.Submit());
			CHECK(!whole || (made.present_tick == before.present_tick && before.present_tick == real.present_tick));
			show(made, place, 0); // (by the generator, on this scheduler)
			show(real, N + place, filled[place]);
		}
		presents.Wait(presents.CurrentTick() - 1);
		maker.Wait(maker.CurrentTick() - 1);
		look(PICTURES);
		CHECK(presents.OwnQueue() == gpu.own_queue && presents.Detours() == (gpu.own_queue ? PICTURES - 1 : 0));
		std::printf("by turns, %s: %llu pictures made on the graphics queue, %llu of them behind a pass%s\n", named ? "needs" : "all", static_cast<unsigned long long>(presents.Detours()),
		            static_cast<unsigned long long>(presents.DetoursThatWaited()), gpu.own_queue ? "" : " (there is no other queue here)");
		for (auto* frames: {&reals, &mades}) {
			for (auto& f: *frames) {
				gpu.graphics.device.destroyImageView(f.view, nullptr);
				if (f.image.image != nullptr) {
					gpu.graphics.DeleteImage(f.image);
				}
			}
		}
	}
}

// With it go the pads of that app alone: for the title they are at rest and taken, as all are behind Kyty's Home menu.
void TheirMenuHasThePads(Gpu& gpu) {
	using namespace KytyLink;
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	CHECK(SDL_Init(SDL_INIT_GAMEPAD | SDL_INIT_AUDIO));
	setenv("KYTY_PAD_PROFILES", (std::filesystem::temp_directory_path() / ("link-host-pads-" + std::to_string(getpid()))).c_str(), 1);
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	options.keyboard_player  = 4; // (else player 1 is connected without a pad)
	Config::Load(options);
	Controller::Initialize();
	CHECK(Controller::PadInit() == 0 && Controller::PadOpen(Config::GetUserId(), 0, 0, nullptr) == 1 && Controller::PadOpen(Config::GetPlayerUserId(1), 0, 0, nullptr) == 2);
	const auto until = [](const std::function<bool()>& is, int ms = COMES) {
		return Within(ms, [&] {
			Pump();
			return is();
		});
	};
	constexpr uint32_t TAKEN = Controller::PAD_BUTTON_INTERCEPTED, CROSS = Controller::PAD_BUTTON_CROSS, CIRCLE = Controller::PAD_BUTTON_CIRCLE;
	const auto         reads = [](int player, uint32_t buttons, int stick) { // by both ways that a title has
        Controller::PadData all[64] {};
        const int           n  = Controller::PadRead(player, all, 64);
        const auto          is = Pad(player);
        CHECK(n > 0 && ((all[n - 1].buttons ^ is.buttons) & TAKEN) == 0);
        return is.connected && is.buttons == buttons && std::abs(is.left_stick_x - stick) <= 1; // (SDL's middle is 127, that of a pad nobody has touched 128)
	};
	auto                       here = std::make_shared<Here>();
	Controller::VirtualPadKind kind {.name = "Here"};
	kind.buttons = (1u << SDL_GAMEPAD_BUTTON_MISC1) - 1;
	CHECK(here->plug.Plug(kind, here) && until([&] { return Controller::PadPlayer(here->plug.Id()) == 0; }));

	Link::Start(gpu.graphics);
	App app;
	app.can.player = 2;
	app.Connect();
	CHECK(until([&] { return app.IsConnected(); }));
	auto&          pads = app.session.Pads();
	PadDescription xbox {.pad = 1, .maker = 0x045e, .product = 0x0b12, .type = SDL_GAMEPAD_TYPE_XBOXONE, .can = PAD_MOTORS};
	std::strcpy(xbox.name.data(), "Xbox pad");
	PadState   state;
	const auto press = [&](PadButton button, bool down) {
		state.Set(button, down);
		pads.State(1, state);
	};
	const auto plug = [&] {
		state.presses = {};
		pads.Describe(xbox);
		pads.State(1, state);
	};
	state.sticks[0] = 32767;
	press(PadButton::South, true);
	plug();
	CHECK(until([&] { return reads(2, CROSS, 255); }) && reads(1, 0, 128));
	// An app that goes on saying what is held. The other player is at the TV, and his presses count.
	app.session.Covered(true);
	CHECK(until([&] { return reads(2, TAKEN, 128); }));
	here->Hold(SDL_GAMEPAD_BUTTON_SOUTH, true);
	press(PadButton::East, true);
	CHECK(until([&] { return reads(1, CROSS, 128); }) && !until([&] { return !reads(2, TAKEN, 128); }, 150));
	// The switch is the Home menu's, and counts at once. Without it the presses are the menu's all the same.
	MenuPause::Set(false);
	CHECK(reads(2, 0, 128) && reads(1, CROSS, 128));
	MenuPause::Set(true);
	CHECK(reads(2, TAKEN, 128));
	// Both are still held when it closes: the stick is with the title again, and a button when it is pressed anew.
	app.session.Covered(false);
	CHECK(until([&] { return reads(2, 0, 255); }) && !until([&] { return !reads(2, 0, 255); }, 150));
	press(PadButton::East, false);
	press(PadButton::South, false);
	CHECK(!until([&] { return !reads(2, 0, 255); }, 50));
	press(PadButton::East, true);
	CHECK(until([&] { return reads(2, CIRCLE, 255); }));
	// The connection is lost without a word, and the menu is closed when the app is back.
	app.session.Covered(true);
	CHECK(until([&] { return reads(2, TAKEN, 128); }));
	const auto old = app.session.Status().connection;
	CHECK(CutAt(Link::Asked().port));
	app.session.Covered(false);
	CHECK(until([&] { return Pad(2).buttons == 0 && !Pad(2).connected; }) && reads(1, CROSS, 128));
	CHECK(until([&] {
		const auto now = app.session.Status().connection;
		return app.IsConnected() && now != 0 && now != old;
	}));
	press(PadButton::East, false);
	plug();
	CHECK(until([&] { return reads(2, 0, 255); }));
	// It leaves while the menu is open. The pad that plays on in its place is not taken.
	app.session.Covered(true);
	CHECK(until([&] { return reads(2, TAKEN, 128); }));
	app.session.Disconnect();
	CHECK(until([&] { return Pad(2).buttons == 0 && !Pad(2).connected; }) && Controller::PadJoin(here->plug.Id(), 1) && until([&] { return Pad(2).connected; }) && (Pad(2).buttons & TAKEN) == 0);
	Link::Stop();
	here->plug.Unplug();
	Pump();
	Controller::Shutdown();
	SDL_Quit();
}

// A title's port with 8 channels, and an app whose device has loudspeakers for them, for 5.1 only, or for two (KYTY_KYTYLINK_SURROUND: main turns it on for InSurround). SDL's driver that plays nothing.
void TheSound(Gpu& gpu, bool surround) {
	namespace Surround = Audio::Surround;
	CHECK(Link::Asked().surround == surround);
	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
	Audio::Initialize();
	Link::Start(gpu.graphics);
	Title title(gpu);
	title.Begin();
	constexpr uint32_t FRAMES = 256;
	const int          port   = Audio::AudioInternal::AudioOutOpen(0, FRAMES, 48000, Audio::AudioInternal::Format::Float8ChStd);
	CHECK(port > 0 && Audio::TitleOutputChannels() == 2);
	std::atomic<bool> over = false;
	std::thread       plays([&] { // each channel has a level of its own
		std::vector<float> block(size_t {FRAMES} * 8);
		for (size_t i = 0; i < block.size(); i++) {
			block[i] = 0.05f * static_cast<float>(i % 8 + 1);
		}
		const Audio::AudioInternal::OutputParam param {.handle = port, .data = block.data()};
		while (!over) {
			(void)Audio::AudioInternal::AudioOutOutputs(&param, 1);
		}
	});
	App app;
	app.can.sound_channels = 8;
	app.Connect();
	std::vector<int> levels; // of the last piece, in hundredths
	const auto       comes = [&](std::vector<int> want) {
		const bool is = Within(COMES, [&] {
			for (KytyLink::SoundToPlay piece; app.session.Player().TakeSound(NowUs(), piece);) {
				levels.assign(piece.format.channels, 0);
				for (size_t c = 0; c < levels.size(); c++) {
					int16_t value = 0;
					std::memcpy(&value, piece.bytes.data() + c * 2, 2);
					levels[c] = static_cast<int>(std::lround(value / 327.67));
				}
			}
			return levels == want;
		});
		if (!is) {
			std::printf("the last piece has %zu channels:", levels.size());
			for (const int level: levels) {
				std::printf(" %d", level);
			}
			std::printf("\n");
		}
		return is;
	};
	const auto told = [](int app_has, int title_is_told) { return Within(COMES, [&] { return Surround::App() == app_has && Surround::Told() == title_is_told; }); };
	// 0.05 + 0.7071 * (0.15 + 0.25 + 0.35) and 0.1 + 0.7071 * (0.15 + 0.3 + 0.4)
	const std::vector<int> stereo {58, 70}, six {5, 10, 15, 20, 42, 49}, eight {5, 10, 15, 20, 25, 30, 35, 40};
	CHECK(comes(surround ? eight : stereo) && told(surround ? 8 : 0, surround ? 8 : 0) && Audio::TitleOutputChannels() == (surround ? 8 : 2) && Audio::DetectedOutputChannels() == 2);
	app.can.sound_channels = 6; // other loudspeakers
	app.session.Wish(app.can);
	CHECK(comes(surround ? six : stereo) && told(surround ? 6 : 0, surround ? 6 : 0));
	app.can.player = 0; // he only watches: the title is told of this machine's
	app.session.Wish(app.can);
	CHECK(told(surround ? 6 : 0, 0) && comes(surround ? six : stereo));
	app.can.player         = 1;
	app.can.sound_channels = 2; // headphones
	app.session.Wish(app.can);
	CHECK(comes(stereo) && told(0, 0));
	app.can.sound_channels = 8;
	app.session.Wish(app.can);
	CHECK(comes(surround ? eight : stereo));
	app.session.Disconnect();
	CHECK(told(0, 0) && Within(COMES, [&] { return title.drawn > 60; }));
	app.Connect();
	CHECK(comes(surround ? eight : stereo));
	Link::Stop(); // with the app still there
	CHECK(Surround::App() == 0 && Surround::Told() == 0);
	over = true;
	plays.join();
	Audio::AudioInternal::AudioOutClose(port);
	title.End();
}
void InSurround(Gpu& gpu) { TheSound(gpu, true); }
void InStereo(Gpu& gpu) { TheSound(gpu, false); }

constexpr auto FlatByPass = ByPass<Flat>, InHdrByPass = ByPass<InHdr>, InFullColourByPass = ByPass<InFullColour>;

#define CASE(name) {#name, name}
constexpr SideBySide::Case<void (*)(Gpu&)> CASES[] = { // in three groups: QUIET. In each the longest first
	CASE(NeverWorks), CASE(InFullColour), CASE(InFullColourByPass), CASE(NoFullColour), CASE(ThePads), CASE(AtTheService), CASE(ClosedFromAfar), CASE(ByACode),
	CASE(ThePortIsTaken), CASE(TheServiceStaysAway), CASE(Flat), CASE(AsItIsSeen), CASE(InTheHeadset), CASE(InHdr), CASE(MadeOnes),
	CASE(ByThePlayersWish), CASE(EndWithoutTheGpu), CASE(Effects), CASE(NoRoom), CASE(TheAppsScreen), CASE(TakesNone), CASE(Marks), CASE(MarksByPass), CASE(PictureByPass), CASE(ByTurns), CASE(FlatByPass), CASE(InHdrByPass), CASE(TheChosenPlayer), CASE(AnotherPlays), CASE(FiguresAtAHand), CASE(TheirMenu), CASE(TheirMenuHasThePads), CASE(InSurround), CASE(InStereo)};
#undef CASE
// NeverWorks takes the codec's library away for a while: nobody beside it. Then those who want full colour, for which the library measures the way of each picture, and a thread that waits
// for a processor is a slow network to it: beside them only cases that mostly wait. Then those who paint much.
constexpr size_t QUIET = 8;

} // namespace

int main(int argc, char** argv) {
	static Common::Subsystems subsystems;
	Common::InitializeThreads();
	subsystems.Initialize<Config::Lifecycle>();
	Config::ConfigOptions options;
	options.printf_direction = Config::LogDirection::Silent;
	Config::Load(options);
	subsystems.Initialize<Log::Lifecycle>();

	if (argc > 1 && std::strcmp(argv[1], "serve") == 0) {
		setenv("KYTY_KYTYLINK", "1", 1);
		static Gpu gpu; // (the emulator's own threads have no end here)
		std::_Exit(Serve(gpu, argc > 2 ? std::atoi(argv[2]) : 0, argc > 3 && std::strcmp(argv[3], "eyes") == 0));
	}
	if (argc > 3 && std::strcmp(argv[1], "watch") == 0) {
		const auto has = [&](std::string_view word) { return argc > 5 && std::find(argv + 5, argv + argc, word) != argv + argc; };
		WatchWish  wish {.eyes = has("eyes") || has("eyes-without-gaze"), .gaze = has("eyes"), .fine = has("fine"), .full = has("full"), .hdr = has("hdr"), .fkat = has("fkat"), .still = has("still"), .fingers = has("fingers"), .pacing = has("pacing")};
		for (int i = 5; i < argc; i++) {
			(void)(std::sscanf(argv[i], "rate=%u", &wish.rate) + std::sscanf(argv[i], "kbit=%u", &wish.kbit) + std::sscanf(argv[i], "size=%ux%u", &wish.width, &wish.height));
		}
		const int code = Watch(std::atoi(argv[2]), argv[3], argc > 4 ? std::atoi(argv[4]) : 0, wish);
		std::fflush(stdout);
		std::_Exit(code);
	}
	if (argc > 2 && std::strcmp(argv[1], "read") == 0) {
		std::_Exit(ReadAgain(argv[2], argc > 3 ? static_cast<uint32_t>(std::atoi(argv[3])) : 0));
	}
	const auto config = std::filesystem::temp_directory_path() / ("link-host-tests-" + std::to_string(getpid()));
	int        code   = 0;
	if (argc < 2) {
		setenv("LINK_HOST_TESTS_LINES", config.c_str(), 1);
		setenv("LP_NUM_THREADS", "2", 0); // (the driver for the processor takes one for each of its cores, and here are several such drivers)
		std::filesystem::create_directories(config);
		for (const auto& group: {std::span(CASES).first(1), std::span(CASES).subspan(1, QUIET), std::span(CASES).subspan(1 + QUIET)}) {
			code = code != 0 ? code : SideBySide::All(group);
		}
		if (code == 0) {
			TheLines(config);
			std::printf("LinkHostTests: ok\n");
		}
		std::filesystem::remove_all(config);
		return code;
	}
	const auto* const mine = SideBySide::Mine(argv[1], std::span(CASES), code);
	if (mine == nullptr) {
		return code;
	}
	const char* const lines = std::getenv("LINK_HOST_TESTS_LINES");
	setenv("KYTY_KYTYLINK", "1", 1);
	setenv("KYTY_KYTYLINK_BITS", "10", 1);
	setenv("KYTY_KYTYLINK_AT", "127.0.0.1", 1);
	setenv("KYTY_KYTYLINK_PORT", std::to_string(OwnPort(0)).c_str(), 1);
	setenv("KYTY_KYTYLINK_TELLS_AT", ("127.0.0.1:" + std::to_string(OwnPort(1))).c_str(), 1);
	setenv("XDG_CONFIG_HOME", config.c_str(), 1);
	setenv("KYTY_FKAT", "1", 1);
	setenv("KYTY_KYTYLINK_PASS", std::string_view(mine->name).ends_with("ByPass") ? "1" : "0", 1);
	setenv("KYTY_KYTYLINK_SURROUND", mine->run == InSurround ? "1" : "0", 1);
	setenv("KYTY_FRAMEGEN_PACE_LOG", ((lines != nullptr ? std::filesystem::path(lines) / mine->name : config / "fkat").string() + ".txt").c_str(), 1);
	std::filesystem::create_directories(Link::Asked().folder);
	std::filesystem::permissions(Link::Asked().folder, std::filesystem::perms::owner_all);
	const auto secret = std::filesystem::path(Link::Asked().folder) / "secret"; // (the other way in, for the tests that are not about who may)
	std::ofstream(secret) << std::string(64, 'a') << "\n";
	std::filesystem::permissions(secret, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
	std::string why;
	if (!Link::Coder::IsThere(why)) {
		std::printf("LinkHostTests: %s\n", why.c_str());
		CHECK(!"the stand-in lies beside the test");
	}
	Gpu gpu;
	if (mine->run != NeverWorks) { // (which is about a codec that was not loaded before)
		Link::Coder           coder(gpu.graphics);
		VulkanImage           images[Link::Coder::SLOTS];
		const Link::Coder::Images all {&images[0], &images[1], &images[2], &images[3]};
		const auto            made = coder.Make(256, 256, false, false, false, all, why);
		coder.Close(all);
		if (made != Link::Coder::Made::Yes) {
			NothingToTest(why.c_str());
		}
	}
	mine->run(gpu);
	if (!Link::Asked().by_pass) { // the draws alone, and with a picture for an app there were some
		const auto ways = Link::GetScreenWays();
		CHECK(ways.by_pass == 0 && ways.refused == 0 && (ways.drawn > 30 || (mine->run != Flat && mine->run != InHdr && mine->run != InFullColour)));
	}
	auto& log = Picture::Control::ThePaceLog();
	for (int i = 0; i < 300; i++) {
		log.Words('Z', "0"); // (so that all is on the disk)
	}
	std::filesystem::remove_all(config);
	std::fflush(stdout);
	std::_Exit(0); // (the emulator's own threads have no end here)
}
