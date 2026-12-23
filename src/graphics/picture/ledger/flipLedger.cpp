#include "graphics/picture/ledger/flipLedger.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <string>

namespace Picture {

namespace {
// VideoOut's EopFlipContext: a kernel context (bit 27), the request's low byte, nothing between.
constexpr uint32_t kFlipContext = 0x08000000u, kFlipContextMask = 0x0fffff00u;
} // namespace

void FlipLedger::Reserve(uint32_t ctx, uint64_t request, uint64_t base) {
	// (The title gets the context after this and submits it later: whoever reads the entry for a packet sees it whole.)
	Reserved& r = m_reserved[ctx & 0xffu];
	r.base.store(base, std::memory_order_relaxed);
	r.request.store(request, std::memory_order_release);
}

void FlipLedger::Call(bool on_ring, uint64_t packet) {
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
void FlipLedger::Dispatch(bool on_ring, uint64_t packet, bool starts) {
	if (starts) return Call(on_ring, packet);
	if (!on_ring || packet == 0) return;
	for (size_t i = 0; i < std::min(m_again.n, m_again.list.size()); i++) {
		if (m_again.list[i].packet != packet) continue;
		Call(true, packet);
		if (m_again.list[i].id != 0) Named(m_again.list[i].id); // (its boundary went with the snapshot)
		return;
	}
}
void FlipLedger::Named(uint64_t id) {
	Settle();
	const auto frame = static_cast<uint64_t>(m_ledger.Current());
	if (frame == 0) return;
	if (m_calls.n != 0 && m_calls.n <= m_calls.list.size()) m_calls.list[m_calls.n - 1].id = id;
	std::lock_guard lock(m_mutex);
	Number&         n = m_numbers[frame % m_numbers.size()];
	if (n.frame == frame && n.id != id) m_renumbered.fetch_add(1, std::memory_order_relaxed);
	n = {frame, id}; // (also before Commit: an abandoned frame's id is never given again)
}
void FlipLedger::Draw(const uint64_t* targets) {
	Settle();
	if (m_from_scan) {
		for (; m_cut_at < m_note_at; m_cut_at++) (void)m_ledger.Write(m_note[m_cut_at].target, m_note[m_cut_at].bytes);
		return;
	}
	PlacePass();
	for (int i = 0; i < 8; i++) {
		if (targets[i] != 0) (void)m_ledger.Write(targets[i]);
	}
}
void FlipLedger::Pass(const StoringPass& pass) {
	Settle();
	PlacePass();
	m_pass       = pass;
	m_pass_waits = true;
}
void FlipLedger::Place(const Note& n) {
	if (n.pass == 0) return void(m_ledger.Write(n.target, n.bytes));
	m_trail.Add(m_note_pass[n.pass - 1], m_ledger.Current());
}
void FlipLedger::Lost() {
	m_pass_waits = false;
	m_trail.Clear();
	m_ledger.Lost();
	m_epoch++;
	m_again.n = 0;
}
void FlipLedger::Flip(uint32_t ctx) {
	if ((ctx & kFlipContextMask) != kFlipContext) return;
	const Reserved& r       = m_reserved[ctx & 0xffu];
	const uint64_t  request = r.request.load(std::memory_order_acquire);
	if (request == 0 || request == m_recorded[ctx & 0xffu]) return; // another output's, or its command buffer submitted again
	Settle();
	PlacePass();
	const uint64_t base = r.base.load(std::memory_order_relaxed);
	if (const auto unsure = m_ledger.AskFor(base)) {
		if (const auto frame = m_trail.Writer(base, unsure->bytes, unsure->since, unsure->frame)) m_ledger.WrittenBy(base, *frame);
	}
	m_ledger.Flip(static_cast<FlipId>(request), base, m_trail.Head());
	m_epoch++;
	if (m_flips_used < m_flips.size()) m_flips[m_flips_used++] = request;
}
void FlipLedger::End(bool accepted) {
	PlacePass();
	if (accepted) {
		m_trail.Commit();
		for (size_t i = 0; i < m_flips_used; i++) m_recorded[m_flips[i] & 0xffu] = m_flips[i];
		if (m_from_scan) m_unplaced.fetch_add(m_notes - m_note_at, std::memory_order_relaxed);
		m_ledger.Commit();
		m_again.n = 0;
	} else {
		m_ledger.Abandon();
		m_trail.Abandon();
		m_again = m_calls;
	}
	m_epoch++;
	m_calls.n = m_flips_used = m_notes = m_note_at = m_cut_at = 0;
	m_from_scan                                               = false;
}

void FlipLedger::ScanDraw(uint64_t va, uint32_t run, const uint64_t* targets) {
	for (uint32_t i = 0; i < 8; i++) {
		if (targets[i] == 0 || !m_ledger.Covers(targets[i])) continue;
		if (m_notes == m_note.size()) {
			m_missed.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		m_note[m_notes++] = {va, targets[i], 1, run};
	}
}
void FlipLedger::ScanCopy(uint64_t va, uint32_t run, uint64_t lo, uint64_t hi) {
	if (!m_ledger.Covers(lo, hi - lo)) return;
	if (m_notes == m_note.size()) {
		m_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	m_note[m_notes++] = {va, lo, hi - lo, run};
}
void FlipLedger::ScanPass(uint64_t va, uint32_t run, uint64_t shader, const uint32_t* ud) {
	if (m_notes >= kNotesForPasses) {
		m_missed.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	if (m_note_passes == m_note_pass.size()) m_note_pass.resize(std::max<size_t>(256, 2 * m_note_passes));
	StoringPass& pass = m_note_pass[m_note_passes++];
	pass.shader       = shader;
	std::copy_n(ud, pass.ud.size(), pass.ud.begin());
	m_note[m_notes++] = {va, 0, 0, run, static_cast<uint32_t>(m_note_passes)};
}
// The scan walks the packets in the order the ring runs them, so the next draw kept is in this stretch or in a later one. A stretch that is
// called twice is in the list twice, each time with a run of its own.
void FlipLedger::Span(uint64_t va, uint64_t bytes) {
	Settle();
	PlacePass();
	const size_t first = m_note_at;
	for (; m_note_at < m_notes; m_note_at++) {
		const Note& n = m_note[m_note_at];
		if (n.run != m_note[first].run || n.va < va || n.va - va >= bytes) break;
		Place(n);
	}
	m_cut_at = m_note_at;
}
void FlipLedger::Cut(uint64_t va) {
	PlacePass();
	m_cut_at = m_note_at;
	for (; m_note_at < m_notes && m_note[m_note_at].va == va && m_note[m_note_at].run == m_note[m_cut_at].run; m_note_at++) {
		if (m_note[m_note_at].pass != 0) m_pass = m_note_pass[m_note[m_note_at].pass - 1], m_pass_waits = true;
	}
}

void FlipLedger::Take(uint32_t ctx, uint64_t request, bool passed, FlipFrom from) {
	if (m_reserved[ctx & 0xffu].request.load(std::memory_order_acquire) != request) return; // another output's
	const Shown     shown = m_ledger.Take(static_cast<FlipId>(request), passed, from);
	std::lock_guard lock(m_mutex);
	m_answers[request % m_answers.size()] = {request, shown};
}

// Counts the flip, and says how the two answers differ.
size_t FlipLedger::Judge(const FlipFrame& ledger, uint64_t today) {
	Tally& t = m_tally;
	t.flips++;
	if (const auto* const why = std::get_if<NoFrame>(&ledger.shown.frame)) {
		const auto reason = static_cast<size_t>(*why);
		t.gets_none[reason]++;
		(today == 0 ? t.neither : t.alone[reason])++;
		return today == 0 ? kSame : kNone + reason;
	}
	(ledger.id == 0 ? t.gets_unnumbered : ledger.shown.again ? t.gets_again : t.gets_new)++;
	if (today == 0) {
		t.today_none++;
		return kSame; // (more is known than today: nothing is lost)
	}
	(ledger.id == today ? t.agree : ledger.id == 0 ? t.unnumbered : t.differ)++;
	return ledger.id == today ? kSame : ledger.id == 0 ? kUnnumbered : kOtherFrame;
}

namespace {
std::string Reasons(const std::array<uint64_t, kNoFrames>& n) {
	std::string all;
	for (size_t i = 0; i < n.size(); i++) all += (i != 0 ? ",\"" : "\"") + std::string(Name(static_cast<NoFrame>(i))) + "\":" + std::to_string(n[i]);
	return all;
}
} // namespace

bool FlipLedger::Compare(uint64_t request, uint64_t buffer, uint64_t today, char* line, size_t size, FlipFrame* answer) {
	FlipFrame ledger;
	Tally     t;
	uint64_t  frame = 0;
	bool      tell  = false;
	{ // (MARK and RECORD need this lock: what is said is put together after it)
		std::lock_guard lock(m_mutex);
		Answer&         a = m_answers[request % m_answers.size()];
		// (A flip without an interrupt of its own came from the CPU: nothing recorded it.)
		ledger.shown = a.request == request ? a.shown : m_ledger.Take(static_cast<FlipId>(request), false, FlipFrom::Cpu);
		a            = {};
		if (const auto* const id = std::get_if<FrameId>(&ledger.shown.frame)) frame = static_cast<uint64_t>(*id);
		if (const Number& n = m_numbers[frame % m_numbers.size()]; frame != 0 && n.frame == frame) ledger.id = n.id;
		const size_t kind = Judge(ledger, today);
		tell              = kind != kSame && m_told[kind] < kTold;
		m_told[kind] += tell ? 1 : 0;
		if (tell || m_tally.flips % kEvery == 0) t = m_tally;
	}
	if (answer != nullptr) *answer = ledger;
	if (t.flips == 0) return false;
	char one[320] = "";
	if (tell) {
		const std::string none = frame == 0 ? Name(std::get<NoFrame>(ledger.shown.frame)) : ledger.id == 0 ? "no_guides" : "";
		std::snprintf(one, sizeof(one),
		              ",\"difference\":{\"flip\":%" PRIu64 ",\"buffer\":\"0x%" PRIx64 "\",\"today\":%" PRIu64 ",\"ledger\":%" PRIu64 ",\"frame\":%" PRIu64
		              ",\"again\":%d%s}",
		              request, buffer, today, ledger.id, frame, ledger.shown.again ? 1 : 0, none.empty() ? "" : (",\"none\":\"" + none + "\"").c_str());
	}
	const FrameLedger::Counts c = m_ledger.Count();
	const PassTrail::Counts   p = m_trail.Count();
	std::snprintf(line, size,
	              "{\"event\":\"frame_ledger\",\"flips\":%" PRIu64 ",\"agree\":%" PRIu64 ",\"differ\":%" PRIu64 ",\"unnumbered\":%" PRIu64
	              ",\"today_none\":%" PRIu64 ",\"neither\":%" PRIu64 ",\"ledger_none\":{%s},\"flips_get\":{\"guides\":%" PRIu64 ",\"again\":%" PRIu64
	              ",\"no_guides\":%" PRIu64 ",%s},\"ledger\":{\"opened\":%" PRIu64 ",\"flips\":%" PRIu64 ",\"shown\":%" PRIu64 ",\"again\":%" PRIu64
	              ",\"before_call\":%" PRIu64 ",\"skipped\":%" PRIu64 ",\"mixed\":%" PRIu64 ",\"lost\":%" PRIu64 ",\"refused\":%" PRIu64 "},\"renumbered\":%" PRIu64
	              ",\"calls_off_ring\":%" PRIu64 ",\"scan_missed\":%" PRIu64 ",\"scan_unplaced\":%" PRIu64 ",\"passes\":{\"asked\":%" PRIu64 ",\"found\":%" PRIu64 ",\"looked\":%" PRIu64
	              ",\"reads\":%" PRIu64 ",\"unread\":%" PRIu64 ",\"unknown\":%" PRIu64 ",\"cut\":%" PRIu64 "}%s}",
	              t.flips, t.agree, t.differ, t.unnumbered, t.today_none, t.neither, Reasons(t.alone).c_str(), t.gets_new, t.gets_again, t.gets_unnumbered,
	              Reasons(t.gets_none).c_str(), c.opened, c.flips, c.shown, c.again, c.before_call, c.skipped, c.mixed, c.lost, c.refused,
	              m_renumbered.load(std::memory_order_relaxed), m_elsewhere.load(std::memory_order_relaxed), m_missed.load(std::memory_order_relaxed),
	              m_unplaced.load(std::memory_order_relaxed), p.asked, p.found, p.looked, p.read, p.unread, p.unknown,
	              p.cut, one);
	return true;
}

} // namespace Picture
