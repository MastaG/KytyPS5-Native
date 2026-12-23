#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/codeHash.h"
#include "graphics/picture/gpu/guestRead.h"
#include "picture/check.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <sys/mman.h>
#include <thread>

using namespace Picture::Gpu;

namespace {
using Try = GuestBacking::Try;

// The rest of Kyty, scripted: what its two copies answer, and how often each was asked. A copy that works fills with `bytes`.
struct Fake {
	int     copies = 0, tries = 0, asked_proc_mem = 0;
	bool    copy_works = false, proc_mem = false;
	Try     answer      = Try::NotNow;
	int     answer_from = 1; // `answer` from this attempt on; NotNow before
	uint8_t bytes       = 0xa5;
} g_fake;

// Sets the scripted backing for one test and takes it away again.
struct WithFake {
	WithFake() {
		g_fake = {};
		SetGuestBacking({
		    [](uint64_t, void* dst, size_t n) {
			    g_fake.copies++;
			    if (g_fake.copy_works) std::memset(dst, g_fake.bytes, n);
			    return g_fake.copy_works;
		    },
		    [](uint64_t, void* dst, size_t n) {
			    if (++g_fake.tries < g_fake.answer_from) return Try::NotNow;
			    if (g_fake.answer == Try::Copied) std::memset(dst, g_fake.bytes, n);
			    return g_fake.answer;
		    },
		    nullptr,
		    [] {
			    g_fake.asked_proc_mem++;
			    return g_fake.proc_mem;
		    },
		});
	}
	~WithFake() { SetGuestBacking({}); }
};

// A page whose protection stands in for a GPU buffer: process_vm_readv cannot read it, /proc/self/mem can.
struct Page {
	explicit Page(uint8_t fill) {
		p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		CHECK(p != MAP_FAILED);
		std::memset(p, fill, 4096);
		CHECK(mprotect(p, 4096, PROT_NONE) == 0);
	}
	~Page() { munmap(p, 4096); }
	[[nodiscard]] uint64_t Va() const { return reinterpret_cast<uint64_t>(p); }
	void*                  p = nullptr;
};

uint64_t Va(const void* p) {
	return reinterpret_cast<uint64_t>(p);
}
constexpr uint64_t kNowhere = 0x10000; // the lowest address a read accepts; nothing is mapped there
} // namespace

PICTURE_TEST(GuestReadBounds) {
	const WithFake       with;
	static unsigned char big[0x10001];
	g_fake.copy_works = true;
	g_fake.answer     = Try::Copied;
	CHECK(!Read(0xffff, big, 1) && !Read(0x800000000000ull, big, 1) && !Read(0x20000, big, 0x10001));
	CHECK(TryRead(0xffff, big, 1) == 0 && TryRead(0x800000000000ull, big, 1) == 0 && TryRead(0x20000, big, 0x10001) == 0);
	CHECK(g_fake.copies == 0 && g_fake.tries == 0); // refused before anyone is asked
	CHECK(Read(0x10000, big, 1) && Read(0x7fffffffffffull, big, 1) && Read(0x20000, big, 0x10000));
	CHECK(TryRead(0x10000, big, 1) == 1 && TryRead(0x7fffffffffffull, big, 1) == 1 && TryRead(0x20000, big, 0x10000) == 0x10000);
}

PICTURE_TEST(GuestReadWithoutBacking) {
	const uint32_t value = 0x12345678;
	uint32_t       got   = 0;
	CHECK(Read(Va(&value), &got, 4) && got == value);
	got = 0;
	CHECK(TryRead(Va(&value), &got, 4) == 4 && got == value);
	CHECK(At<uint32_t>(Va(&value)) == value && At<uint32_t>(kNowhere) == 0);
	CHECK(!Read(kNowhere, &got, 4) && TryRead(kNowhere, &got, 4) == 0); // a failed read, not a fault
}

PICTURE_TEST(GuestReadHalf) { // a value across the end of what is mapped
	auto* pages = static_cast<uint8_t*>(mmap(nullptr, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
	CHECK(pages != MAP_FAILED && munmap(pages + 4096, 4096) == 0);
	std::memset(pages, 0x5a, 4096);
	const uint64_t end = Va(pages + 4096);
	CHECK(At<uint64_t>(end - 8) == 0x5a5a5a5a5a5a5a5aull && At<uint64_t>(end - 4) == 0 && At<uint32_t>(end - 4) == 0x5a5a5a5au);
	SetGuestBacking({.copy = [](uint64_t, void* dst, size_t) { return std::memset(dst, 0x77, 2) == nullptr; }}); // (GemBacking clips at a view's end)
	CHECK(At<uint32_t>(kNowhere) == 0);
	SetGuestBacking({});
	munmap(pages, 4096);
}

PICTURE_TEST(GuestReadWaits) {
	const WithFake with;
	const uint8_t  own = 7;
	uint8_t        got = 0;
	CHECK(Read(Va(&own), &got, 1) && got == 7 && g_fake.copies == 1); // the backing first, then this process's memory
	g_fake.copy_works = true;
	CHECK(Read(Va(&own), &got, 1) && got == 0xa5 && g_fake.copies == 2);
	CHECK(g_fake.tries == 0);
}

PICTURE_TEST(GuestTryReadOrder) {
	const WithFake with;
	const uint8_t  own = 7;
	uint8_t        got = 0;
	g_fake.answer      = Try::Copied;
	CHECK(TryRead(Va(&own), &got, 1) == 1 && got == 0xa5 && g_fake.tries == 1);
	g_fake.answer = Try::NotNow;
	CHECK(TryRead(Va(&own), &got, 1) == 1 && got == 7 && g_fake.tries == 2); // ordinary memory needs no second attempt
	CHECK(g_fake.asked_proc_mem == 0);
	CHECK(TryRead(kNowhere, &got, 1) == 0 && g_fake.asked_proc_mem == 1);
	CHECK(g_fake.copies == 0); // never the copy that waits
}

PICTURE_TEST(GuestTryReadRetries) {
	const WithFake with;
	uint8_t        got = 0;
	g_fake.answer      = Try::Copied;
	g_fake.answer_from = 2; // the lock comes free after the first attempt
	CHECK(TryRead(kNowhere, &got, 1) == 1 && got == 0xa5 && g_fake.tries == 2);

	// What a read that never succeeds costs RECORD: 1.5 ms. A loaded build host may stop the thread meanwhile, so one round near it is enough.
	g_fake          = {};
	double shortest = 1;
	for (int i = 0; i < 200 && shortest >= 2e-3; i++) {
		const double start = Picture::MonoSec();
		CHECK(TryRead(kNowhere, &got, 1) == 0);
		shortest = std::min(shortest, Picture::MonoSec() - start);
	}
	CHECK(shortest >= 1.5e-3 && shortest < 2e-3);

	g_fake        = {};
	g_fake.answer = Try::NoBacking;
	CHECK(TryRead(kNowhere, &got, 1) == 0 && g_fake.tries == 1); // nothing to wait for

	{
		const SingleAttempt outer;
		{ const SingleAttempt inner; }
		g_fake = {};
		CHECK(TryRead(kNowhere, &got, 1) == 0 && g_fake.tries == 1); // the inner one's end leaves the outer one's rule
		g_fake       = {};
		size_t other = 1; // another thread keeps its retries
		std::thread([&] { other = TryRead(kNowhere, &got, 1); }).join();
		CHECK(other == 0 && g_fake.tries >= 2);
	}
	g_fake = {};
	CHECK(TryRead(kNowhere, &got, 1) == 0 && g_fake.tries >= 2);
}

PICTURE_TEST(GuestTryReadProcMem) {
	const WithFake with;
	const Page     gpu(0x3c);
	uint8_t        got = 0;
	CHECK(TryRead(gpu.Va(), &got, 1) == 0 && g_fake.asked_proc_mem == 1); // once a read, not once an attempt
	g_fake.proc_mem = true;
	g_fake.tries    = 0;
	CHECK(TryRead(gpu.Va() + 4095, &got, 1) == 1 && got == 0x3c && g_fake.tries == 1);
	CHECK(TryRead(kNowhere, &got, 1) == 0);
	CHECK(g_fake.copies == 0);
}

PICTURE_TEST(GuestBlockingReads) {
	const WithFake with;
	const Page     gpu(0x3c);
	uint8_t        got = 0;
	{
		const BlockingReads outer;
		{ const BlockingReads inner; }
		CHECK(TryRead(gpu.Va(), &got, 1) == 1 && got == 0x3c && g_fake.copies == 0); // without the lock where that works
		CHECK(TryRead(kNowhere, &got, 1) == 0 && g_fake.copies == 1);                // then with it, once
		g_fake.copy_works = true;
		CHECK(TryRead(kNowhere, &got, 1) == 1 && got == 0xa5);
		CHECK(g_fake.tries == 0);
		size_t other = 0; // the rule is the thread's own
		std::thread([&] {
			const SingleAttempt once;
			other = TryRead(kNowhere, &got, 1);
		}).join();
		CHECK(other == 0 && g_fake.tries == 1);
	}
	const SingleAttempt once;
	CHECK(TryRead(kNowhere, &got, 1) == 0 && g_fake.tries == 2);
}

PICTURE_TEST(GuestPrefetch) {
	const WithFake with;
	uint8_t        memory[64], got[64] {};
	for (size_t i = 0; i < sizeof(memory); i++) memory[i] = static_cast<uint8_t>(i);
	const uint64_t at = Va(memory);
	{
		Prefetch p;
		CHECK(p.Add(at + 16, 32) && g_fake.tries == 1);
		std::memset(memory, 0xee, sizeof(memory)); // from here on the block and the memory differ
		CHECK(TryRead(at + 16, got, 32) == 32 && got[0] == 16 && got[31] == 47);
		CHECK(TryRead(at + 47, got, 1) == 1 && got[0] == 47 && g_fake.tries == 1); // nobody was asked
		CHECK(TryRead(at + 15, got, 2) == 2 && got[1] == 0xee && TryRead(at + 47, got, 2) == 2 && got[0] == 0xee); // half in it is not in it
		CHECK(g_fake.tries == 3);
		{
			Prefetch inner; // hides the outer one until it ends
			CHECK(TryRead(at + 16, got, 1) == 1 && got[0] == 0xee);
		}
		CHECK(TryRead(at + 16, got, 1) == 1 && got[0] == 16);
		g_fake.tries = 0;
		size_t other = 0; // another thread reads the memory as it is now
		std::thread([&] { other = TryRead(at + 16, got, 1); }).join();
		CHECK(other == 1 && got[0] == 0xee && g_fake.tries == 1);
		const BlockingReads waits; // the block comes before either way of reading
		CHECK(TryRead(at + 16, got, 1) == 1 && got[0] == 16);
	}
	CHECK(TryRead(at + 16, got, 1) == 1 && got[0] == 0xee);
}

PICTURE_TEST(GuestPrefetchLimits) {
	static const uint8_t memory[2048] = {1, 2, 3, 4};
	const uint64_t       at           = Va(memory);
	Prefetch             p;
	CHECK(!p.Add(at, 0) && !p.Add(at, 1025) && !p.Add(kNowhere, 16));
	CHECK(p.Add(at, 1024) && p.Add(at + 1024, 16) && p.Add(at + 1040, 16)); // the refused ones took no place
	CHECK(!p.Add(at + 1056, 16));
}

PICTURE_TEST(GuestPath) {
	alignas(8) uint32_t last[4]  = {0, 0, 0xcafe, 0xbeef};
	alignas(8) uint32_t table[4] = {};
	const uint64_t      tagged   = Va(last) | 0xabcd000000000000ull; // the bits above 48 are not part of a pointer
	std::memcpy(&table[2], &tagged, 8);
	uint32_t       ud[34] {}; // 32 registers, and past them a pointer nobody may take
	const uint64_t root = Va(table);
	std::memcpy(&ud[30], &root, 8);
	std::memcpy(&ud[32], &root, 8);
	const Path path {30, {8, 12}};
	uint64_t   at = 0;
	uint32_t   v  = 0;
	CHECK(ResolvePath(ud, 0xc0000000u, path, &at) && at == Va(&last[3]));
	at = 0;
	CHECK(ReadPath(ud, 0xc0000000u, path, &v, 4, &at) && v == 0xbeef && at == Va(&last[3]));
	CHECK(ReadPath(ud, 0xffffffffu, Path {30, {8}}, &v, 4) && v == static_cast<uint32_t>(tagged)); // one offset: no pointer load
	CHECK(!ResolvePath(ud, 0x40000000u, path, &at) && !ResolvePath(ud, 0x80000000u, path, &at)); // half the pair is known
	CHECK(!ResolvePath(ud, 0xffffffffu, Path {31, {8}}, &at) && !ResolvePath(ud, 0xffffffffu, Path {32, {8}}, &at)); // the pair ends past the registers
	CHECK(!ResolvePath(ud, 0xffffffffu, Path {30, {}}, &at) && !Path().Valid());
	CHECK(!ResolvePath(ud, 0xffffffffu, Path {0, {8}}, &at)); // a null pointer, though its offset may be readable
	table[2] = table[3] = 0;
	CHECK(!ResolvePath(ud, 0xffffffffu, path, &at) && !ReadPath(ud, 0xffffffffu, path, &v, 4));
}

PICTURE_TEST(GuestPathBadPointers) {
	const WithFake with; // answers at every address, so only the walk's own checks can refuse
	g_fake.answer         = Try::Copied;
	const uint32_t ud[32] = {0, 0, 0x10000, 0xffff8000};
	uint64_t       at     = 0;
	uint32_t       v      = 0;
	CHECK(!ResolvePath(ud, 0xffffffffu, Path {0, {0x20000, 8}}, &at) && g_fake.tries == 0); // null, though its offset alone is an address
	// Bit 47 belongs to the pointer: one that is no guest address is refused by the read, not turned into another address.
	CHECK(ResolvePath(ud, 0xffffffffu, Path {2, {8}}, &at) && at == 0x800000010008ull);
	CHECK(!ReadPath(ud, 0xffffffffu, Path {2, {8}}, &v, 4) && g_fake.tries == 0);
}

PICTURE_TEST(GuestPathInRegisters) {
	uint32_t ud[32];
	for (uint32_t i = 0; i < 32; i++) ud[i] = 100 + i;
	uint32_t   got[33] {};
	uint64_t   at = 1;
	const Path path {28, {}, true};
	CHECK(path.Valid() && ReadPath(ud, 0xf0000000u, path, got, 16, &at) && got[0] == 128 && got[3] == 131 && at == 0);
	CHECK(!ReadPath(ud, 0x70000000u, path, got, 16)); // one register unknown
	CHECK(ReadPath(ud, 0x70000000u, path, got, 12));
	CHECK(!ReadPath(ud, 0x10000000u, path, got, 5) && ReadPath(ud, 0x30000000u, path, got, 5)); // a part of a register needs all of it
	CHECK(!ReadPath(ud, 0xffffffffu, path, got, 20) && !ReadPath(ud, 0xffffffffu, path, got, 0));
	CHECK(ReadPath(ud, 0xffffffffu, Path {0, {}, true}, got, 128) && got[31] == 131);
	CHECK(!ReadPath(ud, 0x7fffffffu, Path {0, {}, true}, got, 128));
	CHECK(!ResolvePath(ud, 0xffffffffu, path, &at)); // it has no address
}

PICTURE_TEST(GuestCodeHash) {
	uint32_t code[65];
	for (uint32_t i = 0; i < std::size(code); i++) code[i] = 0xbf800000u + i * 0x01010101u;
	const uint64_t hash = CodeHash64(Va(code));
	CHECK(hash == 0xdf7e1d4371dfbce5ull); // computed apart, as profiles hold it
	uint32_t first[Picture::Facts::kHashedWords];
	std::copy_n(code, std::size(first), first);
	CHECK(Picture::Facts::HashOfCode(first) == hash); // (what the pass capture and the patched shaders use)
	first[63] = 0;
	CHECK(Picture::Facts::HashOfCode(first) != hash); // a shader that is read short has no hash, not the one of zeros
	code[64] = 0;
	CHECK(CodeHash64(Va(code)) == hash); // 64 dwords, no more
	code[63]++;
	CHECK(CodeHash64(Va(code)) != hash);
	CHECK(CodeHash64(kNowhere) == 0);

	static uint64_t patched = 0;
	patched                 = Va(code);
	GuestBacking backing;
	backing.try_copy     = [](uint64_t, void*, size_t) { return ++g_fake.tries, Try::NoBacking; };
	backing.patched_hash = [](uint64_t at, uint64_t* h) { return at == patched ? (*h = g_fake.bytes, true) : false; };
	g_fake               = {};
	SetGuestBacking(backing);
	CHECK(CodeHash64(Va(code)) == 0xa5);
	g_fake.bytes = 0; // the original could not be read: known to be patched, hash unknown, and still no read
	CHECK(CodeHash64(Va(code)) == 0 && g_fake.tries == 0);
	CHECK(CodeHash64(Va(code) + 4) != 0 && g_fake.tries == 1);
	SetGuestBacking({});
}

PICTURE_TEST(GuestNeverHashed) {
	CHECK(!NeverHashed(0x20000)); // nobody patches shaders
	SetGuestBacking({.patched_hash = [](uint64_t code, uint64_t* hash) {
		*hash = code == 0x20000 ? 0 : 7;
		return code != 0x40000;
	}});
	CHECK(NeverHashed(0x20000) && !NeverHashed(0x30000) && !NeverHashed(0x40000));
	SetGuestBacking({});
}
