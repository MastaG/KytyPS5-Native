// gpu/: own buffers, image descriptors, the control buffer's map and the control buffer.
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/kfd.h"
#include "graphics/picture/gpu/lateBuffer.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Picture;
using namespace Picture::Gpu;
using PictureTests::FakeKfd;

namespace {
constexpr uint32_t kColor2D = 9, kColor3D = 10; // T# types

std::string g_log;
struct LogCapture {
	LogCapture() {
		g_log.clear();
		LogSetSink([](const char* line) { g_log += line; });
	}
	~LogCapture() { LogSetSink(nullptr); }
};
bool IsOpen(int fd) {
	return fcntl(fd, F_GETFD) != -1;
}
} // namespace

PICTURE_TEST(GpuBufferIsOneMemoryForAll) {
	FakeKfd&    kfd = FakeKfd::Install();
	OwnedBuffer b;
	CHECK(b.Cpu() == nullptr && b.Va() == 0 && b.Size() == 0 && b.DupFd() == -1);
	CHECK(b.Create(8192, true) && kfd.uncached && kfd.bytes == 8192);
	CHECK(b.Va() == FakeKfd::kVa && b.Size() == 8192);
	b.Cpu()[8191] = 0x5a;
	const int fd  = b.DupFd();
	CHECK(fd != kfd.last_fd && (fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
	uint8_t last = 0;
	CHECK(pread(fd, &last, 1, 8191) == 1 && last == 0x5a);
	close(fd);
	CHECK(b.Cpu()[8191] == 0x5a);
}

PICTURE_TEST(GpuBufferRefused) {
	FakeKfd::Install().refuse = true;
	OwnedBuffer b;
	CHECK(!b.Create(4096, false) && b.Cpu() == nullptr && b.Va() == 0);
	CHECK(FakeKfd::The().freed == 0);
	SetKfdOps({}); // no backend at all
	CHECK(!b.Create(4096, false));
}

PICTURE_TEST(GpuBufferThatCannotBeMapped) { // it goes back at once, also from an owner that keeps its buffers
	const LogCapture log;
	for (const bool keep: {false, true}) {
		FakeKfd& kfd   = FakeKfd::Install();
		kfd.unmappable = true;
		OwnedBuffer b;
		if (keep) b.Keep();
		CHECK(!b.Create(4096, false) && b.Cpu() == nullptr && b.Va() == 0 && b.Size() == 0 && b.DupFd() == -1);
		CHECK(kfd.created == 1 && kfd.freed == 1 && kfd.freed_handle == 1 && !IsOpen(kfd.last_fd));
		kfd.unmappable = false;
		CHECK(b.Create(4096, false) && kfd.freed == 1);
	}
	CHECK(g_log.starts_with("{\"event\":\"error\",\"what\":\"mmap staging\",\"errno\":"));
}

PICTURE_TEST(GpuBufferLives) {
	FakeKfd& kfd = FakeKfd::Install();
	{
		OwnedBuffer b;
		CHECK(b.Create(4096, false) && b.Create(4096, false)); // the first goes when the second comes
		CHECK(kfd.created == 2 && kfd.freed == 1 && kfd.freed_handle == 1);
	}
	CHECK(kfd.freed == 2 && kfd.freed_handle == 2 && !IsOpen(kfd.last_fd));
	uint8_t* kept = nullptr;
	{
		OwnedBuffer b;
		b.Keep();
		CHECK(b.Create(4096, false));
		kept    = b.Cpu();
		kept[0] = 7;
		CHECK(b.Create(4096, false));
	}
	CHECK(kfd.freed == 2 && kept[0] == 7);
	OwnedBuffer known; // kept, and its owner knows when it is done with
	known.Keep();
	CHECK(known.Create(4096, false));
	known.Free();
	CHECK(kfd.freed == 3 && known.Cpu() == nullptr && known.DupFd() == -1);
	known.Free();
	CHECK(kfd.freed == 3);
}

PICTURE_TEST(GpuLateBufferComesAndGoes) {
	FakeKfd&   kfd = FakeKfd::Install();
	LateBuffer late;
	using Phase = LateBuffer::Phase;
	CHECK(!late.Enter() && late.Number() == 0);
	late.Close(); // (nothing to do)
	late.Free();
	CHECK(late.State() == Phase::None && late.Make(4096) && late.Make(8192) && kfd.created == 1 && late.Number() == 1);
	{
		auto       first  = late.Enter();
		const auto second = std::move(first);
		CHECK(!first && second && !late.Unused());
		late.Close();
		CHECK(late.State() == Phase::Leaving && !late.Enter() && !late.Make(4096));
	}
	CHECK(late.Unused());
	late.Reopen();
	CHECK(late.Enter());
	late.Free(); // not closed: it stays
	CHECK(late.Ready() && kfd.freed == 0);
	late.Close();
	late.Free();
	CHECK(late.State() == Phase::None && kfd.freed == 1);
	kfd.refuse = true;
	CHECK(!late.Make(4096) && late.State() == Phase::Failed);
	late.Close();
	CHECK(late.State() == Phase::None);
	kfd.refuse = false;
	CHECK(late.Make(4096) && late.Number() == 2);
	CHECK(late.SetAside().Size() == 0 && late.Ready()); // in use: nothing to take away
	late.Close();
	kfd.va += 0x10000;
	{
		auto aside = late.SetAside();
		CHECK(late.State() == Phase::None && late.Buffer().Size() == 0 && aside.Va() == FakeKfd::kVa && late.Make(4096) && late.Buffer().Va() != aside.Va());
		aside.Free();
		CHECK(kfd.freed == 2 && kfd.freed_handle == 2 && late.Ready());
		late.Close();
		(void)late.SetAside(); // dropped: it stays for good
	}
	CHECK(kfd.freed == 2 && late.State() == Phase::None);
}

PICTURE_TEST(GpuLateBufferIsNotFreedInUse) { // threads that write to it, one that closes it and takes it away, again and again
	FakeKfd::Install();
	LateBuffer               late;
	std::atomic<bool>        end {false};
	std::vector<std::thread> users;
	for (int i = 0; i < 3; i++) {
		users.emplace_back([&, i] {
			while (!end.load()) {
				if (const auto use = late.Enter()) late.Buffer().Cpu()[64 * i]++; // (unmapped memory if it went meanwhile)
			}
		});
	}
	for (int round = 0; round < 20000; round++) {
		CHECK(late.Make(4096));
		std::this_thread::yield();
		late.Close();
		while (!late.Unused()) std::this_thread::yield();
		late.Free();
	}
	end.store(true);
	for (auto& user: users) user.join();
}

PICTURE_TEST(GpuBufferSyncFlags) { // the kernel's numbers: read 1, write 2, end 4
	CHECK(SyncFlags(true, true) == 1 && SyncFlags(true, false) == 3 && SyncFlags(false, true) == 5 && SyncFlags(false, false) == 7);
}

PICTURE_TEST(GpuFormats) {
	const std::array<uint32_t, 512> bytes = [] {
		std::array<uint32_t, 512> b {};
		b[1]  = 1;
		b[13] = 2;
		b[22] = b[29] = b[36] = b[50] = 4;
		b[71]                         = 8;
		return b;
	}();
	for (uint32_t f = 0; f < 512; f++) CHECK(BytesPerElement(f) == bytes[f]);
}

PICTURE_TEST(GpuLinearTexture) {
	for (const Size size: {Size {32, 32}, Size {33, 18}, Size {3840, 2160}, Size {16384, 1}}) {
		const Texture t = LinearTexture(0x612345678900ull, size.w, size.h, 71);
		CHECK(t.Base40() == 0x612345678900ull && t.Width5() + 1u == size.w && t.Height5() + 1u == size.h);
		CHECK(static_cast<uint32_t>(t.Format()) == 71 && static_cast<uint32_t>(t.Type()) == kColor2D && t.DstSelXYZW() == kSelectXyzw);
		CHECK(static_cast<uint32_t>(t.TileMode()) == 0 && t.LastLevel() == 0 && !t.MetaCompress());
		CHECK(t.fields[4] == 0 && t.fields[5] == 0 && t.fields[6] == 0 && t.fields[7] == 0);
	}
	// The words the empty UI texture had when it was written out by hand.
	const uint64_t va = 0x600000018000ull;
	const Texture  t  = LinearTexture(va, 32, 32, 71);
	CHECK(t.fields[0] == static_cast<uint32_t>(va >> 8u) && t.fields[1] == (static_cast<uint32_t>(va >> 40u) | (71u << 20u) | (3u << 30u)));
	CHECK(t.fields[2] == ((31u >> 2u) | (31u << 14u)) && t.fields[3] == (4u | (5u << 3u) | (6u << 6u) | (7u << 9u) | (9u << 28u)));
}

// The channels that a format does not hold are 0 and 1, as in the games' own images: a store goes by them too, and one into Kyty's 16_16 image lost the second.
PICTURE_TEST(GpuImagesNameTheirChannels) {
	constexpr uint32_t kZero = 0, kOne = 1, kX = 4, kY = 5, kZ = 6, kW = 7;
	const auto select = [](uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | (y << 3u) | (z << 6u) | (w << 9u); };
	for (const auto& make: {+[](uint32_t format) { return LinearTexture(0x100000, 1920, 1080, format); }, +[](uint32_t format) { return TiledTexture(0x100000, {1920, 1080}, format); }}) {
		CHECK(make(kRg16f).DstSelXYZW() == select(kX, kY, kZero, kOne));
		for (const uint32_t one: {1u, 13u, kR32f}) CHECK(make(one).DstSelXYZW() == select(kX, kZero, kZero, kOne));
		for (const uint32_t colours: {36u, 50u, kRgba16f}) CHECK(make(colours).DstSelXYZW() == select(kX, kY, kZ, kW));
	}
	// A format that Kyty learns to copy needs its place in SelectOf: with X, Y, Z, W by default one of two channels would lose the second.
	for (uint32_t format = 0; format < 512; format++) {
		const bool known = format == 1 || format == 13 || format == kR32f || format == kRg16f || format == 36 || format == 50 || format == kRgba16f;
		CHECK((BytesPerElement(format) != 0) == known);
	}
}

PICTURE_TEST(GpuPlainImages) {
	CHECK(Plain2D(LinearTexture(0x10000, 32, 18, 71)));
	CHECK(!Plain2D(LinearTexture(0x10000, 31, 18, 71)) && !Plain2D(LinearTexture(0x10000, 32, 17, 71)));
	const Texture other = LinearTexture(0x10000, 64, 64, 56); // a format no program copies
	CHECK(Plain2DShape(other) && !Plain2D(other));
	const auto with = [](unsigned field, uint32_t clear, uint32_t set) {
		Texture t       = LinearTexture(0x10000, 64, 64, 71);
		t.fields[field] = (t.fields[field] & ~clear) | set;
		return t;
	};
	CHECK(Plain2D(with(3, 0, 0)));
	CHECK(!Plain2D(with(3, 0xfu << 28u, kColor3D << 28u))); // another type
	CHECK(!Plain2D(with(3, 0, 1u << 12u)));                 // a view that starts at level 1
	CHECK(!Plain2D(with(4, 0, 1u)));                        // slices
	CHECK(!Plain2D(with(4, 0, 1u << 16u)));                 // a view that starts at slice 1
	CHECK(Plain2D(with(3, 0, 3u << 16u)));                  // more levels do not matter: level 0 is copied
}

PICTURE_TEST(GpuImageMetadata) {
	const LogCapture        log;
	std::array<uint32_t, 12> md {1, (0x1002u << 16u) | 0x13feu};
	const Texture made = LinearTexture(0, 1920, 1080, 71);
	std::memcpy(&md[2], made.fields, 32);
	md[3] |= 0x5500u; // MIN_LOD lies beside the address and stays
	const uint64_t va = 0x640010000000ull;
	const auto     t  = TextureFromMetadata(md, va, 71, 1920, 1080);
	CHECK(t && t->Base40() == va && t->MinLod() == 0x55 && t->fields[2] == made.fields[2] && t->fields[3] == made.fields[3]);
	CHECK(g_log.empty());
	const auto taken = [&](auto change) {
		auto copy = md;
		change(copy);
		g_log.clear();
		return TextureFromMetadata(copy, va, 71, 1920, 1080).has_value();
	};
	CHECK(taken([](auto& m) { m[0] = 2; }));
	CHECK(!taken([](auto& m) { m[0] = 3; }) && g_log == "{\"event\":\"error\",\"what\":\"radv metadata\",\"bytes\":48}");
	CHECK(!taken([](auto& m) { m[1] ^= 1; }));            // another GPU
	CHECK(!taken([](auto& m) { m[8] |= 1u << 21u; }) &&   // compressed
	      g_log == "{\"event\":\"error\",\"what\":\"radv descriptor mismatch\",\"format\":71,\"size\":[1920,1080],\"compress\":1}");
	CHECK(!taken([](auto& m) { m[5] |= 1u << 16u; }));    // two levels
	CHECK(!taken([](auto& m) { m[5] ^= 3u << 28u; }));    // not 2D
	CHECK(!TextureFromMetadata(md, va, 29, 1920, 1080) && !TextureFromMetadata(md, va, 71, 1919, 1080) &&
	      !TextureFromMetadata(md, va, 71, 1920, 1081));
	CHECK(TextureFromMetadata(std::span(md).first(10), va, 71, 1920, 1080) && !TextureFromMetadata(std::span(md).first(9), va, 71, 1920, 1080));
	CHECK(!TextureFromMetadata({}, va, 71, 1920, 1080));
}

PICTURE_TEST(GpuImportRefused) {
	const LogCapture log;
	SetKfdOps({});
	CHECK(!ImportImage(-1, 0x640000000000ull, 256ull << 20u, 71, 64, 64) && g_log.empty());
	CHECK(!ImportImage(-1, 0x640000000000ull, (256ull << 20u) + 1, 71, 8192, 4096) &&
	      g_log == "{\"event\":\"error\",\"what\":\"image too large to import\",\"bytes\":268435457,\"size\":[8192,4096]}");
	FreeImported({});
}

// The map as it was when every place was a constant of its own. A change here moves addresses in the command stream.
PICTURE_TEST(GpuControlMap) {
	struct OldProgram {
		ProgramId       id;
		const uint32_t* words;
		uint32_t        at, room;
	};
	for (const OldProgram& o: std::initializer_list<OldProgram> {
	         {ProgramId::Pack, k_upscaler_pack, 0x0000, 0x100},
	         {ProgramId::Unpack, k_upscaler_unpack, 0x0100, 0x100},
	         {ProgramId::PackRg16f, k_upscaler_pack_rg16f, 0x0200, 0x100},
	         {ProgramId::UnpackRgb0, k_upscaler_unpack_rgb0, 0x0300, 0x100},
	         {ProgramId::Copy4, k_upscaler_copy4, 0x0400, 0x100},
	         {ProgramId::Copy2, k_upscaler_copy2, 0x0500, 0x100},
	         {ProgramId::Copy1, k_upscaler_copy1, 0x0600, 0x100},
	         {ProgramId::Copy4A0, k_upscaler_copy4_a0, 0x0700, 0x100},
	         {ProgramId::FgGuides, k_upscaler_fg_guides, 0x0800, 0x800},
	         {ProgramId::Scale4A0, k_upscaler_scale4_a0, 0x11000, 0x800},
	         {ProgramId::Clear1, k_upscaler_clear1, 0x12000, 0x100},
	         {ProgramId::Copy4Scale, k_upscaler_copy4_scale, 0x12100, 0x100},
	         {ProgramId::FgHudless, k_upscaler_fg_hudless, 0x12200, 0x200},
	         {ProgramId::CalLuma, k_upscaler_cal_luma, 0x16800, 0x200},
	         {ProgramId::Copy4A1, k_upscaler_copy4_a1, 0x17000, 0x100},
	         {ProgramId::Copy1Rz, k_upscaler_copy1_rz, 0x17100, 0x100},
	         {ProgramId::Despeckle4, k_upscaler_despeckle4, 0x17200, 0x200},
	         {ProgramId::Despeckle4g, k_upscaler_despeckle4g, 0x17400, 0x400},
	         {ProgramId::Despeckle4gs, k_upscaler_despeckle4gs, 0x17800, 0x800},
	         {ProgramId::PssrPack, k_upscaler_pssr_pack, 0x21000, 0x800},
	         {ProgramId::PssrTmUnpackA0, k_upscaler_pssr_tm_unpack_a0, 0x23800, 0x200},
	         {ProgramId::MvUe4, k_upscaler_mv_ue4, 0x27000, 0x200},
	         {ProgramId::Scale4ExposedA1, k_upscaler_scale4_exposed_a1, 0x11800, 0x800},
	         {ProgramId::Copy2Add, k_upscaler_copy2_add, 0x10800, 0x100},
	         {ProgramId::TimesExposure, k_upscaler_times_exposure, 0x23E00, 0x200},
	     }) {
		CHECK(Get(o.id).words.data() == o.words && Get(o.id).at == o.at && Get(o.id).room == o.room);
	}
	struct OldSet {
		SetId    id;
		uint32_t at, stride, count;
	};
	for (const OldSet& o: std::initializer_list<OldSet> {
	         {SetId::Slot, 0x1000, 64, 640},        {SetId::Early, 0xB000, 128, 64},          {SetId::HdrSnap, 0xD000, 64, 6},
	         {SetId::HdrReplay, 0xD200, 256, 6},    {SetId::HdrEmptyUi, 0xD800, 0x2000, 1},   {SetId::HdrBlend, 0xF800, 128, 6},
	         {SetId::Flags, 0x10000, 4, 64},        {SetId::FailFlags, 0x10100, 4, 64},       {SetId::Stamps, 0x10400, 16, 64},
	         {SetId::ImagesDone, 0x2FE00, 4, 576},  {SetId::Hudless, 0x12400, 64, 6},         {SetId::Composite, 0x12800, 128, 64},
	         {SetId::Passthrough, 0x14800, 128, 64}, {SetId::Cal, 0x16A00, 64, 12},           {SetId::TransparentUi, 0x18000, 0x2000, 1},
	         {SetId::CompositeWide, 0x1A000, 320, 64}, {SetId::EarlyMask, 0x1F000, 64, 64},   {SetId::Pssr, 0x20000, 128, 32},
	         {SetId::PssrPack, 0x21800, 128, 64},   {SetId::PssrExposure, 0x23A00, 16, 64},   {SetId::PssrTm, 0x24000, 192, 64},
	         {SetId::Mv, 0x27200, 128, 64},         {SetId::HistoryScale, 0x29200, 128, 64},
	         {SetId::EarlyMv, 0x2B200, 128, 64},    {SetId::HistoryPlain, 0x2D200, 128, 64}, {SetId::Dump, 0x2F200, 384, 8},
	         {SetId::Effects, 0x31000, 1280, 64},   {SetId::Tone, 0x45000, 512, 16}}) {
		CHECK(Get(o.id).at == o.at && Get(o.id).stride == o.stride && Get(o.id).count == o.count);
	}
	CHECK(kControlBytes == 0x47000 && kSlots == 64 && kTablesPerSlot == 10);
}

PICTURE_TEST(GpuControlMapCheck) { // what the static_assert would catch
	const std::vector<Program> programs(std::begin(kPrograms), std::end(kPrograms));
	const std::vector<Set>     sets(std::begin(kSets), std::end(kSets));
	CHECK(IsSound(programs, sets));
	const auto sound = [&](auto change) {
		auto p = programs;
		auto s = sets;
		change(p, s);
		return IsSound(p, s);
	};
	CHECK(!sound([](auto& p, auto&) { std::swap(p[0], p[1]); }));
	CHECK(!sound([](auto&, auto& s) { std::swap(s[0], s[1]); }));
	CHECK(!sound([](auto& p, auto&) { p.pop_back(); }));
	CHECK(!sound([](auto&, auto& s) { s.pop_back(); }));
	CHECK(!sound([](auto& p, auto&) { p[0].room = static_cast<uint32_t>(p[0].words.size_bytes()) - 1; }));
	CHECK(sound([](auto& p, auto&) { p[0].room = static_cast<uint32_t>(p[0].words.size_bytes()); }));
	CHECK(!sound([](auto& p, auto&) { p[0].vgprs = 9; }));
	CHECK(!sound([](auto& p, auto&) { p[0].user_sgprs = 7; }));
	CHECK(!sound([](auto& p, auto&) { p[0].room = 0x101; }));   // into the next program
	CHECK(!sound([](auto&, auto& s) { s[0].count++; }));        // Slot into Early
	CHECK(!sound([](auto& p, auto&) { p[8].room = 0x801; }));   // FgGuides into Slot
	CHECK(!sound([](auto&, auto& s) { s.back().at += 4; }));    // not at a multiple of 256
	const auto last = static_cast<size_t>(SetId::Tone); // (it ends the buffer)
	CHECK(sound([&](auto&, auto& s) { s[last].count = (kControlBytes - s[last].at) / s[last].stride; }));
	CHECK(!sound([&](auto&, auto& s) { s[last].count = (kControlBytes - s[last].at) / s[last].stride + 1; })); // past the end
}

PICTURE_TEST(GpuControlPageContents) {
	const LogCapture log;
	for (const bool alpha: {false, true}) {
		FakeKfd&    kfd = FakeKfd::Install();
		ControlPage page;
		CHECK(!page.Ready() && page.Cpu() == nullptr && page.Va() == 0);
		kfd.refuse = true;
		CHECK(!page.Open({}) && !page.Ready() && g_log == "{\"event\":\"error\",\"what\":\"control buffer\"}");
		g_log.clear();
		kfd.refuse = false;
		CHECK(page.Open({.transparent_ui_alpha_one = alpha}) && page.Ready() && kfd.uncached && kfd.bytes == kControlBytes);
		CHECK(page.Open({.transparent_ui_alpha_one = !alpha}) && kfd.created == 1); // the first decides

		std::vector<uint8_t> want(kControlBytes);
		for (const Program& p: kPrograms) std::memcpy(&want[p.at], p.words.data(), p.words.size_bytes());
		for (uint32_t i = 0; alpha && i < 32 * 32; i++) {
			want[0x18000 + i * 8 + 6] = 0x00;
			want[0x18000 + i * 8 + 7] = 0x3c;
		}
		CHECK(std::memcmp(page.Cpu(), want.data(), want.size()) == 0);

		CHECK(page.Va() == FakeKfd::kVa && page.Code(ProgramId::Clear1) == FakeKfd::kVa + 0x12000);
		CHECK(page.TableVa(SetId::PssrTm, 63) == FakeKfd::kVa + 0x24000 + 63 * 192);
		page.Table(SetId::Flags, 5)[0] = 1;
		CHECK(page.Cpu()[0x10014] == 1);
	}
	CHECK(FakeKfd::The().freed == 0); // the GPU may read it until the process ends
}

// An entry a set does not have: said, and never another region, where a program or a table that the GPU reads would be written over.
PICTURE_TEST(GpuControlPageKeepsToTheSet) {
	const LogCapture log;
	FakeKfd::Install();
	ControlPage page;
	CHECK(page.Open({}) && g_log.empty());
	for (const Set& s: kSets) {
		for (const uint32_t i: {s.count, s.count + 1, 0xffffffffu}) {
			const uint64_t at = page.TableVa(s.id, i) - page.Va();
			CHECK(at >= s.at && at + s.stride <= s.at + s.count * s.stride);
		}
	}
	CHECK(g_log.find("\"what\":\"control buffer: no such entry\",\"set\":0,\"entry\":640") != std::string::npos);
}

// The guest's exit() runs static destructors while other threads still translate: what they write must stay an address the GPU can read.
PICTURE_TEST(GpuKeptBuffersOutliveExit) {
	FakeKfd::Install();
	const pid_t child = fork();
	if (child == 0) {
		static const ControlPage* page_there   = nullptr;
		static const OwnedBuffer* buffer_there = nullptr;
		std::atexit([] { // (registered before the two objects exist, so it runs after their destructors)
			const ControlPage& page   = *page_there;
			const OwnedBuffer& buffer = *buffer_there;
			const bool page_stays     = page.Ready() && page.Va() == FakeKfd::kVa && page.Cpu()[Get(ProgramId::Pack).at] == (k_upscaler_pack[0] & 0xffu);
			const bool buffer_stays   = buffer.Va() == FakeKfd::kVa && buffer.Size() == 4096 && buffer.Cpu()[0] == 7 && buffer.DupFd() >= 0;
			_exit(page_stays && buffer_stays && FakeKfd::The().freed == 0 ? 0 : 1);
		});
		static ControlPage page;
		static OwnedBuffer buffer;
		page_there   = &page;
		buffer_there = &buffer;
		buffer.Keep();
		if (!page.Open({}) || !buffer.Create(4096, false)) _exit(2);
		buffer.Cpu()[0] = 7;
		std::exit(3);
	}
	int status = 0;
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

PICTURE_TEST(GpuControlPageOpensOnce) { // several threads open it, others look: whoever sees it, sees all of it
	for (int round = 0; round < 50; round++) {
		FakeKfd::Install();
		ControlPage              page;
		std::vector<std::thread> threads;
		for (int i = 0; i < 3; i++) threads.emplace_back([&] { CHECK(page.Open({.transparent_ui_alpha_one = true})); });
		for (int i = 0; i < 2; i++) {
			threads.emplace_back([&] {
				while (!page.Ready()) std::this_thread::yield();
				const Program& last = Get(ProgramId::Stamp);
				CHECK(page.Va() == FakeKfd::kVa && std::memcmp(page.Cpu() + last.at, last.words.data(), last.words.size_bytes()) == 0);
				CHECK(page.Cpu()[Get(SetId::TransparentUi).at + 0x1fff] == 0x3c);
			});
		}
		for (auto& t: threads) t.join();
		CHECK(FakeKfd::The().created == 1);
	}
}

PICTURE_TEST(GpuTableRef) {
	FakeKfd::Install();
	ControlPage page;
	CHECK(page.Open({}));
	const TableRef at {SetId::Early, 5, 64};
	CHECK(page.TableVa(at) == FakeKfd::kVa + 0xB000 + 5 * 128 + 64 && page.Table(at) == page.Table(SetId::Early, 5) + 16);
}
