// MAKO FG's own program, mako-fg-host, as a generator. Per real frame, on the presenter's queue:
//   1. the real frame -> shared input A or B (alternating), a compute copy; the submission signals timeline value v;
//   2. Schedule: one request {0.5} (or {} to prime the history) over the context's socket; the program waits for v on
//      the GPU and signals v + 1 when the generated frame is in the shared output;
//   3. a second submission waits for v + 1 and copies the output into a presenter frame, shown at the flip's vblank;
//      the real frame follows at the next one (as FSR 3's 2x, presentation/window/frameGenFixed.cpp).
// The program is started, given a context for the frames' size and ended by the stage's thread (programLink.h); meanwhile the game's frames are
// shown alone. So they are when an answer to 2. takes longer than PRESENT waits for one. If it refuses or ends, frame generation stays off; also if it
// holds the game's frames up or hangs, and the stage starts another after a while (not with KYTY_MAKO_FG_PATIENCE=0), and one
// that refused the size of the game's frames is tried again when they have another (HowEnded). Only when it has ended or hangs is the timeline signalled from here, so that no presenter submission waits for ever.
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/mako/answerWaits.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/picture/framegen/mako/programLink.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

namespace Picture::FrameGen::Mako {
namespace {

using Libs::Graphics::CommandScheduler;
using Libs::Graphics::GraphicContext;
using Libs::Graphics::SubmitInfo;
using Protocol::Encoding;

// An answer to Schedule says that the program has put its work on the GPU. PRESENT waits for it so long at most. It never does again once so many were
// late with no generated frame answered in time between them, or once the waits have taken too much of the last seconds, in time or not (answerWaits.h):
// that is what a program that hangs or crawls can cost the game's frames.
constexpr int kPatienceMs = 100;
constexpr int kMostLate   = 3;

class Program final: public Generator {
public:
	Program(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, ProgramSettings settings)
	    : m_latency_log(settings.latency_log), m_patient(settings.patient), m_link(std::make_shared<ProgramLink>(graphics, scheduler, errands, std::move(settings))) {
		m_link->Start();
	}
	~Program() override;

	[[nodiscard]] bool NeedsGraphicsQueue() const override { return false; } // (two compute passes)
	[[nodiscard]] bool Failed() const override { return m_link->Failed(); }
	[[nodiscard]] Ended HowEnded() const override { return m_link->HowEnded(); }
	[[nodiscard]] bool Ready() const override { return m_link->Ready(); }
	void               Reset() override { m_turns.Break(); }
	[[nodiscard]] bool RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) override;
	[[nodiscard]] bool Schedule() override;
	void               RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) override;
	void               Submitted(uint64_t tick) override { m_last_tick = std::max(m_last_tick, tick); }
	void               SetHudMoves(Hud::Wish wish) override { // (it gets no picture without HUD)
		const bool on = wish != Hud::Wish::Off;
		if (!std::exchange(m_hud_moves, on) && on) std::fprintf(stderr, "[MAKO FG] KYTY_FRAMEGEN_HUD_MOVES: nothing to do: MAKO FG's own program gets no picture without HUD\n");
	}

	// The program makes the frame halfway only: the rest is not called.
	[[nodiscard]] bool CanDynamic() const override { return false; }
	[[nodiscard]] bool TakeGuides(GuideFrame* /*out*/, uint64_t /*boundary*/) override { return false; }
	[[nodiscard]] bool RecordInputDynamic(vk::CommandBuffer /*command*/, const FrameRef& /*real*/, const GuideFrame* /*guides*/) override { return false; }
	void RecordOutputAt(vk::CommandBuffer /*command*/, const FrameRef& /*output*/, float /*t*/) override {}

private:
	bool Ask(); // for a frame. True: the program has taken it
	void Late(bool counts);
	bool StoodStill(double since, double now); // the machine, for most of this wait of PRESENT's

	const bool                         m_latency_log, m_patient;
	const std::shared_ptr<ProgramLink> m_link; // shared with its errands, the last of which ends it

	Protocol::Turns m_turns;
	double          m_last_real = 0; // when the last real frame came (seconds)
	float           m_interval  = 0; // from the one before to it; 0: they do not belong together
	bool            m_linear    = false;
	uint64_t        m_output    = 0; // the timeline value of the generated frame asked for last
	uint64_t        m_last_tick = 0;
	bool            m_hud_moves = false; // asked for
	uint64_t        m_generated = 0, m_primed = 0, m_late = 0;
	int             m_late_now  = 0; // answers since the last generated frame that was answered in time
	AnswerWaits     m_waits;
	Common::StandstillWatch m_still; // of PRESENT's wait
	double          m_input_submitted = 0;
};

Program::~Program() {
	m_link->End(m_last_tick);
	std::fprintf(stderr, "[MAKO FG] stopped: %llu frames generated, %llu histories primed, %llu answers late, %s\n", static_cast<unsigned long long>(m_generated),
	             static_cast<unsigned long long>(m_primed), static_cast<unsigned long long>(m_late), m_waits.Describe().c_str());
}

bool Program::RecordInput(vk::CommandBuffer command, const FrameRef& real, SubmitInfo* submit) {
	if (!Ready()) return false;
	const Encoding encoding = real.hdr ? Encoding::Hdr10Pq : Encoding::Sdr8;
	if (!m_link->IsFor(real.extent, encoding)) {
		m_link->Open(real.extent, encoding, m_last_tick);
		m_turns.Restart();
		return false;
	}
	m_linear = real.linear && !real.hdr;
	// The time since the last real frame; a long gap (a pause, a load) starts a new history.
	const double now = MonoSec();
	const float  gap = static_cast<float>(now - m_last_real);
	const bool   one = gap > 0.0F && gap <= 0.25F; // (one history)
	m_interval       = one ? gap : 0.0F;
	m_last_real      = now;
	if (!one) m_turns.Break();
	m_link->RecordIn(static_cast<VkCommandBuffer>(command), static_cast<VkImageView>(real.view), m_turns.Input(), m_linear);
	submit->AddSignal(static_cast<vk::Semaphore>(m_link->Shared().Handle()), m_turns.Signal());
	m_input_submitted = MonoSec();
	return true;
}

bool Program::Ask() {
	Channel&        context = m_link->Context();
	Protocol::Reply reply;
	const bool      sent   = context.Send(Protocol::Schedule(m_turns.Prime(), m_interval));
	const double    since  = MonoSec();
	if (m_patient) m_still.Begin(ToUs(since));
	const auto      answer = sent ? context.Receive(&reply, kPatienceMs) : Channel::Answer::Gone;
	const double    now    = MonoSec();
	const bool      counts = !StoodStill(since, now);
	m_waits.Add(now, now - since, counts);
	if (m_waits.TooMuch(now) && answer != Channel::Answer::Gone && reply.failed == 0) {
		m_late += answer == Channel::Answer::NotYet ? 1 : 0;
		m_link->Fail("mako-fg-host holds the game's frames up: " + std::to_string(std::lround(m_waits.Held(now) * 1e3)) + " ms of the last " +
		             std::to_string(AnswerWaits::kWindowSec) + " s", Ended::Late);
		return false;
	}
	if (answer == Channel::Answer::There && reply.failed == 0) {
		if (!m_turns.Prime()) m_late_now = 0; // (a prime asks for no work, and one follows every late answer: that it is quick says nothing)
		return true;
	}
	if (answer == Channel::Answer::NotYet) {
		Late(counts);
	} else { // (nothing of Kyty's waits for this batch yet)
		m_link->Fail("schedule: " + (answer == Channel::Answer::There ? Protocol::TextOf(reply) : std::string("mako-fg-host stopped responding")));
	}
	return false;
}

bool Program::StoodStill(double since, double now) {
	if (!m_patient || now - since <= AnswerWaits::kFreeSec) return false;
	m_still.Look(ToUs(now), ToUs(since + kPatienceMs / 1e3));
	return m_still.Since(ToUs(now)).Explains((now - since) * 1e3);
}

// The stage's thread waits on, and the next frame it is ready for starts a new history.
void Program::Late(bool counts) {
	m_late++;
	if (counts && ++m_late_now == kMostLate) return m_link->Fail("mako-fg-host takes longer than " + std::to_string(kPatienceMs) + " ms to take a frame", Ended::Late);
	m_link->AwaitAnswer(m_turns.Taken());
	m_turns.Break();
}

bool Program::Schedule() {
	if (Failed() || !Ask()) return false;
	const uint64_t input  = m_turns.Signal();
	const auto     output = m_turns.Taken();
	if (!output) {
		m_primed++;
		return false;
	}
	if (!m_link->Shared().Await(*output)) return false; // (the program has answered and ended since: the frame will not come)
	m_output = *output;
	if (m_latency_log) m_link->Latency().Add(input, m_output, m_input_submitted);
	m_generated++;
	if (m_generated <= 3 || m_generated % 3600 == 0) {
		std::fprintf(stderr, "[MAKO FG] %llu frames generated (interval %.1f ms), %s\n", static_cast<unsigned long long>(m_generated),
		             static_cast<double>(m_interval) * 1000.0, m_waits.Describe().c_str());
	}
	return true;
}

void Program::RecordOutput(vk::CommandBuffer command, const FrameRef& output, SubmitInfo* submit) {
	m_link->RecordOut(static_cast<VkCommandBuffer>(command), static_cast<VkImageView>(output.view), m_linear);
	submit->AddWait(static_cast<vk::Semaphore>(m_link->Shared().Handle()), m_output, vk::PipelineStageFlagBits::eComputeShader);
}

} // namespace

std::unique_ptr<Generator> MakeProgram(GraphicContext& graphics, CommandScheduler& scheduler, Errands& errands, ProgramSettings settings) {
	return std::make_unique<Program>(graphics, scheduler, errands, std::move(settings));
}

} // namespace Picture::FrameGen::Mako
