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
	explicit Fixture(bool prove = true, bool open = true): images(page, Board::Ops(), prove) {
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
	std::optional<SharedImages::Textures> Import(bool keep_output = false, bool marks = false) {
		ImageFiles files;
		for (size_t i = 0; i < Wire::kRegions; i++) {
			files.file[i]  = OwnedFd(memfd_create("picture-test-image", MFD_CLOEXEC));
			files.bytes[i] = 0x1000u * (i + 1);
		}
		output = FileOf(files.file[Wire::kOutput].Get());
		return images.Import(std::move(files), SomeLayout(), keep_output, marks);
	}
	void Done(uint64_t id, ImageWork work = ImageWork::Frame) { // (the GPU writes it)
		const uint64_t at = images.DoneAt(work, id);
		CHECK(at >= page.Va() + 0x2FE00 && at < page.Va() + 0x30400);
		*reinterpret_cast<volatile uint32_t*>(page.Cpu() + (at - page.Va())) = static_cast<uint32_t>(id);
	}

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
	CHECK(Board::The().freed == UpTo(6) && g_log.empty()); // without proof: at once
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
	Fixture        f;
	const uint64_t at = f.page.TableVa(Gpu::SetId::ImagesDone, 0);
	CHECK(f.images.DoneAt(ImageWork::Frame, 5) == at + 5 * 4 && f.images.DoneAt(ImageWork::Frame, 64 + 5) == at + 5 * 4);
	CHECK(f.images.DoneAt(ImageWork::EarlyCopies, 5) == at + (64 + 5) * 4); // (their ids are of another count)
	CHECK(f.images.DoneAt(ImageWork::Frame, 0) == 0); // no frame
	Fixture off(false);
	CHECK(off.images.DoneAt(ImageWork::Frame, 5) == 0);
	Fixture closed(true, false);
	CHECK(closed.images.DoneAt(ImageWork::Frame, 5) == 0);
}

// Kyty's own, for an upscaler without a server: one piece of memory, whose use is proven also where that of a server's images is not. It goes once the GPU is through.
PICTURE_TEST(ImagesOfKytys) {
	for (const bool prove: {true, false}) {
		Fixture          f(prove);
		auto&            kfd = PictureTests::FakeKfd::The();
		Gpu::OwnedBuffer memory;
		CHECK(memory.Create(0x200000, false) && f.images.Adopt(std::move(memory)) && memory.Va() == 0);
		f.images.Note(ImageWork::EarlyCopies, 5), f.images.Note(ImageWork::Frame, 7);
		CHECK(!f.images.Idle());
		const int freed = kfd.freed;
		CHECK(!f.images.Drop());
		f.Done(5, ImageWork::EarlyCopies);
		f.images.Reap();
		CHECK(kfd.freed == freed);
		f.Done(7);
		f.images.Reap();
		CHECK(kfd.freed == freed + 1 && f.images.Drop() && Board::The().freed.empty());
		// Nobody has used the next ones; and a frame that never comes is none that they wait for.
		for (const bool taken_back: {false, true}) {
			CHECK(memory.Create(0x200000, false) && f.images.Adopt(std::move(memory)));
			if (taken_back) f.images.Note(ImageWork::Frame, 9), f.images.TakeBack(ImageWork::Frame, 9);
			CHECK(f.images.Drop());
		}
		CHECK(kfd.freed == freed + 3);
		// A server's after them: its frames get an end mark only where somebody will ask for it. One of the former images' keeps its word.
		CHECK(memory.Create(0x200000, false) && f.images.Adopt(std::move(memory)));
		f.images.Note(ImageWork::Frame, 10);
		const uint64_t word = f.images.DoneAt(ImageWork::Frame, 10);
		f.Done(10);
		CHECK(f.images.Drop() && f.Import().has_value());
		f.images.Note(ImageWork::Frame, 11);
		CHECK((f.images.DoneAt(ImageWork::Frame, 11) != 0) == prove && word != 0);
		if (prove) f.Done(11);
		CHECK(f.images.Drop() && Board::The().freed.size() == 6);
	}
}

// A stopped server's images go once the GPU has passed every frame that uses them, of either count.
PICTURE_TEST(ImagesWaitForTheirReaders) {
	Fixture f;
	CHECK(f.Import(true).has_value());
	for (const uint64_t id: {6, 7, 8}) f.images.Note(ImageWork::Frame, id);
	f.images.Note(ImageWork::EarlyCopies, 8);
	f.Done(6), f.Done(8);
	g_log.clear();
	CHECK(!f.images.Drop() && f.images.OutputFile() == -1 && Board::The().freed.empty());
	CHECK(g_log.size() == 1 && g_log[0] == "{\"event\":\"hlx_deferred\",\"handles\":6,\"frames\":2}");
	g_now += 0.5;
	f.images.Reap();
	f.Done(8, ImageWork::EarlyCopies);
	f.images.Reap();
	CHECK(Board::The().freed.empty()); // (7 was on another of the game's queues: that 8 is through says nothing about it)
	f.Done(7);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6));
	CHECK(g_log.size() == 2 && g_log[1] == "{\"event\":\"hlx_deferred_free\",\"ms\":500}");
	f.images.Reap();
	CHECK(Board::The().freed.size() == 6);

	CHECK(f.Import().has_value());
	f.images.Note(ImageWork::Frame, 9);
	f.Done(9);
	CHECK(f.images.Drop()); // all have passed already
	CHECK(Board::The().freed == UpTo(12) && g_log.back() == "{\"event\":\"hlx_deferred_free\",\"ms\":0}");
}

// Commands that were thrown away use nothing: a stop waits for the frames before them, also one that was asked for in between.
PICTURE_TEST(ImagesOfCommandsThrownAway) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Note(ImageWork::Frame, 5);
	f.images.Note(ImageWork::Frame, 6), f.images.TakeBack(ImageWork::Frame, 6);
	f.images.Note(ImageWork::EarlyCopies, 5), f.images.TakeBack(ImageWork::EarlyCopies, 5);
	CHECK(!f.images.Idle());
	f.Done(5);
	CHECK(f.images.Idle());
	const uint64_t next = 5 + Gpu::kSlots;
	f.images.Note(ImageWork::Frame, 6), f.images.Note(ImageWork::Frame, 6 + Gpu::kSlots); // (6 is not through, and what comes in its place never goes to the GPU)
	f.images.TakeBack(ImageWork::Frame, 6 + Gpu::kSlots);
	CHECK(!f.images.Idle());
	f.Done(6);
	CHECK(f.images.Idle());
	f.images.Note(ImageWork::Frame, next), f.images.TakeBack(ImageWork::Frame, next), f.images.Note(ImageWork::Frame, next); // translated once more
	f.images.TakeBack(ImageWork::Frame, 5); // (not the one there now)
	CHECK(!f.images.Drop() && Board::The().freed.empty());
	f.images.TakeBack(ImageWork::Frame, next);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6));
}

// The kernel takes its time to free them. Another look at them meanwhile neither waits nor frees them again, and new images wait for the end of it.
PICTURE_TEST(ImagesAreFreedOnce) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Note(ImageWork::Frame, 5);
	f.images.Drop();
	f.Done(5);
	std::thread start;
	Board::The().while_freeing = [&] {
		f.images.Reap();
		start = std::thread([&f] { CHECK(f.Import().has_value()); });
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		CHECK(Board::The().at.size() == 6);
	};
	f.images.Reap();
	start.join();
	CHECK(Board::The().freed == UpTo(6) && Board::The().at.size() == 12 && Board::The().at[6] == Board::The().at[0]);
}

// Images the GPU may still get to: they are never freed, and those of the next servers lie elsewhere, for a while.
PICTURE_TEST(ImagesKept) {
	for (const bool prove: {false, true}) {
		Fixture   f(prove);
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
	f.Done(0xffffffc5ull);
	f.images.Note(ImageWork::Frame, 0x100000005ull); // in the same slot, and later, though smaller in the 32 bits the GPU writes
	f.images.Drop();
	CHECK(Board::The().freed.empty());
	f.Done(0x100000005ull);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6));
}

// Nothing is freed because time has passed. A new server's images wait 2 s for the memory of the former ones, then lie elsewhere; after half a minute those
// count as kept. Should the GPU get through them after all they go, and no longer count.
PICTURE_TEST(ImagesAreNeverFreedUnproven) {
	constexpr uint64_t kSet = 6 * 0x10000000ull;
	Fixture            f;
	CHECK(f.Import().has_value());
	f.images.Note(ImageWork::Frame, 4); // not passed for a long time
	f.images.Drop();
	double began = g_now;
	MonoSetSource([] { return g_now += 0.25; });
	const auto second = f.Import();
	CHECK(second && (*second)[0].Base40() == 0x640000000000ull + kSet && g_now - began >= 2.0 && g_now - began < 4.0 && Board::The().freed.empty());
	MonoSetSource([] { return g_now; });
	CHECK(f.images.Idle()); // (no frame of this one's yet)
	f.images.Note(ImageWork::Frame, 5); // nor this one
	f.images.Drop();
	g_now = began + 30;
	f.images.Reap();
	CHECK(Board::The().freed.empty() && g_log.back().starts_with("{\"event\":\"hlx_deferred\""));
	g_now += 3;
	f.images.Reap();
	CHECK(g_log.back() == "{\"event\":\"memory_kept\",\"what\":\"the upscaler's images\",\"why\":\"a lost end mark\",\"mib\":1,\"kept\":2}");
	CHECK(f.images.Full() && !f.Import() && Board::The().at.size() == 12 && Board::The().freed.empty());

	f.Done(4);
	f.images.Reap();
	CHECK(!f.images.Full() && Board::The().freed == UpTo(6) && g_log.back().starts_with("{\"event\":\"hlx_deferred_free\",\"ms\":3"));
	const auto third = f.Import(); // (the one that is kept is not waited for)
	CHECK(third && (*third)[0].Base40() == 0x640000000000ull);
	f.images.Note(ImageWork::Frame, 5 + Gpu::kSlots); // the slot's next frame, of this server: that it has passed says nothing about the former one,
	f.Done(5 + Gpu::kSlots);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6) && f.images.Idle());
	f.Done(5); // whose own mark does
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(12) && g_log.back().starts_with("{\"event\":\"hlx_deferred_free\""));
	CHECK(f.images.Drop() && Board::The().freed == UpTo(18));
}

// A frame is not through when, kSlots frames later, another one gets its word: from then on nobody can know when it is. The images count as in use until it is known
// that they stay, and that is said.
PICTURE_TEST(ImagesOfAFrameOvertaken) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Note(ImageWork::Frame, 5), f.images.Note(ImageWork::EarlyCopies, 6);
	f.Done(6, ImageWork::EarlyCopies);
	for (uint64_t id: {5, 6}) f.images.Note(id == 5 ? ImageWork::Frame : ImageWork::EarlyCopies, id + Gpu::kSlots);
	f.Done(5 + Gpu::kSlots), f.Done(6 + Gpu::kSlots, ImageWork::EarlyCopies);
	CHECK(!f.images.Idle() && !f.images.Drop());
	CHECK(g_log.back() == "{\"event\":\"hlx_deferred\",\"handles\":6,\"frames\":1}");
	g_now += 31;
	f.images.Reap();
	CHECK(g_log.back() == "{\"event\":\"memory_kept\",\"what\":\"the upscaler's images\",\"why\":\"a lost end mark\",\"mib\":1,\"kept\":1}");
	f.Done(5); // (too late: the word can also be that of a frame between the two)
	g_now += 1000;
	f.images.Reap();
	CHECK(Board::The().freed.empty() && f.Import().has_value() && f.images.Idle() && f.images.Drop() && Board::The().freed == UpTo(12, 7)); // the next ones have nothing of it
}

// The commands of a frame are still being written when its images are dropped and others are there: its mark goes to the words of its own.
PICTURE_TEST(ImagesMarksStayWithTheirSet) {
	Fixture f;
	CHECK(f.Import().has_value());
	f.images.Note(ImageWork::EarlyCopies, 5);
	const uint64_t at = f.images.DoneAt(ImageWork::EarlyCopies, 5);
	f.images.Drop();
	MonoSetSource([] { return g_now += 0.25; });
	CHECK(f.Import().has_value() && f.images.DoneAt(ImageWork::EarlyCopies, 5) == at && f.images.DoneAt(ImageWork::EarlyCopies, 6) == at + 4 + 3 * Gpu::kSlots * 4);
	f.Done(5, ImageWork::EarlyCopies);
	f.images.Reap();
	CHECK(Board::The().freed == UpTo(6));
}

// All places hold images that the GPU has yet to get through: a start waits until one is free, or it is known that none will be.
PICTURE_TEST(ImagesWaitForAPlace) {
	for (const bool passes: {false, true}) {
		Fixture f;
		MonoSetSource([] { return g_now += 0.05; });
		for (uint64_t id = 1; id <= Memory::kMostKept + 1; id++) {
			CHECK(f.Import().has_value());
			f.images.Note(ImageWork::Frame, id);
			f.images.Drop();
		}
		if (passes) f.Done(2);
		CHECK(f.Import().has_value() == passes && Board::The().freed.size() == (passes ? 6 : 0));
		if (passes) CHECK(Board::The().at.back() == 0x640000000000ull + 11 * 0x10000000ull);
	}
}

// Without proof at a stop the marks can be wanted all the same: who builds in the images between two frames asks whether the GPU is through them.
PICTURE_TEST(ImagesTellWhenTheyAreIdle) {
	Fixture f(false);
	CHECK(f.Import().has_value() && f.images.DoneAt(ImageWork::Frame, 5) == 0);
	f.images.Note(ImageWork::Frame, 5);
	CHECK(f.images.Idle() && f.images.Drop());
	CHECK(f.Import(false, true).has_value() && f.images.DoneAt(ImageWork::Frame, 5) != 0 && f.images.Idle());
	f.images.Note(ImageWork::Frame, 6), f.images.Note(ImageWork::EarlyCopies, 2);
	f.Done(6);
	CHECK(!f.images.Idle());
	f.Done(2, ImageWork::EarlyCopies);
	CHECK(f.images.Idle());
	f.images.Note(ImageWork::Frame, 7);
	CHECK(!f.images.Idle() && f.images.Drop() && Board::The().freed.size() == 12); // (a stop goes by its second, as ever)
}
