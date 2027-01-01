#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESCANSHADOW_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESCANSHADOW_H_

// KYTY_NATIVE_GPU_SCAN_SHADOW=1 (default off): superkeka's safe-forms scan (nativeSafeForms.h, from his 8bdeda063
// "native_gpu: command buffers run as written") walks every command buffer the translator gets, beside it. Nothing it
// finds changes what runs: the translator's output goes to the GPU as before. What it reports is what his direct path
// would do with the same buffers on this build: run them from guest memory (as written, with cuts), or refuse them (his
// path stops the game then, exit 71), and why.
//
// One line per 10 s, per ring (DCB, ACB): buffers scanned, how many his path would run, the plan's dwords as written
// and cut, the cuts by kind, refusals by reason, the strict-dangerous forms by buffer count, scan time (total ms per
// second and the slowest buffer). The first 16 refusals and the first buffer with each strict form are logged with
// the address. Everything is bounded: fixed arrays, no per-buffer storage kept beyond the reused scan result.
//
// Known differences from his path, so the numbers are read right:
// - Guest memory is read through Shadow::ReadGuest (a copy per IB target and table): his scan reads through the
//   backing's guest alias (GuestViewRange, from his 6068915c8, not in our tree). The scan time here is an upper bound.
// - Our libSceAgc HLE writes the packets of before his 77c6e3d54: forms its words cause (0x342 tags, push/pop pieces,
//   ResetQueue) are counted like the title's (Options::hle unset). Those are a to-do of the 77c6e3d54 port, not of
//   the title.
// - No GPU-written-bytes tracking (Options::gpu_wrote unset: Refuse::GpuWrote never shows), no streamed parts, no
//   stop_va from a submit of its own (a LabelPipeline job passes its RewindStop::deep). keep_sh holds only the PSSR cut's registers (kScanFeatSh), keep_ctx none.
// - ACBs: "would run" is AcbDirect(stage 2) with no plan refusal; his path also needs KFD queues per ring.
// - AGR buffers are counted on their own: his path refuses them all.
//
// Features (nativeScanFeatures.h): the buffers in which the translator's upscaler / frame-generation hooks put work
// in or took it out, their share of the dwords, and how many of them his path would otherwise run. A buffer's marks
// are what the hooks set on this thread between its scan and the next scan here (the translator runs a buffer
// after its scan, on the same thread); the last buffer before a quiet spell is counted at the next scan.
//
// PSSR cut (ours, Options::kyty_features): the scan's Feature cuts go into a table of the last kCutTable cuts of both
// rings; the translator's PSSR hook sends each boundary it puts in (address, its values of the registers the boundary
// sets back) through g_scan_site_sink, matched by address. The `pssr cut:` part of the features line counts both sides.

#include "common/liveFlags.h"
#include "graphics/native_gpu/gpuMappingIndex.h"
#include "graphics/native_gpu/nativePassthrough.h"
#include "graphics/native_gpu/nativePathParts.h"
#include "graphics/native_gpu/nativeSafeForms.h"
#include "graphics/native_gpu/nativeScanFeatures.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <iterator>
#include <utility>
#include <chrono>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <span>
#include <string>

namespace Libs::Graphics::NativeGpu {

// The buffer ScanShadow::Scan scanned last on this thread, whose feature marks are still coming (the translator runs
// it now).
struct ScanShadowPending {
	bool     on   = false;
	int      ring = 0;
	uint64_t dw   = 0;
	bool     runs = false;
};
inline thread_local ScanShadowPending t_scan_shadow_pending {};

class ScanShadow {
public:
	using ReadFn = std::function<size_t(uint64_t va, void* dst, size_t bytes)>;
	using MappedFn = std::function<bool(uint64_t va)>;
	// Guest memory in place: `dwords` dwords at va, nullptr when they are not in one view (then `read` copies them).
	using ViewFn = std::function<const uint32_t*(uint64_t va, uint64_t dwords)>;
	// (ours) Whether our hooks act on a draw or dispatch (SafeForms::Options::hook_cut).
	using HookFn = std::function<uint32_t(const SafeForms::HookQuery&)>;

	// The buffer `buf` (a pointer into guest memory: its address is its guest address) on a DCB (acb false) or ACB
	// ring; agr: the AGR queue's. `read` reads guest memory (IB targets, tables).
	// stop_va: the job ends at this packet down its chain (Options::stop_va); 0: at the buffer's end.
	// gpu_mapped: whether the GPU VM maps va (the layout's check that a segment can run as an IB2); unset: no layout.
	// guest_view: what the buffer calls, read in place (superkeka's guest view); unset: through `read`.
	// watch (ours): SafeForms::Options::watch; it outlives the buffer's last part.
	void Scan(std::span<const uint32_t> buf, bool acb, bool agr, const ReadFn& read, uint64_t stop_va = 0, const MappedFn& gpu_mapped = {},
	          const ViewFn& guest_view = {}, const HookFn* hook = nullptr, std::function<bool()> part = {},
	          SafeForms::TargetWatch* watch = nullptr, std::function<bool()> turn = {}, bool turn_gated = false,
	          std::function<bool(uint32_t, uint64_t, bool)> gate_runs = {}) {
		if (buf.empty()) {
			return;
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		m_take_ok = false;
		s_self = this;
		g_scan_site_sink.store(&SiteSink, std::memory_order_release);
		FlushFeaturesLocked();
		const int       ring = acb ? 1 : 0;
		RingStats&      s    = m_win[ring];
		const uint64_t  va   = reinterpret_cast<uint64_t>(buf.data());
		const uint64_t  end  = va + 4ull * buf.size();
		SafeForms::Options opt;
		opt.ring     = acb ? SafeForms::Ring::Acb : SafeForms::Ring::Dcb;
		opt.plan     = true;
		opt.acb_plan = acb;
		opt.read     = read;
		// The feature cuts (ours) and the SH registers they need the title's values of.
		opt.kyty_features = true;
		// The registers his direct path's heads SET from the translator's copy (PassthroughKeep*), plus the PSSR cut's.
		opt.keep_ctx      = &PassthroughKeepContext();
		opt.keep_sh       = &FeatureSh();
		opt.stop_va       = stop_va;
		opt.cut_sh        = m_cut_sh.any() && !acb ? &m_cut_sh : nullptr;
		opt.cut_ctx       = m_cut_ctx.any() && !acb ? &m_cut_ctx : nullptr;
		opt.cut_inline_waits = m_cut_inline_waits && !acb;
		// (superkeka aab8ba46a, PassthroughLocked; KYTY_NATIVE_GPU_PASSTHROUGH_SLOT_PUSHED) The push/pop slot as the
		// graphics buffer before left it: a pop of a push in the buffer before is then planned, not refused.
		if (!acb && !agr && SlotPushedOn()) {
			opt.slot_pushed = m_slot_pushed;
			m_rec_pushed    = !acb ? m_slot_pushed : m_rec_pushed;
		}
		// The copy's writes, the last only (user, "dedupe them"); KYTY_NATIVE_GPU_KEPT_ALL=1: every write, as before.
		opt.kept_last           = !KeptAll();
		m_layout.last_at_point  = !KeptAll();
		// (ours) Draws and dispatches our hooks act on are cut; the copy then keeps the registers the hooks read.
		if (hook != nullptr && *hook && !acb) {
			opt.hook_cut  = hook;
			opt.hook_regs = &m_hook_regs[ring];
			opt.keep_ctx  = &HookKeepContext();
			opt.keep_sh   = &HookKeepSh();
		}
		opt.watch = watch;
		// (superkeka's, from aab8ba46a PassthroughLocked; KYTY_NATIVE_GPU_PASSTHROUGH_GPU_WROTE=1) Refuse::GpuWrote: a segment's
		// packet on bytes the GPU work of an earlier graphics buffer wrote, when the GPU has not finished that buffer: the CPU
		// read what the GPU will write over (GL2 write-back), so the plan must not run it as written. Each scan is numbered;
		// its GPU writes are noted at the buffer's end (its last part); Finished(mark) drops what finished buffers wrote.
		// (ours, G69) A compute or AGR buffer scanned between two parts of a graphics buffer (the worker translates compute
		// buffers ahead there) leaves that buffer's open scan as it is: its part state, its top and stop, its write tracking.
		// Before, it closed the scan, Next then failed and the rest of the graphics buffer was dropped (PPSA38500: a frame's
		// label writes never ran and the compute queues waited for good, 2026-12-19). superkeka's has a scan object of its
		// own for the graphics buffer (m_dcb_scan).
		const bool keep_part = m_part_open && (acb || agr);
		if (!keep_part) {
			m_cur_track = !acb && GpuWroteOn();
		}
		if (m_cur_track && !keep_part) {
			const uint64_t finished = m_finished.load(std::memory_order_acquire);
			m_cur_mark              = ++m_mark;
			m_cur_finished          = finished;
			(void)(GpuMappingIndex::KeepMode() != 0 ? m_written.DropSome(finished) : m_written.DropFinished(finished));
			m_pend_writes.clear();
			opt.gpu_wrote = [this, finished](uint64_t lo, uint64_t hi) { return m_written.First(lo, hi, finished); };
		}
		s.stops += stop_va != 0 ? 1u : 0u;
		m_scan_top  = va;
		m_scan_stop = stop_va;
		if (!keep_part) {
			m_part_top  = va;
			m_part_stop = stop_va;
		}
		// The buffer itself is read in place; what it calls goes through `read`.
		opt.view = [va, end, &guest_view](uint64_t a, uint64_t dwords) -> const uint32_t* {
			if (a >= va && a + 4ull * dwords <= end) {
				return reinterpret_cast<const uint32_t*>(a);
			}
			return guest_view ? guest_view(a, dwords) : nullptr;
		};
		const auto t0 = std::chrono::steady_clock::now();
		if (!keep_part) {
			m_part_open = false;
			m_part_fn   = {};
		}
		if (part && !acb && !keep_part) {
			// (ours) Streamed parts: the walk stops at an IB's entry or exit whenever `part` says the CP has run dry, and Next
			// goes on. What the walk calls through outlives this call: the hook and the view are kept here.
			if (opt.hook_cut != nullptr) {
				m_part_hook  = *opt.hook_cut;
				opt.hook_cut = &m_part_hook;
			}
			m_part_view = guest_view;
			m_part_end  = end;
			opt.view    = [va, end, this](uint64_t a, uint64_t dwords) -> const uint32_t* {
                if (a >= va && a + 4ull * dwords <= end) {
                    return reinterpret_cast<const uint32_t*>(a);
                }
                return m_part_view ? m_part_view(a, dwords) : nullptr;
			};
			m_part_fn   = std::move(part);
			opt.part    = [this] { return m_part_fn && m_part_fn(); };
			opt.gate_runs = std::move(gate_runs); // KYTY_NATIVE_GPU_PARTS_PAST_GATES
			opt.turn    = std::move(turn); // (SafeForms::Options::turn)
			opt.turn_gated = turn_gated;
			// KYTY_NATIVE_GPU_PASSTHROUGH_PART_RUNS=0 (live) turns it off: no part without something that runs (SafeForms::Options::part_runs). Without it
			// a graphics buffer that begins with a REWIND, cut at its first chain, had an empty first part, and all of it went to the translator (I110).
			static const Common::Live::Int part_runs("KYTY_NATIVE_GPU_PASSTHROUGH_PART_RUNS", 1);
			opt.part_runs = part_runs.Get() != 0;
			m_part_open = m_parts.Begin(va, static_cast<uint32_t>(buf.size()), std::move(opt));
			m_res       = m_parts.Result();
			if (!m_part_open) {
				m_part_fn = {};
			}
		} else {
			SafeForms::ScanBuffer(va, static_cast<uint32_t>(buf.size()), opt, &m_res);
		}
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		AfterScanLocked(acb, agr, va, end, read, stop_va, gpu_mapped, guest_view, ms);
	}

	// (ours, sk-native-poc) KYTY_NATIVE_GPU_PASSTHROUGH_PARTS: the next part of the graphics buffer Scan began with `part`
	// (superkeka's streamed DCBs): planned and laid out as the first was, for TakeLayout. False when no part is open; `more`:
	// another part follows this one.
	bool Next(bool* more, const ReadFn& read, const MappedFn& gpu_mapped) {
		std::lock_guard<std::mutex> lock(m_mutex);
		*more = false;
		if (!m_part_open) {
			return false;
		}
		m_take_ok = false;
		FlushFeaturesLocked();
		const auto t0 = std::chrono::steady_clock::now();
		m_part_open   = m_parts.Next();
		m_res         = m_parts.Result();
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		if (!m_part_open) {
			m_part_fn = {};
		}
		AfterScanLocked(false, false, m_part_top, m_part_end, read, m_part_stop, gpu_mapped, m_part_view, ms);
		*more = m_part_open;
		return true;
	}
	// KYTY_NATIVE_GPU_PASSTHROUGH_GPU_WROTE: the number of the graphics buffer scanned last (once; 0: none since), and the
	// GPU having finished the buffer of a number (its writes are in memory: later CPU stores stay).
	uint64_t TakeMark() { return m_mark_last.exchange(0, std::memory_order_acq_rel); }
	// (ours) For BufferRecorder, by the thread that scanned, right after Scan or Next: the graphics buffer's plan so far, its
	// number, the last one the GPU had finished when it began, and Options::slot_pushed as it was scanned.
	struct Recorded {
		const SafeForms::Plan* plan;
		uint64_t               mark, finished;
		bool                   pushed;
	};
	[[nodiscard]] Recorded ForRecord() const { return {&m_res.plan, m_cur_track ? m_cur_mark : 0u, m_cur_track ? m_cur_finished : 0u, m_rec_pushed}; }
	void     Finished(uint64_t mark) {
		uint64_t prev = m_finished.load(std::memory_order_relaxed);
		while (mark > prev && !m_finished.compare_exchange_weak(prev, mark, std::memory_order_acq_rel)) {
		}
	}
	static bool GpuWroteOn() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_NATIVE_GPU_PASSTHROUGH_GPU_WROTE");
			(void)v;
			const bool  b = NativePathPart("KYTY_NATIVE_GPU_PASSTHROUGH_GPU_WROTE");
			if (b) {
				std::fprintf(stderr, "scan shadow: KYTY_NATIVE_GPU_PASSTHROUGH_GPU_WROTE: segments on bytes unfinished GPU work wrote are refused\n");
			}
			return b;
		}();
		return on;
	}
	// Whether the buffer or part TakeLayout gave last holds a DMA_DATA without CP_SYNC (BufferResult::dma_unsynced).
	// The GPU writes of the buffer TakeLayout took last, with their values (Shadow's GpuReleasedWords).
	[[nodiscard]] const std::vector<SafeForms::GpuWrite>& TakenGpuWrites() const { return m_res.gpu_writes; }
	bool TakenBehindGate() { // (BufferResult::behind_gate)
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_take_behind_gate;
	}
	bool TakenDmaUnsynced() {
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_take_dma_unsynced;
	}
	// (ours) An SH register whose writes by the title are cut for the translator's rewrite (Options::cut_sh). Set once,
	// before the first scan.
	void CutSh(uint32_t reg) {
		std::lock_guard<std::mutex> lock(m_mutex);
		if (reg < m_cut_sh.size()) {
			m_cut_sh.set(reg);
		}
	}
	// (ours) The same for a context register (Options::cut_ctx).
	void CutCtx(uint32_t reg) {
		std::lock_guard<std::mutex> lock(m_mutex);
		if (reg < m_cut_ctx.size()) {
			m_cut_ctx.set(reg);
		}
	}
	// (ours) Options::cut_inline_waits. Set once, before the first scan.
	void CutInlineWaits(bool on) {
		std::lock_guard<std::mutex> lock(m_mutex);
		m_cut_inline_waits = on;
	}
	static bool SlotPushedOn() {
		static const bool on = NativePathPart("KYTY_NATIVE_GPU_PASSTHROUGH_SLOT_PUSHED");
		return on;
	}
	// Whether the buffer Scan or Next planned last goes on in another part.
	bool PartOpen() {
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_part_open;
	}
	// BufferScan::From of the part Next gave last. Asked before PartAbandon.
	std::vector<SafeForms::BufferScan::Tail> PartFrom() {
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_parts.From();
	}
	// The push/pop slot as the translator left it behind a buffer whose rest it ran (Options::slot_pushed for the next one).
	void SlotPushed(bool pushed) {
		std::lock_guard<std::mutex> lock(m_mutex);
		m_slot_pushed = pushed;
	}
	// The rest of an open buffer is not taken in parts (its first part went whole, or a part was refused). `runs`: it runs
	// all the same (the translator takes it): the walk goes on to its end, for what the GPU writes in it, and the buffer has
	// its number (Refuse::GpuWrote asks later buffers for both).
	void PartAbandon(bool runs = false) {
		std::lock_guard<std::mutex> lock(m_mutex);
		m_part_fn = {};
		if (std::exchange(m_part_open, false) && runs && m_cur_track) {
			while (m_parts.Next()) {
			}
			const auto& writes = m_parts.Result().gpu_writes;
			m_pend_writes.insert(m_pend_writes.end(), writes.begin(), writes.end());
			for (const SafeForms::GpuWrite& w: m_pend_writes) {
				m_written.Note(w.lo, w.hi, m_cur_mark, m_total_buffers[0], w.va);
			}
			m_pend_writes.clear();
			m_mark_last.store(m_cur_mark, std::memory_order_release);
		}
	}

private:
	// What Scan and Next note of a buffer (or part) the scan just planned, in m_res.
	void AfterScanLocked(bool acb, bool agr, uint64_t va, uint64_t end, const ReadFn& read, uint64_t stop_va, const MappedFn& gpu_mapped,
	                     const ViewFn& guest_view, double ms) {
		const int              ring = acb ? 1 : 0;
		RingStats&             s    = m_win[ring];
		const SafeForms::Plan& p    = m_res.plan;

		if (!acb && !agr && !m_part_open) {
			m_slot_pushed = m_res.plan.slot_pushed;
		}
		if (m_cur_track && !acb) {
			m_pend_writes.insert(m_pend_writes.end(), m_res.gpu_writes.begin(), m_res.gpu_writes.end());
			if (!m_part_open) {
				for (const SafeForms::GpuWrite& w: m_pend_writes) {
					m_written.Note(w.lo, w.hi, m_cur_mark, m_total_buffers[ring], w.va);
				}
				m_pend_writes.clear();
				m_mark_last.store(m_cur_mark, std::memory_order_release);
			}
		}
		s.buffers++;
		s.agr += agr ? 1u : 0u;
		s.dwords += m_res.dwords;
		s.wd_unconfirmed += m_res.wd_unconfirmed;
		s.wd_ce += m_res.wd_ce;
		s.targets += m_res.targets;
		s.segment_dw += p.segment_dw;
		s.cut_dw += p.cut_dw;
		s.scan_ms += ms;
		s.scan_max_ms = std::max(s.scan_max_ms, ms);
		for (size_t k = 0; k < p.counts.size(); k++) {
			s.items[k] += p.counts[k];
		}
		for (const SafeForms::PlanItem& i: p.items) {
			if (i.kind == SafeForms::Item::Packet) {
				s.packet_ops[i.op]++;
			} else if (SafeForms::IsFlip(i)) {
				s.flips++;
			}
		}
		bool strict = false;
		for (uint32_t f = 0; f < SafeForms::kFormCount; f++) {
			if (m_res.counts[f] != 0 && SafeForms::Info(static_cast<SafeForms::Form>(f)).strict) {
				s.strict_forms[f]++;
				strict = true;
			}
		}
		s.strict_buffers += strict ? 1u : 0u;
		bool runs = false;
		if (p.refuse != SafeForms::Refuse::None) {
			s.refused[static_cast<size_t>(p.refuse)]++;
			if (p.refuse == SafeForms::Refuse::Form && p.form < SafeForms::kFormCount) {
				s.refused_forms[p.form]++;
			}
			if (m_refusals_logged < 16) {
				m_refusals_logged++;
				std::fprintf(stderr, "scan shadow: %s %llu%s would be refused: %s%s%s at 0x%llx (op 0x%02x)\n", acb ? "ACB" : "DCB",
				             static_cast<unsigned long long>(m_total_buffers[ring]), agr ? " (AGR)" : "", SafeForms::RefuseName(p.refuse),
				             p.refuse == SafeForms::Refuse::Form ? " " : "",
				             p.refuse == SafeForms::Refuse::Form ? SafeForms::RefusedForm(p).c_str() : "",
				             static_cast<unsigned long long>(p.refuse_va), p.refuse_op);
			}
		} else if (acb) {
			runs = SafeForms::AcbDirect(m_res, 2);
		} else {
			runs = p.Direct(4);
			if (!runs) {
				const SafeForms::Item later = p.FirstLater(4);
				if (later < SafeForms::Item::Count) {
					s.later[static_cast<size_t>(later)]++;
				}
			}
		}
		if (!acb && p.refuse == SafeForms::Refuse::None && gpu_mapped) {
			m_take_ok   = LayLocked(s, va, end, read, stop_va, gpu_mapped, guest_view) && !agr;
			m_take_va   = va;
			m_take_stop = stop_va;
		}
		runs = runs && !agr;
		s.runs += runs ? 1u : 0u;
		t_scan_shadow_pending = {true, ring, m_res.dwords, runs};
		NoteCutsLocked(ring);
		NoteHookCutsLocked(s);
		t_scan_feature_hits = 0;
		// The first buffer with each strict form, per ring: where it is.
		for (const SafeForms::Finding& f: m_res.findings) {
			if (f.form < SafeForms::kFormCount && SafeForms::Info(f.form).strict && !m_form_logged[ring][f.form]) {
				m_form_logged[ring][f.form] = true;
				std::fprintf(stderr, "scan shadow: %s %llu: first %s at 0x%llx (op 0x%02x, addr 0x%llx, detail 0x%x)%s\n", acb ? "ACB" : "DCB",
				             static_cast<unsigned long long>(m_total_buffers[ring]), SafeForms::Info(f.form).name,
				             static_cast<unsigned long long>(f.va), f.op, static_cast<unsigned long long>(f.addr), f.detail,
				             f.va >= va && f.va < end ? "" : " (in a called buffer)");
			}
		}
		m_total_buffers[ring]++;
		ReportLocked();
	}

private:
	struct RingStats {
		uint64_t buffers = 0, agr = 0, runs = 0, strict_buffers = 0, flips = 0;
		uint64_t dwords = 0, targets = 0, segment_dw = 0, cut_dw = 0, wd_unconfirmed = 0, wd_ce = 0;
		double   scan_ms = 0.0, scan_max_ms = 0.0;
		std::array<uint64_t, static_cast<size_t>(SafeForms::Item::Count)> items {};
		std::array<uint64_t, static_cast<size_t>(SafeForms::Item::Count)> later {}; // DCB: the first item stage 4 lacks
		std::array<uint64_t, 8>                                           refused {};
		std::array<uint64_t, SafeForms::kFormCount>                       refused_forms {};
		std::array<uint64_t, SafeForms::kFormCount>                       strict_forms {};
		std::array<uint64_t, 256>                                         packet_ops {};
		uint64_t feat_buffers = 0, feat_dw = 0, feat_would_run = 0;
		// The PSSR cut against the translator's boundary, by address over the last kCutTable cuts of both rings (counted on
		// the cut's ring; translator_only and site_again on the translator's): match, of those on the other ring's
		// translator (cross_ring); translator only; scan only (a cut no boundary came for before it left the table);
		// rescanned (the same address cut again before a boundary came: one buffer scanned twice); site_again (a boundary
		// at a cut matched already: one NOP translated twice). The SH values at matches: equal, different, unknown to
		// the scan, also per register.
		uint64_t cut_match = 0, cut_cross_ring = 0, cut_translator_only = 0, cut_scan_only = 0, cut_rescanned = 0, cut_site_again = 0;
		uint64_t sh_equal = 0, sh_differ = 0, sh_scan_unknown = 0;
		uint64_t stops = 0; // scans that ended at the job's stop (stop_va)
		// PassthroughLayout::Lay of the graphics plans: laid out, refused (by reason, kLayWhy slots), the stream the
		// translator would walk, the guest dwords the spans call, spans, their waits (cut ones) and kept registers.
		uint64_t lay_ok = 0, lay_refused = 0, lay_stream_dw = 0, lay_span_dw = 0, lay_spans = 0, lay_waits = 0, lay_waits_cut = 0;
		uint64_t lay_regs = 0, lay_features = 0, lay_hooks = 0;
		double   lay_ms   = 0.0;
		// The kept register writes (user, "count them"): by kind (kKept*), the last write of each register in its span
		// and at its stream point (the spans the translator emits before one stream dword), and per register
		// (space << 16 | offset; cleared each window, at most 4 x 65536 keys).
		std::array<uint64_t, 8>                kept_kind {};
		uint64_t                               kept_last_span = 0, kept_last_point = 0;
		uint64_t                               kept_plan = 0; // the scan's writes (Plan::regs) before the layout's
		std::unordered_map<uint32_t, uint64_t> kept_reg;
		std::array<uint64_t, 8> lay_why {};
		std::array<uint64_t, kScanFeatShCount> sh_unknown_reg {}, sh_differ_reg {};
		uint64_t gate_items[4] {};
		std::array<uint64_t, kScanFeatCount>                              feat {};
		// (ours) The hook cuts (draws, dispatches) and the translator's hook sites at a cut and with none, per feature.
		uint64_t                             hook_draws = 0, hook_dispatches = 0;
		std::array<uint64_t, kScanFeatCount> hook_at_cut {}, hook_missed {};
	};


	void FlushFeaturesLocked() {
		if (!t_scan_shadow_pending.on) {
			return;
		}
		const uint32_t hits = t_scan_feature_hits;
		t_scan_shadow_pending.on        = false;
		t_scan_feature_hits = 0;
		if (hits == 0) {
			return;
		}
		RingStats& s = m_win[t_scan_shadow_pending.ring];
		s.feat_buffers++;
		s.feat_dw += t_scan_shadow_pending.dw;
		s.feat_would_run += t_scan_shadow_pending.runs ? 1u : 0u;
		for (uint32_t b = 0; b < kScanFeatCount; b++) {
			if ((hits & (1u << b)) != 0) {
				s.feat[b]++;
			}
		}
	}

	void ReportLocked() {
		const auto now = std::chrono::steady_clock::now();
		if (m_win_start.time_since_epoch().count() == 0) {
			m_win_start = now;
			return;
		}
		const double secs = std::chrono::duration<double>(now - m_win_start).count();
		if (secs < 10.0) {
			return;
		}
		for (int ring = 0; ring < 2; ring++) {
			const RingStats& s = m_win[ring];
			if (s.buffers == 0) {
				continue;
			}
			std::string items, refused, forms, later, ops;
			for (size_t k = 0; k < s.items.size(); k++) {
				if (s.items[k] != 0) {
					items += std::string(" ") + SafeForms::ItemName(static_cast<SafeForms::Item>(k)) + "=" + std::to_string(s.items[k]);
				}
				if (s.later[k] != 0) {
					later += std::string(" ") + SafeForms::ItemName(static_cast<SafeForms::Item>(k)) + "=" + std::to_string(s.later[k]);
				}
			}
			for (size_t r = 1; r < s.refused.size(); r++) {
				if (s.refused[r] != 0) {
					refused += std::string(" ") + SafeForms::RefuseName(static_cast<SafeForms::Refuse>(r)) + "=" + std::to_string(s.refused[r]);
				}
			}
			for (uint32_t f = 0; f < SafeForms::kFormCount; f++) {
				if (s.strict_forms[f] != 0 || s.refused_forms[f] != 0) {
					forms += std::string(" ") + SafeForms::Info(static_cast<SafeForms::Form>(f)).name + "=" + std::to_string(s.strict_forms[f]);
					if (s.refused_forms[f] != 0) {
						forms += "/refused " + std::to_string(s.refused_forms[f]);
					}
				}
			}
			for (uint32_t op = 0; op < 256; op++) {
				if (s.packet_ops[op] != 0) {
					char b[32];
					std::snprintf(b, sizeof(b), " 0x%02x=%llu", op, static_cast<unsigned long long>(s.packet_ops[op]));
					ops += b;
				}
			}
			static constexpr const char* kFeatName[kScanFeatCount] = {"taa", "taa_skip", "composite", "pssr", "fg_hudless", "fg_hdr", "fg_display", "tone"};
			std::string                  feat;
			for (uint32_t b = 0; b < kScanFeatCount; b++) {
				if (s.feat[b] != 0) {
					feat += std::string(" ") + kFeatName[b] + "=" + std::to_string(s.feat[b]);
				}
			}
			if (s.hook_draws != 0 || s.hook_dispatches != 0) {
				std::string at, missed;
				for (uint32_t b = 0; b < kScanFeatCount; b++) {
					if (s.hook_at_cut[b] != 0) {
						at += std::string(" ") + kFeatName[b] + "=" + std::to_string(s.hook_at_cut[b]);
					}
					if (s.hook_missed[b] != 0) {
						missed += std::string(" ") + kFeatName[b] + "=" + std::to_string(s.hook_missed[b]);
					}
				}
				std::fprintf(stderr, "scan shadow: %s %.1fs hook cuts: draws=%llu dispatches=%llu | hooks at a cut:%s | hooks with none:%s\n",
				             ring == 1 ? "ACB" : "DCB", secs, static_cast<unsigned long long>(s.hook_draws),
				             static_cast<unsigned long long>(s.hook_dispatches), at.c_str(), missed.c_str());
			}
			std::string regs;
			for (uint32_t k = 0; k < kScanFeatShCount; k++) {
				if (s.sh_unknown_reg[k] != 0 || s.sh_differ_reg[k] != 0) {
					char b[64];
					std::snprintf(b, sizeof(b), " 0x%03x=%llu/%llu", kScanFeatSh[k], static_cast<unsigned long long>(s.sh_unknown_reg[k]),
					              static_cast<unsigned long long>(s.sh_differ_reg[k]));
					regs += b;
				}
			}
			std::fprintf(stderr, "scan shadow: %s %.1fs features: stops=%llu buffers=%llu kdw=%.1f (of %.1f) would_run=%llu |%s | pssr cut: match=%llu "
			             "cross_ring=%llu translator_only=%llu scan_only=%llu rescanned=%llu site_again=%llu sh_equal=%llu sh_differ=%llu "
			             "sh_scan_unknown=%llu | sh unknown/differ:%s\n",
			             ring == 1 ? "ACB" : "DCB", secs, static_cast<unsigned long long>(s.stops), static_cast<unsigned long long>(s.feat_buffers),
			             static_cast<double>(s.feat_dw) / 1e3, static_cast<double>(s.dwords) / 1e3, static_cast<unsigned long long>(s.feat_would_run),
			             feat.c_str(), static_cast<unsigned long long>(s.cut_match), static_cast<unsigned long long>(s.cut_cross_ring),
			             static_cast<unsigned long long>(s.cut_translator_only), static_cast<unsigned long long>(s.cut_scan_only),
			             static_cast<unsigned long long>(s.cut_rescanned), static_cast<unsigned long long>(s.cut_site_again),
			             static_cast<unsigned long long>(s.sh_equal), static_cast<unsigned long long>(s.sh_differ),
			             static_cast<unsigned long long>(s.sh_scan_unknown), regs.c_str());
			if (ring == 0) {
				std::string why;
				for (size_t k = 0; k < m_lay_why_names.size(); k++) {
					if (s.lay_why[k] != 0) {
						why += std::string(" '") + m_lay_why_names[k] + "'=" + std::to_string(s.lay_why[k]);
					}
				}
				{
					std::string kinds;
					for (uint32_t k = 0; k < 8; k++) {
						if (s.kept_kind[k] != 0) {
							kinds += " " + std::string(KeptKindName(k)) + "=" + std::to_string(s.kept_kind[k]);
						}
					}
					std::vector<std::pair<uint64_t, uint32_t>> top;
					top.reserve(s.kept_reg.size());
					for (const auto& [key, n]: s.kept_reg) {
						top.emplace_back(n, key);
					}
					const size_t shown = std::min<size_t>(top.size(), 16);
					std::partial_sort(top.begin(), top.begin() + static_cast<std::ptrdiff_t>(shown), top.end(), std::greater<>());
					std::string most;
					static const char* const space[] = {"c", "sh", "uc", "draw"};
					for (size_t k = 0; k < shown; k++) {
						char b[48];
						std::snprintf(b, sizeof(b), " %s:0x%03x=%llu", (top[k].second >> 16u) < 4 ? space[top[k].second >> 16u] : "?",
						              top[k].second & 0xffffu, static_cast<unsigned long long>(top[k].first));
						most += b;
					}
					std::fprintf(stderr, "scan shadow: DCB %.1fs kept: %s writes=%llu (scan %llu) last_in_span=%llu last_at_point=%llu registers=%zu |%s | most:%s\n",
					             secs, KeptAll() ? "all" : "last", static_cast<unsigned long long>(s.lay_regs),
					             static_cast<unsigned long long>(s.kept_plan), static_cast<unsigned long long>(s.kept_last_span),
					             static_cast<unsigned long long>(s.kept_last_point), s.kept_reg.size(), kinds.c_str(), most.c_str());
				}
				std::fprintf(stderr,
				             "scan shadow: DCB %.1fs layout: ok=%llu refused=%llu stream_kdw=%.1f span_kdw=%.1f spans=%llu waits=%llu (cut %llu) "
				             "regs=%llu features=%llu (hooks %llu) lay_ms/s=%.2f gates(cpu,lod,rewind_valid,rewind_gate)=%llu,%llu,%llu,%llu | why:%s\n",
				             secs, static_cast<unsigned long long>(s.lay_ok), static_cast<unsigned long long>(s.lay_refused),
				             static_cast<double>(s.lay_stream_dw) / 1e3, static_cast<double>(s.lay_span_dw) / 1e3,
				             static_cast<unsigned long long>(s.lay_spans), static_cast<unsigned long long>(s.lay_waits),
				             static_cast<unsigned long long>(s.lay_waits_cut), static_cast<unsigned long long>(s.lay_regs),
				             static_cast<unsigned long long>(s.lay_features), static_cast<unsigned long long>(s.lay_hooks), s.lay_ms / secs, static_cast<unsigned long long>(s.gate_items[0]),
				             static_cast<unsigned long long>(s.gate_items[1]), static_cast<unsigned long long>(s.gate_items[2]),
				             static_cast<unsigned long long>(s.gate_items[3]), why.c_str());
			}
			std::fprintf(stderr,
			             "scan shadow: %s %.1fs buffers=%llu agr=%llu would_run=%llu strict=%llu flips=%llu kdw=%.1f targets=%llu as_written_kdw=%.1f "
			             "cut_kdw=%.1f scan_ms/s=%.2f scan_max_ms=%.3f write_data(no confirm,CE)=%llu,%llu | items:%s | refused:%s | dcb_not_stage4:%s | forms (buffers):%s | packet_ops:%s\n",
			             ring == 1 ? "ACB" : "DCB", secs, static_cast<unsigned long long>(s.buffers), static_cast<unsigned long long>(s.agr),
			             static_cast<unsigned long long>(s.runs), static_cast<unsigned long long>(s.strict_buffers),
			             static_cast<unsigned long long>(s.flips), static_cast<double>(s.dwords) / 1e3, static_cast<unsigned long long>(s.targets),
			             static_cast<double>(s.segment_dw) / 1e3, static_cast<double>(s.cut_dw) / 1e3, s.scan_ms / secs, s.scan_max_ms,
			             static_cast<unsigned long long>(s.wd_unconfirmed), static_cast<unsigned long long>(s.wd_ce), items.c_str(), refused.c_str(), later.c_str(), forms.c_str(), ops.c_str());
		}
		m_win       = {};
		m_win_start = now;
	}

	// (ours) With hook cuts: the registers the translator's draw and dispatch hooks read, kept as well (PS and CS address
	// and user data; the colour targets' base, view, info, attributes; CB_BLEND0_CONTROL).
	static const std::bitset<1024>& HookKeepContext() {
		static const std::bitset<1024> bits = [] {
			std::bitset<1024> b = PassthroughKeepContext();
			for (uint32_t i = 0; i < 8; i++) {
				for (const uint32_t off: {0x318u, 0x31Bu, 0x31Cu, 0x31Du}) {
					b.set(off + 0xFu * i);
				}
				b.set(0x390u + i);
				b.set(0x3B0u + i);
				b.set(0x3B8u + i);
			}
			b.set(0x1E0u);
			// The depth target (NativeUpscaler::PassthroughDepthNote): DB_DEPTH_SIZE_XY, DB_Z_INFO, Z write base and
			// its bits 47:40, DB_DEPTH_CONTROL.
			for (const uint32_t off: {0x007u, 0x010u, 0x014u, 0x01Cu, 0x200u}) {
				b.set(off);
			}
			return b;
		}();
		return bits;
	}
	static const std::bitset<1024>& HookKeepSh() {
		static const std::bitset<1024> bits = [] {
			std::bitset<1024> b = FeatureSh();
			b.set(0x008u);
			b.set(0x009u);
			for (uint32_t i = 0; i < 32; i++) {
				b.set(0x00Cu + i);
			}
			b.set(0x20Cu);
			b.set(0x20Du);
			for (uint32_t i = 0; i < 16; i++) {
				b.set(0x240u + i);
			}
			return b;
		}();
		return bits;
	}

	// PassthroughKeepSh plus the PSSR cut's registers (kScanFeatSh).
	static const std::bitset<1024>& FeatureSh() {
		static const std::bitset<1024> bits = [] {
			std::bitset<1024> b = PassthroughKeepSh();
			for (const uint32_t off: kScanFeatSh) {
				b.set(off);
			}
			return b;
		}();
		return bits;
	}

	// What the kept register writes are (the layout line's `kept:`): context the direct session's head SETs or LOADs,
	// SH it SETs, the feature cut reads, or it LOADs, UCONFIG, CP draw state.
	enum : uint32_t { kKeptCtxSet, kKeptCtxLoad, kKeptShSet, kKeptShFeat, kKeptShLoad, kKeptUconfig, kKeptDraw, kKeptOther };
	static const char* KeptKindName(uint32_t k) {
		static const char* const names[] = {"ctx_set", "ctx_load", "sh_set", "sh_feature", "sh_load", "uconfig", "draw", "other"};
		return k < 8 ? names[k] : "?";
	}

public:
	// KYTY_NATIVE_GPU_SCAN_LEAN (#47; live; on by default since 2026-12-22, 0 off): the scan of a compute buffer that the ACB
	// passthrough scans itself is left out (Shadow::Submit): it only feeds the scan's log lines, which then show no compute
	// buffers. Nothing the plan, the layout or the translator reads changes. (The kept registers' count: KeptStats.)
	static bool Lean() {
		static const Common::Live::Int on("KYTY_NATIVE_GPU_SCAN_LEAN", 1);
		if (on.Get() == 0) {
			return false;
		}
		static const bool told = [] {
			std::fprintf(stderr, "scan shadow: KYTY_NATIVE_GPU_SCAN_LEAN: no second scan of compute buffers\n");
			return true;
		}();
		return told;
	}

private:
	// KYTY_NATIVE_GPU_KEPT_STATS=1: count them for the `kept:` line. Off by default: it sorts every span's registers on the
	// thread that hands the title's buffers to the GPU.
	static bool KeptStats() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_NATIVE_GPU_KEPT_STATS");
			return v != nullptr && v[0] == '1';
		}();
		return on;
	}
	void CountKeptLocked(RingStats& s) {
		const auto& regs = m_layout.regs;
		for (const DirectReg& r: regs) {
			uint32_t k = kKeptOther;
			switch (r.space) {
				case SafeForms::PlanReg::kContext: k = HeadSetsContext(r.reg) ? kKeptCtxSet : kKeptCtxLoad; break;
				case SafeForms::PlanReg::kSh:
					k = HeadSetsSh(r.reg) ? kKeptShSet : (r.reg < 1024 && FeatureOnlySh()[r.reg]) ? kKeptShFeat : kKeptShLoad;
					break;
				case SafeForms::PlanReg::kUconfig: k = kKeptUconfig; break;
				case SafeForms::PlanReg::kDraw: k = kKeptDraw; break;
				default: break;
			}
			s.kept_kind[k]++;
			if (s.kept_reg.size() < 4u * 65536u || s.kept_reg.count((uint32_t {r.space} << 16u) | (r.reg & 0xffffu)) != 0) {
				s.kept_reg[(uint32_t {r.space} << 16u) | (r.reg & 0xffffu)]++;
			}
		}
		// The last write of each register: in its span, and over the spans at one stream dword.
		auto unique = [this](size_t first, size_t count) {
			m_kept_keys.clear();
			for (size_t i = first; i < first + count && i < m_layout.regs.size(); i++) {
				m_kept_keys.push_back((uint32_t {m_layout.regs[i].space} << 16u) | (m_layout.regs[i].reg & 0xffffu));
			}
			std::sort(m_kept_keys.begin(), m_kept_keys.end());
			return static_cast<uint64_t>(std::unique(m_kept_keys.begin(), m_kept_keys.end()) - m_kept_keys.begin());
		};
		const auto& spans = m_layout.spans;
		for (size_t i = 0; i < spans.size();) {
			s.kept_last_span += unique(spans[i].reg_first, spans[i].reg_count);
			size_t j     = i + 1;
			size_t first = spans[i].reg_first, last = first + spans[i].reg_count;
			while (j < spans.size() && spans[j].dw == spans[i].dw) {
				s.kept_last_span += unique(spans[j].reg_first, spans[j].reg_count);
				last = spans[j].reg_first + spans[j].reg_count;
				j++;
			}
			s.kept_last_point += unique(first, last - first);
			i = j;
		}
		if (m_kept_keys.capacity() > (1u << 20u)) {
			std::vector<uint32_t>().swap(m_kept_keys);
		}
	}
	// The SH registers only the feature cut keeps (FeatureSh without what a head SETs).
	static bool KeptAll() {
		static const bool on = [] {
			const char* v = std::getenv("KYTY_NATIVE_GPU_KEPT_ALL");
			return v != nullptr && v[0] == '1';
		}();
		return on;
	}
	static const std::bitset<1024>& FeatureOnlySh() {
		static const std::bitset<1024> bits = [] {
			std::bitset<1024> b;
			for (const uint32_t off: kScanFeatSh) {
				if (off < 1024) {
					b.set(off);
				}
			}
			return b;
		}();
		return bits;
	}
	std::vector<uint32_t> m_kept_keys; // CountKeptLocked's scratch (freed past 4 MiB)

	// The plan in m_res as superkeka's passthrough would lay it out for the translator (counts only).
	bool LayLocked(RingStats& s, uint64_t va, uint64_t end, const ReadFn& read, uint64_t stop_va, const MappedFn& gpu_mapped,
	               const ViewFn& guest_view) {
		PassthroughLayout::Guest guest;
		guest.read = [&](uint64_t a, void* dst, size_t bytes) -> size_t {
			if (a >= va && a + bytes <= end) {
				std::memcpy(dst, reinterpret_cast<const void*>(a), bytes);
				return bytes;
			}
			if (guest_view && bytes % 4u == 0) {
				if (const uint32_t* in_place = guest_view(a, bytes / 4u); in_place != nullptr) {
					std::memcpy(dst, in_place, bytes);
					return bytes;
				}
			}
			return read(a, dst, bytes);
		};
		guest.gpu_mapped = gpu_mapped;
		const auto  t0     = std::chrono::steady_clock::now();
		const auto  gates0 = m_layout.gate_items;
		const auto  feat0  = m_layout.features;
		const auto  hooks0 = m_layout.hooks;
		const char* why    = m_layout.Lay(m_res.plan, stop_va, guest, &m_stream);
		s.lay_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		if (why != nullptr) {
			s.lay_refused++;
			size_t k = 0;
			while (k < m_lay_why_names.size() && m_lay_why_names[k] != why && m_lay_why_names[k] != nullptr) {
				k++;
			}
			if (k == m_lay_why_names.size()) {
				k--; // (the last slot takes any further reason)
			} else if (m_lay_why_names[k] == nullptr) {
				m_lay_why_names[k] = why;
			}
			s.lay_why[k]++;
			if (m_lay_logged < 8) {
				m_lay_logged++;
				std::fprintf(stderr, "scan shadow: DCB 0x%llx: the passthrough would not lay it out: %s\n", static_cast<unsigned long long>(va), why);
			}
			return false;
		}
		s.lay_ok++;
		s.lay_stream_dw += m_stream.size();
		s.lay_spans += m_layout.spans.size();
		for (const DirectSpan& sp: m_layout.spans) {
			s.lay_span_dw += sp.guest_dw;
		}
		s.lay_waits += m_layout.waits.size();
		for (const DirectWait& w: m_layout.waits) {
			s.lay_waits_cut += w.cut ? 1u : 0u;
		}
		s.lay_regs += m_layout.regs.size();
		s.kept_plan += m_res.plan.regs.size();
		if (KeptStats()) {
			CountKeptLocked(s);
		}
		s.lay_features += m_layout.features - feat0;
		s.lay_hooks += m_layout.hooks - hooks0;
		for (size_t g = 0; g < 4; g++) {
			s.gate_items[g] += m_layout.gate_items[g] - gates0[g];
		}
		return true;
	}

public:
	// KYTY_NATIVE_GPU_PASSTHROUGH=1: the layout of the last graphics buffer scanned, when it is the one at `va` cut at
	// `stop_va` and it laid out (not an AGR buffer): its stream and spans, and the GPU writes of its packets. Once.
	bool TakeLayout(uint64_t va, uint64_t stop_va, std::vector<uint32_t>* stream, std::vector<DirectSpan>* spans,
	                std::vector<DirectWait>* waits, std::vector<DirectReg>* regs, std::vector<DirectWrite>* writes,
	                std::vector<PassthroughLayout::Source>* sources = nullptr) {
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_take_ok || m_take_va != va || m_take_stop != stop_va) {
			return false;
		}
		m_take_ok = false;
		// Handed over, not copied: it is taken once, and the next Lay clears what it gets back before it fills it.
		stream->swap(m_stream);
		spans->swap(m_layout.spans);
		waits->swap(m_layout.waits);
		regs->swap(m_layout.regs);
		if (sources != nullptr) {
			sources->swap(m_layout.sources);
		}
		m_take_dma_unsynced = m_res.dma_unsynced;
		m_take_behind_gate  = m_res.behind_gate;
		writes->clear();
		writes->reserve(m_res.gpu_writes.size());
		for (const SafeForms::GpuWrite& w: m_res.gpu_writes) {
			writes->push_back({w.lo, w.hi, w.va, w.block});
		}
		return true;
	}

private:
	bool     m_take_ok   = false; // TakeLayout: m_stream and m_layout hold the last DCB's layout
	uint64_t m_take_va   = 0;
	uint64_t m_take_stop = 0;
	PassthroughLayout                     m_layout;
	std::vector<uint32_t>                 m_stream; // reused buffer to buffer (bounded by the largest plan's cuts)
	std::array<const char*, 8>            m_lay_why_names {};
	uint32_t                              m_lay_logged = 0;

	// The SH values of kScanFeatSh as the ring's buffers left them, scan order (bit i of known: a value for kScanFeatSh[i]).
	struct ShState {
		uint32_t known = 0;
		uint32_t v[kScanFeatShCount] {};
		void     Set(const SafeForms::PlanReg& w) {
            if (w.space != SafeForms::PlanReg::kSh) {
                return;
            }
            for (uint32_t i = 0; i < kScanFeatShCount; i++) {
                if (kScanFeatSh[i] == w.reg) {
                    v[i] = w.value;
                    known |= 1u << i;
                }
            }
		}
	};
	// The plan's Feature cuts into the cut table, with the SH values known at each: the ring's state before the buffer,
	// then the plan's SH writes of the items before the cut. Then the ring's state takes all of the buffer's writes.
	void NoteCutsLocked(int ring) {
		ShState&               st = m_sh[ring];
		const SafeForms::Plan& p  = m_res.plan;
		size_t                 r  = 0;
		for (uint32_t item = 0; item < p.items.size(); item++) {
			for (; r < p.regs.size() && p.regs[r].item < item; r++) {
				st.Set(p.regs[r]);
			}
			if (p.items[item].kind == SafeForms::Item::Feature && p.items[item].op == 0x10u) { // the PSSR NOP (not a hook's draw)
				AddCutLocked(ring, p.items[item].va, st);
			}
		}
		for (; r < p.regs.size(); r++) {
			st.Set(p.regs[r]);
		}
	}

	struct Cut {
		uint64_t va      = 0;
		int      ring    = 0;
		bool     live    = false;
		bool     matched = false;
		uint32_t known   = 0;
		uint32_t sh[kScanFeatShCount] {};
		uint64_t top = 0, stop = 0; // the scan's top buffer and stop_va
	};
	static constexpr uint32_t kCutTable = 64; // about 1 s of PPSA38500's cuts

	void AddCutLocked(int ring, uint64_t va, const ShState& st) {
		for (Cut& c: m_cuts) {
			if (c.live && !c.matched && c.va == va) {
				m_win[c.ring].cut_rescanned++;
				c.live = false;
				if (m_rescan_logged < 8) {
					m_rescan_logged++;
					std::fprintf(stderr, "scan shadow: pssr cut at 0x%llx cut again: first by a scan of 0x%llx (stop 0x%llx), now of 0x%llx (stop 0x%llx)\n",
					             static_cast<unsigned long long>(va), static_cast<unsigned long long>(c.top), static_cast<unsigned long long>(c.stop),
					             static_cast<unsigned long long>(m_scan_top), static_cast<unsigned long long>(m_scan_stop));
				}
			}
		}
		Cut& c = m_cuts[m_cut_next++ % kCutTable];
		if (c.live && !c.matched) {
			m_win[c.ring].cut_scan_only++;
		}
		c.va      = va;
		c.ring    = ring;
		c.live    = true;
		c.matched = false;
		c.known   = st.known;
		c.top     = m_scan_top;
		c.stop    = m_scan_stop;
		std::copy(std::begin(st.v), std::end(st.v), std::begin(c.sh));
	}

	static void SiteSink(const ScanFeatureSite& site, bool compute_ring) {
		if (ScanShadow* self = s_self; self != nullptr) {
			std::lock_guard<std::mutex> lock(self->m_mutex);
			self->SiteLocked(site, compute_ring ? 1 : 0);
		}
	}

	void SiteLocked(const ScanFeatureSite& t, int t_ring) {
		if (t.feature != kScanFeatPssr) {
			HookSiteLocked(t, t_ring);
			return;
		}
		Cut* c = nullptr;
		for (uint32_t i = 1; i <= kCutTable && c == nullptr; i++) { // newest first
			Cut& e = m_cuts[(m_cut_next - i) % kCutTable];
			if (e.live && e.va == t.va) {
				c = &e;
			}
		}
		if (c == nullptr) {
			m_win[t_ring].cut_translator_only++;
			if (m_cut_logged < 8) {
				m_cut_logged++;
				const Cut& last = m_cuts[(m_cut_next - 1) % kCutTable];
				std::fprintf(stderr, "scan shadow: pssr cut: the %s translator's boundary at 0x%llx has no cut in the scan (newest cut 0x%llx, %s)\n",
				             t_ring == 1 ? "ACB" : "DCB", static_cast<unsigned long long>(t.va), static_cast<unsigned long long>(last.va),
				             last.ring == 1 ? "ACB" : "DCB");
			}
			return;
		}
		if (c->matched) {
			m_win[t_ring].cut_site_again++;
			return;
		}
		c->matched    = true;
		RingStats& s  = m_win[c->ring];
		s.cut_match++;
		s.cut_cross_ring += t_ring != c->ring ? 1u : 0u;
		for (uint32_t k = 0; k < kScanFeatShCount; k++) {
			const bool tk = (t.known >> k) & 1u, ck = (c->known >> k) & 1u;
			if (!tk) {
				continue;
			}
			if (!ck) {
				s.sh_scan_unknown++;
				s.sh_unknown_reg[k]++;
			} else if (c->sh[k] == t.sh[k]) {
				s.sh_equal++;
			} else {
				s.sh_differ++;
				s.sh_differ_reg[k]++;
				if (m_sh_logged < 8) {
					m_sh_logged++;
					std::fprintf(stderr, "scan shadow: pssr cut at 0x%llx: SH 0x%03x is 0x%08x in the scan, 0x%08x in the translator\n",
					             static_cast<unsigned long long>(c->va), kScanFeatSh[k], c->sh[k], t.sh[k]);
				}
			}
		}
	}

	// (ours) The hook cuts: their addresses (this set and the one before it, at most 2 x kHookCuts), for the sites the
	// translator reports.
	static constexpr size_t kHookCuts = 65536;
	void NoteHookCutsLocked(RingStats& s) {
		for (const SafeForms::PlanItem& i: m_res.plan.items) {
			if (i.kind != SafeForms::Item::Feature || i.op == 0x10u) {
				continue;
			}
			(i.op == 0x15u || i.op == 0x16u ? s.hook_dispatches : s.hook_draws)++;
			if (m_hook_vas.size() >= kHookCuts) {
				m_hook_vas.swap(m_hook_vas_old);
				m_hook_vas.clear();
			}
			m_hook_vas.insert(i.va);
		}
	}
	void HookSiteLocked(const ScanFeatureSite& t, int ring) {
		uint32_t b = 0;
		while (b + 1 < kScanFeatCount && (t.feature >> b) != 1u) {
			b++;
		}
		RingStats& s = m_win[ring];
		if (m_hook_vas.count(t.va) != 0 || m_hook_vas_old.count(t.va) != 0) {
			s.hook_at_cut[b]++;
			return;
		}
		s.hook_missed[b]++;
		if (m_hook_missed_logged < 8) {
			m_hook_missed_logged++;
			std::fprintf(stderr, "scan shadow: hook cut: a %s hook (feature bit %u) acted at 0x%llx with no cut there\n", ring == 1 ? "ACB" : "DCB",
			             b, static_cast<unsigned long long>(t.va));
		}
	}
	std::array<SafeForms::HookRegs, 2> m_hook_regs {};
	std::unordered_set<uint64_t>       m_hook_vas, m_hook_vas_old;
	uint32_t                           m_hook_missed_logged = 0;

	std::array<ShState, 2>    m_sh {};
	std::array<Cut, kCutTable> m_cuts {};
	uint32_t                  m_cut_next = 0;
	uint32_t                  m_cut_logged = 0, m_sh_logged = 0, m_rescan_logged = 0;
	uint64_t                  m_scan_top = 0, m_scan_stop = 0; // the scan in progress (under m_mutex)
	static inline ScanShadow* s_self = nullptr; // (one Shadow, one ScanShadow)

	std::mutex                                                m_mutex;
	SafeForms::BufferResult                                   m_res; // storage reused buffer to buffer
	// KYTY_NATIVE_GPU_PASSTHROUGH_GPU_WROTE (GpuWroteOn): the bytes graphics buffers' GPU work wrote, by scan number; bounded
	// by the buffers the GPU has not finished (DropFinished at each scan).
	SafeForms::GpuWrittenBytes                                m_written;
	std::vector<SafeForms::GpuWrite>                          m_pend_writes; // the open buffer's parts so far
	uint64_t                                                  m_mark     = 0;
	uint64_t                                                  m_cur_finished = 0;
	bool                                                      m_rec_pushed   = false;
	uint64_t                                                  m_cur_mark = 0;
	bool                                                      m_cur_track = false;
	std::atomic<uint64_t>                                     m_mark_last {0};
	std::atomic<uint64_t>                                     m_finished {0};
	// (ours) Streamed parts (Scan's `part`, Next): the open scan and what its walk calls through.
	SafeForms::BufferScan                                     m_parts;
	uint64_t                                                  m_part_top  = 0; // the graphics buffer whose scan is open in parts
	uint64_t                                                  m_part_stop = 0;
	std::bitset<1024>                                         m_cut_sh; // CutSh
	std::bitset<1024>                                         m_cut_ctx; // CutCtx
	bool                                                      m_cut_inline_waits = false; // CutInlineWaits
	bool                                                      m_take_dma_unsynced = false;
	bool                                                      m_take_behind_gate  = false;
	bool                                                      m_slot_pushed = false; // Plan::slot_pushed of the last graphics buffer
	bool                                                      m_part_open = false;
	uint64_t                                                  m_part_end  = 0;
	HookFn                                                    m_part_hook;
	ViewFn                                                    m_part_view;
	std::function<bool()>                                     m_part_fn;
	std::array<RingStats, 2>                                  m_win {};
	std::array<uint64_t, 2>                                   m_total_buffers {};
	std::array<std::array<bool, SafeForms::kFormCount>, 2>    m_form_logged {};
	uint32_t                                                  m_refusals_logged = 0;
	std::chrono::steady_clock::time_point                     m_win_start {};
};

} // namespace Libs::Graphics::NativeGpu

#endif /* EMULATOR_SRC_GRAPHICS_NATIVE_GPU_NATIVESCANSHADOW_H_ */
