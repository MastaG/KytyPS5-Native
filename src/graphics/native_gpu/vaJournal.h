#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_VAJOURNAL_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_VAJOURNAL_H_

// GPU VM journal (KYTY_NATIVE_GPU_VA_JOURNAL), for GPU page faults. A lock-free ring of the VM changes Kyty makes and
// the events around them: every GEM_VA GemBacking issues (which code path, which buffer and what kind of buffer, the
// timeline point, the ioctl's duration), the points seen landed, GEM buffers retired and closed, KFD TLB flushes, and
// the native stream chain's heads and renewals. On a GPU page fault the watchdog prints what touched the faulting
// page and its neighbourhood (DumpFault): the last mapping of the page, whether its update landed, whether its buffer
// was closed since, every op in the surrounding 6 MiB and the last events of any kind.
// Diagnostic only: nothing waits, nothing changes order. Writers claim a slot with one atomic add; each slot is a
// seqlock, so the watchdog reads it without any lock while mapping threads go on.
// KYTY_NATIVE_GPU_VA_JOURNAL: 0 off; else the entry count, rounded up to a power of two (default 131072, 80 B each).
// KYTY_NATIVE_GPU_VA_JOURNAL_FILE: on a fault the whole ring is written to this file too.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include <sys/syscall.h>
#include <unistd.h>

namespace Libs::Graphics::NativeGpu {

class VaJournal {
public:
	enum Kind : uint8_t { kNone, kOp, kLanded, kWaitFail, kClose, kRetire, kTlbFlush, kStreamHead, kStreamBreak, kKinds };
	// The GemBacking path an op came from (Scope); nested scopes (a pre-split inside a bind) show the inner one.
	enum Tag : uint8_t {
		tNone,
		tInit,
		tNet,
		tBind,
		tUnbind,
		tPreSplit,
		tNetHoles,
		tAperture,
		tTouch,
		tDemote,
		tPromote,
		tExport,
		tCarve,
		tExternal,
		tCloseExternal,
		tRetype,
		tRelease,
		tTags
	};
	// What a GEM handle is (NoteHandle at creation): the kernel's in-place REPLACE (explicit sync V2) covers always-valid
	// buffers and PRT only, every other kind takes the clear-then-map path.
	enum Class : uint8_t { cNone, cBlock, cDummy, cDmabuf, cScanout, cUserptr, cKfd, cPrt, cClasses }; // cNone: no buffer, not PRT

	struct Entry {
		uint64_t seq    = 0; // 1-based position in the journal
		uint64_t t_ns   = 0; // CLOCK_MONOTONIC
		uint64_t vaddr  = 0;
		uint64_t size   = 0;
		uint64_t offset = 0;
		uint64_t point  = 0; // GEM_VA timeline point (0: none or failed)
		uint64_t gen    = 0; // GemBacking::VaChanges() at the time
		uint64_t dur_ns = 0;
		uint32_t handle = 0;
		uint32_t flags  = 0;
		Kind     kind   = kNone;
		uint8_t  op     = 0;
		Tag      tag    = tNone;
		Class    cls    = cNone;
		int32_t  result = 0;
		uint32_t txn    = 0; // one per outermost Scope: the ops of one mapping call share it
		uint32_t tid    = 0;
	};

	// Marks the ops issued until it ends as coming from `tag`; the outermost scope opens a new transaction.
	class Scope {
	public:
		explicit Scope(Tag tag): m_prev(t_tag), m_prev_txn(t_txn) {
			if (t_tag == tNone) {
				t_txn = s_txn.fetch_add(1, std::memory_order_relaxed);
			}
			t_tag = tag;
		}
		~Scope() {
			t_tag = m_prev;
			t_txn = m_prev_txn;
		}
		Scope(const Scope&)            = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		Tag      m_prev;
		uint32_t m_prev_txn;
	};

	static bool On() {
		const int s = s_state.load(std::memory_order_acquire);
		if (s != 0) {
			return s == 1;
		}
		std::call_once(s_once, Init);
		return s_state.load(std::memory_order_acquire) == 1;
	}

	static void NoteHandle(uint32_t handle, Class c) {
		if (handle != 0) {
			s_class[handle & kClassMask].store(c, std::memory_order_relaxed);
		}
	}
	static Class HandleClass(uint32_t handle) {
		return handle != 0 ? static_cast<Class>(s_class[handle & kClassMask].load(std::memory_order_relaxed)) : cNone;
	}

	static void Op(uint32_t op, int result, uint32_t handle, uint32_t flags, uint64_t vaddr, uint64_t size, uint64_t offset,
	               uint64_t point, uint64_t gen, uint64_t dur_ns) {
		Put(kOp, op, result, handle, flags, vaddr, size, offset, point, gen, dur_ns);
	}
	// The latest point a wait saw signalled; only increases are kept.
	static void Landed(uint64_t point, uint64_t dur_ns) {
		uint64_t cur = s_landed.load(std::memory_order_relaxed);
		while (cur < point && !s_landed.compare_exchange_weak(cur, point, std::memory_order_relaxed)) {
		}
		if (cur < point) {
			Put(kLanded, 0, 0, 0, 0, 0, 0, 0, point, 0, dur_ns);
		}
	}
	static void WaitFail(uint64_t point, int result, uint64_t dur_ns) { Put(kWaitFail, 0, result, 0, 0, 0, 0, 0, point, 0, dur_ns); }
	static void Close(uint32_t handle) {
		if (handle == 0) {
			return;
		}
		Put(kClose, 0, 0, handle, 0, 0, 0, 0, 0, 0, 0);
		s_class[handle & kClassMask].store(cNone, std::memory_order_relaxed);
	}
	static void Retire(uint32_t handle, uint64_t gen) { Put(kRetire, 0, 0, handle, 0, 0, 0, 0, 0, gen, 0); }
	static void TlbFlush(bool ok, uint64_t gen, uint64_t dur_ns) { Put(kTlbFlush, 0, ok ? 0 : -1, 0, 0, 0, 0, 0, 0, gen, dur_ns); }
	// Stream chain: size = chunk number, offset = the head CS's sequence number (head) or the reason (break: 1 a remap,
	// 2 a deferred point); point = the generation the head sampled, gen = the current one.
	static void StreamHead(uint32_t chunk, uint64_t seq, uint64_t gen) { Put(kStreamHead, 0, 0, 0, 0, 0, chunk, seq, gen, gen, 0); }
	static void StreamBreak(uint32_t chunk, uint64_t reason, uint64_t head_gen, uint64_t gen) {
		Put(kStreamBreak, 0, 0, 0, 0, 0, chunk, reason, head_gen, gen, 0);
	}

	static uint64_t Written() { return s_next.load(std::memory_order_acquire); }

	// Every entry still in the ring, oldest first (entries being rewritten right now are skipped).
	static std::vector<Entry> Snapshot() {
		std::vector<Entry> out;
		if (!On()) {
			return out;
		}
		const uint64_t end   = s_next.load(std::memory_order_acquire);
		const uint64_t size  = s_mask + 1;
		const uint64_t begin = end > size ? end - size : 0;
		out.reserve(end - begin);
		for (uint64_t i = begin; i < end; i++) {
			Entry e;
			if (Read(i, &e)) {
				out.push_back(e);
			}
		}
		return out;
	}

	// The fault report (see the top). `page_state`: GemBacking's own view of the page (DescribeGpuPage), or null.
	// At most kMaxDumps reports per process (KYTY_NATIVE_GPU_WATCH_FAULT=log goes on after a fault).
	// `write_file`: also write the whole ring now (WriteRingFile); the watchdog's stop passes false and writes it once the
	// title's GPU work has stopped (formatting 131072 entries takes tens of ms, inside amdgpu's reset deadline).
	static void DumpFault(uint64_t addr, uint32_t status, const char* page_state, FILE* out = stderr, bool write_file = true) {
		if (!On()) {
			std::fprintf(out, "[va-journal] GPU page fault 0x%llx: journal off (KYTY_NATIVE_GPU_VA_JOURNAL=0)\n",
			             static_cast<unsigned long long>(addr));
			return;
		}
		if (s_dumps.fetch_add(1, std::memory_order_relaxed) >= kMaxDumps) {
			return;
		}
		s_fault_addr.store(addr, std::memory_order_relaxed);
		s_fault_status.store(status, std::memory_order_relaxed);
		const uint64_t           now  = NowNs();
		const std::vector<Entry> all  = Snapshot();
		const uint64_t           page = addr & ~0xfffull;
		constexpr uint64_t       k2M  = 2ull << 20u;
		const uint64_t           blk  = addr & ~(k2M - 1);
		const uint64_t           lo   = blk >= k2M ? blk - k2M : 0;
		const uint64_t           hi   = blk + 2 * k2M;
		const double             span = all.empty() ? 0.0 : Ms(now, all.front().t_ns);
		std::fprintf(out,
		             "[va-journal] GPU page fault at 0x%llx (status 0x%08x): %zu entries in the ring (%llu written), the oldest "
		             "%.1f ms ago; last landed point %llu\n",
		             static_cast<unsigned long long>(addr), status, all.size(), static_cast<unsigned long long>(Written()), span,
		             static_cast<unsigned long long>(s_landed.load(std::memory_order_relaxed)));
		std::fprintf(out, "[va-journal] Kyty's view of the page: %s\n", page_state != nullptr && page_state[0] != '\0' ? page_state : "(none)");

		// 1. The last op covering the faulting page, and what happened to it since.
		size_t last = all.size();
		for (size_t i = all.size(); i-- > 0;) {
			if (all[i].kind == kOp && all[i].result == 0 && Covers(all[i], page)) {
				last = i;
				break;
			}
		}
		if (last == all.size()) {
			std::fprintf(out, "[va-journal] no op on the page in the ring: it has not changed in the last %.1f ms\n", span);
		} else {
			const Entry& e = all[last];
			std::fprintf(out, "[va-journal] LAST OP ON THE PAGE: %s\n", Format(e, now, page).c_str());
			const Entry* landed = nullptr;
			const Entry* closed = nullptr;
			uint32_t     ops_after = 0;
			for (size_t i = last + 1; i < all.size(); i++) {
				const Entry& x = all[i];
				if (landed == nullptr && x.kind == kLanded && x.point >= e.point && e.point != 0) {
					landed = &x;
				}
				if (closed == nullptr && e.handle != 0 && x.handle == e.handle && (x.kind == kClose || x.kind == kRetire)) {
					closed = &x;
				}
				ops_after += x.kind == kOp ? 1u : 0u;
			}
			std::fprintf(out, "[va-journal]   its update: %s; its buffer: %s; %u ops on other pages since\n",
			             landed != nullptr ? ("seen landed " + Fixed(Ms(landed->t_ns, e.t_ns)) + " ms after").c_str()
			             : e.point == 0      ? "no timeline point"
			                                 : (e.point <= s_landed.load(std::memory_order_relaxed) ? "landed (no wait saw it)" : "NOT seen landed"),
			             e.handle == 0 ? "none (PRT or clear)"
			             : closed != nullptr
			                 ? ((closed->kind == kClose ? std::string("CLOSED ") : std::string("retired ")) + Fixed(Ms(now, closed->t_ns)) +
			                    " ms before the fault")
			                       .c_str()
			                 : "still open",
			             ops_after);
		}

		// 2. Every op on [fault's 2 MiB block - 2 MiB, + 4 MiB), newest kMaxNear, in order; '*' marks the faulting page.
		std::vector<size_t> near;
		for (size_t i = all.size(); i-- > 0 && near.size() < kMaxNear;) {
			const Entry& x = all[i];
			if ((x.kind == kOp && x.vaddr < hi && x.vaddr + x.size > lo) || (x.kind == kClose && Touched(all, i, lo, hi))) {
				near.push_back(i);
			}
		}
		std::fprintf(out, "[va-journal] ops on [0x%llx, 0x%llx) (and closes of their buffers): %zu%s\n", static_cast<unsigned long long>(lo),
		             static_cast<unsigned long long>(hi), near.size(), near.size() == kMaxNear ? " (the newest)" : "");
		for (size_t k = near.size(); k-- > 0;) {
			std::fprintf(out, "[va-journal]   %s\n", Format(all[near[k]], now, page).c_str());
		}

		// 3. The last events of any kind, and the stream chain's last heads and renewals.
		const size_t tail = std::min<size_t>(all.size(), kTail);
		std::fprintf(out, "[va-journal] last %zu events:\n", tail);
		for (size_t i = all.size() - tail; i < all.size(); i++) {
			std::fprintf(out, "[va-journal]   %s\n", Format(all[i], now, page).c_str());
		}
		std::vector<size_t> stream;
		for (size_t i = all.size(); i-- > 0 && stream.size() < kStream;) {
			if (all[i].kind == kStreamHead || all[i].kind == kStreamBreak || all[i].kind == kTlbFlush) {
				stream.push_back(i);
			}
		}
		std::fprintf(out, "[va-journal] last stream heads, renewals and KFD TLB flushes:\n");
		for (size_t k = stream.size(); k-- > 0;) {
			std::fprintf(out, "[va-journal]   %s\n", Format(all[stream[k]], now, page).c_str());
		}
		PrintCounts(all, out);

		if (write_file) {
			WriteRingFile("GPU page fault", out);
		}
		std::fflush(out);
	}

	// The whole ring, oldest first, to KYTY_NATIVE_GPU_VA_JOURNAL_FILE (nothing without it): after a fault report, or at
	// the watchdog's stop for any reason. '*' marks the ops covering the last faulting page.
	static void WriteRingFile(const char* why, FILE* out = stderr) {
		if (!On()) {
			return;
		}
		const uint64_t           addr = s_fault_addr.load(std::memory_order_relaxed);
		const uint64_t           page = addr & ~0xfffull;
		const uint64_t           now  = NowNs();
		const std::vector<Entry> all  = Snapshot();
		if (const char* path = std::getenv("KYTY_NATIVE_GPU_VA_JOURNAL_FILE"); path != nullptr && path[0] != '\0') {
			std::string name = path;
			if (s_dumps.load(std::memory_order_relaxed) > 1) {
				name += "." + std::to_string(s_dumps.load(std::memory_order_relaxed));
			}
			if (FILE* f = std::fopen(name.c_str(), "w"); f != nullptr) {
				std::fprintf(f, "# %s; last GPU page fault at 0x%llx status 0x%08x; %zu entries, oldest first; '*' covers the faulting page\n", why,
				             static_cast<unsigned long long>(addr), s_fault_status.load(std::memory_order_relaxed), all.size());
				for (const Entry& e: all) {
					std::fprintf(f, "%s\n", Format(e, now, page).c_str());
				}
				std::fclose(f);
				std::fprintf(out, "[va-journal] whole ring written to %s\n", name.c_str());
			} else {
				std::fprintf(out, "[va-journal] could not write %s: %s\n", name.c_str(), std::strerror(errno));
			}
		}
		std::fflush(out);
	}

	// Totals by kind, and ops by path and buffer kind: one line at a stop, to see the journal recorded.
	static void PrintCounts(const std::vector<Entry>& all, FILE* out) {
		uint64_t kinds[kKinds] {};
		uint64_t ops[tTags][cClasses] {};
		for (const Entry& e: all) {
			kinds[e.kind < kKinds ? e.kind : 0]++;
			if (e.kind == kOp && e.tag < tTags && e.cls < cClasses) {
				ops[e.tag][e.cls]++;
			}
		}
		std::string s;
		for (int k = 1; k < kKinds; k++) {
			s += " " + std::string(KindName(static_cast<Kind>(k))) + "=" + std::to_string(kinds[k]);
		}
		std::string o;
		for (int t = 0; t < tTags; t++) {
			for (int c = 0; c < cClasses; c++) {
				if (ops[t][c] != 0) {
					o += " " + std::string(TagName(static_cast<Tag>(t))) + "/" + ClassName(static_cast<Class>(c)) + "=" + std::to_string(ops[t][c]);
				}
			}
		}
		std::fprintf(out, "[va-journal] in the ring:%s; ops by path/buffer:%s\n", s.c_str(), o.c_str());
	}
	static void PrintSummary(const char* why, FILE* out = stderr) {
		if (!On()) {
			return;
		}
		std::fprintf(out, "[va-journal] %s: %llu events written\n", why, static_cast<unsigned long long>(Written()));
		PrintCounts(Snapshot(), out);
	}

	static const char* KindName(Kind k) {
		static const char* const n[] = {"-", "op", "landed", "wait-fail", "close", "retire", "kfd-tlb", "stream-head", "stream-break"};
		return k < kKinds ? n[k] : "?";
	}
	static const char* TagName(Tag t) {
		static const char* const n[] = {"-",     "init",   "net",    "bind",  "unbind",   "presplit", "netholes", "aperture", "touch",
		                                "demote", "promote", "export", "carve", "external", "close-ext", "retype",  "release"};
		return t < tTags ? n[t] : "?";
	}
	static const char* ClassName(Class c) {
		static const char* const n[] = {"none", "block", "dummy", "dmabuf", "scanout", "userptr", "kfd", "prt"};
		return c < cClasses ? n[c] : "?";
	}
	static const char* OpName(uint8_t op) {
		switch (op) {
			case 1: return "MAP";
			case 2: return "UNMAP";
			case 3: return "CLEAR";
			case 4: return "REPLACE";
			default: return "?";
		}
	}

	static std::string Format(const Entry& e, uint64_t now, uint64_t page) {
		char b[320];
		const double ago = Ms(now, e.t_ns);
		switch (e.kind) {
			case kOp:
				std::snprintf(b, sizeof(b),
				              "%c#%llu -%.3fms tid %u txn %u %-9s %-7s %-7s h%-5u va 0x%llx +0x%llx off 0x%llx pt %llu gen %llu flags 0x%x%s "
				              "r %d %.0fus",
				              Covers(e, page) ? '*' : ' ', static_cast<unsigned long long>(e.seq), ago, e.tid, e.txn, TagName(e.tag), OpName(e.op),
				              ClassName(e.cls), e.handle, static_cast<unsigned long long>(e.vaddr),
				              static_cast<unsigned long long>(e.size), static_cast<unsigned long long>(e.offset),
				              static_cast<unsigned long long>(e.point), static_cast<unsigned long long>(e.gen), e.flags,
				              (e.flags & kPagePrt) != 0 ? " PRT" : "", e.result, static_cast<double>(e.dur_ns) / 1e3);
				break;
			case kLanded:
			case kWaitFail:
				std::snprintf(b, sizeof(b), " #%llu -%.3fms tid %u %s pt %llu r %d after %.0fus", static_cast<unsigned long long>(e.seq), ago,
				              e.tid, KindName(e.kind), static_cast<unsigned long long>(e.point), e.result, static_cast<double>(e.dur_ns) / 1e3);
				break;
			case kClose:
			case kRetire:
				std::snprintf(b, sizeof(b), " #%llu -%.3fms tid %u txn %u %-9s %s h%u (%s) gen %llu", static_cast<unsigned long long>(e.seq), ago,
				              e.tid, e.txn, TagName(e.tag), KindName(e.kind), e.handle, ClassName(e.cls), static_cast<unsigned long long>(e.gen));
				break;
			case kTlbFlush:
				std::snprintf(b, sizeof(b), " #%llu -%.3fms tid %u kfd-tlb gen %llu %s %.0fus", static_cast<unsigned long long>(e.seq), ago,
				              e.tid, static_cast<unsigned long long>(e.gen), e.result == 0 ? "ok" : "FAILED", static_cast<double>(e.dur_ns) / 1e3);
				break;
			case kStreamHead:
				std::snprintf(b, sizeof(b), " #%llu -%.3fms tid %u stream-head chunk %llu cs %llu gen %llu", static_cast<unsigned long long>(e.seq),
				              ago, e.tid, static_cast<unsigned long long>(e.size), static_cast<unsigned long long>(e.offset),
				              static_cast<unsigned long long>(e.gen));
				break;
			case kStreamBreak:
				std::snprintf(b, sizeof(b), " #%llu -%.3fms tid %u stream-break at chunk %llu (%s) head gen %llu now %llu",
				              static_cast<unsigned long long>(e.seq), ago, e.tid, static_cast<unsigned long long>(e.size),
				              e.offset == 1 ? "remap" : e.offset == 2 ? "deferred point" : "both", static_cast<unsigned long long>(e.point),
				              static_cast<unsigned long long>(e.gen));
				break;
			default: std::snprintf(b, sizeof(b), " #%llu ?", static_cast<unsigned long long>(e.seq)); break;
		}
		return b;
	}

private:
	struct Slot {
		std::atomic<uint64_t> w[10];
	};
	static_assert(std::atomic<uint64_t>::is_always_lock_free);

	static constexpr uint32_t kClassMask = (1u << 16u) - 1u;
	static constexpr uint32_t kPagePrt   = 1u << 4u; // AMDGPU_VM_PAGE_PRT
	static constexpr int      kMaxDumps  = 4;
	static constexpr size_t   kMaxNear   = 160;
	static constexpr size_t   kTail      = 48;
	static constexpr size_t   kStream    = 12;

	static void Init() {
		uint64_t n = 131072;
		if (const char* v = std::getenv("KYTY_NATIVE_GPU_VA_JOURNAL"); v != nullptr && v[0] != '\0') {
			n = std::strtoull(v, nullptr, 0);
		}
		if (n == 0) {
			s_state.store(2, std::memory_order_release);
			return;
		}
		uint64_t p = 1024;
		while (p < n && p < (1ull << 22u)) {
			p <<= 1u;
		}
		s_ring = new (std::nothrow) Slot[p]();
		if (s_ring == nullptr) {
			s_state.store(2, std::memory_order_release);
			return;
		}
		s_mask = p - 1;
		const char* file = std::getenv("KYTY_NATIVE_GPU_VA_JOURNAL_FILE");
		std::fprintf(stderr, "[va-journal] on: %llu entries (%llu MiB), reported on a GPU page fault%s%s (KYTY_NATIVE_GPU_VA_JOURNAL=0 off)\n",
		             static_cast<unsigned long long>(p), static_cast<unsigned long long>((p * sizeof(Slot)) >> 20u),
		             file != nullptr && file[0] != '\0' ? ", whole ring to " : "", file != nullptr ? file : "");
		s_state.store(1, std::memory_order_release);
	}

	static uint64_t NowNs() {
		struct timespec t {};
		clock_gettime(CLOCK_MONOTONIC, &t);
		return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_nsec);
	}
	static double      Ms(uint64_t later, uint64_t earlier) { return later >= earlier ? static_cast<double>(later - earlier) / 1e6 : -static_cast<double>(earlier - later) / 1e6; }
	static std::string Fixed(double v) {
		char b[32];
		std::snprintf(b, sizeof(b), "%.3f", v);
		return b;
	}
	static uint32_t Tid() {
		if (t_tid == 0) {
			t_tid = static_cast<uint32_t>(::syscall(SYS_gettid));
		}
		return t_tid;
	}
	static bool Covers(const Entry& e, uint64_t page) { return e.kind == kOp && e.vaddr <= page && page < e.vaddr + e.size; }
	// A close at all[i] of a buffer one of the ring's earlier ops mapped into [lo, hi).
	static bool Touched(const std::vector<Entry>& all, size_t i, uint64_t lo, uint64_t hi) {
		for (size_t k = i; k-- > 0;) {
			const Entry& x = all[k];
			if (x.kind == kOp && x.handle == all[i].handle && x.vaddr < hi && x.vaddr + x.size > lo) {
				return true;
			}
		}
		return false;
	}

	static void Put(Kind kind, uint8_t op, int result, uint32_t handle, uint32_t flags, uint64_t vaddr, uint64_t size, uint64_t offset,
	                uint64_t point, uint64_t gen, uint64_t dur_ns) {
		if (!On()) {
			return;
		}
		const uint64_t i = s_next.fetch_add(1, std::memory_order_relaxed);
		Slot&          s = s_ring[i & s_mask];
		s.w[0].store(0, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		s.w[1].store(NowNs(), std::memory_order_relaxed);
		s.w[2].store(vaddr, std::memory_order_relaxed);
		s.w[3].store(size, std::memory_order_relaxed);
		s.w[4].store(offset, std::memory_order_relaxed);
		s.w[5].store(point, std::memory_order_relaxed);
		s.w[6].store(gen, std::memory_order_relaxed);
		s.w[7].store((dur_ns & ((1ull << 40u) - 1)) | (static_cast<uint64_t>(Tid() & 0xffffffu) << 40u), std::memory_order_relaxed);
		s.w[8].store(static_cast<uint64_t>(handle) | (static_cast<uint64_t>(flags) << 32u), std::memory_order_relaxed);
		s.w[9].store(static_cast<uint64_t>(kind) | (static_cast<uint64_t>(op) << 8u) | (static_cast<uint64_t>(t_tag) << 16u) |
		                 (static_cast<uint64_t>(handle != 0 ? HandleClass(handle) : (kind == kOp && (flags & kPagePrt) != 0 ? cPrt : cNone)) << 24u) |
		                 (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(result))) << 32u) |
		                 (static_cast<uint64_t>(t_txn & 0xffffu) << 48u),
		             std::memory_order_relaxed);
		s.w[0].store(i + 1, std::memory_order_release);
	}
	static bool Read(uint64_t i, Entry* e) {
		const Slot&    s = s_ring[i & s_mask];
		const uint64_t a = s.w[0].load(std::memory_order_acquire);
		if (a != i + 1) {
			return false;
		}
		uint64_t w[10];
		for (int k = 1; k < 10; k++) {
			w[k] = s.w[k].load(std::memory_order_relaxed);
		}
		std::atomic_thread_fence(std::memory_order_acquire);
		if (s.w[0].load(std::memory_order_relaxed) != a) {
			return false;
		}
		e->seq    = a;
		e->t_ns   = w[1];
		e->vaddr  = w[2];
		e->size   = w[3];
		e->offset = w[4];
		e->point  = w[5];
		e->gen    = w[6];
		e->dur_ns = w[7] & ((1ull << 40u) - 1);
		e->tid    = static_cast<uint32_t>(w[7] >> 40u);
		e->handle = static_cast<uint32_t>(w[8]);
		e->flags  = static_cast<uint32_t>(w[8] >> 32u);
		e->kind   = static_cast<Kind>(w[9] & 0xffu);
		e->op     = static_cast<uint8_t>(w[9] >> 8u);
		e->tag    = static_cast<Tag>((w[9] >> 16u) & 0xffu);
		e->cls    = static_cast<Class>((w[9] >> 24u) & 0xffu);
		e->result = static_cast<int16_t>(static_cast<uint16_t>(w[9] >> 32u));
		e->txn    = static_cast<uint32_t>(w[9] >> 48u);
		return true;
	}

	static inline std::once_flag        s_once;
	static inline std::atomic<int>      s_state {0}; // 0 not set up, 1 on, 2 off
	static inline Slot*                 s_ring = nullptr;
	static inline uint64_t              s_mask = 0;
	static inline std::atomic<uint64_t> s_next {0};
	static inline std::atomic<uint64_t> s_landed {0};
	static inline std::atomic<uint32_t> s_txn {1};
	static inline std::atomic<int>      s_dumps {0};
	static inline std::atomic<uint64_t> s_fault_addr {0};
	static inline std::atomic<uint32_t> s_fault_status {0};
	static inline std::atomic<uint8_t>  s_class[kClassMask + 1] {};
	static inline thread_local Tag      t_tag = tNone;
	static inline thread_local uint32_t t_txn = 0;
	static inline thread_local uint32_t t_tid = 0;
};

} // namespace Libs::Graphics::NativeGpu

#endif // EMULATOR_SRC_GRAPHICS_NATIVE_GPU_VAJOURNAL_H_
