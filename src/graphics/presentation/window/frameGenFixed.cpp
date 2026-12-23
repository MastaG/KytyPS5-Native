#include "graphics/presentation/window/frameGenFixed.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"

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
	const double now = MonoSec();
	m_pace.Flip(now, m_follows ? 0 : m_slots.Vblank());
	m_common.log.Line('F', now);
	if (!m_common.generators.Ready(grant)) return Unpaired(); // (it can be starting for seconds: the game's frames go on meanwhile)
	if (!Room()) {
		m_common.counts.Break();
		return false;
	}
	Frame* generated = Generate(real);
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
	if (m_pace.Paced() && host.pace.draw_ahead) host.draw_ahead(real); // (only with VRR: at a fixed refresh rate it waits in a slot, or has no time of its own)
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
	const double shortest = m_follows ? m_shortest : std::max(m_shortest, m_slots.Refresh()); // (a slot can be shorter: gamescope's frame limit)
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
	if (auto* driver = m_common.generators.Get(); driver != nullptr) driver->Reset();
}

void FixedFrameGen::Rest() {
	if (!m_room.Room()) m_common.host.room(true);
	m_room = {};
}

FixedFrameGen::Frame* FixedFrameGen::Generate(Frame& real) {
	const auto made = m_common.generators.Get()->Generate(real);
	if (made.picture == nullptr && made.given && GameWaits()) m_cadence.Unpaired();
	return made.picture;
}

void FixedFrameGen::ShowGenerated(Frame& generated, Frame& real) {
	m_common.PutUp(generated);
	m_common.CountShown(true);
	m_real = &real;
	m_cadence.Generated();
}

bool FixedFrameGen::Tick(int slots, double lead, double shortest) {
	m_follows  = false;
	m_shortest = shortest;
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
	m_shortest = min_frame;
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
