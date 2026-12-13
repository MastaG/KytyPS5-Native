#ifndef EMULATOR_SRC_COMMON_DIRECTREAD_H_
#define EMULATOR_SRC_COMMON_DIRECTREAD_H_

#include <atomic>
#include <cstdint>

// File reads without the page cache (O_DIRECT), for the APR engine (KYTY_APR_DIRECT, libs/libAmpr.cpp). Linux only;
// elsewhere Open refuses every file, so the caller reads buffered.
//
// O_DIRECT wants the file offset, the length and the memory of every piece aligned (to the file system's block, or to
// what statx reports as STATX_DIOALIGN). A read that is not aligned is done as the aligned span around it:
// - Mode::Bounce: the whole span lands in an aligned buffer of the calling thread and is copied out.
// - Mode::Destination: one preadv puts the first and last partial blocks in the thread's buffer and every whole block
//   in between straight into the destination (no copy); only the partial blocks are copied. That needs the destination
//   as aligned as the file offset (destination and offset equal modulo the memory alignment), at least
//   kMinDestination bytes of whole blocks and a read that ends inside the file; one that does not qualify goes the
//   Bounce way. So does one whose
//   destination the kernel cannot pin (EFAULT: a device mapping such as a GPU buffer, or a write-protected page);
//   after a few of those in a row the thread skips the attempt for a while.
//
// The kernel writes a Destination read into the pages it pinned when the read started, not through the page tables:
// a write protection put on the destination afterwards does not stop or see it, and a mapping replaced afterwards
// does not get it. Gate lets the owner of the destination keep such changes away for the time of the syscall.
namespace Common::DirectRead {

struct Align {
	uint32_t mem    = 0; // of the memory
	uint32_t offset = 0; // of the file offset and the length; 0: no direct reads for this file
	// The file's size when it was asked. A Destination read stays below it: at the end of a file the kernel fills the
	// rest of the last block's memory with zeros, which in the destination would be bytes the read did not return
	// (a buffered read leaves them alone). Reads reaching past it go the Bounce way.
	uint64_t file_size = 0;
};

enum class Mode { Bounce, Destination };

// Held around the preadv of a Destination read (never around a copy into the destination). `enter` false: not now,
// the read goes the Bounce way.
struct Gate {
	bool (*enter)(void* ctx) = nullptr;
	void (*leave)(void* ctx) = nullptr;
	void* ctx                = nullptr;
};

struct Stats {
	std::atomic<uint64_t> destination_bytes {0}; // read straight into the destination
	std::atomic<uint64_t> bounce_bytes {0};      // copied out of the thread's buffer
	std::atomic<uint64_t> unpinnable {0};        // Destination reads the kernel refused with EFAULT
	std::atomic<uint64_t> gated {0};             // Destination reads the gate turned down
	std::atomic<uint64_t> misaligned {0};        // Destination reads whose destination or size did not qualify
	std::atomic<uint64_t> fallbacks {0};         // Read calls that returned false
};
Stats& Counters();

constexpr uint64_t kMinDestination = 32u * 1024u;

// Opens `path` for direct reads: the descriptor (the caller closes it) and its alignment, or -1 when the file or its
// file system does not take O_DIRECT.
int Open(const char* path, Align* align);

// The alignment direct reads of `fd` need (offset 0: none are possible).
Align QueryAlign(int fd);

// Reads [offset + *bytes_read, offset + size) of `fd` (from Open) to dst + *bytes_read and advances *bytes_read.
// True: all of it, or up to the end of the file. False: a direct read failed (the file system refused it, an I/O
// error); *bytes_read bytes are valid and the caller reads the rest buffered.
bool Read(int fd, Align align, uint64_t offset, uint8_t* dst, uint64_t size, Mode mode, const Gate* gate, uint64_t* bytes_read);

} // namespace Common::DirectRead

#endif // EMULATOR_SRC_COMMON_DIRECTREAD_H_
