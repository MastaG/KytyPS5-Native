#include "graphics/presentation/window/frameGenFixed.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/picture/base/base.h"
#include "graphics/presentation/window/presentGpuTimes.h"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <utility>

namespace Libs::Graphics {

using Picture::MonoSec;

bool FixedFrameGen::Flip(Frame& real, const FrameGen::Grant& grant) {
	if (grant.choice.maker == FrameGen::Maker::None) {
		Rest();
		return false;
	}
	const bool   mako = grant.choice.maker == FrameGen::Maker::Mako;
	const double now  = MonoSec();
	m_pace.Flip(now, m_follows ? 0 : m_slots.Vblank());
	m_common.log.Line('F', now);
	if (!m_common.generators.Ready(grant)) return Unpaired(); // (it can be starting for seconds: the game's frames go on meanwhile)
	if (!Room()) {
		m_common.counts.Break();
		return false;
	}
	Frame* generated = mako ? GenerateMako(real) : GenerateFsr3(real);
	if (generated == nullptr) return Unpaired();
	if (InSlots()) {
		m_slots.Pair(*generated, real);
		return true;
	}
	m_slots.Clear(nullptr); // (VRR has come on: what still waits for a refresh is older than these two)
	if (m_follows && m_common.host.pace.On() && (m_pace.Crowded(now) || m_pace.LateFlip())) {
		m_common.host.frames.Release(generated); // (once the GPU is done with it)
		m_pace.Alone(now);
		m_generated_at = 0;
		m_real         = &real;
		m_cadence.Generated();
		return true;
	}
	m_generated_tick = generated->present_tick;
	ShowGenerated(*generated, real);
	m_generated_at = MonoSec();
	m_common.log.Line('G', m_generated_at);
	const auto& host = m_common.host;
	m_pace.Generated(host.pace.On());
	// (At a fixed refresh rate the real frame has no time of its own. MAKO FG's is drawn ahead there all the same, as it always was; FSR 3's never was.)
	if (m_pace.Paced() && host.pace.draw_ahead && (m_follows || mako)) host.draw_ahead(real);
	return true;
}

// The frame is shown alone; when it came still counts for the next pair.
bool FixedFrameGen::Unpaired() {
	m_common.counts.Break();
	if (InSlots()) m_slots.Passed();
	return false;
}

// Whether the display has refreshes for a second picture a frame. Without them none is made, and the player reads why.
bool FixedFrameGen::Room() {
	const bool   before   = m_room.Room();
	const double shortest = m_follows ? m_shortest : m_slots.Refresh();
	const bool   room     = !m_common.host.pace.On() || m_room.Flip(m_pace.Interval(), shortest, m_follows);
	if (room == before) return room;
	m_common.host.room(room);
	ResetGenerators(); // (what they have is of a frame long ago when they go on)
	return room;
}

void FixedFrameGen::Another() {
	m_pace.Another();
	m_slots.Break();
	ResetGenerators();
}

void FixedFrameGen::ResetGenerators() {
	if (auto* fsr3 = m_common.generators.Fsr3(); fsr3 != nullptr) fsr3->Reset();
	if (auto* mako = m_common.generators.Mako(); mako != nullptr) mako->Reset();
}

void FixedFrameGen::Rest() {
	if (!m_room.Room()) m_common.host.room(true);
	m_room = {};
}

FixedFrameGen::Frame* FixedFrameGen::GenerateFsr3(Frame& real) {
	auto& fsr3 = *m_common.generators.Fsr3();
	if (++m_flips <= 3 || m_flips % 600 == 0) {
		std::fprintf(stderr, "[frame generation] input %llu: format=%u hdr=%u blank=%u usage=0x%x guides=%lld\n",
		             static_cast<unsigned long long>(m_flips), static_cast<unsigned>(real.image.format), real.IsHdr() ? 1u : 0u,
		             real.blank ? 1u : 0u, static_cast<unsigned>(static_cast<VkImageUsageFlags>(real.image.usage)),
		             static_cast<long long>(real.fg_boundary)); // (-1: it has none)
	}
	if (!FrameGen::CanBeInput(real)) {
		fsr3.Reset();
		return nullptr;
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
	real.present_tick = std::max(real.present_tick, tick); // read by this submission
	if (dumping) {
		scheduler.Wait(tick);
		fsr3.DumpWrite();
	}
	if (generated != nullptr) generated->present_tick = tick;
	if (!made) {
		if (generated != nullptr) m_common.host.frames.Release(generated);
		if (GameWaits()) m_cadence.Unpaired();
		return nullptr;
	}
	return generated;
}

// Two submissions: the real frame into the generator's history (MAKO FG's program is told by a semaphore), then, once it was asked for the
// picture between that frame and the one before, its output into a frame of the pool (waiting for the program on the GPU).
FixedFrameGen::Frame* FixedFrameGen::GenerateMako(Frame& real) {
	auto& mako = *m_common.generators.Mako();
	if (!FrameGen::CanBeInput(real)) {
		mako.Reset();
		return nullptr;
	}
	auto&  host      = m_common.host;
	Frame& generated = m_common.NewGenerated(real);
	if (!FrameGen::CanBeOutput(generated)) {
		host.frames.Release(&generated);
		mako.Reset();
		return nullptr;
	}
	real.EnsureView(host.graphics);
	generated.EnsureView(host.graphics);
	const vk::CommandBuffer input = host.scheduler.BeginCommand().Handle();
	real.Transit(input, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	SubmitInfo in_submit;
	const bool recorded = mako.RecordInput(input, FrameGen::MakoReal(real), &in_submit);
	const uint64_t read = host.scheduler.Submit(in_submit);
	mako.Submitted(read);
	real.present_tick = std::max(real.present_tick, read); // (the program and the output work on copies)
	if (!recorded || !mako.Schedule()) {
		host.frames.Release(&generated);
		if (recorded && !mako.Failed() && GameWaits()) m_cadence.Unpaired(); // the first frame of a history only fills it
		return nullptr;
	}
	const vk::CommandBuffer output = host.scheduler.BeginCommand().Handle();
	generated.Transit(output, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	SubmitInfo out_submit;
	mako.RecordOutput(output, FrameGen::MakoOutput(generated), &out_submit);
	generated.image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	generated.present_tick = host.scheduler.Submit(out_submit);
	mako.Submitted(generated.present_tick);
	return &generated;
}

void FixedFrameGen::ShowGenerated(Frame& generated, Frame& real) {
	m_common.PutUp(generated);
	m_common.CountShown(true);
	m_real = &real;
	m_cadence.Generated();
}

bool FixedFrameGen::Tick(int slots, double lead) {
	m_follows = false;
	m_slots.Tick(slots, lead);
	return !InSlots() && ShowPending();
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
	const bool paced   = m_pace.Paced();
	const bool lead    = paced && m_common.host.pace.lead;
	bool       on_time = false;
	if (paced) {
		const double now = MonoSec();
		m_common.log.Line('Q', now);
		on_time = m_pace.Taken(now, lead);
	}
	m_common.PutUp(*m_real);
	const double done = MonoSec();
	if (m_generated_at != 0) m_common.counts.At(m_generated_at);
	m_common.counts.At(done);
	if (m_follows) {
		if (m_generated_at != 0) m_pace.Handed(m_generated_at);
		m_pace.Handed(done);
	}
	if (paced) {
		m_common.log.Line('R', done, on_time ? 1 : 0);
		if (m_follows) CountPace(on_time, m_pace.Late(done));
		if (lead && on_time) m_pace.Shown(done);
	}
}

void FixedFrameGen::CountPace(bool on_time, double late) {
	auto& pace = m_common.counts.pace;
	(!on_time ? pace.early : late > Picture::FrameGen::PaceCounts::kLate ? pace.late : pace.on_time)++;
	pace.latency = m_pace.Latency();
	pace.lead    = m_pace.Lead();
}

double FixedFrameGen::PendingIn(double min_frame) {
	m_follows = true;
	if (min_frame > 0) m_shortest = min_frame;
	m_tell_shortest |= min_frame > 0 && m_pace.SetShortestFrame(min_frame);
	if (m_tell_shortest && m_cadence.HoldsReal()) {
		m_tell_shortest = false;
		std::fprintf(stderr, "[frame generation] pacing: shortest wait %.2f ms (the display's shortest frame %.2f ms + 0.1)\n",
		             m_pace.ShortestWait() * 1000.0, min_frame * 1000.0);
	}
	if (!m_slots.Empty()) return 0; // (the display followed none of them when they were made)
	if (!m_cadence.HoldsReal() || !m_pace.Paced()) return std::numeric_limits<double>::infinity();
	const double now = MonoSec();
	if (!m_pace.IsDone()) {
		if (!m_common.host.scheduler.IsFree(m_generated_tick)) return 0.0005; // (asked again then: the generated picture is still on the GPU)
		m_generated_at = now;
		m_pace.Done(now, m_common.host.pace.mode == Picture::FrameGen::PaceMode::Midway);
		m_common.log.Line('D', now);
		m_common.log.Line('W', m_pace.Wait() * 1000.0);
	}
	return m_pace.In(now, m_common.host.pace.lead);
}

void FixedFrameGen::GiveUp(const Frame* kept) {
	if (m_cadence.HoldsReal() && m_real != kept) m_common.host.frames.Release(m_real);
	m_slots.Clear(kept);
	m_common.counts.Break();
	m_cadence.RealGone();
}

} // namespace Libs::Graphics
