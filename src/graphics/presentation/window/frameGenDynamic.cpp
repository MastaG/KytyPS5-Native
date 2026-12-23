#include "graphics/presentation/window/frameGenDynamic.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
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
	if (works) {
		w.has_guides = grant.choice.maker == FrameGen::Maker::Mako ? generators.Mako()->TakeGuides(&w.guides, real.fg_boundary)
		                                                     : generators.Fsr3()->TakeGuides(&w.guides, real.fg_boundary);
	}
	m_queue.push_back(w);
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
	const FrameGen::Maker maker = m_grant.choice.maker;
	m_common.generators.Retire();
	const auto due = m_cadence.Now(Picture::Control::DynamicClockSmooth());
	DropOldest(due.passed);

	const auto as_pair = [](const Waiting& w) {
		return Picture::FrameGen::PairFrame {w.frame->serial, FrameGen::LookOf(*w.frame), w.has_guides};
	};
	Waiting&      a         = m_queue[0];
	Waiting*      b         = m_queue.size() >= 2 ? &m_queue[1] : nullptr;
	const bool    generator = m_common.generators.WorksDynamic();
	const auto    first     = as_pair(a);
	const auto    second    = b != nullptr ? as_pair(*b) : Picture::FrameGen::PairFrame {};
	const Pairing pair      = m_chain.Judge(generator, first, b != nullptr ? &second : nullptr);
	counts.no_guides += pair == Pairing::NoGuides ? 1 : 0;

	vk::CommandBuffer command = nullptr;
	bool              held    = pair == Pairing::Held;
	if (MustBeGiven(pair)) {
		command = m_common.host.scheduler.BeginCommand().Handle();
		held    = Give(command, maker, a, *b, pair == Pairing::Follows);
	}
	if (due.between) {
		counts.between++;
		counts.wanted += due.generate ? 1 : 0;
		counts.apart[std::min<uint64_t>(due.apart, 4)]++;
	}
	Frame* generated = nullptr;
	bool   made = false, dumping = false;
	if (held && due.generate) {
		if (!command) command = m_common.host.scheduler.BeginCommand().Handle();
		generated = &m_common.NewGenerated(*b->frame);
		made      = Generate(command, maker, *b->frame, *generated, due.phase, dumping);
	}
	if (command) Submit(maker, dumping, *a.frame, *b->frame, generated);
	if (generated != nullptr && !made) {
		counts.not_shown++;
		m_common.host.frames.Release(generated);
		generated = nullptr;
	}
	return ShowDue(due, generated);
}

bool DynamicFrameGen::ShowDue(const Picture::FrameGen::DynamicCadence::Shows& due, Frame* generated) {
	Frame* frame = generated != nullptr ? generated : m_queue[due.second ? 1 : 0].frame;
	// The last picture stays: it is due again, or an older one is. That happens when a picture between two frames is on the screen, or waits for it, and no
	// further one can be made: the first of the two is then the nearer. (It can still wait in front of that picture, and must not be in the list twice.)
	const double content = generated != nullptr ? due.generated_time : due.real_time;
	if (frame == (m_later.empty() ? m_common.host.main.frame : m_later.back().frame) || content < m_content || Waits(frame)) {
		if (generated != nullptr) m_common.host.frames.Release(generated); // (once the GPU is done with it)
		LogShown(2);
		return ShowLater();
	}
	m_content = content;
	LogShown(generated != nullptr ? 1 : 0);
	m_real_alone = generated != nullptr ? 0 : m_real_alone + 1;
	if (generated != nullptr && m_asked == 0) { // (one at a time: with a picture a vblank, one that takes longer than that would never be seen done)
		m_tick  = generated->present_tick;
		m_asked = m_vblank;
	}
	const double after = Delay();
	(void)ShowLater();
	if (m_later.size() >= kMost) { // (vblanks that come faster than they did)
		Frame* const oldest = m_later.front().frame;
		m_later.pop_front();
		GiveBack(oldest);
	}
	m_later.push_back({frame, generated != nullptr, m_vblank + after});
	if (after > 0 && m_common.host.pace.draw_ahead) m_common.host.draw_ahead(*frame);
	return ShowLater();
}

double DynamicFrameGen::Delay() const {
	if (!m_common.host.pace.On() || m_real_alone > kRealAlone) return 0; // (a game that needs no pictures between its own waits for none)
	return m_follows ? std::min(m_latency.Usual(), kLongest * m_cadence.Period()) : m_slots.Late();
}

bool DynamicFrameGen::ShowLater() {
	if (m_later.empty() || Picture::MonoSec() < m_later.front().due - 0.0002) return false;
	const Later next = m_later.front();
	m_later.pop_front();
	Show(*next.frame);
	m_common.counts.At(Picture::MonoSec());
	if (!m_follows) m_common.counts.Held(m_slots.Now(), next.generated);
	m_common.CountShown(next.generated);
	return true;
}

double DynamicFrameGen::In(bool follows) {
	m_follows        = follows;
	const double now = Picture::MonoSec();
	if (m_asked != 0 && m_common.host.scheduler.IsFree(m_tick)) {
		m_latency.Done(now - m_asked);
		if (!follows) m_slots.Done(now - m_asked);
		m_asked = 0;
	}
	const double in = m_later.empty() ? std::numeric_limits<double>::infinity() : m_later.front().due - now;
	return m_asked == 0 || in <= 0 ? in : std::min(in, 0.0005); // (asked again then: the picture is still on the GPU)
}

void DynamicFrameGen::LogShown(int kind) {
	m_common.log.Line('T', m_vblank);
	m_common.log.Line('C', m_content, kind);
}

bool DynamicFrameGen::Give(vk::CommandBuffer command, FrameGen::Maker maker, Waiting& a, Waiting& b, bool follows) {
	const bool ok = maker == FrameGen::Maker::Mako ? GiveMako(command, *a.frame, b, follows) : GiveFsr3(command, *a.frame, b, follows);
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

bool DynamicFrameGen::GiveFsr3(vk::CommandBuffer command, Frame& a, Waiting& b, bool follows) {
	b.frame->Transit(command, vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	a.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	auto&      fsr3     = *m_common.generators.Fsr3();
	const auto previous = FrameGen::Fsr3Real(a);
	fsr3.SetHdr(b.frame->IsHdr());
	return fsr3.Advance(command, follows ? &previous : nullptr, FrameGen::Fsr3Real(*b.frame), b.guides, !follows);
}

// Each real frame goes into MAKO FG's history once, in order: the first one too when the pair does not follow the last.
bool DynamicFrameGen::GiveMako(vk::CommandBuffer command, Frame& a, Waiting& b, bool follows) {
	auto&      mako = *m_common.generators.Mako();
	const auto read = [&](Frame& f, const Picture::FrameGen::GuideFrame* guides) {
		return mako.RecordInputDynamic(command, FrameGen::MakoReal(f), guides);
	};
	const auto prepare = [&](Frame& f) {
		f.EnsureView(m_common.host.graphics);
		f.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	};
	bool ok = true;
	if (!follows) {
		mako.Reset();
		prepare(a);
		ok = read(a, nullptr);
	}
	prepare(*b.frame);
	if (ok) {
		ok = read(*b.frame, &b.guides); // (which are its own from here)
	} else {
		NativeUpscaler::FgRelease(b.guides.set);
	}
	return ok && mako.Schedule();
}

bool DynamicFrameGen::Generate(vk::CommandBuffer command, FrameGen::Maker maker, Frame& b, Frame& generated, float phase, bool& dumping) {
	generated.Transit(command, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	bool made = FrameGen::CanBeOutput(generated);
	if (maker == FrameGen::Maker::Mako) { // (it reads its own copies of the pair)
		generated.EnsureView(m_common.host.graphics);
		if (made) m_common.generators.Mako()->RecordOutputAt(command, FrameGen::MakoOutput(generated), phase);
	} else {
		b.Transit(command, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		auto&      fsr3 = *m_common.generators.Fsr3();
		const auto real = FrameGen::Fsr3Real(b), output = FrameGen::Fsr3Output(generated);
		made    = made && fsr3.Generate(command, real, output, phase);
		dumping = made && fsr3.DumpRecord(command, real, output);
	}
	generated.image.state = {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite, vk::ImageLayout::eGeneral};
	return made;
}

void DynamicFrameGen::Submit(FrameGen::Maker maker, bool dumping, Frame& a, Frame& b, Frame* generated) {
	auto&          scheduler = m_common.host.scheduler;
	const uint64_t tick      = scheduler.Submit();
	if (maker == FrameGen::Maker::Mako) {
		m_common.generators.Mako()->Submitted(tick);
	} else {
		m_common.generators.Fsr3()->Submitted(tick);
	}
	if (dumping) {
		scheduler.Wait(tick);
		m_common.generators.Fsr3()->DumpWrite();
	}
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
	if (!Waits(frame)) m_common.host.frames.Release(frame);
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
