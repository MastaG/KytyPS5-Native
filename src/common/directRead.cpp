#include "common/directRead.h"

#if defined(__linux__)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

namespace Common::DirectRead {

namespace {

constexpr uint64_t kSpan           = 4ull << 20u;  // the thread's buffer, and the most one Bounce pread reads
constexpr uint64_t kMaxDestination = 64ull << 20u; // the most one preadv reads into the destination
constexpr uint32_t kMaxAlign       = 64u * 1024u;

bool PowerOfTwo(uint64_t v) {
	return v != 0 && (v & (v - 1u)) == 0;
}

struct Buffer {
	uint8_t* p = nullptr;
	~Buffer() { std::free(p); }
};

uint8_t* ThreadBuffer() {
	static thread_local Buffer buffer;
	if (buffer.p == nullptr) {
		// kMaxAlign covers every alignment QueryAlign returns.
		buffer.p = static_cast<uint8_t*>(std::aligned_alloc(kMaxAlign, kSpan));
	}
	return buffer.p;
}

// Destination reads the kernel could not pin, per thread: after kStrikes in a row the thread goes the Bounce way for
// `skip` reads (64, doubling to 4096 while the retries fail too), then tries again.
struct Backoff {
	uint32_t strikes = 0;
	uint32_t skip    = 0;
	uint32_t next    = 64;
};
constexpr uint32_t kStrikes = 4;

} // namespace

Stats& Counters() {
	static Stats stats;
	return stats;
}

Align QueryAlign(int fd) {
	Align       align;
	struct stat st {};
	if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		return align;
	}
	align.file_size = static_cast<uint64_t>(st.st_size);
#if defined(STATX_DIOALIGN)
	struct statx sx {};
	if (::statx(fd, "", AT_EMPTY_PATH, STATX_DIOALIGN, &sx) == 0 && (sx.stx_mask & STATX_DIOALIGN) != 0) {
		// The file system says what it needs; 0 is its "no direct I/O on this file".
		if (PowerOfTwo(sx.stx_dio_offset_align) && PowerOfTwo(sx.stx_dio_mem_align) && sx.stx_dio_offset_align <= kMaxAlign &&
		    sx.stx_dio_mem_align <= kMaxAlign) {
			align.offset = sx.stx_dio_offset_align;
			align.mem    = sx.stx_dio_mem_align;
		}
		return align;
	}
#endif
	// A file system that does not report it (btrfs): its block size, for the memory too (btrfs reads buffered behind
	// the caller's back when either is not a multiple of its sector size).
	const auto block = static_cast<uint64_t>(st.st_blksize);
	align.offset     = PowerOfTwo(block) && block >= 512 && block <= kMaxAlign ? static_cast<uint32_t>(block) : 4096u;
	align.mem        = align.offset;
	return align;
}

int Open(const char* path, Align* align) {
	const int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_DIRECT);
	if (fd < 0) {
		return -1;
	}
	*align = QueryAlign(fd);
	if (align->offset == 0) {
		::close(fd);
		return -1;
	}
	return fd;
}

bool Read(int fd, Align align, uint64_t offset, uint8_t* dst, uint64_t size, Mode mode, const Gate* gate, uint64_t* bytes_read) {
	static thread_local Backoff backoff;
	Stats&                      stats = Counters();
	const uint64_t              a     = align.offset;
	const uint64_t              m     = align.mem;
	uint8_t* const              buf   = ThreadBuffer();
	if (buf == nullptr || !PowerOfTwo(a) || !PowerOfTwo(m) || a > kMaxAlign || m > kMaxAlign) {
		stats.fallbacks.fetch_add(1, std::memory_order_relaxed);
		return false;
	}
	bool to_destination = mode == Mode::Destination;
	if (to_destination && backoff.skip != 0) {
		backoff.skip--;
		to_destination = false;
	}
	while (*bytes_read < size) {
		const uint64_t pos  = offset + *bytes_read;
		const uint64_t left = size - *bytes_read;
		uint8_t* const d    = dst + *bytes_read;
		const uint64_t from = pos & ~(a - 1u);
		const uint64_t head = pos - from;

		if (to_destination) {
			// [from, mid) is the partial first block (none when pos is aligned), [mid, mid + mid_len) whole blocks,
			// then the partial last block when the read ends inside the block after them.
			const uint64_t end     = pos + left;
			const uint64_t mid     = head != 0 ? from + a : from;
			const uint64_t mid_end = end & ~(a - 1u);
			uint8_t* const mid_dst = d + (mid - pos);
			if (mid_end <= mid || mid_end - mid < kMinDestination || (reinterpret_cast<uintptr_t>(mid_dst) & (m - 1u)) != 0 ||
			    end > align.file_size) {
				stats.misaligned.fetch_add(1, std::memory_order_relaxed);
				to_destination = false;
				continue;
			}
			const uint64_t mid_len  = std::min(mid_end - mid, kMaxDestination);
			const uint64_t tail_len = mid + mid_len == mid_end ? end - mid_end : 0; // bytes wanted of the last block
			struct iovec   iov[3];
			int            n_iov = 0;
			if (head != 0) {
				iov[n_iov++] = {buf, static_cast<size_t>(a)};
			}
			iov[n_iov++] = {mid_dst, static_cast<size_t>(mid_len)};
			if (tail_len != 0) {
				iov[n_iov++] = {buf + a, static_cast<size_t>(a)};
			}
			if (gate != nullptr && gate->enter != nullptr && !gate->enter(gate->ctx)) {
				stats.gated.fetch_add(1, std::memory_order_relaxed);
				to_destination = false;
				continue;
			}
			ssize_t n = 0;
			int     e = 0;
			do {
				n = ::preadv(fd, iov, n_iov, static_cast<off_t>(from));
				e = errno;
			} while (n < 0 && e == EINTR);
			if (gate != nullptr && gate->leave != nullptr) {
				gate->leave(gate->ctx);
			}
			if (n < 0 && e == EFAULT) {
				// The destination cannot be pinned. Whatever the kernel wrote before it found out is rewritten below.
				stats.unpinnable.fetch_add(1, std::memory_order_relaxed);
				if (++backoff.strikes >= kStrikes) {
					backoff.strikes = 0;
					backoff.skip    = backoff.next;
					backoff.next    = std::min<uint32_t>(backoff.next * 2u, 4096u);
				}
				to_destination = false;
				continue;
			}
			if (n < 0) {
				stats.fallbacks.fetch_add(1, std::memory_order_relaxed);
				return false;
			}
			backoff.strikes = 0;
			backoff.next    = 64;
			const auto     got       = static_cast<uint64_t>(n);
			const uint64_t head_span = mid - from; // 0 or a
			if (got <= head) {
				return true; // end of file
			}
			if (head != 0) {
				const uint64_t take = std::min(got, head_span) - head;
				std::memcpy(d, buf + head, static_cast<size_t>(take));
				*bytes_read += take;
				stats.bounce_bytes.fetch_add(take, std::memory_order_relaxed);
			}
			if (got > head_span) {
				const uint64_t take = std::min(got - head_span, mid_len);
				*bytes_read += take;
				stats.destination_bytes.fetch_add(take, std::memory_order_relaxed);
			}
			if (got > head_span + mid_len && tail_len != 0) {
				const uint64_t take = std::min(got - head_span - mid_len, tail_len);
				std::memcpy(mid_dst + mid_len, buf + a, static_cast<size_t>(take));
				*bytes_read += take;
				stats.bounce_bytes.fetch_add(take, std::memory_order_relaxed);
			}
			// A short read: the next round finds the end of the file (or reads on).
			continue;
		}

		const uint64_t want = std::min<uint64_t>(kSpan, (head + left + a - 1u) & ~(a - 1u));
		const ssize_t  n    = ::pread(fd, buf, static_cast<size_t>(want), static_cast<off_t>(from));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0) {
			stats.fallbacks.fetch_add(1, std::memory_order_relaxed);
			return false;
		}
		if (static_cast<uint64_t>(n) <= head) {
			return true; // end of file
		}
		const uint64_t take = std::min<uint64_t>(static_cast<uint64_t>(n) - head, left);
		std::memcpy(d, buf + head, static_cast<size_t>(take));
		*bytes_read += take;
		stats.bounce_bytes.fetch_add(take, std::memory_order_relaxed);
		to_destination = mode == Mode::Destination && backoff.skip == 0; // the rest of a read past kSpan may qualify
	}
	return true;
}

} // namespace Common::DirectRead

#else

namespace Common::DirectRead {

Stats& Counters() {
	static Stats stats;
	return stats;
}

Align QueryAlign(int /*fd*/) {
	return {};
}

int Open(const char* /*path*/, Align* /*align*/) {
	return -1;
}

bool Read(int /*fd*/, Align /*align*/, uint64_t /*offset*/, uint8_t* /*dst*/, uint64_t /*size*/, Mode /*mode*/, const Gate* /*gate*/,
          uint64_t* /*bytes_read*/) {
	return false;
}

} // namespace Common::DirectRead

#endif
