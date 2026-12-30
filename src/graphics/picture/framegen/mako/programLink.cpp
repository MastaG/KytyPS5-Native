#include "graphics/picture/framegen/mako/programLink.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"

#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <utility>

namespace Picture::FrameGen::Mako {

using Protocol::Encoding;

ProgramLink::ProgramLink(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, ProgramSettings settings)
    : m_graphics(graphics), m_scheduler(scheduler), m_errands(errands), m_settings(std::move(settings)), m_copy(m_vk, m_device),
      m_latency([this](uint64_t value, uint64_t ns) { return Failed() ? Timeline::Wait::Gone : m_timeline.WaitFor(value, ns); }) {}

void ProgramLink::Fail(const std::string& why, Ended how) {
	Over none = Over::No;
	if (!m_end.compare_exchange_strong(none, how == Ended::Late ? Over::Late : how == Ended::Refused ? Over::Refused : Over::Failed)) return;
	const Ended end = HowEnded();
	std::fprintf(stderr, "[MAKO FG] %s: %s\n", end == Ended::Late ? "given up for now" : end == Ended::Refused ? "off for frames of this size" : "off", why.c_str());
}
// Not in Fail: a program that is alive signals its values itself, later, and a timeline takes no value twice.
void ProgramLink::Gone(const std::string& why, Ended how) {
	Fail(why, how);
	m_timeline.Release();
}

// ---- PRESENT

void ProgramLink::Start() {
	m_errands.Add([self = shared_from_this()] { return self->StepStart(); });
}

void ProgramLink::Open(vk::Extent2D extent, Encoding encoding, uint64_t last_tick) {
	m_ready.store(false);
	m_errands.Add([self = shared_from_this(), extent, encoding, last_tick, closed = false]() mutable {
		closed = closed || self->StepClose(last_tick);
		return closed && self->StepOpen(extent, encoding);
	});
}

void ProgramLink::AwaitAnswer(std::optional<uint64_t> frame) {
	BeginWait();
	m_ready.store(false);
	m_errands.Add([self = shared_from_this(), frame, answered = false]() mutable { return self->StepAwait(frame, &answered); });
}

void ProgramLink::End(uint64_t last_tick) {
	m_leaving.store(true);
	m_errands.Add([self = shared_from_this(), last_tick] { return self->StepEnd(last_tick); });
}

// ---- The stage's thread

bool ProgramLink::IsOver(const std::string& why) {
	Fail(why);
	return true;
}

bool ProgramLink::HandBack() {
	m_ready.store(true, std::memory_order_release);
	return true;
}

std::string ProgramLink::Prepare() {
	if (m_settings.host.empty()) {
		return "no mako-fg-host: KYTY_MAKO_FG_HOST is not set and MAKO FG's program is not downloaded (choosing Original MAKO FG program on the MAKO FG variant row offers the download; or the Decky plugin's Setup tab)";
	}
	if (!m_graphics.external_semaphore_fd_enabled) return "the device has no VK_KHR_external_semaphore_fd";
	if (const char* missing = m_vk.Load(m_device)) return std::string("missing Vulkan function ") + missing;
	if (!m_copy.Create()) return "the copy pass could not be created";
	VkPhysicalDeviceIDProperties ids {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
	VkPhysicalDeviceProperties2  properties {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
	properties.pNext = &ids;
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties2(static_cast<VkPhysicalDevice>(m_graphics.physical_device), &properties);
	std::memcpy(m_gpu.device, ids.deviceUUID, sizeof(m_gpu.device));
	std::memcpy(m_gpu.driver, ids.driverUUID, sizeof(m_gpu.driver));
	return {};
}

bool ProgramLink::StepStart() {
	if (m_leaving.load()) return true;
	if (!std::exchange(m_prepared, true)) {
		if (const std::string why = Prepare(); !why.empty()) return IsOver(why);
	}
	std::string why;
	const auto  progress = m_host.Start(m_gpu, &why);
	if (progress == Progress::Later) return false;
	if (progress == Progress::Failed) {
		Fail(why, m_host.WasLate() ? Ended::Late : Ended::ForGood);
		return true;
	}
	// (PRESENT's queue stands still behind a frame that the program has promised and does not make: 3 s, and up to one look more.)
	m_host.Watch([this] { Gone("mako-fg-host ended"); },
	             [this] {
		             if (m_timeline.Stuck(static_cast<int>(kReplySeconds * 1000) / kWatchMs)) Gone("mako-fg-host did not finish a frame", Ended::Late);
	             });
	std::fprintf(stderr, "MAKO FG: program %s (%s), %s, GPU %d, motion period %d\n", m_settings.host.c_str(),
	             m_settings.host_named ? "KYTY_MAKO_FG_HOST" : "the downloaded one", m_host.Label().c_str(), m_host.Gpu(), m_settings.motion_period);
	return HandBack();
}

const char* ProgramLink::MakeContext(vk::Extent2D extent, Encoding encoding) {
	struct Files { // for the program, in its order: the context's socket, input A, input B, the timeline, the output. It gets copies
		std::array<int, Channel::kMaxFiles> fd {-1, -1, -1, -1, -1};
		~Files() {
			for (const int f: fd) {
				if (f >= 0) close(f);
			}
		}
	} files;
	m_extent              = extent;
	m_encoding            = encoding;
	const VkFormat format = encoding == Encoding::Hdr10Pq ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_UNORM;
	for (size_t i = 0; i < m_images.size(); i++) {
		if (!m_images[i].Create(m_vk, m_graphics, extent, format, &files.fd[i == kOutput ? 4 : 1 + i])) return "the shared images could not be created";
	}
	if (!m_timeline.Create(&files.fd[3])) return "the shared timeline could not be created";
	if (!m_context.Open(&files.fd[0])) return "socketpair failed";
	const auto open = Protocol::Open(m_host.Gpu(), encoding, extent.width, extent.height, m_settings.motion_period, m_settings.flow_percent);
	if (!m_host.Control().SendWithFiles(open, files.fd)) return "mako-fg-host stopped responding (open)";
	m_until = MonoSec() + kSetupSeconds;
	return nullptr;
}

bool ProgramLink::StepOpen(vk::Extent2D extent, Encoding encoding) {
	if (m_leaving.load() || Failed()) return true;
	if (!m_context.IsOpen()) {
		if (const char* what = MakeContext(extent, encoding)) return IsOver(what);
	}
	Protocol::Reply reply;
	const auto      answer = m_context.Receive(&reply, 0);
	if (answer == Channel::Answer::NotYet && MonoSec() < m_until) return false;
	if (answer == Channel::Answer::NotYet) {
		Fail("mako-fg-host did not open a context", Ended::Late);
		return true;
	}
	if (answer == Channel::Answer::Gone) return IsOver("mako-fg-host stopped responding (open)");
	if (reply.failed != 0) {
		Fail("open: " + Protocol::TextOf(reply), Ended::Refused);
		return true;
	}
	std::fprintf(stderr, "[MAKO FG] context %ux%u %s, motion period %d, flow %.3f, analysis %ux%u, %.0f MB shared\n", extent.width, extent.height,
	             encoding == Encoding::Hdr10Pq ? "HDR10 PQ" : "SDR 8-bit", m_settings.motion_period,
	             static_cast<double>(Protocol::FlowScale(m_settings.flow_percent, extent.height)), reply.first, reply.second,
	             3.0 * extent.width * extent.height * 4.0 / (1024.0 * 1024.0));
	return HandBack();
}

constexpr double kLookSec = 0.02; // the stage's thread looks so often while there are errands (Stage::Run)

void ProgramLink::BeginWait() {
	const double now = MonoSec();
	m_until          = now + kReplySeconds;
	m_next_look      = now + kLookSec;
	m_once_more      = false;
	if (m_settings.patient) m_still.Begin(ToUs(now));
}
bool ProgramLink::WaitGoesOn() {
	const double now = MonoSec();
	if (m_settings.patient) m_still.Look(ToUs(now), ToUs(std::exchange(m_next_look, now + kLookSec)));
	if (now < m_until) return true;
	// (PRESENT does not wait for this, and its queue only for the watch's time.)
	if (!m_settings.patient || m_once_more || !m_still.Since(ToUs(now)).Explains(kReplySeconds * 1e3)) return false;
	BeginWait();
	m_once_more = true;
	return true;
}

bool ProgramLink::StepAwait(const std::optional<uint64_t>& frame, bool* answered) {
	if (m_leaving.load() || Failed()) return true;
	const bool in_time = WaitGoesOn();
	const auto late    = [this](const char* why) { return Fail(why, Ended::Late), true; };
	if (!*answered) {
		Protocol::Reply reply;
		const auto      answer = m_context.Receive(&reply, 0);
		if (answer == Channel::Answer::NotYet) return in_time ? false : late("schedule: mako-fg-host stopped responding");
		if (answer == Channel::Answer::Gone) return IsOver("schedule: mako-fg-host has gone");
		if (reply.failed != 0) return IsOver("schedule: " + Protocol::TextOf(reply));
		*answered = true;
	}
	if (!frame || m_timeline.WaitFor(*frame, 0) == Timeline::Wait::Reached) return HandBack();
	return in_time ? false : late("mako-fg-host did not finish a frame");
}

// The process is in the background, and Kyty has no hold on it. One that hangs has its images as long as it does: whether it has gone is to be seen here.
void ProgramLink::LeaveContext() {
	if (m_settings.patient && !m_context.TheirsIsClosed()) {
		m_errands.LeaveBehind([context = std::make_shared<Channel>(std::move(m_context))] { return !context->TheirsIsClosed(); });
	}
	m_context.Close();
}

// The program closes its end once the context's GPU work has finished; for one that has failed nobody waits. Then the images go, when PRESENT's own
// work with them has finished too: that may wait for a last frame of the program's, or until the watch gives it up.
bool ProgramLink::StepClose(uint64_t last_tick) {
	if (m_context.IsOpen()) {
		if (!std::exchange(m_closing, true)) {
			m_context.StopSending();
			BeginWait();
		}
		if (!Failed() && !m_context.TheirsIsClosed()) {
			if (WaitGoesOn()) return false;
			Fail("mako-fg-host did not close its context", Ended::Late);
		}
		LeaveContext();
		m_closing = false;
	}
	if (!m_scheduler.IsFree(last_tick)) return false;
	m_latency.Clear();
	if (m_vk.vkDestroyImage != nullptr) {
		for (auto& i: m_images) i.Destroy(m_vk, m_device);
		m_timeline.Destroy();
	}
	return true;
}

bool ProgramLink::StepEnd(uint64_t last_tick) {
	if (!StepClose(last_tick)) return false;
	m_latency.Stop();
	m_host.Stop();
	m_copy.Destroy();
	return true;
}

void ProgramLink::RecordIn(VkCommandBuffer command, VkImageView real, uint32_t input, bool linear) {
	m_copy.In(command, m_scheduler.RecordingFamily(), real, m_images[input], m_extent, linear);
}

void ProgramLink::RecordOut(VkCommandBuffer command, VkImageView shown, bool linear) {
	m_copy.Out(command, m_scheduler.RecordingFamily(), m_images[kOutput], shown, m_extent, linear);
}

} // namespace Picture::FrameGen::Mako
