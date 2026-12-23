#include "graphics/picture/ledger/frameLedgerShadow.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <string>

namespace Picture {

namespace {
// VideoOut's EopFlipContext: a kernel context (bit 27), the request's low byte, nothing between.
constexpr uint32_t kFlipContext = 0x08000000u, kFlipContextMask = 0x0fffff00u;
} // namespace

void FrameLedgerShadow::Reserve(uint32_t ctx, uint64_t request, uint64_t base) {
	// (The title gets the context after this and submits it later: whoever reads the entry for a packet sees it whole.)
	Reserved& r = m_reserved[ctx & 0xffu];
	r.base.store(base, std::memory_order_relaxed);
	r.request.store(request, std::memory_order_release);
}

void FrameLedgerShadow::Call(bool on_ring, uint64_t packet) {
	if (!on_ring) {
		m_elsewhere.fetch_add(1, std::memory_order_relaxed);
		m_off_ring.store(true, std::memory_order_release);
		return;
	}
	Settle();
	(void)m_ledger.Open();
	m_epoch++;
	if (m_calls.n < m_calls.list.size()) m_calls.list[m_calls.n] = {packet, 0};
	m_calls.n++;
}
void FrameLedgerShadow::Dispatch(bool on_ring, uint64_t packet, bool starts) {
	if (starts) return Call(on_ring, packet);
	if (!on_ring || packet == 0) return;
	for (size_t i = 0; i < std::min(m_again.n, m_again.list.size()); i++) {
		if (m_again.list[i].packet != packet) continue;
		Call(true, packet);
		if (m_again.list[i].id != 0) Named(m_again.list[i].id); // (its boundary went with the snapshot)
		return;
	}
}
void FrameLedgerShadow::Named(uint64_t id) {
	Settle();
	const auto frame = static_cast<uint64_t>(m_ledger.Current());
	if (frame == 0) return;
	if (m_calls.n != 0 && m_calls.n <= m_calls.list.size()) m_calls.list[m_calls.n - 1].id = id;
	std::lock_guard lock(m_mutex);
	Number&         n = m_numbers[frame % m_numbers.size()];
	if (n.frame == frame && n.id != id) m_renumbered.fetch_add(1, std::memory_order_relaxed);
	n = {frame, id}; // (also before Commit: an abandoned frame's id is never given again)
}
void FrameLedgerShadow::Draw(const uint64_t* targets) {
	Settle();
	if (m_from_scan) {
		for (; m_cut_at < m_note_at; m_cut_at++) (void)m_ledger.Write(m_note[m_cut_at].target);
		return;
	}
	for (int i = 0; i < 8; i++) {
		if (targets[i] != 0) (void)m_ledger.Write(targets[i]);
	}
}
void FrameLedgerShadow::Lost() {
	m_ledger.Lost();
	m_epoch++;
	m_again.n = 0;
}
void FrameLedgerShadow::Flip(uint32_t ctx) {
	if ((ctx & kFlipContextMask) != kFlipContext) return;
	const Reserved& r       = m_reserved[ctx & 0xffu];
	const uint64_t  request = r.request.load(std::memory_order_acquire);
	if (request == 0 || request == m_recorded[ctx & 0xffu]) return; // another output's, or its command buffer submitted again
	Settle();
	m_ledger.Flip(static_cast<FlipId>(request), r.base.load(std::memory_order_relaxed));
	m_epoch++;
	if (m_flips_used < m_flips.size()) m_flips[m_flips_used++] = request;
}
void FrameLedgerShadow::End(bool accepted) {
	if (accepted) {
		for (size_t i = 0; i < m_flips_used; i++) m_recorded[m_flips[i] & 0xffu] = m_flips[i];
		if (m_from_scan) m_unplaced.fetch_add(m_notes - m_note_at, std::memory_order_relaxed);
		m_ledger.Commit();
		m_again.n = 0;
	} else {
		m_ledger.Abandon();
		m_again = m_calls;
	}
	m_epoch++;
	m_calls.n = m_flips_used = m_notes = m_note_at = m_cut_at = 0;
	m_from_scan                                               = false;
}

void FrameLedgerShadow::ScanDraw(uint64_t va, uint32_t run, const uint64_t* targets) {
	for (uint32_t i = 0; i < 8; i++) {
		if (targets[i] == 0 || !m_ledger.Covers(targets[i])) continue;
		if (m_notes == m_note.size()) {
			m_missed.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		m_note[m_notes++] = {va, targets[i], run};
	}
}
// The scan walks the packets in the order the ring runs them, so the next draw kept is in this stretch or in a later one. A stretch that is
// called twice is in the list twice, each time with a run of its own.
void FrameLedgerShadow::Span(uint64_t va, uint64_t bytes) {
	Settle();
	const size_t first = m_note_at;
	for (; m_note_at < m_notes; m_note_at++) {
		const Note& n = m_note[m_note_at];
		if (n.run != m_note[first].run || n.va < va || n.va - va >= bytes) break;
		(void)m_ledger.Write(n.target);
	}
	m_cut_at = m_note_at;
}
void FrameLedgerShadow::Cut(uint64_t va) {
	m_cut_at = m_note_at;
	while (m_note_at < m_notes && m_note[m_note_at].va == va && m_note[m_note_at].run == m_note[m_cut_at].run) m_note_at++;
}

void FrameLedgerShadow::Take(uint32_t ctx, uint64_t request, bool passed) {
	if (m_reserved[ctx & 0xffu].request.load(std::memory_order_acquire) != request) return; // another output's
	const Shown     shown = m_ledger.Take(static_cast<FlipId>(request), passed);
	std::lock_guard lock(m_mutex);
	m_answers[request % m_answers.size()] = {request, shown};
}

// Counts the flip, and says how the two answers differ.
FrameLedgerShadow::Kind FrameLedgerShadow::Judge(const FlipFrame& ledger, uint64_t today) {
	Tally& t = m_tally;
	t.flips++;
	if (const auto* const why = std::get_if<NoFrame>(&ledger.shown.frame)) {
		const Kind kind = Why(*why);
		(kind == Kind::NoCall ? t.gets_no_call : kind == Kind::NotFinished ? t.gets_not_finished : t.gets_not_seen)++;
		(today == 0 ? t.neither : kind == Kind::NoCall ? t.no_call : kind == Kind::NotFinished ? t.not_finished : t.not_seen)++;
		return today == 0 ? Kind::Same : kind;
	}
	(ledger.id == 0 ? t.gets_unnumbered : ledger.shown.again ? t.gets_again : t.gets_new)++;
	if (today == 0) {
		t.today_none++;
		return Kind::Same; // (more is known than today: nothing is lost)
	}
	(ledger.id == today ? t.agree : ledger.id == 0 ? t.unnumbered : t.differ)++;
	return ledger.id == today ? Kind::Same : ledger.id == 0 ? Kind::Unnumbered : Kind::OtherFrame;
}

bool FrameLedgerShadow::Compare(uint64_t request, uint64_t buffer, uint64_t today, char* line, size_t size, FlipFrame* answer) {
	std::lock_guard lock(m_mutex);
	Answer&         a = m_answers[request % m_answers.size()];
	// (A flip without an interrupt of its own came from the CPU: nothing recorded it, and Take says so.)
	FlipFrame ledger {.shown = a.request == request ? a.shown : m_ledger.Take(static_cast<FlipId>(request), false)};
	a = {};
	const auto* const id    = std::get_if<FrameId>(&ledger.shown.frame);
	const uint64_t    frame = id != nullptr ? static_cast<uint64_t>(*id) : 0;
	if (const Number& n = m_numbers[frame % m_numbers.size()]; frame != 0 && n.frame == frame) ledger.id = n.id;
	if (answer != nullptr) *answer = ledger;
	const Kind   kind = Judge(ledger, today);
	const Tally& t    = m_tally;
	const bool   tell = kind != Kind::Same && m_told[static_cast<size_t>(kind)] < kTold;
	if (!tell && t.flips % kEvery != 0) return false;
	char one[320] = "";
	if (tell) {
		const std::string none = frame == 0 ? Name(std::get<NoFrame>(ledger.shown.frame)) : ledger.id == 0 ? "no guides" : "";
		m_told[static_cast<size_t>(kind)]++;
		std::snprintf(one, sizeof(one),
		              ",\"difference\":{\"flip\":%" PRIu64 ",\"buffer\":\"0x%" PRIx64 "\",\"today\":%" PRIu64 ",\"ledger\":%" PRIu64 ",\"frame\":%" PRIu64
		              ",\"again\":%d%s}",
		              request, buffer, today, ledger.id, frame, ledger.shown.again ? 1 : 0,
		              none.empty() ? "" : (",\"none\":\"" + none + "\"").c_str());
	}
	const FrameLedger::Counts c = m_ledger.Count();
	std::snprintf(line, size,
	              "{\"event\":\"frame_ledger\",\"flips\":%" PRIu64 ",\"agree\":%" PRIu64 ",\"differ\":%" PRIu64 ",\"unnumbered\":%" PRIu64
	              ",\"today_none\":%" PRIu64 ",\"neither\":%" PRIu64 ",\"ledger_none\":{\"no_call\":%" PRIu64 ",\"not_seen\":%" PRIu64
	              ",\"not_finished\":%" PRIu64 "},\"flips_get\":{\"guides\":%" PRIu64 ",\"again\":%" PRIu64 ",\"no_call\":%" PRIu64 ",\"not_seen\":%" PRIu64
	              ",\"not_finished\":%" PRIu64 ",\"no_guides\":%" PRIu64 "},\"ledger\":{\"opened\":%" PRIu64 ",\"flips\":%" PRIu64 ",\"shown\":%" PRIu64
	              ",\"again\":%" PRIu64 ",\"no_call\":%" PRIu64 ",\"not_seen\":%" PRIu64 ",\"not_finished\":%" PRIu64 ",\"skipped\":%" PRIu64
	              ",\"mixed\":%" PRIu64 ",\"lost\":%" PRIu64 ",\"refused\":%" PRIu64 "},\"renumbered\":%" PRIu64 ",\"calls_off_ring\":%" PRIu64
	              ",\"scan_missed\":%" PRIu64 ",\"scan_unplaced\":%" PRIu64 "%s}",
	              t.flips, t.agree, t.differ, t.unnumbered, t.today_none, t.neither, t.no_call, t.not_seen, t.not_finished, t.gets_new, t.gets_again,
	              t.gets_no_call, t.gets_not_seen, t.gets_not_finished, t.gets_unnumbered, c.opened, c.flips, c.shown, c.again, c.no_call, c.not_seen,
	              c.not_finished, c.skipped, c.mixed, c.lost, c.refused, m_renumbered.load(std::memory_order_relaxed),
	              m_elsewhere.load(std::memory_order_relaxed), m_missed.load(std::memory_order_relaxed), m_unplaced.load(std::memory_order_relaxed), one);
	return true;
}

} // namespace Picture
