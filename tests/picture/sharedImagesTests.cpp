#include "graphics/picture/upscale/sharedImages.h"
#include "graphics/picture/base/base.h"
#include "picture/check.h"
#include "picture/fakeKfd.h"
#include "picture/fakeServer.h"

#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/stat.h>

using namespace Picture;
using namespace Picture::Upscale;
using PictureTests::SomeLayout;

namespace {
double                   g_now = 100;
std::vector<std::string> g_log;

// What the GPU's memory manager was asked for: handles are numbered from 1.
struct Board {
	std::vector<uint64_t> at;    // of each image mapped
	std::vector<uint64_t> freed; // handles, in order
	uint64_t              refuses = 0; // this one is not mapped
	std::function<void()> while_freeing;

	static Board& The() {
		static Board one;
		return one;
	}
	static SharedImages::Ops Ops() {
		The() = {};
		return {[](int fd, uint64_t va, uint64_t bytes, uint32_t format, uint32_t w, uint32_t h) -> std::optional<Gpu::Imported> {
			        const size_t i = The().at.size() % Wire::kRegions;
			        CHECK(fd >= 0 && bytes == 0x1000u * (i + 1) && format == 20 + i && w == 100 + i && h == 50 + i);
			        if (The().at.size() + 1 == The().refuses) return std::nullopt;
			        The().at.push_back(va);
			        return Gpu::Imported {The().at.size(), Gpu::LinearTexture(va, w, h, format)};
		        },
		        [](std::span<const uint64_t> handles) {
			        if (const auto also = std::exchange(The().while_freeing, nullptr)) also();
			        The().freed.insert(The().freed.end(), handles.begin(), handles.end());
		        }};
	}
};

ino_t FileOf(int fd) { // which file it is, whatever its number here
	struct stat s {};
	return fstat(fd, &s) == 0 ? s.st_ino : 0;
}

struct Fixture {
	explicit Fixture(bool defer = true, bool open = true): images(page, Board::Ops(), defer) {
		PictureTests::FakeKfd::Install();
		if (open) CHECK(page.Open({}));
		g_now = 100;
		g_log.clear();
		MonoSetSource([] { return g_now; });
		LogSetSink([](const char* line) { g_log.emplace_back(line); });
	}
	~Fixture() {
		MonoSetSource(nullptr);
		LogSetSink(nullptr);
	}
	std::optional<SharedImages::Textures> Import(bool keep_output = false) {
		ImageFiles files;
		for (size_t i = 0; i < Wire::kRegions; i++) {
			files.file[i]  = OwnedFd(memfd_create("picture-test-image", MFD_CLOEXEC));
			files.bytes[i] = 0x1000u * (i + 1);
		}
		output = FileOf(files.file[Wire::kOutput].Get());
		return images.Import(std::move(files), SomeLayout(), keep_output);
	}
	void Done(Reader reader, uint32_t id) { *page.Table(Gpu::SetId::RefDone, static_cast<uint32_t>(reader)) = id; } // (the GPU writes it)

	Gpu::ControlPage page;
	SharedImages     images;
	ino_t            output = 0; // the file of the last output image
};
std::vector<uint64_t> UpTo(uint64_t last, uint64_t first = 1) {
	std::vector<uint64_t> v;
	for (uint64_t i = first; i <= last; i++) v.push_back(i);
	return v;
}
} // namespace

PICTURE_TEST(ImagesImport) {
	Fixture   f(false);
	const int files = PictureTests::OpenFiles();
	const auto got  = f.Import();
	CHECK(got && f.images.OutputFile() == -1 && PictureTests::OpenFiles() == files);
	for (size_t i = 0; i < Wire::kRegions; i++) CHECK(Board::The().at[i] == 0x640000000000ull + i * 0x10000000ull && (*got)[i].Base40() == Board::The().at[i]);
	f.images.Drop();
	CHECK(Board::The().freed == UpTo(6) && g_log.empty()); // without deferral: at once
	f.images.Drop();
	CHECK(Board::The().freed.size() == 6);

	CHECK(f.Import(true) && f.output != 0 && FileOf(f.images.OutputFile()) == f.output && PictureTests::OpenFiles() == files + 1);
	f.images.Drop();
	CHECK(Board::The().freed == UpTo(12) && f.images.OutputFile() == -1 && PictureTests::OpenFiles() == files);

	Board::Ops();
	Board::The().refuses = 4; // one of them is not what was asked for: none stays
	CHECK(!f.Import(true) && Board::The().freed == UpTo(3) && f.images.OutputFile() == -1 && PictureTests::OpenFiles() == files);
}

PICTURE_TEST(ImagesMarks) {
	Fixture f;
	CHECK(f.images.Mark(Reader::Graphics, 5) == f.page.TableVa(Gpu::SetId::RefDone, 0));
	CHECK(f.images.Mark(Reader::Compute, 5) == f.page.TableVa(Gpu::SetId::RefDone, 1));
	CHECK(f.images.Mark(Reader::EarlyGraphics, 5) == f.page.TableVa(Gpu::SetId::RefDone, 2));
	CHECK(f.images.Mark(Reader::EarlyCompute, 5) == f.page.TableVa(Gpu::SetId::RefDone, 3));
	CHECK(f.images.Mark(Reader::Graphics, 0) == 0); // no frame
	f.images.Mark(Reader::Graphics, 6); // its commands are thrown away: a stop waits for frame 5 again, unless a later one has come
	f.images.Unmark(Reader::Graphics, 6, 5);
	CHECK(f.images.Latest(Reader::Graphics) == 5 && f.images.Latest(Reader::Compute) == 5);
	f.images.Mark(Reader::Graphics, 7);
	f.images.Unmark(Reader::Graphics, 6, 5);
	CHECK(f.images.Latest(Reader::Graphics) == 7);
	Fixture off(false);
	CHECK(off.images.Mark(Reader::Graphics, 5) == 0);
	Fixture closed(true, false);
	CHECK(closed.images.Mark(Reader::Graphics, 5) == 0);
}

// A stopped server's images go once the GPU has passed the last user of every kind.
PICTURE_TEST(ImagesWaitForTheirReaders) {
	Fixture f;
	CHECK(f.Import(true).has_value());
	f.images.Mark(Reader::Graphics, 8);
	f.images.Mark(Reader::Graphics, 7); // (an earlier frame, noted late)
	f.images.Mark(Reader::EarlyGraphics, 9);
	f.Done(Reader::Graphics, 7);
	f.Done(Reader::EarlyGraphics, 9);
	g_log.clear();
	f.images.Drop();
	CHECK(f.images.OutputFile() == -1 && Board::The().freed.empty());
	CHECK(g_log.size() == 1 && g_log[0] == "{\"event\":\"hlx_deferred\",\"handles\":6,\"ref\":[8,0,9,0],\"done\":[7,0,9,0]}");
	g_now += 0.5;
	f.images.Reap();
	CHECK(Board::The().freed.empty());
	f.Done(Reader::Graphics, 8);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6));
	CHECK(g_log.size() == 2 && g_log[1] == "{\"event\":\"hlx_deferred_free\",\"ms\":500,\"evicted\":0,\"ref\":[8,0,9,0],\"done\":[8,0,9,0]}");
	f.images.Reap();
	CHECK(Board::The().freed.size() == 6);

	CHECK(f.Import().has_value());
	f.images.Drop(); // all have passed already
	CHECK(Board::The().freed == UpTo(12) && g_log.back() == "{\"event\":\"hlx_deferred_free\",\"ms\":0,\"evicted\":0,\"ref\":[8,0,9,0],\"done\":[8,0,9,0]}");
}

// The kernel takes its time to free them. Another look at them meanwhile neither waits nor frees them again, and new images, which go to the same
// addresses, wait for the end of it.
PICTURE_TEST(ImagesAreFreedOnce) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Mark(Reader::Graphics, 5);
	f.images.Drop();
	f.Done(Reader::Graphics, 5);
	std::thread start;
	Board::The().while_freeing = [&] {
		f.images.Reap();
		start = std::thread([&f] { CHECK(f.Import().has_value()); });
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		CHECK(Board::The().at.size() == 6);
	};
	f.images.Reap();
	start.join();
	CHECK(Board::The().freed == UpTo(6) && Board::The().at.size() == 12);
}

// Images the GPU may still get to: they are never freed, and those of the next servers lie elsewhere, for a while.
PICTURE_TEST(ImagesKept) {
	for (const bool defer: {false, true}) {
		Fixture   f(defer);
		const int files = PictureTests::OpenFiles();
		f.images.Keep(); // there are none
		CHECK(g_log.empty());
		constexpr uint64_t kSet = 6 * 0x10000000ull;
		for (uint64_t set = 0; set < Memory::kMostKept; set++) {
			const auto got = f.Import(true);
			CHECK(!f.images.Full() && got && (*got)[0].Base40() == 0x640000000000ull + set * kSet && (*got)[5].Base40() == 0x640000000000ull + set * kSet + 5 * 0x10000000ull);
			f.images.Drop(); // (an ordinary stop: the addresses are used again)
			CHECK(Board::The().freed.size() == 6 * (set + 1));
			CHECK(f.Import(true).has_value() && Board::The().at.back() == 0x640000000000ull + set * kSet + 5 * 0x10000000ull);
			f.images.Keep();
			CHECK(f.images.OutputFile() == -1 && g_log.back() == "{\"event\":\"memory_kept\",\"what\":\"the upscaler's images\",\"why\":\"a lost end mark\",\"mib\":1,\"kept\":" + std::to_string(set + 1) + "}");
			f.images.Drop();
			f.images.Reap();
			CHECK(Board::The().freed.size() == 6 * (set + 1) && PictureTests::OpenFiles() == files);
		}
		const size_t mapped = Board::The().at.size();
		CHECK(f.images.Full() && !f.Import() && Board::The().at.size() == mapped);
	}
}

PICTURE_TEST(ImagesFrameIdsWrap) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Mark(Reader::Graphics, 0x0fffffff0ull);
	f.Done(Reader::Graphics, 0xfffffff0u);
	f.images.Mark(Reader::Graphics, 0x100000003ull); // later, though smaller in the 32 bits the GPU writes
	f.images.Drop();
	CHECK(Board::The().freed.empty());
	f.Done(Reader::Graphics, 3);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6));
}

// The wait has an end: 10 s, and 2 s for a new server's images at the same addresses.
PICTURE_TEST(ImagesDoNotWaitForEver) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Mark(Reader::Compute, 4); // never passed
	f.images.Drop();
	g_now += 10.0;
	f.images.Reap();
	CHECK(Board::The().freed.empty());
	g_now += 0.1;
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6) && g_log.back().starts_with("{\"event\":\"hlx_deferred_free\",\"ms\":10100,\"evicted\":1,"));

	CHECK(f.Import().has_value());
	f.images.Drop();
	const double began = g_now;
	MonoSetSource([] { return g_now += 0.25; });
	CHECK(f.Import().has_value());
	CHECK(Board::The().freed == UpTo(12) && g_now - began >= 2.0 && g_now - began < 4.0 && g_log.back().find("\"evicted\":1,") != std::string::npos);
}
