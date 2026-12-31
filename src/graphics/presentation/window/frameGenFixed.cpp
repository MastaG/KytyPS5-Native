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
	m_flips++;
	m_pace.Flip(now, m_follows ? 0 : m_slots.Vblank());
	m_common.log.Line('F', now);
	const bool room = Room(); // (first: how fast the game is by itself is seen while the generator is made)
	if (!m_common.generators.Ready(grant)) return Unpaired(); // (it can be starting for seconds: the game's frames go on meanwhile)
	if (!room) {
		TellHold();
		m_common.counts.Break();
		return false;
	}
	if (m_follows && m_common.host.pace.On() && m_common.generators.Get()->PicturesCome() && (m_pace.TooSlow(WouldStand()) || m_held_try.Waits(now))) return LeftBehind(real);
	Frame* generated = Generate(real);
	if (generated != nullptr && !m_common.host.pace.On() && generated->coming != 0) { // (it has no time of its own: this flip waits for it)
		(void)m_common.Bring(true);
		if (generated->coming != 0) m_common.Release(std::exchange(generated, nullptr));
	}
	if (generated == nullptr) return Unpaired();
	m_hold.Made();
	TellHold();
	m_held_try.Back(now);
	if (InSlots()) {
		m_slots.Pair(*generated, real);
		return true;
	}
	m_slots.Clear(nullptr); // (VRR has come on: what still waits for a refresh is older than these two)
	if (m_follows && m_common.host.pace.On() && (m_pace.Crowded(now) || m_pace.LateFlip())) {
		if (generated->coming != 0) {
			NotSeen(*generated);
		} else {
			m_common.Release(generated);
		}
		m_pace.Alone(now);
		m_generated_at = 0;
		m_real         = &real;
		m_cadence.Generated();
		return true;
	}
	m_generated_at = 0;
	m_real         = &real;
	m_cadence.Generated();
	m_pace.Generated(m_common.host.pace.On());
	if (m_follows && m_pace.Paced() && m_common.StillComing(*generated)) {
		m_coming = generated; // (PendingIn puts it up as soon as it is there)
	} else {
		ShowGenerated(*generated);
	}
	return true;
}

// The frame is shown alone; when it came still counts for the next pair.
bool FixedFrameGen::Unpaired() {
	NoPicture();
	m_common.counts.Break();
	if (InSlots()) m_slots.Passed();
	return false;
}

// The game's frames go out as they come, each at its flip. The generator gets two frames a second, for one picture that nobody sees: it tells whether that is still so. Now and
// then it gets a few more, with the game held (heldTry.h).
bool FixedFrameGen::LeftBehind(Frame& real) {
	const double now  = m_pace.LastFlip();
	const bool   held = m_held_try.Flip(now, m_flips, WouldStand() > 0.98 * m_pace.Interval(), m_common.host.work());
	if (held) {
		m_hold.Made();
	} else {
		m_hold.LetGo();
	}
	if (now >= m_try_at) {
		m_try_at = now + 1;
		m_tries  = 2;
	}
	if (held) m_tries = std::max(m_tries, 1);
	if (m_tries > 0) {
		m_tries--;
		if (Frame* const generated = Generate(real); generated != nullptr) NotSeen(*generated);
	} else {
		ResetGenerators(); // (nothing is made between frames that others lie between)
	}
	if (m_not_taken >= 4) { // (a loading screen: it is not the program now, and how fast it is will be seen anew)
		m_not_taken = 0;
		m_pace.Another();
		m_held_try.Back(now);
		m_hold.LetGo();
	} else {
		m_common.TellTooSlow();
	}
	return Unpaired();
}

void FixedFrameGen::Learn(double flip, double took) {
	using Says = Picture::FrameGen::HeldTry::Says;
	m_pace.Took(took);
	const Says says = m_held_try.Took(flip, m_pace.Fits(took, WouldStand()), m_pace.LastFlip());
	if (says == Says::Fast) m_pace.Learned(took);
	if (says == Says::Slow) {
		m_hold.LetGo();
		TellHold();
	}
}

void FixedFrameGen::NoPicture() {
	m_hold.None();
	TellHold();
}

void FixedFrameGen::TellHold() {
	const double held = Holds() ? m_hold.Frame(m_shortest) : 0;
	if (held == std::exchange(m_held, held)) return;
	m_common.log.Line('L', held * 1e3);
	m_common.host.hold(held);
}

// Whether pictures are made beside the game's frames. If not, the player reads why: the game fills the display by itself, or that takes too few to hold the
// game for them (GameHold).
bool FixedFrameGen::Room() {
	using Told = FrameGenHost::Room;
	using Picture::FrameGen::GameHold;
	Told room  = Told::There;
	bool looks = false;
	if (Holds()) {
		const double work = m_common.host.work();
		const auto   does = m_hold.Flip(m_pace.LastFlip(), m_shortest, work);
		m_common.log.Line('B', work * 1e3);
		looks           = does == GameHold::Does::Looks;
		room            = does == GameHold::Does::Idle ? Told::Full : GameHold::Fits(m_shortest) ? Told::There : Told::None;
		m_room = {};
	} else if (m_common.host.pace.On()) {
		const double shortest = m_follows ? m_shortest : std::max(m_shortest, m_slots.Refresh()); // (a slot can be shorter: gamescope's frame limit)
		room                  = m_room.Flip(m_pace.Interval(), shortest, m_follows) ? Told::There : Told::Full;
	}
	const bool other = m_shortest != std::exchange(m_none_for, m_shortest);
	// A game that Kyty's menu has paused fills the display by itself. The player who looks at the menu wants to know how it runs in play: what was so before stays
	// on the row, and only a game that still fills the display when it goes on is said to.
	constexpr double kAfterMenuSec = 2; // (thirty frames decide: a second and a half at 20 fps)
	const double     now           = m_pace.LastFlip();
	if (m_common.host.menu()) m_menu_until = now + kAfterMenuSec;
	const Told tell = room == Told::Full && now < m_menu_until ? m_told : room;
	const Told was  = std::exchange(m_told, tell);
	if (tell != was || (tell != Told::There && other)) m_common.host.room(tell); // (another frame limit: the reason names it)
	const bool makes = room == Told::There && !looks;
	if (makes != std::exchange(m_makes, makes)) ResetGenerators(); // (what they have is of a frame long ago when they go on)
	return makes;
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
	if (std::exchange(m_told, FrameGenHost::Room::There) != FrameGenHost::Room::There) m_common.host.room(FrameGenHost::Room::There);
	m_room   = {};
	m_hold   = {};
	m_makes  = true;
	m_held_try = {};
	TellHold();
}

FixedFrameGen::Frame* FixedFrameGen::Generate(Frame& real) {
	const auto made = m_common.generators.Get()->Generate(real);
	if (made.behind) {
		Learn(m_pace.LastFlip(), std::max(m_pace.Interval(), WouldStand())); // (or longer)
		m_common.TellTooSlow();
	}
	if (made.picture != nullptr) made.picture->mark = FkatMark::Between(m_given, real.mark, 0.5f);
	m_given     = made.given ? real.mark : FkatMark {};
	m_not_taken = made.given || made.behind ? 0 : m_not_taken + 1;
	if (made.picture == nullptr && made.given && GameWaits()) m_cadence.Unpaired();
	return made.picture;
}

void FixedFrameGen::ShowGenerated(Frame& generated) {
	m_generated = FrameGenCommon::Of(generated); // (before the present, whose own tick it has then)
	m_common.PutUp(generated);
	m_common.CountShown(true);
	m_generated_at = MonoSec();
	m_common.log.Line('G', m_generated_at);
	if (m_pace.Paced() && m_common.host.pace.draw_ahead) m_common.host.draw_ahead(*m_real); // (only with VRR: at a fixed refresh rate it waits in a slot, or has no time of its own)
}

void FixedFrameGen::DropComing(bool late) {
	Frame* const generated = std::exchange(m_coming, nullptr);
	if (generated == nullptr) return;
	if (late) m_common.TellTooSlow();
	NotSeen(*generated);
}

void FixedFrameGen::NotSeen(Frame& generated) {
	m_unseen      = FrameGenCommon::Of(generated);
	m_unseen_from = m_pace.LastFlip();
	m_common.Release(&generated);
}

bool FixedFrameGen::Tick(const VideoOut::FixedVblank& at) {
	m_follows  = false;
	m_shortest = at.shortest;
	TellHold();
	m_slots.Tick(at);
	return !InSlots() && ShowPending();
}

bool FixedFrameGen::ShowPending() {
	using Next = Picture::FrameGen::DoubleCadence::Next;
	DropComing(true); // (the next flip is here: its turn is over)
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
	TellHold();
	m_tell_shortest |= min_frame > 0 && m_pace.SetShortestFrame(min_frame);
	if (m_tell_shortest && m_cadence.HoldsReal()) {
		m_tell_shortest = false;
		std::fprintf(stderr, "[frame generation] pacing: shortest wait %.2f ms (the display's shortest frame %.2f ms + 0.1)\n",
		             m_pace.ShortestWait() * 1000.0, min_frame * 1000.0);
	}
	if (!m_slots.Empty()) return 0; // (the display followed none of them when they were made)
	double now = MonoSec();
	if (m_unseen.coming != 0) {
		(void)m_common.Bring();
		if (const double took = now - m_unseen_from; took >= Picture::FrameGen::RealFramePace::kLongest || m_common.IsDone(m_unseen)) {
			Learn(m_unseen_from, took);
			m_unseen = {};
		}
	}
	const double look = m_unseen.coming != 0 ? 0.0005 : std::numeric_limits<double>::infinity();
	if (!m_cadence.HoldsReal() || !m_pace.Paced()) return look;
	if (m_coming != nullptr) {
		if (!m_common.StillComing(*m_coming)) {
			ShowGenerated(*std::exchange(m_coming, nullptr));
			now = MonoSec();
		} else if (m_pace.Leaves(now) > 0) {
			return 0.0005;
		} else {
			DropComing(true);
			m_pace.Alone(now); // (the real frame's own time has come)
		}
	}
	if (!m_pace.IsDone()) {
		if (!m_common.IsDone(m_generated)) return 0.0005; // (asked again then: the generated picture is still on the GPU)
		m_generated_at = now;
		m_pace.Done(now, m_common.host.pace.mode == Picture::FrameGen::PaceMode::Midway);
		m_common.log.Line('D', now);
		m_common.host.finished(now);
		m_common.log.Line('W', m_pace.Wait() * 1000.0);
	}
	return std::min(m_pace.In(now, m_common.host.pace.lead), look);
}

void FixedFrameGen::GiveUp(const Frame* kept) {
	DropComing(false);
	m_unseen = {};
	if (m_cadence.HoldsReal() && m_real != kept) m_common.Release(m_real);
	m_slots.Clear(kept);
	m_common.counts.Break();
	m_cadence.RealGone();
}

} // namespace Libs::Graphics
