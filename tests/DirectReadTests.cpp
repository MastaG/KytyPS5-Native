// Common::DirectRead (KYTY_APR_DIRECT): direct reads against buffered reads, byte for byte.
//   direct_read_tests [--must-be-direct] [dir]   the tests; files are made in `dir` (default: the current directory)
//                                           and in /dev/shm; --must-be-direct fails when `dir` refuses O_DIRECT
//   direct_read_tests --bench file [MiB]    8 threads read random 64-256 KiB tiles of `file` (made with `MiB` MiB of
//                                           random bytes when it does not exist; default 4096): buffered, mode 1, mode 2
#include "common/directRead.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

namespace {

namespace DR = Common::DirectRead;

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "DirectReadTests: failed: %s\n", message);
		std::abort();
	}
}

std::vector<uint8_t> RandomBytes(uint64_t size, uint64_t seed) {
	std::vector<uint8_t> data(size);
	std::mt19937_64      rng(seed);
	uint64_t             i = 0;
	for (; i + 8 <= size; i += 8) {
		const uint64_t v = rng();
		std::memcpy(data.data() + i, &v, 8);
	}
	for (; i < size; i++) {
		data[i] = static_cast<uint8_t>(rng());
	}
	// DIRECT_READ_TESTS_COMPRESSIBLE=1: bytes a compressing file system (btrfs compress=...) does compress, to test
	// its compressed extents (it reads those through the page cache, whatever the descriptor says).
	static const bool compressible = [] {
		const char* v = std::getenv("DIRECT_READ_TESTS_COMPRESSIBLE");
		return v != nullptr && v[0] == '1';
	}();
	if (compressible) {
		for (auto& b: data) {
			b &= 0x03u;
		}
	}
	return data;
}

void WriteFile(const std::string& path, const uint8_t* data, uint64_t size) {
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	Check(fd >= 0, "create the test file");
	uint64_t done = 0;
	while (done < size) {
		const ssize_t n = ::write(fd, data + done, static_cast<size_t>(std::min<uint64_t>(size - done, 64u << 20u)));
		Check(n > 0, "write the test file");
		done += static_cast<uint64_t>(n);
	}
	Check(::fsync(fd) == 0, "fsync the test file");
	::close(fd);
}

uint64_t PreadAll(int fd, uint8_t* dst, uint64_t size, uint64_t offset) {
	uint64_t done = 0;
	while (done < size) {
		const ssize_t n = ::pread(fd, dst + done, static_cast<size_t>(size - done), static_cast<off_t>(offset + done));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		done += static_cast<uint64_t>(n);
	}
	return done;
}

// What libAmpr does with a file: the direct read, then the rest buffered when it fails.
uint64_t ReadLikeApr(int direct, DR::Align align, int buffered, uint64_t offset, uint8_t* dst, uint64_t size, DR::Mode mode,
                     const DR::Gate* gate = nullptr) {
	uint64_t done = 0;
	if (direct >= 0 && DR::Read(direct, align, offset, dst, size, mode, gate, &done)) {
		return done;
	}
	return done + PreadAll(buffered, dst + done, size - done, offset + done);
}

struct Mapping {
	uint8_t* p    = nullptr;
	uint64_t size = 0;
	explicit Mapping(uint64_t n): size(n) {
		void* m = ::mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		Check(m != MAP_FAILED, "mmap");
		p = static_cast<uint8_t*>(m);
	}
	~Mapping() { ::munmap(p, size); }
};

constexpr uint64_t kGuard   = 4096; // bytes around a destination that a read must not touch
constexpr uint8_t  kPattern = 0xA5;

// One read at (offset, size) into a destination `dst_skew` bytes past a page boundary, both modes, against `data`.
void CompareOne(int direct, DR::Align align, int buffered, const std::vector<uint8_t>& data, uint64_t offset, uint64_t size,
                uint64_t dst_skew, Mapping* area, const DR::Gate* gate = nullptr) {
	Check(kGuard + dst_skew + size + kGuard <= area->size, "the test's destination area is too small");
	const uint64_t expect = offset >= data.size() ? 0 : std::min<uint64_t>(size, data.size() - offset);
	for (const DR::Mode mode: {DR::Mode::Bounce, DR::Mode::Destination}) {
		uint8_t* const dst = area->p + kGuard + dst_skew;
		std::memset(dst - kGuard, kPattern, kGuard + size + kGuard);
		const uint64_t got = ReadLikeApr(direct, align, buffered, offset, dst, size, mode, gate);
		if (got != expect || (expect != 0 && std::memcmp(dst, data.data() + offset, expect) != 0)) {
			std::fprintf(stderr, "DirectReadTests: mode %d offset %llu size %llu skew %llu: got %llu bytes, expected %llu%s\n",
			             mode == DR::Mode::Bounce ? 1 : 2, (unsigned long long)offset, (unsigned long long)size,
			             (unsigned long long)dst_skew, (unsigned long long)got, (unsigned long long)expect,
			             got == expect ? ", bytes differ" : "");
			std::abort();
		}
		for (uint64_t i = 0; i < kGuard; i++) {
			Check(dst[-1 - static_cast<int64_t>(i)] == kPattern, "a read wrote before its destination");
		}
		// Past the bytes read nothing may change either (a read to the end of the file leaves the rest alone).
		for (uint64_t i = expect; i < size + kGuard; i++) {
			if (dst[i] != kPattern) {
				std::fprintf(stderr, "DirectReadTests: mode %d offset %llu size %llu skew %llu: byte %llu past the data changed\n",
				             mode == DR::Mode::Bounce ? 1 : 2, (unsigned long long)offset, (unsigned long long)size,
				             (unsigned long long)dst_skew, (unsigned long long)i);
				std::abort();
			}
		}
	}
}

struct TestFile {
	std::string          path;
	std::vector<uint8_t> data;
	int                  buffered = -1;
	int                  direct   = -1;
	DR::Align            align;
	TestFile(const std::string& p, uint64_t size, uint64_t seed): path(p), data(RandomBytes(size, seed)) {
		WriteFile(path, data.data(), data.size());
		buffered = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
		Check(buffered >= 0, "open the test file");
		direct = DR::Open(path.c_str(), &align);
	}
	~TestFile() {
		::close(buffered);
		if (direct >= 0) {
			::close(direct);
		}
		::unlink(path.c_str());
	}
};

void TestFixedCases(TestFile& f, Mapping* area) {
	const uint64_t a    = f.align.offset;
	const uint64_t size = f.data.size();
	const uint64_t offsets[] = {0, 1, a - 1, a, a + 1, 3 * a + 17, 64 * a, size - 5 * a, size - a - 1, size - a, size - 1, size, size + 1, size + 10 * a};
	const uint64_t sizes[]   = {0, 1, a - 1, a, a + 1, 2 * a, 8 * a - 1, 8 * a, 8 * a + 1, 65536, 65536 + 4097, 262144, 262144 + 123, 5u << 20u};
	const uint64_t skews[]   = {0, 1, 17, 512, a - 1};
	for (const uint64_t offset: offsets) {
		for (const uint64_t n: sizes) {
			for (const uint64_t skew: skews) {
				CompareOne(f.direct, f.align, f.buffered, f.data, offset, n, skew, area);
			}
			// The destination as (mis)aligned as the file offset: the layout that reads without a copy.
			CompareOne(f.direct, f.align, f.buffered, f.data, offset, n, offset % 4096u, area);
		}
	}
}

void TestRandomCases(TestFile& f, Mapping* area, uint64_t seed, int count) {
	std::mt19937_64 rng(seed);
	const uint64_t  size = f.data.size();
	for (int i = 0; i < count; i++) {
		const uint64_t offset = rng() % (size + 8192);
		uint64_t       n      = 0;
		switch (rng() % 8) {
			case 0:
			case 1:
			case 2: n = rng() % 9000; break;
			case 3:
			case 4:
			case 5: n = 65536 + rng() % (262144 - 65536 + 1); break; // the title's tiles
			case 6: n = ((rng() % 64) + 1) * 4096; break;
			default: n = rng() % (6u << 20u); break; // past the thread's buffer
		}
		const uint64_t skew = (rng() % 3) == 0 ? offset % 4096u : rng() % 4096u;
		CompareOne(f.direct, f.align, f.buffered, f.data, offset, n, skew, area);
	}
}

void TestThreads(TestFile& f) {
	std::vector<std::thread> threads;
	for (int t = 0; t < 8; t++) {
		threads.emplace_back([&f, t] {
			Mapping area(8u << 20u);
			TestRandomCases(f, &area, 1000 + static_cast<uint64_t>(t), 150);
		});
	}
	for (auto& t: threads) {
		t.join();
	}
}

// A destination the kernel cannot pin for writing: the gate write-protects it for the time of the syscall, as a
// device mapping would refuse it (EFAULT), and the read must then come through the thread's buffer.
struct Protect {
	uint8_t* p;
	uint64_t size;
};
void TestUnpinnable(TestFile& f, Mapping* area) {
	Protect        protect {area->p, area->size};
	const DR::Gate gate {[](void* c) {
		                     auto* r = static_cast<Protect*>(c);
		                     return ::mprotect(r->p, r->size, PROT_READ) == 0;
	                     },
	                     [](void* c) {
		                     auto* r = static_cast<Protect*>(c);
		                     ::mprotect(r->p, r->size, PROT_READ | PROT_WRITE);
	                     },
	                     &protect};
	const uint64_t before = DR::Counters().unpinnable.load();
	// More reads than the back-off's strikes, so skipped attempts and retries are covered as well.
	for (int i = 0; i < 200; i++) {
		const uint64_t offset = static_cast<uint64_t>(i) * 4096u * 3u + (i % 2 == 0 ? 0 : 100);
		CompareOne(f.direct, f.align, f.buffered, f.data, offset, 131072 + static_cast<uint64_t>(i), offset % 4096u, area, &gate);
	}
	Check(DR::Counters().unpinnable.load() > before, "no read met the write-protected destination");
	// A gate that turns every read down: all of it through the buffer.
	const DR::Gate never {[](void*) { return false; }, [](void*) { Check(false, "leave without enter"); }, nullptr};
	const uint64_t gated = DR::Counters().gated.load();
	const uint64_t to_dst = DR::Counters().destination_bytes.load();
	CompareOne(f.direct, f.align, f.buffered, f.data, 8192, 262144, 0, area, &never);
	Check(DR::Counters().gated.load() > gated, "the gate was not asked");
	// (mode 1 of CompareOne does not ask the gate; mode 2 must not have written to the destination itself)
	Check(DR::Counters().destination_bytes.load() == to_dst, "a read went to the destination past its gate");
}

// Reads without a copy really happen where the layout allows them (else the test would only compare bounce reads).
void TestDestinationUsed(TestFile& f, Mapping* area) {
	// After TestUnpinnable the thread may still be skipping attempts: a few reads use that up.
	for (int i = 0; i < 600; i++) {
		CompareOne(f.direct, f.align, f.buffered, f.data, 4096, 65536, 0, area);
	}
	const uint64_t before = DR::Counters().destination_bytes.load();
	CompareOne(f.direct, f.align, f.buffered, f.data, 4096, 262144, 0, area);   // all whole blocks
	CompareOne(f.direct, f.align, f.buffered, f.data, 4196, 262144, 100, area); // partial first and last block
	const uint64_t direct_bytes = DR::Counters().destination_bytes.load() - before;
	Check(direct_bytes >= 262144 + 262144 - 2 * static_cast<uint64_t>(f.align.offset), "aligned reads did not go to the destination");
}

// A direct descriptor that fails every read (closed: EBADF), a wrong alignment (EINVAL, or the file system reads it
// its own way), and no direct descriptor at all: the buffered read takes over and the bytes are the same.
void TestFallbacks(TestFile& f, Mapping* area) {
	const uint64_t before = DR::Counters().fallbacks.load();
	const int      closed = ::dup(f.buffered);
	::close(closed);
	CompareOne(closed, f.align, f.buffered, f.data, 12345, 200000, 57, area);
	CompareOne(closed, f.align, f.buffered, f.data, 4096, 65536, 0, area);
	Check(DR::Counters().fallbacks.load() >= before + 4, "a failed direct read was not reported as one");
	CompareOne(-1, f.align, f.buffered, f.data, 12345, 200000, 57, area);
	if (f.direct >= 0) {
		DR::Align wrong = f.align;
		wrong.offset = wrong.mem = 8;
		CompareOne(f.direct, wrong, f.buffered, f.data, 12345, 200000, 57, area);
		CompareOne(f.direct, wrong, f.buffered, f.data, 4104, 65536, 8, area);
		DR::Align not_a_power = f.align;
		not_a_power.offset = 3000;
		CompareOne(f.direct, not_a_power, f.buffered, f.data, 12345, 200000, 57, area);
	}
	// A file whose file system has no O_DIRECT: Open refuses it.
	DR::Align align;
	const int proc = DR::Open("/proc/self/status", &align);
	Check(proc < 0, "/proc/self/status opened for direct reads");
	Check(DR::Open("/nonexistent/file", &align) < 0, "a missing file opened");
}

const char* FsName(const std::string& path) {
	struct statfs s {};
	if (::statfs(path.c_str(), &s) != 0) {
		return "?";
	}
	switch (static_cast<uint64_t>(s.f_type)) {
		case 0x9123683Eu: return "btrfs";
		case 0x01021994u: return "tmpfs";
		case 0xEF53u: return "ext4";
		case 0x58465342u: return "xfs";
		case 0x794C7630u: return "overlayfs";
		case 0x65735546u: return "fuse";
		default: return "other";
	}
}

void RunTestsIn(const std::string& dir, bool must_be_direct) {
	const std::string path = dir + "/direct_read_tests." + std::to_string(::getpid()) + ".bin";
	// Not a multiple of any block size: the last block is partial.
	TestFile f(path, (24u << 20u) + 1234u, 42);
	std::printf("DirectReadTests: %s (%s): %s, alignment offset %u memory %u\n", dir.c_str(), FsName(path),
	            f.direct >= 0 ? "O_DIRECT" : "no O_DIRECT (buffered fallback only)", f.align.offset, f.align.mem);
	Check(!must_be_direct || f.direct >= 0, "the test directory's file system refuses O_DIRECT (pass a directory on a disk)");
	if (f.direct < 0) {
		f.align = {4096, 4096, f.data.size()};
	}
	Mapping area(8u << 20u);
	TestFixedCases(f, &area);
	TestRandomCases(f, &area, 7, 1500);
	TestThreads(f);
	TestFallbacks(f, &area);
	if (f.direct >= 0) {
		TestUnpinnable(f, &area);
		TestDestinationUsed(f, &area);
	}
	// An empty file and one smaller than a block.
	for (const uint64_t size: {uint64_t {0}, uint64_t {100}}) {
		TestFile small(path + ".small", size, 5);
		if (small.direct < 0) {
			small.align = {4096, 4096, small.data.size()};
		}
		for (const uint64_t offset: {uint64_t {0}, uint64_t {1}, uint64_t {99}, uint64_t {100}, uint64_t {4096}}) {
			for (const uint64_t n: {uint64_t {0}, uint64_t {1}, uint64_t {100}, uint64_t {4096}, uint64_t {70000}}) {
				CompareOne(small.direct, small.align, small.buffered, small.data, offset, n, 0, &area);
				CompareOne(small.direct, small.align, small.buffered, small.data, offset, n, 3, &area);
			}
		}
	}
}

// ---- bench ----

void CpuSplit(double* user, double* sys) {
	struct rusage u {};
	::getrusage(RUSAGE_SELF, &u);
	*user = static_cast<double>(u.ru_utime.tv_sec) + static_cast<double>(u.ru_utime.tv_usec) / 1e6;
	*sys  = static_cast<double>(u.ru_stime.tv_sec) + static_cast<double>(u.ru_stime.tv_usec) / 1e6;
}

void DropCache(const std::string& path) {
	const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
		::close(fd);
	}
}

// mode 0 buffered (FADV_RANDOM, as the APR's descriptor), 1 Bounce, 2 Destination. `aligned`: tiles at 4 KiB offsets
// into page-aligned destinations (what mode 2 reads without a copy); else any offset, any destination.
void BenchRun(const std::string& path, uint64_t file_size, int mode, bool aligned, bool cold, uint64_t total_bytes) {
	if (cold) {
		DropCache(path);
	}
	constexpr int            kThreads = 8;
	std::atomic<uint64_t>    bytes {0};
	std::atomic<uint64_t>    sum {0};
	const uint64_t           to_dst_before = DR::Counters().destination_bytes.load();
	double                   user0 = 0, sys0 = 0, user1 = 0, sys1 = 0;
	CpuSplit(&user0, &sys0);
	const auto               start = std::chrono::steady_clock::now();
	std::vector<std::thread> threads;
	for (int t = 0; t < kThreads; t++) {
		threads.emplace_back([&, t] {
			DR::Align align;
			const int buffered = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
			Check(buffered >= 0, "open the bench file");
			::posix_fadvise(buffered, 0, 0, POSIX_FADV_RANDOM);
			const int direct = mode != 0 ? DR::Open(path.c_str(), &align) : -1;
			Check(mode == 0 || direct >= 0, "the bench file's file system refuses O_DIRECT");
			// 64 MiB of destinations per thread, written over and over like a streaming pool.
			Mapping         pool(64u << 20u);
			std::memset(pool.p, 1, pool.size);
			std::mt19937_64 rng(static_cast<uint64_t>(mode) * 100 + static_cast<uint64_t>(t) + (aligned ? 7777 : 0) + (cold ? 0 : 1));
			uint64_t        mine = 0, check = 0;
			while (mine < total_bytes / kThreads) {
				uint64_t size   = 65536 + rng() % (262144 - 65536 + 1);
				uint64_t offset = rng() % (file_size - size);
				uint64_t at     = rng() % (pool.size - size - 4096);
				if (aligned) {
					size   &= ~uint64_t {4095};
					offset &= ~uint64_t {4095};
					at     &= ~uint64_t {4095};
				}
				uint64_t got = 0;
				if (mode == 0) {
					got = PreadAll(buffered, pool.p + at, size, offset);
				} else {
					got = ReadLikeApr(direct, align, buffered, offset, pool.p + at, size, mode == 2 ? DR::Mode::Destination : DR::Mode::Bounce);
				}
				Check(got == size, "a bench read came back short");
				check += pool.p[at] + pool.p[at + size - 1];
				mine += got;
			}
			bytes += mine;
			sum += check;
			::close(buffered);
			if (direct >= 0) {
				::close(direct);
			}
		});
	}
	for (auto& t: threads) {
		t.join();
	}
	const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	CpuSplit(&user1, &sys1);
	const double mib = static_cast<double>(bytes.load()) / 1048576.0;
	std::printf("%-9s %-9s %-5s %7.0f MiB in %6.2f s = %7.0f MiB/s   cpu user %6.2f s sys %6.2f s = %6.2f ms/GiB   no-copy %3.0f%%\n",
	            mode == 0 ? "buffered" : mode == 1 ? "direct=1" : "direct=2", aligned ? "aligned" : "unaligned", cold ? "cold" : "warm", mib,
	            secs, mib / secs, user1 - user0, sys1 - sys0, (user1 - user0 + sys1 - sys0) * 1000.0 / (mib / 1024.0),
	            100.0 * static_cast<double>(DR::Counters().destination_bytes.load() - to_dst_before) / static_cast<double>(bytes.load()));
	std::fflush(stdout);
}

int Bench(const std::string& path, uint64_t mib) {
	struct stat st {};
	if (::stat(path.c_str(), &st) != 0) {
		std::printf("making %s: %llu MiB of random bytes\n", path.c_str(), (unsigned long long)mib);
		const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		Check(fd >= 0, "create the bench file");
		const auto chunk = RandomBytes(64u << 20u, 99);
		for (uint64_t done = 0; done < mib; done += 64) {
			// Not the same 64 MiB every time (a deduplicating or compressing file system would see it).
			std::vector<uint8_t> piece = chunk;
			for (uint64_t i = 0; i < piece.size(); i += 4096) {
				std::memcpy(piece.data() + i, &done, sizeof(done));
			}
			Check(::write(fd, piece.data(), piece.size()) == static_cast<ssize_t>(piece.size()), "write the bench file");
		}
		Check(::fsync(fd) == 0, "fsync the bench file");
		::close(fd);
		Check(::stat(path.c_str(), &st) == 0, "stat the bench file");
	}
	const auto file_size = static_cast<uint64_t>(st.st_size);
	std::printf("bench: %s (%s), %llu MiB, 8 threads, random 64-256 KiB tiles\n", path.c_str(), FsName(path),
	            (unsigned long long)(file_size >> 20u));
	const uint64_t total = std::min<uint64_t>(file_size, 8ull << 30u);
	for (const bool aligned: {false, true}) {
		for (const int mode: {0, 1, 2}) {
			BenchRun(path, file_size, mode, aligned, true, total);
		}
	}
	// The page cache holding the file (when it fits): what a buffered re-read costs in CPU alone.
	BenchRun(path, file_size, 0, false, false, total);
	BenchRun(path, file_size, 0, false, false, total);
	DropCache(path);
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	if (argc >= 3 && std::strcmp(argv[1], "--bench") == 0) {
		return Bench(argv[2], argc >= 4 ? std::strtoull(argv[3], nullptr, 0) : 4096);
	}
	bool        must = false;
	std::string dir  = ".";
	for (int i = 1; i < argc; i++) {
		if (std::strcmp(argv[i], "--must-be-direct") == 0) {
			must = true;
		} else {
			dir = argv[i];
		}
	}
	RunTestsIn(dir, must);
	// /dev/shm (tmpfs) as a second file system when it is there: older kernels refuse O_DIRECT on it (the buffered
	// fallback), newer ones take it and read through the page cache.
	if (::access("/dev/shm", W_OK) == 0 && dir != "/dev/shm") {
		RunTestsIn("/dev/shm", false);
	}
	std::printf("DirectReadTests: ok\n");
	return 0;
}

#else

int main() {
	std::printf("DirectReadTests: skipped (Linux only)\n");
	return 0;
}

#endif
