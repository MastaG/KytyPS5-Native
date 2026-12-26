#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GPUMAPPINGINDEX_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GPUMAPPINGINDEX_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>

namespace Libs::Graphics::NativeGpu {

// Address/protection metadata only. Never hold this lock across a GPU operation, a fence wait,
// or acquisition of the backing lock. Mapping writers are serialized by GemBacking's lock;
// command preparation can keep querying unrelated ranges while a writer waits for the GPU.
// Invalidate before replacing/freeing a mapping, and publish additions after mapping sync.
class GpuMappingIndex {
public:
	enum class Kind { Direct, External };
	struct Range {
		uint64_t begin;
		uint64_t end;
		bool     writable;
        uint64_t wait_point = 0;
		// (superkeka's 6068915c8) Direct only: where `begin` lies in the backing (GemBacking's view offset), so a
		// reader can find the alias bytes without GemBacking's lock (LookupDirect).
		uint64_t backing = 0;
	};
	struct Answer {
		uint64_t begin    = 0;
		uint64_t end      = 0;
		bool     backed   = false;
		bool     mapped   = false;
		bool     writable = false;
        bool ready = false; // no outstanding tracked fence; independent of permissions
        uint64_t wait_point = 0;
		uint64_t backing    = 0; // LookupDirect: the backing offset of `begin`
	};

	void Replace(Kind kind, Range range) {
		if (range.begin >= range.end) {
			return;
		}
		std::lock_guard lock(m_mutex);
		auto&           ranges = kind == Kind::Direct ? m_direct : m_external;
		EraseUnlocked(ranges, range.begin, range.end);
		ranges.emplace(range.begin, range);
		m_generation.fetch_add(1, std::memory_order_release);
	}

	void Erase(Kind kind, uint64_t begin, uint64_t end) {
		if (begin >= end) {
			return;
		}
		std::lock_guard lock(m_mutex);
		(void)EraseUnlocked(kind == Kind::Direct ? m_direct : m_external, begin, end);
		// Also when nothing of it was here: GemBacking's views change with this call too, and one that was never published (its bind failed,
		// or its page-table update is still waited for) may be kept by a reader that goes by this number.
		m_generation.fetch_add(1, std::memory_order_release);
	}

	// Each thread keeps the last ranges it was given, for as long as no mapping changes: a title maps a few times a second and
	// asks thousands of times a frame, mostly for the same few ranges, and the tree's nodes are in no cache by then.
	[[nodiscard]] Answer Lookup(uint64_t address) const {
		const int keep = s_keep.load(std::memory_order_relaxed);
		if (keep != 0) {
			if (const Recent::Entry* e = Kept(address)) {
				return keep == 2 ? Checked(address, *e) : Say(e->range, e->direct);
			}
		}
		std::lock_guard lock(m_mutex);
		if (const auto* r = Find(m_direct, address)) {
			if (keep != 0) {
				Keep(*r, true);
			}
			return Say(*r, true);
		}
		if (const auto* r = Find(m_external, address)) {
			if (keep != 0 && !Overlaps(m_direct, r->begin, r->end)) { // (a direct range in it would answer for its own addresses)
				Keep(*r, false);
			}
			return Say(*r, false);
		}
		return {};
	}

	// A view of the backing holding `address` (Kind::Direct only), with the backing offset of its start: `backed` false
	// when none is published. The answer is the index's at this moment; the caller reads the alias after the lock is
	// dropped, as GemBacking::GuestViewRange's callers always did.
	[[nodiscard]] Answer LookupDirect(uint64_t address) const {
		std::lock_guard lock(m_mutex);
		if (const auto* r = Find(m_direct, address)) {
			Answer a;
			a.begin   = r->begin;
			a.end     = r->end;
			a.backed  = true;
			a.mapped  = true;
			a.writable = r->writable;
			a.backing = r->backing;
			return a;
		}
		return {};
	}

	// KYTY_NATIVE_GPU_KEEP_RANGES (live; the owner sets it): 0: every question goes to the tree. 1: the kept answers. 2: each kept answer is
	// compared with the tree's, which is given; a difference is counted and logged.
	static void SetKeep(int mode) { s_keep.store(mode, std::memory_order_relaxed); }
	static int  KeepMode() { return s_keep.load(std::memory_order_relaxed); }
	// A kept answer that was compared (KeepMode 2), here or by a reader that keeps views of its own.
	static void NoteCheck(const char* what, bool same, uint64_t address) {
		static std::atomic<uint64_t> checks {0}, wrong {0};
		const uint64_t               n   = checks.fetch_add(1, std::memory_order_relaxed) + 1;
		const uint64_t               bad = same ? wrong.load(std::memory_order_relaxed) : wrong.fetch_add(1, std::memory_order_relaxed) + 1;
		if ((!same && bad <= 32) || n % 1000000 == 0) {
			std::fprintf(stderr, "native gpu: kept ranges: %llu compared, %llu wrong%s%s 0x%llx\n", static_cast<unsigned long long>(n),
			             static_cast<unsigned long long>(bad), same ? "; last" : ": ", same ? "" : what, static_cast<unsigned long long>(address));
		}
	}

	[[nodiscard]] uint64_t Generation() const {
		return m_generation.load(std::memory_order_acquire);
	}

    void Confirm(uint64_t point) {
        auto old=m_completed.load(std::memory_order_acquire);
        while(old<point && !m_completed.compare_exchange_weak(old,point,std::memory_order_acq_rel)) {}
    }

private:
    bool Ready(uint64_t point) const { return point<=m_completed.load(std::memory_order_acquire); }
	Answer Say(const Range& r, bool direct) const {
		// Match GemBacking: a CPU view counts as mapped, but becomes GPU-writable only at BindView.
		return {r.begin, r.end, direct, true, r.writable, (r.writable || !direct) && Ready(r.wait_point), r.wait_point};
	}

	// A thread's last ranges, of one index at one generation. The index has a number of its own: another one may come to lie at
	// the same address.
	struct Recent {
		struct Entry {
			Range range {};
			bool  direct = false;
		};
		uint64_t             index      = 0;
		uint64_t             generation = 0;
		uint32_t             next       = 0;
		std::array<Entry, 8> entries {}; // an empty range holds no address
	};
	static Recent& Mine() {
		static thread_local constinit Recent recent;
		return recent;
	}
	static uint64_t Number() {
		static std::atomic<uint64_t> last {0};
		return last.fetch_add(1, std::memory_order_relaxed) + 1;
	}
	// The generation moves after a change, under the lock. So an entry found at the generation it was kept at is what the tree would have
	// said a moment ago, before the change that is under way; once Replace or Erase is back, no thread finds it.
	const Recent::Entry* Kept(uint64_t address) const {
		const Recent& t = Mine();
		if (t.index != m_number || t.generation != Generation()) {
			return nullptr;
		}
		for (const auto& e: t.entries) {
			if (address >= e.range.begin && address < e.range.end) {
				return &e;
			}
		}
		return nullptr;
	}
	Answer Checked(uint64_t address, const Recent::Entry& e) const {
		const uint64_t  kept_at = Mine().generation;
		std::lock_guard lock(m_mutex);
		const auto*     direct = Find(m_direct, address);
		const auto*     r      = direct != nullptr ? direct : Find(m_external, address);
		if (m_generation.load(std::memory_order_relaxed) == kept_at) { // (else a change came in between: the kept answer was right when it was taken)
			const bool same = r != nullptr && (direct != nullptr) == e.direct && r->begin == e.range.begin && r->end == e.range.end &&
			                  r->writable == e.range.writable && r->wait_point == e.range.wait_point && r->backing == e.range.backing;
			NoteCheck("mapping", same, address);
		}
		return r != nullptr ? Say(*r, direct != nullptr) : Answer {};
	}
	// Under the lock, so the generation is the one of the tree the range was found in.
	void Keep(const Range& r, bool direct) const {
		Recent&        t = Mine();
		const uint64_t g = m_generation.load(std::memory_order_relaxed);
		if (t.index != m_number || t.generation != g) {
			t            = {};
			t.index      = m_number;
			t.generation = g;
		}
		t.entries[t.next] = {r, direct};
		t.next            = (t.next + 1) % t.entries.size();
	}
	using Ranges = std::map<uint64_t, Range>;
	static const Range* Find(const Ranges& ranges, uint64_t address) {
		auto it = ranges.upper_bound(address);
		if (it == ranges.begin()) {
			return nullptr;
		}
		--it;
		return address < it->second.end ? &it->second : nullptr;
	}

	static bool Overlaps(const Ranges& ranges, uint64_t begin, uint64_t end) {
		const auto it = ranges.lower_bound(end); // the first one behind it
		return it != ranges.begin() && std::prev(it)->second.end > begin;
	}

	static bool EraseUnlocked(Ranges& ranges, uint64_t begin, uint64_t end) {
		auto it = ranges.upper_bound(begin);
		if (it != ranges.begin()) {
			--it;
		}
		bool changed = false;
		while (it != ranges.end() && it->first < end) {
			const Range old = it->second;
			if (old.end <= begin) {
				++it;
				continue;
			}
			it      = ranges.erase(it);
			changed = true;
			if (old.begin < begin) {
				ranges.emplace(old.begin, Range {old.begin, begin, old.writable,old.wait_point, old.backing});
			}
			if (old.end > end) {
				ranges.emplace(end, Range {end, old.end, old.writable,old.wait_point, old.backing + (end - old.begin)});
			}
		}
		return changed;
	}

	static inline constinit std::atomic<int> s_keep {0};

	mutable std::mutex    m_mutex;
	Ranges                m_direct;
	Ranges                m_external;
	std::atomic<uint64_t> m_generation {0};
	const uint64_t        m_number = Number();
    std::atomic<uint64_t> m_completed{0};
};

} // namespace Libs::Graphics::NativeGpu

#endif
