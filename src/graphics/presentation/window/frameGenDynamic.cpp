#include "graphics/presentation/window/frameGenDynamic.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/cadenceSwitches.h"
#include "graphics/picture/framegen/guideFrame.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace Libs::Graphics {

using Picture::FrameGen::Pairing;

bool DynamicFrameGen::Flip(Frame& real, const FrameGen::Grant& grant) {
	auto& generators = m_common.generators;
	if (!FrameGen::CanBeInput(real)) return false;
	m_on = true;
	if (std::exchange(m_grant, grant) != grant) m_chain.Forget(); // (a new generator has no pair)
	const bool   works    = generators.Ready(grant);
	const size_t given_up = m_cadence.Arrived(Picture::MonoSec());
	auto&        counts   = m_common.counts.dynamic;
	counts.frames++;
	counts.unknown += real.fg_boundary == 0 || real.fg_boundary == Picture::FrameGen::kNoGuides ? 1 : 0;
	Waiting w {&real};
	if (works) w.has_guides = generators.Get()->TakeGuides(&w.guides, real.fg_boundary);
	m_queue.push_back(w);
	GivePassed(given_up);
	DropOldest(given_up);
	return true;
}

void DynamicFrameGen::Stop() {
	Flush();
	m_on = false;
}

bool DynamicFrameGen::Vblank() {
	if (!m_on) return false; // (not counted either: with VRR the vblanks follow the flips then, and the period is not the one to come)
	m_vblank = Picture::MonoSec();
	m_cadence.Vblank(m_vblank);
	auto& counts = m_common.counts.dynamic;
	counts.vblanks++;
	if (m_queue.empty()) return false;
	m_common.generators.Retire();
	const auto due = m_cadence.Now(Picture::Control::DynamicClockSmooth(), Picture::Control::DynamicEveryReal());
	GivePassed(due.passed);
	DropOldest(due.passed);

	Waiting&      a         = m_queue[0];
	Waiting*      b         = m_queue.size() >= 2 ? &m_queue[1] : nullptr;
	const bool    generator = m_common.generators.WorksDynamic();
	const auto    first     = AsPair(a);
	const auto    second    = b != nullptr ? AsPair(*b) : Picture::FrameGen::PairFrame {};
	const Pairing pair      = m_chain.Judge(generator, first, b != nullptr ? &second : nullptr);
	counts.no_guides += pair == Pairing::NoGuides ? 1 : 0;

	vk::CommandBuffer command = nullptr;
	bool              held    = pair == Pairing::Held;
	if (MustBeGiven(pair)) {
		command = Begin();
		held    = Give(command, a, *b, pair == Pairing::Follows);
	}
	if (due.between) {
		counts.between++;
		counts.wanted += due.generate ? 1 : 0;
		counts.apart[std::min<uint64_t>(due.apart, 4)]++;
	}
	Frame* generated = nullptr;
	bool   made      = false;
	if (held && due.generate) {
		auto& driver = *m_common.generators.Get();
		if (driver.PicturesCome() && command) {
			Submit(*a.frame, *b->frame, nullptr);
			command = nullptr;
		} else if (!driver.PicturesCome() && !command) {
			command = Begin();
		}
		generated = &FrameGen::NewGenerated(m_common.host.graphics, m_common.host.frames, *b->frame);
		made      = driver.PicturesCome() ? driver.Ask(*generated, due.phase) : Generate(command, *b->frame, *generated, due.phase);
		generated->mark = FkatMark::Between(a.frame->mark, b->frame->mark, due.phase);
	}
	if (command) Submit(*a.frame, *b->frame, generated);
	if (generated != nullptr && !made) {
		counts.not_shown++;
		m_common.Release(generated);
		generated = nullptr;
	}
	if (held && due.second && !due.generate) m_common.generators.Get()->EndPair();
	return ShowDue(due, generated);
}

vk::CommandBuffer DynamicFrameGen::Begin() {
	(void)m_common.Bring(true); // (the last pair's picture is through with what the next pair is written into)
	return m_common.host.scheduler.BeginCommand(m_common.generators.Get()->NeedsGraphicsQueue()).Handle();
}

Picture::FrameGen::PairFrame DynamicFrameGen::AsPair(const Waiting& w) {
	return {w.frame->serial, FrameGen::LookOf(*w.frame), w.has_guides};
}
// Two frames that come within a vblank or so of each other can both be due before a vblank has seen them as a pair.
void DynamicFrameGen::GivePassed(size_t passed) {
	if (!m_common.generators.WorksDynamic() || !m_common.generators.Get()->WantsEveryPair()) return;
	for (size_t i = 0; i < passed && i + 1 < m_queue.size(); i++) {
		Waiting &  a = m_queue[i], &b = m_queue[i + 1];
		const auto first = AsPair(a), second = AsPair(b);
		const auto pair  = m_chain.Judge(true, first, &second);
		if (!MustBeGiven(pair)) continue;
		(void)Give(Begin(), a, b, pair == Pairing::Follows);
		Submit(*a.frame, *b.frame, nullptr);
		m_common.generators.Get()->EndPair();
	}
}

bool DynamicFrameGen::ShowDue(const Picture::FrameGen::DynamicCadence::Shows& due, Frame* generated) {
	Frame* frame = generated != nullptr ? generated : m_queue[due.second ? 1 : 0].frame;
	// The last picture stays: it is due again, or an older one is. That happens when a picture between two frames is on the screen, or waits for it, and no
	// further one can be made: the first of the two is then the nearer. (It can still wait in front of that picture, and must not be in the list twice.)
	const double content = generated != nullptr ? due.generated_time : due.real_time;
	if (frame == (m_later.empty() ? m_common.host.main.frame : m_later.back().frame) || content < m_content || Waits(frame)) {
		if (generated != nullptr) m_common.Release(generated);
		LogShown(2);
		return ShowLater();
	}
	m_content = content;
	LogShown(generated != nullptr ? 1 : 0);
	m_real_alone = generated != nullptr ? 0 : m_real_alone + 1;
	if (generated != nullptr && m_asked == 0) { // (one at a time: with a picture a vblank, one that takes longer than that would never be seen done)
		m_made  = FrameGenCommon::Of(*generated);
		m_asked = m_vblank;
	}
	const double after = Delay();
	(void)ShowLater();
	if (m_later.size() >= kMost) { // (vblanks that come faster than they did)
		Frame* const oldest = m_later.front().frame;
		m_later.pop_front();
		GiveBack(oldest);
	}
	// (Not before the one in front of it, when the delay has just become shorter: that one goes first, and In would say that something is due while nothing is.)
	m_later.push_back({frame, generated != nullptr, std::max(m_vblank + after, m_later.empty() ? 0 : m_later.back().due)});
	if (after > 0 && m_common.host.pace.draw_ahead) m_later.back().to_draw = !m_common.DrawAhead(*frame);
	return ShowLater();
}

double DynamicFrameGen::Delay() const {
	if (!m_common.host.pace.On() || m_real_alone > kRealAlone) return 0; // (a game that needs no pictures between its own waits for none)
	return m_follows ? std::min(m_latency.Usual(), kLongest * m_cadence.Period()) : m_slots.Late();
}

bool DynamicFrameGen::ShowLater() {
	const auto due = [now = Picture::MonoSec()](const Later& l) { return now >= l.due - 0.0002; };
	if (m_later.empty() || !due(m_later.front())) return false;
	if (m_common.StillComing(*m_later.front().frame)) { // (In asks again, until the turn of the one behind it)
		if (m_later.size() < 2 || !due(m_later[1])) return false;
		Frame* const late = m_later.front().frame;
		m_later.pop_front();
		m_common.TooLate(late);
	}
	const Later next = m_later.front();
	m_later.pop_front();
	Show(*next.frame);
	m_common.counts.At(Picture::MonoSec());
	if (!m_follows) m_common.counts.Held(m_slots.Now(), next.generated);
	m_common.CountShown(next.generated);
	return true;
}

double DynamicFrameGen::In(bool follows) {
	m_follows         = follows;
	const bool coming = m_common.Bring();
	for (Later& l: m_later) {
		if (l.to_draw) l.to_draw = !m_common.DrawAhead(*l.frame);
	}
	const double now = Picture::MonoSec();
	if (m_asked != 0 && m_common.IsDone(m_made)) {
		m_latency.Done(now - m_asked);
		if (!follows) m_slots.Done(now - m_asked);
		m_asked = 0;
	}
	const size_t next = !m_later.empty() && m_later.front().frame->coming != 0 ? 1 : 0; // (as FrameGenSlots::In)
	const double in   = next >= m_later.size() ? std::numeric_limits<double>::infinity() : m_later[next].due - now;
	return (m_asked == 0 && !coming) || in <= 0 ? in : std::min(in, 0.0005); // (asked again then: the picture is still being made)
}

void DynamicFrameGen::LogShown(int kind) {
	m_common.log.Line('T', m_vblank);
	m_common.log.Line('C', m_content, kind);
}

bool DynamicFrameGen::Give(vk::CommandBuffer command, Waiting& a, Waiting& b, bool follows) {
	const bool ok = m_common.generators.Get()->Give(command, *a.frame, *b.frame, b.guides, follows);
	b.has_guides  = false; // read or released
	if (ok) {
		m_chain.Given(a.frame->serial, b.frame->serial);
	} else {
		m_chain.Forget();
	}
	auto& counts = m_common.counts.dynamic;
	counts.pairs++;
	counts.started_over += follows ? 0 : 1;
	counts.refused += ok ? 0 : 1;
	return ok;
}

bool DynamicFrameGen::Generate(vk::CommandBuffer command, Frame& b, Frame& generated, float phase) {
	generated.Transit(command, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	const bool made       = m_common.generators.Get()->GenerateAt(command, b, generated, phase);
	generated.image.state = {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite, vk::ImageLayout::eGeneral};
	return made;
}

void DynamicFrameGen::Submit(Frame& a, Frame& b, Frame* generated) {
	a.WhenMade(m_common.host.scheduler);
	b.WhenMade(m_common.host.scheduler);
	if (generated != nullptr) generated->WhenMade(m_common.host.scheduler);
	SubmitInfo with;
	m_common.generators.Get()->AddTo(&with);
	const uint64_t tick = m_common.host.scheduler.Submit(with);
	m_common.generators.Get()->Submitted(tick);
	a.present_tick = std::max(a.present_tick, tick); // read by this submission
	b.present_tick = std::max(b.present_tick, tick);
	if (generated != nullptr) generated->present_tick = tick;
}

void DynamicFrameGen::Show(Frame& frame) {
	auto&  main   = m_common.host.main;
	Frame* before = main.frame;
	main          = {&frame, 0, false};
	if (before != &frame) GiveBack(before);
	m_common.host.present();
}

void DynamicFrameGen::GiveBack(Frame* frame) {
	const auto is_it = [frame](const Waiting& w) { return w.frame == frame; };
	if (frame == nullptr || frame == m_common.host.main.frame || std::any_of(m_queue.begin(), m_queue.end(), is_it)) return;
	if (!Waits(frame)) m_common.Release(frame);
}

bool DynamicFrameGen::Waits(const Frame* frame) const {
	return std::ranges::any_of(m_later, [frame](const Later& l) { return l.frame == frame; });
}

void DynamicFrameGen::DropOldest(size_t n) {
	for (; n > 0; n--) {
		const Waiting old = m_queue.front();
		m_queue.pop_front();
		if (old.has_guides) NativeUpscaler::FgRelease(old.guides.set);
		GiveBack(old.frame);
	}
}

void DynamicFrameGen::Flush() {
	while (!m_later.empty()) { // (older than the newest frame, which is shown)
		Frame* const frame = m_later.front().frame;
		m_later.pop_front();
		GiveBack(frame); // (not while it is in the list once more)
	}
	m_content = 0; // (the next frames count from anew)
	if (m_queue.empty()) return;
	for (const Waiting& w: m_queue) {
		if (w.has_guides) NativeUpscaler::FgRelease(w.guides.set);
	}
	const std::deque<Waiting> left = std::exchange(m_queue, {});
	m_cadence.Clear();
	m_chain.Forget();
	Frame* const before = m_common.host.main.frame;
	Frame* const newest = left.back().frame;
	if (newest != before) Show(*newest); // (`before` goes back here, whether it was in the queue or not)
	for (const Waiting& w: left) {
		if (w.frame != before) GiveBack(w.frame);
	}
}

} // namespace Libs::Graphics
