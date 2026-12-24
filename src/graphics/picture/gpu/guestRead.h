// Reads of guest memory, for threads that may wait and for the one that must not.
//
// Guest memory is ordinary memory of this process, or a GPU buffer mapped through DRM. process_vm_readv reads the first kind only; Kyty's
// own mapping (GemBacking) shows both, but behind a lock whose holder may be waiting for GPU work that RECORD still owes: RECORD must never
// wait for it. So there are two reads: Read may wait, TryRead gives up.
// Every read is bounded: an address in [0x10000, 0x7fffffffffff], at most 64 KiB. An unmapped address is a failed read, not a fault; a
// failed read may have written a part of `dst`, so nothing in it counts.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Picture::Gpu {

// What the reads need from the rest of Kyty. A null member is passed over: with none set, this process's ordinary memory is read.
struct GuestBacking {
	enum class Try {
		Copied,    // all n bytes
		NotNow,    // the lock is taken, and nothing is known of the address: worth another attempt
		NoBacking, // no mapping of Kyty's holds the whole range: another attempt cannot help
	};
	bool (*copy)(uint64_t va, void* dst, size_t n)    = nullptr; // all n bytes or false; may wait for the lock
	Try (*try_copy)(uint64_t va, void* dst, size_t n) = nullptr; // never waits
	// Whether `code` is a copy Kyty patched, and then the CodeHash64 of the shader it was made from (0: that one could not be read).
	bool (*patched_hash)(uint64_t code, uint64_t* hash) = nullptr;
	// Whether TryRead may use /proc/self/mem, which needs no lock but is slow. Asked only when the faster ways have failed.
	bool (*proc_mem_when_busy)() = nullptr;
};
void SetGuestBacking(const GuestBacking& backing); // before the first read; not synchronised with reads

// May wait for the lock: the game's threads and threads of our own, never RECORD.
bool Read(uint64_t va, void* dst, size_t n);
template <class T>
T At(uint64_t va) { // zero when not all of it can be read: half a pointer would be an address
	T v {};
	return Read(va, &v, sizeof(v)) ? v : T {};
}

// RECORD's read: n, or 0 when the bytes cannot be had now. Spends at most about 1.5 ms on a taken lock. The scopes below change it for
// the calling thread; they nest, and reach reads made by functions called inside them.
size_t TryRead(uint64_t va, void* dst, size_t n);

// A thread of our own whose TryRead may wait like Read.
class BlockingReads {
public:
	BlockingReads();
	~BlockingReads();
	BlockingReads(const BlockingReads&)            = delete;
	BlockingReads& operator=(const BlockingReads&) = delete;

private:
	bool prev_;
};

// No second attempt on a taken lock: for a caller that tries several sizes, each of which would cost the 1.5 ms.
class SingleAttempt {
public:
	SingleAttempt();
	~SingleAttempt();
	SingleAttempt(const SingleAttempt&)            = delete;
	SingleAttempt& operator=(const SingleAttempt&) = delete;

private:
	bool prev_;
};

// Blocks read ahead: a TryRead that lies whole within one is served from it, so a pass with many descriptors takes the lock once or
// twice, not once for each. Only the innermost scope is looked at.
class Prefetch {
public:
	struct Block {
		uint64_t va = 0;
		uint32_t n  = 0;
		uint8_t  data[1024]; // (not cleared: a scope is opened at every captured pass)
	};
	Prefetch();
	~Prefetch();
	Prefetch(const Prefetch&)            = delete;
	Prefetch& operator=(const Prefetch&) = delete;
	bool      Add(uint64_t va, uint32_t n); // false: nothing or more than a block asked for, all three blocks used, or not readable now

private:
	friend size_t                TryRead(uint64_t va, void* dst, size_t n);
	[[nodiscard]] const uint8_t* Find(uint64_t va, size_t n) const;

	Block           blocks_[3];
	unsigned        count_ = 0;
	const Prefetch* prev_;
};

// Where a shader finds a value: from the pair of user data registers [ud, ud + 1], a pointer, through a pointer load at each offset but the
// last; the value is at the last offset. The paths of a title come from its profile.
struct Path {
	uint32_t              ud = 0;
	std::vector<uint32_t> offs;
	bool                  inline_ud = false; // the value is in the registers from `ud` on; `offs` is not used
	[[nodiscard]] bool    Valid() const { return inline_ud || !offs.empty(); }
};
// `ud`: the 32 user data registers of a pass; `have`: a bit for each whose value is known. Reads are TryRead's.
bool ResolvePath(const uint32_t* ud, uint32_t have, const Path& path, uint64_t* out); // the value's address; false for an inline path
bool ReadPath(const uint32_t* ud, uint32_t have, const Path& path, void* dst, size_t n, uint64_t* where = nullptr); // *where: 0 when inline

// What a shader is recognised by: FNV-1a 64 over its first 64 dwords. 0: they cannot be read now.
uint64_t CodeHash64(uint64_t code);
// Whether that 0 is for good: a copy Kyty patched whose original could not be read. No profile knows such a shader.
bool NeverHashed(uint64_t code);

} // namespace Picture::Gpu
