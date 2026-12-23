#include "graphics/presentation/window/frameGenFixed.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/presentation/window/presentGpuTimes.h"

#include <cstdio>
#include <limits>

namespace Libs::Graphics {

namespace MakoSwitches = Picture::Control::Mako;
using Picture::MonoSec;

bool FixedFrameGen::Flip(Frame& real, const FrameGen::Grant& grant) {
	switch (grant.choice.maker) {
		case FrameGen::Maker::None: break;
		case FrameGen::Maker::Fsr3: return FlipFsr3(real, grant);
		case FrameGen::Maker::Mako: return FlipMako(real, grant);
	}
	return false;
}

bool FixedFrameGen::FlipFsr3(Frame& real, const FrameGen::Grant& grant) {
	if (!m_common.generators.Ready(grant)) return false;
	auto& fsr3 = *m_common.generators.Fsr3();
	if (++m_flips <= 3 || m_flips % 600 == 0) {
		std::fprintf(stderr, "[frame generation] input %llu: format=%u hdr=%u blank=%u usage=0x%x guides=%lld\n",
		             static_cast<unsigned long long>(m_flips), static_cast<unsigned>(real.image.format), real.IsHdr() ? 1u : 0u,
		             real.blank ? 1u : 0u, static_cast<unsigned>(static_cast<VkImageUsageFlags>(real.image.usage)),
		             static_cast<long long>(real.fg_boundary)); // (-1: it has none)
	}
	if (!FrameGen::CanBeInput(real)) {
		fsr3.Reset();
		return false;
	}
	fsr3.SetHdr(real.IsHdr());
	auto&                   scheduler = m_common.host.scheduler;
	const vk::CommandBuffer command   = scheduler.BeginCommand().Handle();
	// (KYTY_PRESENT_GPU_TIMES) Frame generation's own GPU time: its inputs (Begin) and its interpolation (Record), the
	// diagnostic dump's copies left out. A frame Begin refuses leaves its record incomplete: counted as skipped.
	auto&          times  = PresentGpuTimes::Get();
	const uint32_t record = PresentGpuTimes::On() ? times.Begin(m_common.host.graphics, command, 2) : PresentGpuTimes::kNone;
	real.Transit(command, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	const auto source    = FrameGen::Fsr3Real(real);
	Frame*     generated = nullptr;
	bool       made      = false;
	bool       dumping   = false;
	if (fsr3.Begin(command, source)) {
		times.Mark(command, record, 1);
		generated = &m_common.NewGenerated(real);
		real.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		generated->Transit(command, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		const auto output = FrameGen::Fsr3Output(*generated);
		made              = FrameGen::CanBeOutput(*generated) && fsr3.Record(command, source, output);
		times.Mark(command, record, 2);
		dumping                = made && fsr3.DumpRecord(command, source, output);
		generated->image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	}
	// (Submitted even when nothing was generated: the recorded transitions are the frames' tracked state.)
	const uint64_t tick = scheduler.Submit();
	fsr3.Submitted(tick);
	if (dumping) {
		scheduler.Wait(tick);
		fsr3.DumpWrite();
	}
	if (generated != nullptr) generated->present_tick = tick;
	if (!made) {
		if (generated != nullptr) m_common.host.frames.Release(generated);
		m_cadence.Unpaired();
		return false;
	}
	ShowGenerated(*generated, real);
	return true;
}

// Two submissions: the real frame into the generator's history (MAKO FG's program is told by a semaphore), then, once it was asked for the
// picture between that frame and the one before, its output into a frame of the pool (waiting for the program on the GPU).
bool FixedFrameGen::FlipMako(Frame& real, const FrameGen::Grant& grant) {
	const double now = MonoSec();
	m_pace.Flip(now);
	m_common.log.Line('F', now);
	if (!m_common.generators.Ready(grant)) return false;
	auto& mako = *m_common.generators.Mako();
	if (!FrameGen::CanBeInput(real)) {
		mako.Reset();
		return false;
	}
	auto&  host      = m_common.host;
	Frame& generated = m_common.NewGenerated(real);
	if (!FrameGen::CanBeOutput(generated)) {
		host.frames.Release(&generated);
		mako.Reset();
		return false;
	}
	real.EnsureView(host.graphics);
	generated.EnsureView(host.graphics);
	const vk::CommandBuffer input = host.scheduler.BeginCommand().Handle();
	real.Transit(input, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	SubmitInfo in_submit;
	const bool recorded = mako.RecordInput(input, FrameGen::MakoReal(real), &in_submit);
	mako.Submitted(host.scheduler.Submit(in_submit));
	if (!recorded || !mako.Schedule()) {
		host.frames.Release(&generated);
		if (recorded && !mako.Failed()) m_cadence.Unpaired(); // the first frame of a history only fills it
		return false;
	}
	const vk::CommandBuffer output = host.scheduler.BeginCommand().Handle();
	generated.Transit(output, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	SubmitInfo out_submit;
	mako.RecordOutput(output, FrameGen::MakoOutput(generated), &out_submit);
	generated.image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	m_generated_tick      = host.scheduler.Submit(out_submit);
	mako.Submitted(m_generated_tick);
	generated.present_tick = m_generated_tick;
	ShowGenerated(generated, real);
	m_common.log.Line('G', MonoSec());
	m_pace.Generated(host.pace.On());
	if (m_pace.Paced() && host.pace.draw_ahead) host.draw_ahead(real);
	return true;
}

void FixedFrameGen::ShowGenerated(Frame& generated, Frame& real) {
	auto& main = m_common.host.main;
	if (main.frame != nullptr) m_common.host.frames.Release(main.frame);
	main = {&generated, 0, false};
	m_common.host.present();
	m_common.CountShown(true);
	m_real  = &real;
	m_timed = false;
	m_cadence.Generated();
}

bool FixedFrameGen::ShowPending() {
	using Next = Picture::FrameGen::DoubleCadence::Next;
	switch (m_cadence.Take(m_common.host.main.frame != nullptr)) {
		case Next::Nothing: return false;
		case Next::Again: m_common.host.present(); break;
		case Next::Real: ShowReal(); break;
	}
	return true;
}

void FixedFrameGen::ShowReal() {
	m_common.CountShown(false);
	auto& main = m_common.host.main;
	if (main.frame != nullptr && main.frame != m_real) m_common.host.frames.Release(main.frame);
	const bool paced   = m_pace.Paced();
	const bool lead    = paced && m_common.host.pace.lead;
	bool       on_time = false;
	if (paced) {
		const double now = MonoSec();
		m_common.log.Line('Q', now);
		on_time = m_pace.Taken(now, lead);
		if (m_timed) TellPace(on_time);
	}
	main = {m_real, 0, false};
	m_common.host.present();
	if (paced) {
		const double done = MonoSec();
		m_common.log.Line('R', done, on_time ? 1 : 0);
		if (lead && on_time) m_pace.Shown(done);
	}
}

void FixedFrameGen::TellPace(bool on_time) {
	(on_time ? m_on_time : m_early)++;
	if ((m_on_time + m_early) % 1200 != 0) return;
	std::fprintf(stderr,
	             "[MAKO FG] pacing: %llu real frames at their time, %llu early (the next flip came first); interval %.1f ms, "
	             "generated frame done %.1f ms after its flip (smoothed); lead %.2f ms\n",
	             static_cast<unsigned long long>(m_on_time), static_cast<unsigned long long>(m_early), m_pace.Interval() * 1000.0,
	             m_pace.Latency() * 1000.0, m_pace.Lead() * 1000.0);
}

double FixedFrameGen::PendingIn(double min_frame) {
	if (min_frame > 0 && m_pace.SetShortestFrame(min_frame) && MakoSwitches::Selected()) {
		std::fprintf(stderr, "[MAKO FG] pacing: shortest wait %.2f ms (the display's shortest frame %.2f ms + 0.1)\n",
		             m_pace.ShortestWait() * 1000.0, min_frame * 1000.0);
	}
	if (!m_cadence.HoldsReal() || !m_pace.Paced()) return std::numeric_limits<double>::infinity();
	m_timed          = true;
	const double now = MonoSec();
	if (!m_pace.IsDone()) {
		if (!m_common.host.scheduler.IsFree(m_generated_tick)) return 0.0005; // (asked again then: the generated picture is still on the GPU)
		m_pace.Done(now, m_common.host.pace.mode == Picture::FrameGen::PaceMode::Midway);
		m_common.log.Line('D', now);
		m_common.log.Line('W', m_pace.Wait() * 1000.0);
	}
	return m_pace.In(now, m_common.host.pace.lead);
}

void FixedFrameGen::GiveUp(const Frame* kept) {
	if (m_cadence.HoldsReal() && m_real != kept) m_common.host.frames.Release(m_real);
	m_cadence.RealGone();
	m_pace.GivenUp();
}

} // namespace Libs::Graphics
