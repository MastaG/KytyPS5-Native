#include "graphics/picture/framegen/lsfg/link.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"

#include <chrono>
#include <cstdio>
#include <unistd.h>
#include <utility>

namespace Picture::FrameGen::Lsfg {
namespace {
constexpr int kWatchMs = 250, kStuckMs = 3000; // (as long as for MAKO FG's program)
} // namespace

Link::Link(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, Settings settings, const Api* api)
    : m_graphics(graphics), m_scheduler(scheduler), m_errands(errands), m_settings(std::move(settings)), m_api(api) {}

void Link::Fail(const std::string& why) {
	if (m_failed.exchange(true)) return;
	std::fprintf(stderr, "[LSFG] off: %s\n", why.c_str());
}

// ---- PRESENT

void Link::Start() {
	m_errands.Add([self = shared_from_this()] { return self->StepStart(); });
}

void Link::Open(vk::Extent2D extent, bool hdr, uint64_t last_tick) {
	m_ready.store(false);
	m_errands.Add([self = shared_from_this(), extent, hdr, last_tick] { return self->StepClose(last_tick) && self->StepOpen(extent, hdr); });
}

void Link::End(uint64_t last_tick) {
	m_leaving.store(true);
	m_errands.Add([self = shared_from_this(), last_tick] { return self->StepEnd(last_tick); });
}

void Link::RecordInHudless(VkCommandBuffer command, const HudPass::Hudless& from, uint32_t source) const {
	m_copy.FromProgram(command, m_scheduler.RecordingFamily(), m_images[source].image, VK_ACCESS_SHADER_WRITE_BIT);
	m_hud.Take(command, from, m_images[source].view, m_extent);
	m_copy.ToProgram(command, m_scheduler.RecordingFamily(), m_images[source].image, VK_ACCESS_SHADER_WRITE_BIT);
}

// (The barrier before it also covers what RecordOut wrote. The model has given the source back: the submission waits for its frame.)
void Link::RecordHud(VkCommandBuffer command, HudPass::Paste from, uint32_t source, VkImageView shown) const {
	from.hudless = m_images[source].view;
	m_copy.FromProgram(command, m_scheduler.RecordingFamily(), m_images[source].image, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
	m_hud.PutBack(command, from, shown, m_extent);
	m_copy.ToProgram(command, m_scheduler.RecordingFamily(), m_images[source].image, VK_ACCESS_SHADER_READ_BIT);
}

// ---- The stage's thread

std::string Link::Prepare() {
	if (m_api == nullptr) {
		if (m_settings.library.empty()) return "libkyty-lsfg.so is not on this PC (tools/kyty-lsfg/README.md)";
		if (m_settings.dll.empty()) return "Lossless.dll is not on this PC: it comes with Lossless Scaling, from Steam (or KYTY_FRAMEGEN_LSFG_DLL names it)";
	}
	if (!m_graphics.external_semaphore_fd_enabled) return "the device has no VK_KHR_external_semaphore_fd";
	if (const char* missing = m_vk.Load(m_device)) return std::string("missing Vulkan function ") + missing;
	if (!m_copy.Create() || !m_hud.Create()) return "its copy passes could not be created";
	std::string why;
	if (m_api == nullptr) m_api = Api::Load(m_settings.library, &why);
	return m_api != nullptr ? m_backend.Start(*m_api, Host::Of(m_graphics), m_settings) : why;
}

bool Link::StepStart() {
	if (m_leaving.load()) return true;
	const double since = MonoSec();
	if (const std::string why = Prepare(); !why.empty()) {
		Fail(why);
		return true;
	}
	m_watch = std::thread([this] { Watch(); });
	std::fprintf(stderr, "[LSFG] ready in %.0f ms: %s, %s\n", (MonoSec() - since) * 1e3, m_settings.library.c_str(), m_settings.dll.c_str());
	m_ready.store(true, std::memory_order_release);
	return true;
}

std::string Link::MakeContext() {
	if (m_hdr && !m_backend.TakesHdr10()) return "it takes no HDR10 frames on this driver";
	const VkFormat  format = m_hdr ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_UNORM;
	Backend::Shared shared;
	const bool      made = m_images[0].Create(m_vk, m_graphics, m_extent, format, &shared.sources[0]) &&
	                  m_images[1].Create(m_vk, m_graphics, m_extent, format, &shared.sources[1]) &&
	                  m_images[kOutput].Create(m_vk, m_graphics, m_extent, format, &shared.output) && m_timeline.Create(&shared.timeline);
	if (made) return m_backend.Open(shared, m_extent.width, m_extent.height, m_hdr, m_settings);
	for (const int fd: {shared.sources[0], shared.sources[1], shared.output, shared.timeline}) {
		if (fd >= 0) ::close(fd);
	}
	return "the shared images could not be created";
}

bool Link::StepOpen(vk::Extent2D extent, bool hdr) {
	if (m_leaving.load() || Failed()) return true;
	m_extent = extent;
	m_hdr    = hdr;
	if (const std::string why = MakeContext(); !why.empty()) {
		Fail(why);
		return true;
	}
	std::fprintf(stderr, "[LSFG] frames %ux%u %s, the %s model, flow scale %.2f (asked for %.2f), %s\n", extent.width, extent.height, hdr ? "HDR10" : "SDR",
	             m_settings.performance ? "Performance" : "Quality", static_cast<double>(m_backend.Flow()), static_cast<double>(m_settings.flow),
	             m_settings.half ? "FP16" : "FP32");
	m_ready.store(true, std::memory_order_release);
	return true;
}

// PRESENT's work first: the model's own is before its last part, or was given up by the watch.
bool Link::StepClose(uint64_t last_tick) {
	if (!m_scheduler.IsFree(last_tick)) return false;
	m_backend.Close();
	if (m_vk.vkDestroyImage != nullptr) {
		for (auto& i: m_images) i.Destroy(m_vk, m_device);
		m_timeline.Destroy();
	}
	return true;
}

bool Link::StepEnd(uint64_t last_tick) {
	if (!StepClose(last_tick)) return false;
	if (m_watch.joinable()) {
		{
			std::lock_guard lock(m_watch_mutex);
			m_watch_ends = true;
		}
		m_watch_over.notify_one();
		m_watch.join();
	}
	m_backend.Destroy();
	m_hud.Destroy();
	m_copy.Destroy();
	return true;
}

void Link::Watch() {
	std::unique_lock lock(m_watch_mutex);
	while (!m_watch_over.wait_for(lock, std::chrono::milliseconds(kWatchMs), [this] { return m_watch_ends; })) {
		if (!m_timeline.Stuck(kStuckMs / kWatchMs)) continue;
		Fail("it did not finish a frame");
		m_timeline.Release();
	}
}

} // namespace Picture::FrameGen::Lsfg
