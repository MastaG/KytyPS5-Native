#ifndef EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GPUMAPPINGINDEX_H_
#define EMULATOR_SRC_GRAPHICS_NATIVE_GPU_GPUMAPPINGINDEX_H_

#include <atomic>
#include <cstdint>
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
		if (EraseUnlocked(kind == Kind::Direct ? m_direct : m_external, begin, end)) {
			m_generation.fetch_add(1, std::memory_order_release);
		}
	}

	[[nodiscard]] Answer Lookup(uint64_t address) const {
		std::lock_guard lock(m_mutex);
		if (const auto* r = Find(m_direct, address)) {
			// Match GemBacking: a CPU view counts as mapped, but becomes GPU-writable only at
			// BindView.
			return {r->begin, r->end, true, true, r->writable, r->writable && Ready(r->wait_point), r->wait_point};
		}
		if (const auto* r = Find(m_external, address)) {
			return {r->begin, r->end, false, true, r->writable, Ready(r->wait_point), r->wait_point};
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

	[[nodiscard]] uint64_t Generation() const {
		return m_generation.load(std::memory_order_acquire);
	}

    void Confirm(uint64_t point) {
        auto old=m_completed.load(std::memory_order_acquire);
        while(old<point && !m_completed.compare_exchange_weak(old,point,std::memory_order_acq_rel)) {}
    }

private:
    bool Ready(uint64_t point) const { return point<=m_completed.load(std::memory_order_acquire); }
	using Ranges = std::map<uint64_t, Range>;
	static const Range* Find(const Ranges& ranges, uint64_t address) {
		auto it = ranges.upper_bound(address);
		if (it == ranges.begin()) {
			return nullptr;
		}
		--it;
		return address < it->second.end ? &it->second : nullptr;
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

	mutable std::mutex    m_mutex;
	Ranges                m_direct;
	Ranges                m_external;
	std::atomic<uint64_t> m_generation {0};
    std::atomic<uint64_t> m_completed{0};
};

} // namespace Libs::Graphics::NativeGpu

#endif
