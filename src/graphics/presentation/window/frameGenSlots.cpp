#include "graphics/presentation/window/frameGenSlots.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"

#include <algorithm>
#include <limits>

namespace Libs::Graphics {

using Picture::MonoSec;
using Picture::FrameGen::SlotPace;

void FrameGenSlots::Tick(const VideoOut::FixedVblank& at) {
	m_pace.Tick(MonoSec(), at.refreshes, at.lead, at.refresh);
}

void FrameGenSlots::Add(const Waiting& w) {
	while (m_waiting.size() >= kMost) { // a generated one goes first, else the oldest
		const auto generated = std::ranges::find_if(m_waiting, [](const Waiting& one) { return one.generated; });
		const auto goes      = generated != m_waiting.end() ? generated : m_waiting.begin();
		m_common.Release(goes->frame);
		m_waiting.erase(goes);
	}
	m_waiting.push_back(w);
	if (m_common.host.pace.draw_ahead && w.slot > m_pace.Slot(MonoSec())) m_waiting.back().to_draw = !m_common.DrawAhead(*w.frame);
}

void FrameGenSlots::Pair(Frame& generated, Frame& real) {
	m_flip          = MonoSec();
	m_made          = FrameGenCommon::Of(generated);
	m_seen          = false;
	const auto pair = m_pace.Flip(m_flip, m_waiting.empty() ? m_shown : m_waiting.back().slot);
	if (pair.generated == SlotPace::kNone) {
		m_common.Release(&generated);
	} else {
		Add({&generated, true, pair.generated});
		(void)ShowDue(); // (before anything is drawn ahead behind it)
	}
	Add({&real, false, pair.real});
	(void)ShowDue();
}

void FrameGenSlots::Alone(Frame& real, double interval) {
	// (With a flip in nearly every refresh those that wait would never catch up: the older ones are not shown then.)
	const size_t may_wait = interval > 0 && interval < 1.5 * m_pace.Period() ? 0 : 1;
	while (m_waiting.size() > may_wait) {
		m_common.TooLate(m_waiting.front().frame);
		m_waiting.pop_front();
	}
	const int64_t last = m_waiting.empty() ? m_shown : m_waiting.back().slot;
	Add({&real, false, std::max(last + 1, m_pace.Slot(MonoSec()))});
	(void)ShowDue();
}

bool FrameGenSlots::ShowDue(bool any) {
	const int64_t slot = m_pace.Slot(MonoSec());
	if (m_waiting.empty() || (!any && (m_waiting.front().slot > slot || m_shown >= slot))) return false;
	while (m_waiting.size() > 1 && m_waiting.front().generated && m_waiting[1].slot <= slot) { // its turn is over
		m_common.TooLate(m_waiting.front().frame);
		m_waiting.pop_front();
	}
	if (m_common.StillComing(*m_waiting.front().frame)) { // (In asks again, until its turn is over)
		if (!any) return false;
		m_common.Release(m_waiting.front().frame);
		m_waiting.pop_front();
		if (m_waiting.empty()) return false;
	}
	const Waiting w = m_waiting.front();
	m_waiting.pop_front();
	m_shown = slot;
	m_common.PutUp(*w.frame);
	m_common.CountShown(w.generated);
	const double now = MonoSec();
	m_common.counts.At(now);
	m_common.counts.Held(slot, w.generated);
	m_common.log.Line(w.generated ? 'G' : 'R', now);
	return true;
}

double FrameGenSlots::In() {
	const bool coming = m_common.Bring();
	for (Waiting& w: m_waiting) {
		if (w.to_draw) w.to_draw = !m_common.DrawAhead(*w.frame);
	}
	const double now = MonoSec();
	if (!m_seen && m_common.IsDone(m_made)) {
		m_seen = true;
		m_pace.Done(now - m_flip);
		m_common.log.Line('D', now);
	}
	// (Also when none waits: a picture may be done after its real frame went out, and that has to be known.)
	const size_t next = !m_waiting.empty() && m_waiting.front().frame->coming != 0 ? 1 : 0; // (one that cannot be put up yet: the turn of the one behind it)
	const double in   = next >= m_waiting.size() ? std::numeric_limits<double>::infinity() : m_pace.In(std::max(m_waiting[next].slot, m_shown + 1), now);
	return (m_seen && !coming) || in <= 0 ? in : std::min(in, 0.0005); // (asked again then: the picture is still being made)
}

void FrameGenSlots::Clear(const Frame* kept) {
	for (const Waiting& w: m_waiting) {
		if (w.frame != kept) m_common.Release(w.frame);
	}
	m_waiting.clear();
	m_pace.Break();
}

} // namespace Libs::Graphics
