// Reads of guest memory for the picture path, bounded in place, size and time, with a rule per thread for who may wait.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Picture::Gpu {

// What the reads need from the rest of Kyty. A null member is passed over: with none set, this process's own memory is read.
struct GuestBacking {
	enum class Try { Copied, NotNow, None };
	bool (*copy)(uint64_t va, void* dst, size_t n)    = nullptr;
	Try (*try_copy)(uint64_t va, void* dst, size_t n) = nullptr;
	bool (*patched_hash)(uint64_t code, uint64_t* hash) = nullptr;
	bool (*proc_mem_when_busy)()                        = nullptr;
};
void SetGuestBacking(const GuestBacking& backing);

extern thread_local bool t_blocking_reads; // a thread that may wait for GemBacking's lock (never the translator)
extern thread_local bool t_no_retry;       // one attempt only (the calibration snapshot's size-halving reads on the translator)

bool Read(uint64_t va, void* dst, size_t n);
template <class T>
T At(uint64_t va) {
	T v {};
	Read(va, &v, sizeof(v));
	return v;
}

// A capture's prefetched guest blocks (TaaCapture / TakeComposite on the translator thread): every TryRead inside one
// is served from it, so a capture takes GemBacking's lock once or twice instead of once per descriptor.
struct ReadBlock {
	uint64_t va = 0;
	uint32_t n  = 0;
	uint8_t  data[1024];
};
struct ReadCache {
	ReadBlock b[3];
	unsigned  count = 0;
};
struct ReadCacheScope {
	ReadCache  c;
	ReadCache* prev = nullptr;
	ReadCacheScope();
	~ReadCacheScope();
	ReadCacheScope(const ReadCacheScope&)            = delete;
	ReadCacheScope& operator=(const ReadCacheScope&) = delete;
	bool            Add(uint64_t va, uint32_t n);
};
size_t TryRead(uint64_t va, void* dst, size_t n);

struct Path {
	uint32_t              ud = 0;
	std::vector<uint32_t> offs;
	bool                  inline_ud = false; // [ud] alone: the descriptor is held in the user data registers themselves
	[[nodiscard]] bool    Valid() const { return inline_ud || !offs.empty(); }
};
bool ResolvePath(const uint32_t* ud, uint32_t have, const Path& path, uint64_t* out);
bool ReadPath(const uint32_t* ud, uint32_t have, const Path& path, void* dst, size_t n, uint64_t* where = nullptr);

uint64_t CodeHash64(uint64_t code);

} // namespace Picture::Gpu
