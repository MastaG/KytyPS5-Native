#include "graphics/picture/ledger/frameLedger.h"

#include <algorithm>
#include <cstddef>

namespace Picture {

const char* Name(NoFrame why) {
	switch (why) {
		case NoFrame::NoCall: return "no_call";
		case NoFrame::UnseenWriter: return "unseen_writer";
		case NoFrame::FromCpu: return "from_cpu";
		case NoFrame::FromCompute: return "from_compute";
		case NoFrame::Lost: return "lost";
		case NoFrame::NotFinished: return "not_finished";
	}
	return "?";
}

void FrameLedger::AddSurface(uint64_t base, uint64_t bytes) {
	std::lock_guard lock(m_mutex);
	const auto      it = std::find_if(m_registered.begin(), m_registered.end(), [&](const auto& r) { return r.first.base == base; });
	if (it != m_registered.end()) {
		it->second++;
		if (bytes <= it->first.bytes) return;
		it->first.bytes = bytes;
	} else {
		if (base == 0 || bytes == 0 || m_registered.size() >= kSurfaces) {
			m_counts.refused++;
			return;
		}
		m_registered.push_back({{base, bytes}, 1});
	}
	m_changes.push_back({base, bytes});
	m_changed.store(true, std::memory_order_release);
}
void FrameLedger::RemoveSurface(uint64_t base) {
	std::lock_guard lock(m_mutex);
	const auto      it = std::find_if(m_registered.begin(), m_registered.end(), [&](const auto& r) { return r.first.base == base; });
	if (it == m_registered.end()) {
		m_counts.refused++;
		return;
	}
	if (--it->second > 0) return;
	m_registered.erase(it);
	m_changes.push_back({base, 0});
	m_changed.store(true, std::memory_order_release);
}

std::vector<std::pair<uint64_t, uint64_t>> FrameLedger::Surfaces() const {
	std::lock_guard                            lock(m_mutex);
	std::vector<std::pair<uint64_t, uint64_t>> all;
	for (const auto& [surface, times]: m_registered) all.emplace_back(surface.base, surface.bytes);
	return all;
}

// What the game registered since the last call, into both views: a registration is not a packet of the ring and is not taken back.
void FrameLedger::TakeChanges() {
	if (!m_changed.load(std::memory_order_acquire)) return;
	std::vector<Change> changes;
	{
		std::lock_guard lock(m_mutex);
		changes.swap(m_changes);
		m_changed.store(false, std::memory_order_relaxed);
	}
	for (State* s: {&m_now, &m_kept}) {
		for (const Change& c: changes) {
			auto* const end = s->surfaces.data() + s->used;
			auto* const at  = std::find_if(s->surfaces.data(), end, [&](const Surface& f) { return f.base == c.base; });
			if (c.bytes == 0) {
				if (at != end) {
					*at     = *(end - 1);
					*(end - 1) = {};
					s->used--;
				}
			} else if (at != end) {
				at->bytes = c.bytes;
			} else if (s->used < kSurfaces) {
				s->surfaces[s->used++] = {c.base, c.bytes, FrameId {}, false};
			}
		}
	}
	m_from = m_now.used != 0 ? ~0ull : 0;
	m_to   = 0;
	for (size_t i = 0; i < m_now.used; i++) {
		m_from = std::min(m_from, m_now.surfaces[i].base);
		m_to   = std::max(m_to, m_now.surfaces[i].base + m_now.surfaces[i].bytes);
	}
}

FrameLedger::Surface* FrameLedger::Find(State& s, uint64_t address) {
	for (size_t i = 0; i < s.used; i++) {
		if (address >= s.surfaces[i].base && address - s.surfaces[i].base < s.surfaces[i].bytes) return &s.surfaces[i];
	}
	return nullptr;
}

FrameId FrameLedger::Open() {
	m_new_opened++;
	m_now.current = static_cast<FrameId>(++m_next);
	m_now.lost    = false;
	return m_now.current;
}
bool FrameLedger::Write(uint64_t address, uint64_t bytes) {
	if (bytes == 0) return false;
	TakeChanges();
	bool any = false;
	for (size_t i = 0; i < m_now.used; i++) {
		Surface& s = m_now.surfaces[i];
		if (address >= s.base + s.bytes || s.base >= address + bytes) continue;
		any = true;
		if (m_now.lost) continue; // (by which frame is not known: as not seen)
		if (s.written && s.frame != m_now.current) m_now.mixed++;
		s.frame   = m_now.current;
		s.written = true;
	}
	return any;
}
void FrameLedger::Flip(FlipId flip, uint64_t base) {
	TakeChanges();
	if (std::any_of(m_new.begin(), m_new.end(), [&](const Entry& e) { return e.flip == flip; })) return; // (a buffer submitted twice)
	Entry    e {flip, {m_now.lost ? NoFrame::Lost : NoFrame::UnseenWriter, false}, false};
	Surface* s = Find(m_now, base);
	if (s != nullptr && s->written) {
		if (s->frame == FrameId {}) {
			e.shown.frame = NoFrame::NoCall;
		} else {
			e.shown = {s->frame, s->frame == m_now.flipped};
		}
	} else if (s != nullptr && s->base == m_now.flipped_base && s->frame != FrameId {}) {
		e.shown = {s->frame, true}; // (shown a second time, and no other in between)
	}
	if (s != nullptr) s->written = false;
	const auto* frame  = std::get_if<FrameId>(&e.shown.frame);
	e.before_call      = frame != nullptr && *frame != m_now.current;
	m_now.flipped      = frame != nullptr ? *frame : FrameId {};
	m_now.flipped_base = s != nullptr ? s->base : 0;
	m_new.push_back(e);
}
void FrameLedger::Commit() {
	if (!m_new.empty() || m_new_opened != 0 || m_now.mixed != 0) {
		std::lock_guard lock(m_mutex);
		m_counts.opened += m_new_opened;
		m_counts.mixed += m_now.mixed;
		for (const Entry& e: m_new) {
			const auto end = m_flips.begin() + static_cast<std::ptrdiff_t>(m_count);
			if (std::any_of(m_flips.begin(), end, [&](const Entry& k) { return k.flip == e.flip; })) continue;
			if (m_count == kFlips) { // (nobody takes them: the oldest goes)
				std::move(m_flips.begin() + 1, m_flips.end(), m_flips.begin());
				m_count--;
				m_counts.refused++;
			}
			m_flips[m_count++] = e;
			m_counts.before_call += e.before_call ? 1 : 0;
		}
	}
	m_now.mixed  = 0;
	m_new_opened = 0;
	m_new.clear();
	m_kept = m_now;
}
void FrameLedger::Abandon() {
	TakeChanges();
	m_now        = m_kept;
	m_new_opened = 0;
	m_new.clear();
}

void FrameLedger::Lost() {
	TakeChanges();
	for (State* s: {&m_now, &m_kept}) {
		for (size_t i = 0; i < s->used; i++) {
			s->surfaces[i].frame   = {};
			s->surfaces[i].written = false;
		}
		s->current = s->flipped = {};
		s->flipped_base         = 0;
		s->lost                 = true;
	}
	std::lock_guard lock(m_mutex);
	m_counts.lost++;
}

Shown FrameLedger::Take(FlipId flip, bool passed, FlipFrom from) {
	std::lock_guard lock(m_mutex);
	m_counts.flips++;
	const auto end = m_flips.begin() + static_cast<std::ptrdiff_t>(m_count);
	const auto at  = std::find_if(m_flips.begin(), end, [&](const Entry& e) { return e.flip == flip; });
	Shown      shown {from == FlipFrom::Cpu ? NoFrame::FromCpu : from == FlipFrom::Compute ? NoFrame::FromCompute : NoFrame::Lost, false};
	if (at != end) {
		shown = at->shown;
		std::move(at + 1, end, m_flips.begin()); // (it and those before it)
		m_count = static_cast<size_t>(end - at) - 1;
		if (!passed) shown = {NoFrame::NotFinished, false};
	}
	if (std::holds_alternative<FrameId>(shown.frame)) (shown.again ? m_counts.again : m_counts.shown)++;
	return shown;
}
FrameLedger::Counts FrameLedger::Count() const {
	std::lock_guard lock(m_mutex);
	Counts          c = m_counts;
	c.skipped         = c.opened > c.shown ? c.opened - c.shown : 0;
	return c;
}

} // namespace Picture
