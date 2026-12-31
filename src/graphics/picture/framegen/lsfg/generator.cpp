// Per real frame, on the presenter's queue:
//   1. the real frame, or its picture without the HUD, into source A or B in turn; the submission signals timeline value v;
//   2. Schedule: the model's work goes into the same queue, and signals v + 1 when the generated frame is in the output (the first of a history only primes it);
//   3. a second submission copies the output into a frame of the presenter's, and puts the real frame's HUD on it.
// Nothing waits for a semaphore on the GPU, so that no work of the game's comes between: PRESENT and the watch read the timeline.
#include "graphics/picture/framegen/lsfg/generator.h"

#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/lsfg/link.h"
#include "graphics/picture/framegen/mako/guides.h"
#include "graphics/picture/framegen/mako/protocol.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace Picture::FrameGen::Lsfg {
namespace {

using Libs::Graphics::CommandScheduler;
using Libs::Graphics::GraphicContext;
using Libs::Graphics::SubmitInfo;
using Mako::FrameRef;

constexpr auto kTenBit = vk::Format::eA2B10G10R10UnormPack32;

// The model writes the next frame where the last one was, so PRESENT waits until that one is done: it is, but on a GPU that is far behind. After so long the
// game's frame is shown alone and the next one begins a new history. One that never comes is the watch's (Link).
constexpr uint64_t kPatienceNs = 50'000'000;

class Generator final: public Mako::Generator {
public:
	Generator(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, TellUnusable unusable, Settings settings, const Api* api)
	    : m_scheduler(scheduler), m_unusable(unusable), m_settings(std::move(settings)), m_guides(graphics, scheduler, guides),
	      m_link(std::make_shared<Link>(graphics, scheduler, errands, m_settings, api)) {
		m_link->Start();
	}
	~Generator() override;

	[[nodiscard]] bool Failed() const override { return m_link->Failed(); }
	[[nodiscard]] bool Ready() const override { return m_link->Ready(); }
	void               Reset() override { m_turns.Break(); }
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) override;
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	[[nodiscard]] bool OutputReadsReal() const override { return m_without_hud; }
	void               Submitted(uint64_t tick) override;
	void               SetHudMoves(Hud::Wish /*wish*/) override {} // (its HUD goes back where it was: hudPass.h)
	// The model's work goes to the graphics queue in between, and the order there is what the second submission relies on.
	[[nodiscard]] bool NeedsGraphicsQueue() const override { return true; }

	// The frame halfway only: the rest is not called.
	[[nodiscard]] bool CanDynamic() const override { return false; }
	[[nodiscard]] bool TakeGuides(GuideFrame* /*out*/, uint64_t /*boundary*/) override { return false; }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer /*command*/, const FrameRef& /*real*/, const GuideFrame* /*guides*/) override { return false; }
	void RecordOutputAt(vk::CommandBuffer /*command*/, const FrameRef& /*output*/, float /*t*/) override {}

private:
	bool Takes(const FrameRef& real);
	bool LastIsDone();
	bool TakeHudless(vk::CommandBuffer command, const FrameRef& real);
	void NoteTime();

	CommandScheduler&           m_scheduler;
	const TellUnusable          m_unusable;
	const Settings              m_settings;
	Mako::Guides                m_guides; // of which it reads the picture without the HUD
	const std::shared_ptr<Link> m_link;   // shared with its errands, the last of which ends it

	Mako::Protocol::Turns m_turns; // (the backend counts the timeline as MAKO FG's program does)
	double                m_last_real   = 0; // when the last real frame came (seconds)
	double                m_interval    = 0; // from the one before to it; 0: they do not belong together
	bool                  m_linear      = false;
	uint32_t              m_source      = 0;     // the last real frame is there
	bool                  m_without_hud = false; // ... without its HUD
	vk::ImageView         m_real        = nullptr; // the frame itself
	uint64_t              m_output      = 0;     // the timeline's value of the generated frame asked for last; 0: none in this context
	uint64_t              m_last_tick   = 0;
	uint64_t              m_generated = 0, m_primed = 0, m_late = 0, m_with_hud = 0; // m_with_hud: of a title with pictures without HUD, a frame that had none
	std::vector<double>   m_times; // of the GPU, in ms
};

// The guides are given back here: of what the link has, its last errand waits for the GPU.
Generator::~Generator() {
	if (m_guides.Buffer() && m_last_tick != 0) m_scheduler.Wait(m_last_tick);
	m_guides.GiveBackAll();
	m_guides.DestroyBuffer();
	m_link->End(m_last_tick);
	const auto n = [](uint64_t v) { return static_cast<unsigned long long>(v); };
	std::fprintf(stderr, "[LSFG] stopped: %llu frames generated, %llu histories begun, %llu frames late, %llu with the HUD in the scene\n", n(m_generated), n(m_primed),
	             n(m_late), n(m_with_hud));
}

void Generator::Submitted(uint64_t tick) {
	m_last_tick = std::max(m_last_tick, tick);
	m_guides.Submitted(tick);
}

// A loading screen or a film can come in another format: all stays as it is, for the frames after it.
bool Generator::Takes(const FrameRef& real) {
	if (real.format == vk::Format::eR8G8B8A8Unorm || real.format == kTenBit) return true;
	m_turns.Break();
	m_unusable(Unfit::Format);
	return false;
}

bool Generator::LastIsDone() {
	if (m_output == 0) return true;
	const auto now = m_link->Shared().WaitFor(m_output, kPatienceNs);
	if (now == Mako::Timeline::Wait::Reached) return true;
	if (now == Mako::Timeline::Wait::Gone) m_link->Fail("the device was lost");
	m_late++;
	m_turns.Break();
	return false;
}

// False: the frame has none, or none that can be used. The title's frames are in the format of the real one.
bool Generator::TakeHudless(vk::CommandBuffer command, const FrameRef& real) {
	if (!m_settings.hud.on || m_linear || !m_guides.TitleHasHudless()) return false;
	GuideFrame  f {};
	std::string why;
	const bool  have = m_guides.Take(real.guides, &f);
	if (!have || !f.hudless_ok || f.hudless.width > real.extent.width || f.hudless.height > real.extent.height || !m_guides.Refresh(m_last_tick, &why)) {
		if (have) m_guides.Drop(f);
		m_with_hud++;
		return false;
	}
	vk::BufferMemoryBarrier written {}; // by the title's submissions
	written.srcAccessMask       = vk::AccessFlagBits::eMemoryWrite;
	written.dstAccessMask       = vk::AccessFlagBits::eShaderRead;
	written.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	written.buffer              = m_guides.Buffer();
	written.offset              = 0;
	written.size                = VK_WHOLE_SIZE;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eComputeShader, {}, {}, written, {});
	m_link->RecordInHudless(static_cast<VkCommandBuffer>(command),
	                        {.guides  = static_cast<VkBuffer>(m_guides.Buffer()),
	                         .frame   = f,
	                         .ten_bit = real.format == kTenBit,
	                         .real    = static_cast<VkImageView>(real.view)},
	                        m_source);
	m_guides.Read(f, false);
	return true;
}

bool Generator::RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) {
	m_guides.GiveBackDone();
	if (!Ready() || !Takes(real)) return false;
	if (!m_link->IsFor(real.extent, real.hdr)) {
		m_link->Open(real.extent, real.hdr, m_last_tick);
		m_turns.Restart();
		m_output = 0;
		return false;
	}
	if (!LastIsDone()) return false;
	NoteTime();
	// The time since the last real frame; a long gap (a pause, a load) starts a new history.
	const double now = MonoSec(), gap = now - m_last_real;
	const bool   one = gap > 0 && gap <= 0.25;
	m_interval       = one ? gap : 0;
	m_last_real      = now;
	m_linear         = real.linear && !real.hdr;
	m_source         = m_turns.Input();
	m_real           = real.view;
	const bool without_hud = TakeHudless(command, real);
	if (!without_hud) m_link->RecordIn(static_cast<VkCommandBuffer>(command), static_cast<VkImageView>(real.view), m_source, m_linear);
	// (Between a frame with its HUD and one without, half of the HUD would show.)
	if (std::exchange(m_without_hud, without_hud) != without_hud || !one) m_turns.Break();
	submit->AddSignal(static_cast<vk::Semaphore>(m_link->Shared().Handle()), m_turns.Signal());
	submit->signals_with_work = true; // (the model signals the next value from the graphics queue)
	return true;
}

bool Generator::Schedule() {
	if (Failed()) return false;
	if (const std::string why = m_link->Model().Schedule(m_turns.Prime(), m_interval); !why.empty()) {
		m_link->Fail(why);
		return false;
	}
	const auto output = m_turns.Taken();
	if (!output) {
		m_primed++;
		return false;
	}
	if (!m_link->Shared().Await(*output)) return false; // (the watch has given it up)
	m_output = *output;
	if (++m_generated == 1) {
		std::fprintf(stderr, "[LSFG] the first frame is generated, %s\n",
		             m_without_hud ? "from pictures without the HUD" : "HUD and scene together: this title has no picture without its HUD, or it is off");
	}
	return true;
}

void Generator::RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* /*submit*/) {
	const auto shown = static_cast<VkImageView>(output.view);
	m_link->RecordOut(static_cast<VkCommandBuffer>(command), shown, m_linear);
	if (m_without_hud) {
		// (The steps are those of the shared images, in which the two pictures are compared.)
		m_link->RecordHud(static_cast<VkCommandBuffer>(command),
		                  {.real    = static_cast<VkImageView>(m_real),
		                   .hudless = VK_NULL_HANDLE,
		                   .lo      = m_settings.hud.PasteLo(m_link->Hdr()),
		                   .hi      = m_settings.hud.PasteHi(m_link->Hdr()),
		                   .ten_bit = output.format == kTenBit},
		                  m_source, shown);
	}
}

void Generator::NoteTime() {
	if (!m_settings.timing || m_output == 0) return;
	if (const double ms = m_link->Model().LastMs(); ms > 0) m_times.push_back(ms);
	if (m_times.size() < 300) return;
	std::sort(m_times.begin(), m_times.end());
	std::fprintf(stderr, "[LSFG] GPU time of a generated frame: p50 %.2f ms, p95 %.2f ms; %llu frames late, %llu with the HUD in the scene so far\n",
	             m_times[m_times.size() / 2], m_times[m_times.size() * 95 / 100], static_cast<unsigned long long>(m_late), static_cast<unsigned long long>(m_with_hud));
	m_times.clear();
}

} // namespace

std::unique_ptr<Mako::Generator> Make(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, const GuideSource& guides, TellUnusable unusable,
                                      Settings settings, const Api* api) {
	return std::make_unique<Generator>(graphics, scheduler, errands, guides, unusable, std::move(settings), api);
}

} // namespace Picture::FrameGen::Lsfg
