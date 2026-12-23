// The dispatches of the graphics ring, kept so that a flip can ask which of them stored into its buffer.
//
// A draw says in the ring's registers where it writes. A dispatch does not: its shader stores through a descriptor in a table, and a frame has
// thousands. So a dispatch only leaves its shader and its user data here, and nothing is read until a flip needs it: when nothing seen has
// written the flip's buffer since the newest upscale call, Writer goes back from the flip to the pass that stored into it. Most games draw their
// last picture, and there nothing is ever read. The tables are still there: the GPU has not run these commands yet.
//
// One thread (RECORD), but for Count.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "graphics/picture/ledger/frameLedger.h"
#include "graphics/picture/ledger/shaderStores.h"

namespace Picture {

struct StoringPass {
	uint64_t                 shader = 0;
	std::array<uint32_t, 16> ud {}; // COMPUTE_USER_DATA_0 to 15
};

class PassTrail {
public:
	struct Outside {
		size_t (*read)(uint64_t va, void* dst, size_t n)  = nullptr; // guest memory, n or 0; must not wait
		bool (*stores)(uint64_t shader, ShaderStores* out) = nullptr; // false: its code cannot be read now
	};
	static constexpr size_t   kPasses = 8192;  // kept: more than two frames of the largest game seen (2,300 a frame)
	static constexpr size_t   kShaders = 16384;
	static constexpr uint32_t kBack   = 2048;  // looked at for one flip
	static constexpr uint32_t kDecodes = 4;    // new shaders for one flip: a first look at one takes some 0.1 ms
	static constexpr uint32_t kReads  = 4096;  // for one flip

	void ReadsWith(const Outside& outside) { m_outside = outside; } // without it Writer has no answer

	void Add(const StoringPass& pass, FrameId frame); // behind those added before; frame: of the newest upscale call
	void Commit() { m_kept = m_head; }
	void Abandon() { m_head = m_kept, m_from = std::min(m_from, m_head); }
	void Clear() { m_from = m_head; } // those added before are not looked at any more, also when the part is taken back
	[[nodiscard]] uint64_t Head() const { return m_head; } // a place in the trail: of the next pass

	// The frame of the last pass that stored into [base, base + bytes), of those added since the place `since` and after frame `than`.
	std::optional<FrameId> Writer(uint64_t base, uint64_t bytes, uint64_t since, FrameId than);

	struct Counts {
		uint64_t asked = 0, found = 0; // flips
		uint64_t looked = 0, read = 0; // passes; reads
		uint64_t unread = 0;           // descriptors, or code, that could not be read
		uint64_t unknown = 0;          // passes with a store whose descriptor the code does not show
		uint64_t cut     = 0;          // flips whose look ended at a bound: the next one gets further
	};
	[[nodiscard]] Counts Count() const;

private:
	struct Kept {
		StoringPass pass;
		FrameId     frame {};
	};
	enum Counter : size_t { Asked, Found, Looked, ReadCount, Unread, Unknown, Cut, kCounters };
	void Add(Counter c, uint64_t n = 1) { m_counts[c].store(m_counts[c].load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }

	const ShaderStores* StoresOfPass(uint64_t shader, uint32_t* decodes, bool* wait);
	bool                Into(const StoringPass& pass, const DescriptorPath& path, uint64_t base, uint64_t bytes, uint32_t* reads);

	Outside                                    m_outside;
	std::vector<Kept>                          m_passes; // kPasses once used; the pass at place p is at p % kPasses
	uint64_t                                   m_head = 0, m_kept = 0, m_from = 0;
	std::unordered_map<uint64_t, ShaderStores> m_shaders; // by address
	uint32_t                                   m_created = 0; // of the shaders the game has made, those that m_shaders has heard of (gpu/codeCreated.h)
	std::array<std::atomic<uint64_t>, kCounters> m_counts {};
};

} // namespace Picture
