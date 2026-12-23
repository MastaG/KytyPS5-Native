// MAKO FG's own program, mako-fg-host, as a generator. Per real frame, on the presenter's queue:
//   1. the real frame -> shared input A or B (alternating), a compute copy; the submission signals timeline value v;
//   2. Schedule: one request {0.5} (or {} to prime the history) over the context's socket; the program waits for v on
//      the GPU and signals v + 1 when the generated frame is in the shared output;
//   3. a second submission waits for v + 1 and copies the output into a presenter frame, shown at the flip's vblank;
//      the real frame follows at the next one (as FSR 3's 2x, presentation/window/frameGenFixed.cpp).
// If the program ends or stops answering, the timeline is signalled from here so no presenter submission waits for it, and frame
// generation stays off.
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/mako/copyPass.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/picture/framegen/mako/guides.h"
#include "graphics/picture/framegen/mako/hostProcess.h"
#include "graphics/picture/framegen/mako/latencyLog.h"
#include "graphics/picture/framegen/mako/sharedImage.h"
#include "graphics/picture/framegen/mako/timeline.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <unistd.h>

namespace Picture::FrameGen::Mako {
namespace {

using Libs::Graphics::CommandScheduler;
using Libs::Graphics::GraphicContext;
using Libs::Graphics::SubmitInfo;
using Protocol::Encoding;

class Program final: public Generator {
public:
	Program(GraphicContext& graphics, CommandScheduler& scheduler, ProgramSettings settings)
	    : m_graphics(graphics), m_scheduler(scheduler), m_settings(std::move(settings)) {}
	~Program() override;

	[[nodiscard]] bool Failed() const override { return m_failed || m_lost.load(); }
	void               Reset() override { m_turns.Break(); }
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) override;
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	void               Submitted(uint64_t tick) override {
		m_last_tick = std::max(m_last_tick, tick);
		if (Failed()) FreeAll(); // (now, not only with the object: the presenter drops a failed one at its next flip or vblank. The submission may have used what it holds)
	}

	// The program makes the frame halfway only.
	[[nodiscard]] bool CanDynamic() const override { return false; }
	[[nodiscard]] bool TakeGuides(GuideFrame* /*out*/, uint64_t /*boundary*/) override { return false; }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer /*command*/, const FrameRef& /*real*/, const GuideFrame* guides) override {
		if (guides != nullptr) Guides::Drop(*guides);
		return false;
	}
	void RecordOutputAt(vk::CommandBuffer /*command*/, const FrameRef& /*output*/, float /*t*/) override {}

private:
	bool Off(const std::string& why); // our own refusal. Answers false
	void Lose(const std::string& why); // the program is gone or hung: no presenter submission may wait for it any longer. Any thread
	bool Start();
	bool OpenContext(vk::Extent2D extent, Encoding encoding);
	bool AskForFrame(); // true: it is coming
	void CloseContext();
	void FreeAll(); // the context, and the program ends

	GraphicContext&       m_graphics;
	CommandScheduler&     m_scheduler;
	const ProgramSettings m_settings;
	const VkDevice        m_device = static_cast<VkDevice>(m_graphics.device);
	VulkanFunctions       m_vk;

	bool              m_started = false; // tried: at the first real frame
	bool              m_failed  = false;
	std::atomic<bool> m_lost {false};
	HostProcess       m_host;
	CopyPass          m_copy {m_vk, m_device, m_graphics.queue_family};

	// One context: made anew only when the frames' size or encoding changes.
	Channel                    m_context;
	std::array<SharedImage, 3> m_images; // inputs A and B, the output
	Timeline                   m_timeline {m_vk, m_device};
	vk::Extent2D               m_extent {};
	Encoding                   m_encoding {};
	Protocol::Turns            m_turns;

	double     m_last_real = 0; // when the last real frame came (seconds)
	float      m_interval  = 0;  // from the one before to it; 0: they do not belong together
	bool       m_linear    = false;
	uint64_t   m_output    = 0; // the timeline value of the generated frame asked for last
	uint64_t   m_last_tick = 0;
	uint64_t   m_generated = 0, m_primed = 0;
	double     m_input_submitted = 0;
	LatencyLog m_latency {[this](uint64_t value, uint64_t ns) { return m_lost.load() ? Timeline::Wait::Gone : m_timeline.WaitFor(value, ns); }};
};

bool Program::Off(const std::string& why) {
	if (!m_failed) std::fprintf(stderr, "[MAKO FG] off: %s\n", why.c_str());
	m_failed = true;
	return false;
}

void Program::Lose(const std::string& why) {
	if (m_lost.exchange(true)) return;
	std::fprintf(stderr, "[MAKO FG] off: %s\n", why.c_str());
	m_timeline.Release();
}

bool Program::Start() {
	m_started = true;
	if (m_settings.host.empty()) {
		return Off("no mako-fg-host: KYTY_MAKO_FG_HOST is not set and MAKO FG's program is not downloaded (choosing Original MAKO FG program on the MAKO FG variant row offers the download; or the Decky plugin's Setup tab)");
	}
	if (!m_graphics.external_semaphore_fd_enabled) return Off("the device has no VK_KHR_external_semaphore_fd");
	if (const char* missing = m_vk.Load(m_device)) return Off(std::string("missing Vulkan function ") + missing);
	if (!m_copy.Create()) return Off("the copy pass could not be created");
	std::string why;
	if (!m_host.Start(m_settings, &why)) return Off(why);
	VkPhysicalDeviceIDProperties ids {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
	VkPhysicalDeviceProperties2  properties {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
	properties.pNext = &ids;
	VULKAN_HPP_DEFAULT_DISPATCHER.vkGetPhysicalDeviceProperties2(static_cast<VkPhysicalDevice>(m_graphics.physical_device), &properties);
	if (!m_host.ChooseGpu(ids.deviceUUID, ids.driverUUID, &why)) return Off(why);
	m_host.Watch([this] { Lose("mako-fg-host ended"); });
	std::fprintf(stderr, "MAKO FG: program %s (%s), %s, GPU %d, motion period %d\n", m_settings.host.c_str(),
	             m_settings.host_named ? "KYTY_MAKO_FG_HOST" : "the downloaded one", m_host.Label().c_str(), m_host.Gpu(), m_settings.motion_period);
	return true;
}

bool Program::OpenContext(vk::Extent2D extent, Encoding encoding) {
	m_extent   = extent;
	m_encoding = encoding;
	m_turns.Restart();
	std::array<int, Channel::kMaxFiles> files {-1, -1, -1, -1, -1}; // in the program's order: the context's socket, input A, input B, timeline, output
	const auto                          close_files = [&] {
        for (int& fd: files) {
            if (fd >= 0) close(fd);
            fd = -1;
        }
	};
	const auto refuse = [&](const char* why) {
		close_files();
		return Off(why);
	};
	const VkFormat format = encoding == Encoding::Hdr10Pq ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_UNORM;
	for (size_t i = 0; i < m_images.size(); i++) {
		if (!m_images[i].Create(m_vk, m_graphics, extent, format, &files[i == 2 ? 4 : 1 + i])) return refuse("the shared images could not be created");
	}
	if (!m_timeline.Create(&files[3])) return refuse("the shared timeline could not be created");
	if (!m_context.Open(&files[0])) return refuse("socketpair failed");

	const auto open = Protocol::Open(m_host.Gpu(), encoding, extent.width, extent.height, m_settings.motion_period, m_settings.flow_percent);
	const bool sent = m_host.Control().SendWithFiles(open, files);
	close_files(); // (the program has its own copies now)
	m_context.SetReplyTimeout(kSetupSeconds);
	Protocol::Reply reply;
	if (!sent || !m_context.Receive(&reply)) {
		Lose("mako-fg-host stopped responding (open)");
		return false;
	}
	if (reply.failed != 0) {
		m_context.Close(); // (no context, so no GPU work of it to wait for: FreeAll would, on the presenter's thread)
		return Off("open: " + Protocol::TextOf(reply));
	}
	m_context.SetReplyTimeout(kReplySeconds);
	std::fprintf(stderr, "[MAKO FG] context %ux%u %s, motion period %d, flow %.3f, analysis %ux%u, %.0f MB shared\n", extent.width, extent.height,
	             encoding == Encoding::Hdr10Pq ? "HDR10 PQ" : "SDR 8-bit", open.period, static_cast<double>(open.flow), reply.first, reply.second,
	             3.0 * extent.width * extent.height * 4.0 / (1024.0 * 1024.0));
	return true;
}

void Program::CloseContext() {
	m_latency.Clear();
	if (m_context.IsOpen()) {
		// The program closes its end once the context's GPU work has finished.
		if (!m_lost.load() && !m_context.Finish()) Lose("mako-fg-host did not close its context");
		m_context.Close();
	}
	if (m_last_tick != 0) {
		m_scheduler.Wait(m_last_tick);
		m_last_tick = 0;
	}
	for (auto& i: m_images) i.Destroy(m_vk, m_device);
	m_timeline.Destroy();
	m_extent = vk::Extent2D {};
}

void Program::FreeAll() {
	m_latency.Stop();
	if (m_vk.vkDestroyImage != nullptr) CloseContext();
	m_host.Stop();
	m_copy.Destroy();
}

Program::~Program() {
	FreeAll();
	std::fprintf(stderr, "[MAKO FG] stopped: %llu frames generated, %llu histories primed\n", static_cast<unsigned long long>(m_generated),
	             static_cast<unsigned long long>(m_primed));
}

bool Program::RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) {
	if (!m_started && !Start()) return false;
	if (Failed()) return false;
	const Encoding encoding = real.hdr ? Encoding::Hdr10Pq : Encoding::Sdr8;
	if (!m_context.IsOpen() || real.extent != m_extent || encoding != m_encoding) {
		CloseContext();
		if (Failed() || !OpenContext(real.extent, encoding)) return false;
	}
	m_linear = real.linear && !real.hdr;
	// The time since the last real frame; a long gap (a pause, a load) starts a new history.
	const double now = MonoSec();
	const float  gap = static_cast<float>(now - m_last_real);
	const bool   one = gap > 0.0F && gap <= 0.25F; // (one history)
	m_interval       = one ? gap : 0.0F;
	m_last_real      = now;
	if (!one) m_turns.Break();
	m_copy.In(static_cast<VkCommandBuffer>(command), static_cast<VkImageView>(real.view), m_images[m_turns.Input()], m_extent, m_linear);
	submit->AddSignal(static_cast<vk::Semaphore>(m_timeline.Handle()), m_turns.Signal());
	m_input_submitted = MonoSec();
	return true;
}

bool Program::AskForFrame() {
	if (Failed()) return false;
	Protocol::Reply reply;
	std::string     why;
	if (!m_context.Call(Protocol::Schedule(m_turns.Prime(), m_interval), &reply, &why)) {
		Lose("schedule: " + why); // (the program may be hung; nothing of Kyty's waits for this batch yet)
		return false;
	}
	const uint64_t input  = m_turns.Signal();
	const auto     output = m_turns.Taken();
	if (!output) {
		m_primed++;
		return false;
	}
	if (!m_timeline.Await(*output)) return false; // (the program has answered and ended since: the frame will not come)
	m_output = *output;
	if (m_settings.latency_log) m_latency.Add(input, m_output, m_input_submitted);
	m_generated++;
	if (m_generated <= 3 || m_generated % 3600 == 0) {
		std::fprintf(stderr, "[MAKO FG] %llu frames generated (interval %.1f ms)\n", static_cast<unsigned long long>(m_generated),
		             static_cast<double>(m_interval) * 1000.0);
	}
	return true;
}

bool Program::Schedule() {
	if (AskForFrame()) return true;
	if (Failed()) FreeAll(); // (the presenter submits nothing more for it, so this is the last call that can)
	return false;
}

void Program::RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) {
	m_copy.Out(static_cast<VkCommandBuffer>(command), m_images[2], static_cast<VkImageView>(output.view), m_extent, m_linear);
	submit->AddWait(static_cast<vk::Semaphore>(m_timeline.Handle()), m_output, vk::PipelineStageFlagBits::eComputeShader);
}

} // namespace

std::unique_ptr<Generator> MakeProgram(GraphicContext& graphics, CommandScheduler& scheduler, ProgramSettings settings) {
	return std::make_unique<Program>(graphics, scheduler, std::move(settings));
}

} // namespace Picture::FrameGen::Mako
