// QSSR beside a running title (graphics/picture/upscale/qssr/host.h) with a made-up library: its states, its command buffers and their life, what it refuses, and
// a packet as a picture for it. A part of picture_qssr_module_tests, so all of it runs with KYTY_AGC_WORDS=1 too.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "graphics/native_gpu/libraryCall.h"
#include "graphics/picture/adapters/pssr/qssrInputs.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/upscale/qssr/check.h"
#include "graphics/picture/upscale/qssr/dispatchLook.h"
#include "graphics/picture/upscale/qssr/host.h"
#include "graphics/picture/upscale/qssr/lookByItself.h"
#include "common/childLauncher.h"
#include "libs/agcWords.h"
#include "PictureQssrMadeUp.h"

namespace {
using namespace QssrTest;
using Picture::Upscale::Reach;
using Picture::Upscale::Recorded;
using Answer = Recorded::Answer;
using Phase  = Host::Phase;
using Picture::Size;

constexpr Size kOutput = {1920, 1080};

Inputs::Image Image(uint64_t at, Size size, uint32_t format) {
	const auto    t = Picture::Gpu::LinearTexture(at << 32u, size.w, size.h, format);
	Inputs::Image words;
	std::copy(std::begin(t.fields), std::end(t.fields), words.begin());
	return words;
}
Inputs Good() {
	Inputs in;
	in.output         = Image(1, kOutput, 71);
	in.color          = Image(2, {1280, 720}, 71);
	in.motion         = Image(3, {1280, 720}, 29);
	in.depth          = Image(4, {1280, 720}, 22);
	in.render         = {1280, 720};
	in.near_plane     = 0.1f;
	in.far_plane      = 100;
	in.reversed_depth = true;
	return in;
}
Inputs With(const std::function<void(Inputs&)>& change) {
	Inputs in = Good();
	change(in);
	return in;
}

std::string Written(const std::function<void(std::FILE*)>& by) { // into a file of its own
	std::FILE* const out = std::tmpfile();
	by(out);
	std::string all(static_cast<size_t>(std::ftell(out)), 0);
	std::rewind(out);
	all.resize(std::fread(all.data(), 1, all.size(), out));
	std::fclose(out);
	return all;
}
std::string RoomForAll(uint64_t /*bytes*/) {
	return {};
}

// A folder with a made-up copy, and hosts for it: one after the other, as one run after the other.
class QssrHost: public testing::Test {
protected:
	void SetUp() override {
		TheFake() = {};
		if (Libs::Graphics::AgcWords::On()) {
			ASSERT_EQ(Libs::Graphics::AgcWords::Gen5::AgcInit(nullptr, 11), 0); // the title begins to draw
		}
		const Bytes file = Usual().ResizesItself().File();
		KnownBuild  build = Recognise(file, {}).build;
		build.build_text = "1.2.3.4 build 5";
		build.tested     = true;
		store_.emplace(place_.root / "qssr", std::vector {build});
		std::ofstream(place_.root / "game" / kLibraryName, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
		ASSERT_EQ(store_->TakeFrom(place_.root / "game", How::GameStart).step, Taken::Step::Stored);
		Checked(true);
	}
	void Checked(bool yes, uint32_t resize = kResizeRule) { // as --qssr-check leaves it
		ASSERT_EQ(store_->KeepContextSizes(store_->Load().library->build.checksum, {.kyty = "abc123", .sizes = {}, .dispatch_rule = yes ? kDispatchRule : 0, .resize_rule = resize}), "");
	}
	void TearDown() override {
		if (host_) EndAll();
	}
	Host& New(Block::For memory = Block::For::Processor) {
		host_.reset();
		host_.emplace(*store_, Functions(), "TEST00001", memory);
		return *host_;
	}
	Host& Running() {
		Host& host = New();
		EXPECT_EQ(host.Start({.output = kOutput}, RoomForAll), "");
		return host;
	}
	void EndAll() {
		for (uint64_t frame = 1; frame < 100; frame++) host_->Passed(frame, true);
		EXPECT_TRUE(host_->Stop());
	}

	Place                place_;
	std::optional<Store> store_;
	std::optional<Host>  host_;
};

TEST_F(QssrHost, RunsAPictureAndStops) {
	Host& host = New();
	EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::NotRunning);
	uint64_t asked = 0;
	EXPECT_EQ(host.Start({.output = kOutput}, [&](uint64_t bytes) { asked = bytes; return std::string(); }), "");
	EXPECT_EQ(asked, kFakeContext + 0x10000 + 8 * 0x10000);
	EXPECT_EQ(host.Now(), Phase::Running);
	EXPECT_EQ(host.Start({.output = kOutput}, RoomForAll), "it runs already");
	ASSERT_TRUE(store_->LastMark());
	EXPECT_EQ(store_->LastMark()->title, "TEST00001");

	const Recorded first = host.Record(Good(), 1, false);
	ASSERT_EQ(first.answer, Answer::Ready) << first.error;
	EXPECT_TRUE(first.reset) << "the first picture begins a history, asked or not";
	EXPECT_TRUE(TheFake().reset);
	EXPECT_EQ(first.dwords, 12288u);
	EXPECT_EQ(first.address % 256, 0u);
	const auto* const words = reinterpret_cast<const uint32_t*>(first.address);
	EXPECT_EQ(words[1], kFakeMark + 1);
	EXPECT_EQ(words[first.dwords - 1], kFakeMark + 1);
	EXPECT_EQ(words[first.dwords], 0u) << "past its end";
	EXPECT_EQ(TheFake().last.width, 1280u);
	EXPECT_EQ(TheFake().last.flags, 1u);
	EXPECT_EQ(TheFake().last.exposure, nullptr);

	const Reach& reach = host.MayTouch();
	ASSERT_EQ(reach.writes.size(), 1u);
	const auto& context = reach.writes[0];
	EXPECT_EQ(context.bytes, kFakeContext);
	EXPECT_FALSE(first.address < context.va + context.bytes && first.address + 4ull * first.dwords > context.va) << "the commands are not theirs to write";
	ASSERT_EQ(reach.library.size(), 2u); // (read-only data and data; not the code)
	EXPECT_EQ(reach.library[1].va - reach.library[0].va, MadeUp::kData - MadeUp::kReadOnly);

	const Recorded second = host.Record(Good(), 2, false);
	ASSERT_EQ(second.answer, Answer::Ready);
	EXPECT_FALSE(second.reset);
	EXPECT_NE(second.address, first.address);
	EXPECT_TRUE(host.Record(Good(), 3, true).reset);
	EXPECT_EQ(host.Owed(), 3u);

	EXPECT_FALSE(host.Stop()) << "the GPU may still read them";
	EXPECT_EQ(host.Record(Good(), 4, false).answer, Answer::NotRunning);
	EXPECT_EQ(words[1], kFakeMark + 1);
	EXPECT_TRUE(store_->LastMark()) << "a hang now would be a bad end";
	host.Passed(1, true);
	host.Passed(3, true);
	EXPECT_FALSE(host.Stop());
	host.Passed(2, true);
	host.Passed(2, true);
	host.Passed(77, true);
	EXPECT_TRUE(host.Stop());
	EXPECT_TRUE(host.Stop());
	EXPECT_EQ(host.Now(), Phase::Off);
	EXPECT_FALSE(store_->LastMark());

	// The library stays, and a new context begins a new history.
	EXPECT_EQ(host.Start({.output = kOutput}, RoomForAll), "");
	EXPECT_TRUE(host.Record(Good(), 5, false).reset);
}

// A translation that is thrown away and made again gets the commands that are there: the library is not asked twice.
TEST_F(QssrHost, AFrameHasOneBuffer) {
	Host&          host  = Running();
	const Recorded first = host.Record(Good(), 1, false), again = host.Record(Good(), 1, false);
	EXPECT_EQ(again.answer, Answer::Ready);
	EXPECT_EQ(again.address, first.address);
	EXPECT_TRUE(again.reset);
	EXPECT_EQ(TheFake().calls, 1);
	EXPECT_EQ(host.Record(With([](Inputs& in) { in.jitter[0] = 0.5f; }), 1, false).answer, Answer::Refused);
	EXPECT_EQ(host.Owed(), 1u) << "the buffer was given away";
	ASSERT_FALSE(host.Record(Good(), 2, false).reset);
	EXPECT_EQ(host.Record(Good(), 2, true).answer, Answer::Refused) << "without the reset that is asked now";
	// It never ran: the next one has no last picture.
	host.Passed(2, false);
	EXPECT_TRUE(host.Record(Good(), 3, false).reset);
	EXPECT_FALSE(host.Record(Good(), 4, false).reset);
	host.Passed(99, false); // (not one of its)
	EXPECT_FALSE(host.Record(Good(), 5, false).reset);
}

TEST_F(QssrHost, EightBuffersAndThenBusy) {
	Host&                 host = Running();
	std::vector<uint64_t> at;
	for (uint64_t frame = 1; frame <= 8; frame++) at.push_back(host.Record(Good(), frame, false).address);
	std::sort(at.begin(), at.end());
	for (size_t i = 1; i < at.size(); i++) EXPECT_GE(at[i] - at[i - 1], 12288u * 4u);
	EXPECT_EQ(host.Record(Good(), 9, false).answer, Answer::Busy);
	EXPECT_EQ(host.Owed(), 8u);
	EXPECT_EQ(host.Record(Good(), 5, false).answer, Answer::Ready) << "one that is there needs no other";
	host.Passed(4, true);
	const Recorded next = host.Record(Good(), 10, false);
	EXPECT_EQ(next.answer, Answer::Ready);
	EXPECT_TRUE(next.reset) << "frame 9 is missing";
}

// A label among the commands has its value once the GPU has run them. The next picture in that buffer must not find it, or its wait passes at once.
TEST_F(QssrHost, ABufferThatIsUsedAgainIsZero) {
	Host&      host  = Running();
	const auto label = [](const Recorded& r) { return reinterpret_cast<uint64_t*>(r.address + kFakeLabel * sizeof(uint32_t)); };
	for (uint64_t frame = 1; frame <= 8; frame++) {
		const Recorded r = host.Record(Good(), frame, false);
		ASSERT_EQ(r.answer, Answer::Ready) << r.error;
		EXPECT_EQ(*label(r), 0u);
		*label(r) = 1; // (as the GPU)
	}
	for (uint64_t frame = 1; frame <= 8; frame++) host.Passed(frame, true);
	const Recorded ninth = host.Record(Good(), 9, false);
	ASSERT_EQ(ninth.answer, Answer::Ready) << ninth.error;
	EXPECT_EQ(*label(ninth), 0u) << "it has the value of a picture before";
	*label(ninth) = 1;
	const Recorded again = host.Record(Good(), 9, false);
	EXPECT_EQ(again.address, ninth.address);
	EXPECT_EQ(*label(again), 1u) << "commands that the GPU may be running were touched";
}

TEST_F(QssrHost, ARefusedPictureIsOnlyThat) {
	Host& host = Running();
	EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::Ready);
	const Recorded wrong = host.Record(With([](Inputs& in) { in.pre_exposure = 0; }), 2, false);
	EXPECT_EQ(wrong.answer, Answer::Refused);
	EXPECT_EQ(wrong.error, "the exposure is not positive");
	EXPECT_EQ(TheFake().calls, 1) << "Sony's code got it";
	EXPECT_TRUE(host.Record(Good(), 3, false).reset);
	TheFake().now       = Fake::Refuses;
	const Recorded theirs = host.Record(Good(), 4, false);
	TheFake().now       = Fake::Right;
	EXPECT_EQ(theirs.answer, Answer::Refused);
	EXPECT_EQ(theirs.error, "an image does not suit it (0x8a8a000b)");
	EXPECT_EQ(host.Owed(), 2u);
	EXPECT_EQ(host.Now(), Phase::Running);
	EXPECT_TRUE(host.Record(Good(), 5, false).reset);
	EXPECT_EQ(host.Record(Good(), 0, false).answer, Answer::Refused);
}

TEST_F(QssrHost, ALibraryThatGoesAstrayIsNotCalledAgain) {
	const struct {
		Fake::Way   way;
		const char* says;
	} ways[] = {{Fake::WritesTooFew, "it did not write the 12288 words"}, {Fake::WantsRoom, "it wanted more room"}, {Fake::WantsMemory, "16384 bytes of direct memory"}};
	for (const auto& w: ways) {
		Host& host = Running();
		EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::Ready);
		TheFake().now        = w.way;
		const Recorded wrong = host.Record(Good(), 2, false);
		TheFake().now        = Fake::Right;
		const int calls      = TheFake().calls;
		EXPECT_EQ(wrong.answer, Answer::Broken);
		EXPECT_NE(wrong.error.find(w.says), std::string::npos) << wrong.error;
		EXPECT_EQ(host.Now(), Phase::Broken);
		EXPECT_EQ(host.Record(Good(), 3, false).answer, Answer::Broken);
		EXPECT_EQ(host.Owed(), 1u);
		EXPECT_FALSE(host.Stop()) << "frame 1 is with the GPU";
		host.Passed(1, true);
		EXPECT_TRUE(host.Stop());
		EXPECT_EQ(host.Start({.output = kOutput}, RoomForAll), wrong.error);
		EXPECT_EQ(TheFake().calls, calls);
		EXPECT_FALSE(store_->LastMark());
	}
}

TEST_F(QssrHost, EveryStartThatFailsSaysWhyAndLeavesNothing) {
	const auto why = [](Host& host, Host::Ask ask = {.output = kOutput}) {
		const std::string wrong = host.Start(ask, RoomForAll);
		EXPECT_EQ(host.Now(), wrong.empty() ? Phase::Running : Phase::Off);
		return wrong;
	};
	Host& host = New();
	EXPECT_EQ(why(host, {.output = {1921, 1080}}), "it cannot make a picture of this size");
	EXPECT_EQ(why(host, {.output = kOutput, .color_space = 2}), "there is no such color space or profile");
	EXPECT_EQ(host.Start({.output = kOutput}, [](uint64_t) { return std::string("no room beside this game"); }), "no room beside this game");
	EXPECT_FALSE(store_->LastMark());
	EXPECT_EQ(why(host), "") << "after a failure it can be started";
}
TEST_F(QssrHost, AStartWithoutWhatItNeeds) {
	// There is no GPU here: what the GPU cannot see is not given to it.
	EXPECT_EQ(New(Block::For::Gpu).Start({.output = kOutput}, RoomForAll), "the GPU cannot read the library where it is");
	EXPECT_FALSE(store_->LastMark());
	EXPECT_EQ(Block::Take(0x4000, 256, Block::For::Gpu, "test").error, "there is no room for 16384 bytes that the GPU can use");

	std::filesystem::create_directories(place_.root / "none");
	host_.reset();
	host_.emplace(Store(place_.root / "none", {}), Functions(), "TEST00001", Block::For::Processor);
	EXPECT_EQ(host_->Start({.output = kOutput}, RoomForAll), "there is no copy of it");

	std::filesystem::create_directories(place_.root / "qssr" / "state.json.tmp" / "in the way"); // (it is written under that name first)
	const std::string wrong = New().Start({.output = kOutput}, RoomForAll);
	EXPECT_EQ(wrong.rfind("the mark of this run cannot be written: ", 0), 0u) << wrong;
}

// None of its code runs before the look at its dispatch has been as it should be.
TEST_F(QssrHost, ACopyThatIsNotCheckedDoesNotRun) {
	Checked(false);
	const std::string why = "this copy has not passed its check yet (Kyty makes it by itself at the start of a game; by hand: kyty_emulator --qssr-check)";
	const auto state = place_.root / "qssr" / "state.json", kept = place_.root / "kept";
	std::filesystem::create_hard_link(state, kept); // (a write puts another file in its place)
	EXPECT_EQ(New().Start({.output = kOutput}, RoomForAll), why);
	EXPECT_FALSE(store_->LastMark());
	EXPECT_TRUE(std::filesystem::equivalent(state, kept)) << "nothing runs, so there is nothing to mark, not even for a moment";
	std::filesystem::remove(state);
	EXPECT_EQ(host_->Start({.output = kOutput}, RoomForAll), why);
	EXPECT_FALSE(std::filesystem::exists(state));
	Checked(true);
	bool marked = false;
	EXPECT_EQ(host_->Start({.output = kOutput}, [&](uint64_t) { return marked = store_->LastMark().has_value(), std::string(); }), "");
	EXPECT_TRUE(marked) << "before it runs";
}

// A yes by another rule is none: the bare `true` of the first one, or another number.
TEST_F(QssrHost, AYesByAnotherRuleIsNone) {
	const auto        file = place_.root / "qssr" / "state.json";
	std::ifstream     in(file);
	const std::string kept {std::istreambuf_iterator<char>(in), {}}, name = "\"dispatch_checked\": ", now = name + std::to_string(kDispatchRule);
	const size_t      at = kept.find(now);
	ASSERT_NE(at, std::string::npos) << kept;
	const auto start = [&](const std::string& value) {
		std::ofstream(file, std::ios::trunc) << std::string(kept).replace(at, now.size(), name + value);
		return New().Start({.output = kOutput}, RoomForAll);
	};
	for (const std::string& other: {std::string("true"), std::string("1"), std::to_string(kDispatchRule + 1), std::string("\"2\"")}) {
		EXPECT_EQ(start(other), "this copy has not passed its check yet (Kyty makes it by itself at the start of a game; by hand: kyty_emulator --qssr-check)") << other;
	}
	EXPECT_EQ(start(std::to_string(kDispatchRule)), "");
}

// A signal ends the process once the GPU is idle: whatever was still owed, the next run starts.
TEST_F(QssrHost, ASignalWithAnIdleGpuIsAnEndInOrder) {
	Host& host = Running();
	EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::Ready);
	EXPECT_TRUE(store_->LastMark());
	host.EndsWithTheGpuIdle();
	EXPECT_FALSE(store_->LastMark());
	EXPECT_EQ(host.Owed(), 1u) << "nothing is given back";
}
// In each phase. While it starts the library's own code runs, for the first time perhaps: a GPU without work says nothing of whether that comes to an end.
TEST_F(QssrHost, AnIdleGpuEndsOnlyAContextThatRan) {
	Host& host = New();
	host.EndsWithTheGpuIdle(); // Off
	EXPECT_FALSE(store_->LastMark());
	Phase at_start = Phase::Off;
	bool  marked   = false;
	ASSERT_EQ(host.Start({.output = kOutput}, [&](uint64_t) {
		host.EndsWithTheGpuIdle(); // as from another thread, with this one in the library
		return at_start = host.Now(), marked = store_->LastMark().has_value(), std::string();
	}), "");
	EXPECT_EQ(at_start, Phase::Starting);
	EXPECT_TRUE(marked) << "the next run is to know of it";
	EXPECT_TRUE(store_->LastMark());

	EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::Ready);
	EXPECT_FALSE(host.Stop()) << "a picture is owed";
	EXPECT_EQ(host.Now(), Phase::Stopping);
	EXPECT_TRUE(store_->LastMark());
	host.EndsWithTheGpuIdle();
	EXPECT_FALSE(store_->LastMark());

	Host& breaks = Running();
	TheFake().now = Fake::WantsRoom;
	EXPECT_EQ(breaks.Record(Good(), 1, false).answer, Answer::Broken);
	TheFake().now = Fake::Right;
	breaks.EndsWithTheGpuIdle();
	EXPECT_TRUE(store_->LastMark()) << "that was no end in order";
}

TEST_F(QssrHost, ARunThatEndedBadlyIsNotRepeatedByItself) {
	ASSERT_EQ(store_->Mark("TEST00002"), ""); // the last run, killed
	const std::string since = store_->LastMark()->since;
	Host& host = New();
	EXPECT_EQ(host.Start({.output = kOutput}, RoomForAll), "the last run with QSSR did not end cleanly");
	EXPECT_TRUE(store_->LastMark()) << "a refused start is no answer of the player's";
	EXPECT_EQ(host.Start({.output = kOutput, .although = "1"}, RoomForAll), "the last run with QSSR did not end cleanly") << "that names no run";
	EXPECT_EQ(host.Start({.output = kOutput, .although = since}, RoomForAll), "");
	EXPECT_EQ(store_->LastMark()->title, "TEST00001");
	EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::Ready);
}

// RECORD records, MARK passes, and a third thread stops: the context is there for as long as a picture is owed. (The fake dispatch writes into it.)
TEST_F(QssrHost, StopsUnderAStreamOfPictures) {
	Host& host = Running();
	for (int turn = 0; turn < 20; turn++) {
		std::atomic<uint64_t> recorded {0}, passed {0};
		std::atomic<bool>     over {false};
		int                   ready = 0, bad = 0;
		std::thread           record([&] {
			for (uint64_t frame = 1;; frame++) {
				const Recorded r = host.Record(Good(), frame, false);
				if (r.answer == Answer::NotRunning) break;
				if (r.answer == Answer::Ready) {
					bad += reinterpret_cast<const uint32_t*>(r.address)[1] >> 1u != kFakeMark >> 1u ? 1 : 0;
					ready++;
				} else if (r.answer != Answer::Busy) {
					bad++;
				}
				recorded.store(frame);
			}
			over.store(true);
		});
		std::thread mark([&] {
			while (!over.load() || passed.load() < recorded.load()) {
				if (passed.load() < recorded.load()) host.Passed(passed.fetch_add(1) + 1, true);
			}
		});
		while (recorded.load() < 50) std::this_thread::yield();
		while (!host.Stop()) std::this_thread::yield();
		record.join();
		mark.join();
		EXPECT_EQ(bad, 0);
		EXPECT_GT(ready, 0);
		EXPECT_EQ(host.Owed(), 0u);
		ASSERT_EQ(host.Start({.output = kOutput}, RoomForAll), "");
	}
}

// ---- "Upscale to" below the output ----
constexpr Size kFull = {3840, 2160}, kLess = {2560, 1440};
Inputs ToFull() {
	return With([](Inputs& in) { in.output = Image(1, kFull, 36); });
}
Host::Ask Smaller(bool itself, uint32_t format = 36) {
	return {.output = kFull, .makes = kLess, .format = format, .resizes_itself = itself};
}
Size OutputOf(const Libs::LibPsml::Mfsr2::ContextParameters& p) {
	return {p.width, p.height};
}
std::string LineOf(const char* event) { // the last one
	const std::string begins = std::string("{\"event\":\"") + event + "\"";
	const auto        at     = std::find_if(Lines().rbegin(), Lines().rend(), [&](const std::string& l) { return l.find(begins) != std::string::npos; });
	return at != Lines().rend() ? *at : "";
}
bool Has(const std::string& line, const std::string& what) {
	return line.find(what) != std::string::npos;
}

// The library's own: a context for the game's output whose network makes less, and the picture goes into the game's image.
TEST_F(QssrHost, ItsOwnResizing) {
	Logged   logged;
	Host&    host  = New();
	uint64_t asked = 0;
	ASSERT_EQ(host.Start(Smaller(true), [&](uint64_t bytes) { asked = bytes; return std::string(); }), "");
	const auto& f = TheFake();
	EXPECT_EQ(f.creates, 1);
	EXPECT_EQ(OutputOf(f.asked), kFull);
	EXPECT_EQ((Size {f.more.network_width, f.more.network_height}), kLess);
	EXPECT_EQ(std::vector<int64_t>({f.more.version, f.more.filter, f.more.own_exposure, f.more.memory_outside}), std::vector<int64_t>({4, -1, 1, 0})) << "all else as the plain calls have it";
	EXPECT_EQ(f.more.weights, nullptr);
	EXPECT_EQ(asked, FakeResizing(kLess) + 0x10000 + 8 * 0x10000) << "no image of Kyty's";
	EXPECT_FALSE(host.Leaves().in_image);
	EXPECT_EQ(host.Leaves().size, kLess);
	const std::string line = LineOf("qssr_resize");
	EXPECT_TRUE(Has(line, R"("way":"own","asked":"own","network":[2560,1440],"output":[3840,2160])")) << line;
	EXPECT_TRUE(Has(line, "\"context_bytes_own\":" + std::to_string(FakeResizing(kLess)) + ",\"context_bytes_kyty\":3686400,\"image_bytes\":0")) << line;
	EXPECT_TRUE(Has(line, R"("not_own":"")")) << line;

	const Inputs in = ToFull();
	EXPECT_EQ(host.Record(in, 1, false).answer, Answer::Ready);
	EXPECT_EQ(f.last.width, 1280u);
	// The picture is not above what the network makes, and not under a fifth of the output.
	const auto why = [&](Size render) {
		Inputs other = in;
		other.render = render, other.color = Image(2, kFull, 71), other.motion = Image(3, kFull, 29), other.depth = Image(4, kFull, 22);
		const Recorded r = host.Record(other, 2, false);
		host.Passed(2, true);
		return r.error;
	};
	EXPECT_EQ(why(kLess), "");
	EXPECT_EQ(why({2568, 1440}), "the picture is larger than the output, or empty");
	EXPECT_EQ(why({768, 432}), "");
	EXPECT_EQ(why({760, 432}), "the picture is smaller than a fifth of the output");
	Inputs small = in;
	small.output = Image(1, kLess, 36);
	EXPECT_EQ(host.Record(small, 3, false).error, "the output image is too small");
}

// Kyty's: the library makes the smaller picture as its output, in an image of Kyty's. It is what an unset switch gets.
TEST_F(QssrHost, ResizingLeftToKyty) {
	for (const auto& [format, is, bytes]: {std::tuple {36u, 36u, 240ull << 16u}, {50u, 50u, 240ull << 16u}, {71u, 71u, 460ull << 16u}, {56u, 71u, 460ull << 16u}}) {
		Logged   logged;
		Host&    host  = New();
		uint64_t asked = 0;
		ASSERT_EQ(host.Start(Smaller(false, format), [&](uint64_t b) { asked = b; return std::string(); }), "");
		EXPECT_EQ(TheFake().creates, 0);
		const auto& leaves = host.Leaves();
		ASSERT_TRUE(leaves.in_image);
		EXPECT_EQ(leaves.size, kLess);
		EXPECT_EQ(Picture::Gpu::SizeOf(leaves.image), kLess);
		EXPECT_EQ(Picture::Gpu::FormatOf(leaves.image), is);
		EXPECT_EQ(static_cast<uint32_t>(leaves.image.TileMode()), 27u);
		EXPECT_FALSE(leaves.image.MetaCompress());
		const uint64_t at = leaves.image.Base40(), context = host.MayTouch().writes[0].va;
		EXPECT_EQ(at % 0x10000, 0u);
		const std::string line = LineOf("qssr_resize");
		EXPECT_TRUE(Has(line, R"("way":"kyty","asked":"kyty","network":[2560,1440],"output":[3840,2160])")) << line;
		EXPECT_TRUE(Has(line, "\"context_bytes_own\":" + std::to_string(FakeResizing(kLess)) + ",\"context_bytes_kyty\":3686400,\"image_bytes\":" + std::to_string(bytes) + ",")) << line;

		const Inputs   in    = ToFull();
		const Recorded first = host.Record(in, 1, false);
		ASSERT_EQ(first.answer, Answer::Ready) << first.error;
		EXPECT_GE(at, first.address + 8 * 0x10000) << "it is behind all of the commands";
		EXPECT_EQ(asked, at + bytes - context + 0x10000) << "and in the memory that was asked for, to its end";
		*reinterpret_cast<volatile uint8_t*>(at + bytes - 1) = 1;
		EXPECT_EQ(host.Record(in, 1, false).address, first.address) << "a frame is known by the game's picture";
		EXPECT_EQ(host.MayTouch().writes.size(), 1u) << "no command writes there, only programs do";
		EndAll();
		EXPECT_FALSE(host.Leaves().in_image);
	}
}
TEST_F(QssrHost, KytysImageIsTheLibrarysOutput) {
	Host& host = New();
	ASSERT_EQ(host.Start(Smaller(false), RoomForAll), "");
	Inputs                in = ToFull();
	in.output                = {}; // (the game's image is the caller's matter)
	EXPECT_EQ(host.Record(in, 1, false).answer, Answer::Ready);
	in.render = {2568, 1440};
	EXPECT_EQ(host.Record(in, 2, false).error, "the picture is larger than the output, or empty");
	in        = ToFull();
	in.color  = Inputs::Image {};
	std::copy(std::begin(host.Leaves().image.fields), std::end(host.Leaves().image.fields), in.color.begin());
	EXPECT_EQ(host.Record(in, 3, false).error, "the colour image is the output as well");
}

// Whatever keeps the library from its own, the other way is taken, and the line says why.
TEST_F(QssrHost, WithoutItsOwnResizingItIsKytys) {
	const auto line = [&](bool itself) {
		Logged logged;
		Host&  host = New();
		EXPECT_EQ(host.Start(Smaller(itself), RoomForAll), "");
		EXPECT_TRUE(host.Leaves().in_image);
		EXPECT_EQ(host.Record(ToFull(), 1, false).answer, Answer::Ready);
		const std::string is = LineOf("qssr_resize");
		EXPECT_TRUE(Has(is, itself ? R"("way":"kyty","asked":"own")" : R"("way":"kyty","asked":"kyty")")) << is;
		EndAll();
		return is;
	};
	TheFake().refuses_size = true;
	std::string is         = line(true);
	EXPECT_TRUE(Has(is, R"("context_bytes_own":0,)") && Has(is, "\"not_own\":\"a value is out of its range (0x8a8a000d)\"")) << is;
	TheFake().refuses_size   = false;
	TheFake().refuses_create = true;
	is                       = line(true);
	EXPECT_TRUE(Has(is, "\"not_own\":\"it made no context: it has too little room (0x8a8a0008)\"")) << is;
	TheFake() = {};
	// Without its check none of these calls is made, in neither way.
	for (const uint32_t rule: {0u, kResizeRule + 1}) {
		Checked(true, rule);
		for (const bool itself: {true, false}) {
			is = line(itself);
			EXPECT_TRUE(Has(is, "\"not_own\":\"this copy has not passed its check for its own resizing (Kyty makes it by itself at the start of a game; by hand: kyty_emulator --qssr-check)\"")) << is;
		}
	}
	EXPECT_EQ(TheFake().sizes + TheFake().creates, 0);
}
// The look that Kyty makes by itself ends while a game runs: the next start goes the library's way, with the library loaded all the time.
TEST_F(QssrHost, AYesThatComesLaterCountsAtTheNextStart) {
	Checked(true, 0);
	Logged logged;
	Host&  host = New();
	ASSERT_EQ(host.Start(Smaller(true), RoomForAll), "");
	EXPECT_TRUE(host.Leaves().in_image);
	EndAll();
	Checked(true);
	ASSERT_EQ(host.Start(Smaller(true), RoomForAll), "");
	EXPECT_FALSE(host.Leaves().in_image);
	EXPECT_TRUE(Has(LineOf("qssr_resize"), R"("way":"own","asked":"own")")) << LineOf("qssr_resize");
}

// ---- The look that Kyty makes by itself ----
TEST_F(QssrHost, KytyLooksByItselfOnce) {
	const std::string checksum = store_->Load().library->build.checksum;
	int               runs     = 0;
	std::string       told;
	const auto        look     = [&](const std::string& kyty, const std::function<LookEnd()>& run, long available = 8000) { // the line of the log; empty: none
        Logged logged;
        runs = 0;
        told = LookByItself(*store_, kyty, available, [&] { return runs++, run(); });
        return LineOf("qssr_look");
	};
	const auto dies = [] { return LookEnd {"it crashed (signal 11)", true}; };
	const auto says = [&](uint32_t rule) { return [this, checksum, rule] { return LookEnd {store_->KeepResizeRule(checksum, "abc123", rule)}; }; };
	EXPECT_EQ(look("abc123", dies), "");
	EXPECT_EQ(runs, 0) << "both yeses are there";

	Checked(true, 0); // a no by this Kyty: it stays one, until another Kyty looks
	EXPECT_EQ(look("abc123", dies), "");
	EXPECT_EQ(runs, 0);
	std::string is = look("another", dies, 1000);
	EXPECT_TRUE(Has(is, "\"step\":\"put off\"")) << is;
	EXPECT_EQ(runs, 0);
	for (uint32_t i = 0; i < 2 * Store::kMostTries; i++) { // the game ends first, and with it both processes; or something else ends that one
		std::string error;
		ASSERT_EQ(store_->BeginLook("another", &error), Store::Look::Yes) << i << " " << error;
		for (const char* why: {"its process was ended by signal 9", "start: an import has no answer", ""}) { // nor one that says why, or says nothing
			is = look("another", [&] { return LookEnd {why}; });
			EXPECT_TRUE(Has(is, *why != '\0' ? "\"step\":\"failed\",\"why\":\"" + std::string(why) + "\"" : "\"step\":\"failed\",\"why\":\"it ended without an answer\"") && runs == 1) << is;
			EXPECT_EQ(told, *why != '\0' ? why : "it ended without an answer");
		}
	}
	for (uint32_t i = 0; i < Store::kMostTries; i++) {
		is = look("another", dies);
		EXPECT_TRUE(Has(is, "\"step\":\"failed\",\"why\":\"it crashed (signal 11)\"") && Has(is, "\"dispatch\":1,\"own_resizing\":0}")) << is;
		EXPECT_EQ(runs, 1);
	}
	EXPECT_EQ(look("another", dies), "");
	EXPECT_EQ(runs, 0) << "it has crashed often enough";
	is = look("abc123", says(kResizeRule));
	EXPECT_TRUE(Has(is, "\"step\":\"done\",\"why\":\"\"") && Has(is, "\"dispatch\":1,\"own_resizing\":1}")) << is;
	EXPECT_EQ(look("another", dies), "");
	EXPECT_EQ(runs, 0);

	// A copy from before there was such a look, or one just taken out of a game.
	std::filesystem::remove(place_.root / "qssr" / "state.json");
	is = look("abc123", [&] {
		return (void)store_->KeepContextSizes(checksum, {.kyty = "abc123"}), LookEnd {"1920x1080: an image does not suit it"};
	}); // (a no says what it found, and is an answer)
	EXPECT_TRUE(Has(is, "\"step\":\"done\",\"why\":\"\"") && Has(is, "\"dispatch\":0,\"own_resizing\":0}") && told.empty()) << is;
	EXPECT_EQ(look("abc123", says(0)), "");
	EXPECT_EQ(runs, 0);
	EXPECT_EQ(store_->Facts("abc123"), (CopyFacts {.copy = Copy::Refused, .detail = "1920x1080: an image does not suit it"}));
	for (uint32_t i = 0; i < Store::kMostTries; i++) {
		EXPECT_EQ(store_->Facts("silent").copy, Copy::Unchecked);
		is = look("silent", dies);
	}
	EXPECT_EQ(store_->Facts("silent"), (CopyFacts {.copy = Copy::LookFailed, .detail = "it crashed (signal 11)"})) << "nothing was refused";
	std::filesystem::remove_all(place_.root / "qssr");
	EXPECT_EQ(look("abc123", dies), "") << "no copy, nothing to look at";
	EXPECT_EQ(runs, 0);
}
// Three builds that Kyty was not tested with: each no gives the next its turn in the same start, and the one that passes runs like any other.
TEST_F(QssrHost, UntestedCopiesHaveTheirTurn) {
	const Bytes tested = Usual().ResizesItself().File();
	KnownBuild  row    = Recognise(tested, {}).build;
	row.tested         = true;
	std::filesystem::remove_all(place_.root / "qssr");
	store_.emplace(place_.root / "qssr", std::vector {row}, Untested::Take, "abc123");
	const auto of = [](const char* text, auto change) {
		MadeUp m    = change(Usual());
		m.constants = Weights();
		std::copy_n(text, std::strlen(text) + 1, m.constants.begin());
		return m.File();
	};
	const auto same = [](MadeUp m) { return m; };
	const auto game = place_.root / "game" / kLibraryName;
	const auto take = [&](const Bytes& file) {
		std::ofstream(game, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
		return store_->TakeFrom(place_.root / "game", How::GameStart).step;
	};
	ASSERT_EQ(take(of("9.0.0.0 build 3", [](MadeUp m) { return m.Export("Function001").Call("LackingData", STT_OBJECT), m; })), Taken::Step::Stored); // nothing can stand in for data
	ASSERT_EQ(take(of("9.0.0.0 build 2", [](MadeUp m) { return m.Export("Function001").Call("Lacking0001"), m; })), Taken::Step::Stored);            // a function nobody calls
	ASSERT_EQ(take(of("9.0.0.0 build 1", same)), Taken::Step::Stored);
	const auto version = [&] { return store_->Load().library->build.build_text; };
	ASSERT_EQ(version(), "9.0.0.0 build 3");

	int        runs = 0;
	const auto look = [&] {
		runs++;
		const auto written = Written([&](std::FILE* out) { (void)Check(*store_, Functions(), &Libs::Graphics::NativeGpu::WalkCall, "abc123", out, true); });
		return LookEnd {WhyNoAnswer(written)};
	};
	EXPECT_EQ(LookAtEach(*store_, "abc123", [] { return 8000L; }, look), "");
	EXPECT_EQ(runs, 2);
	EXPECT_EQ(version(), "9.0.0.0 build 2");
	EXPECT_EQ(store_->Facts("abc123"), (CopyFacts {.copy = Copy::Ready, .untested = "9.0.0.0 build 2"}));
	const Bytes third = of("9.0.0.0 build 3", [](MadeUp m) { return m.Export("Function001").Call("LackingData", STT_OBJECT), m; });
	const auto  no    = store_->Load(Recognise(third, {}).build.checksum);
	EXPECT_TRUE(no.looked == "abc123" && no.dispatch_rule == 0 && no.refused_why.starts_with("start: ")) << no.looked << " " << no.refused_why;
	EXPECT_EQ(LookAtEach(*store_, "abc123", [] { return 8000L; }, look), "");
	EXPECT_EQ(runs, 2) << "it has its answers";

	Host& host = Running();
	EXPECT_EQ(host.Record(Good(), 1, false).answer, Answer::Ready);
	const auto mark = store_->LastMark();
	ASSERT_TRUE(mark);
	host_.reset(); // the process ends here, in the middle of it: the mark stays
	EXPECT_EQ(store_->Mark("TEST00001"), "");
	Host& next = New();
	EXPECT_NE(next.Start({.output = kOutput}, RoomForAll), "") << "not again by itself";
	EXPECT_EQ(next.Start({.output = kOutput, .although = store_->LastMark()->since}, RoomForAll), "");
}
// One that calls what Kyty lacks is refused, and the player is told that.
TEST_F(QssrHost, UntestedThatCallsWhatKytyLacks) {
	std::filesystem::remove_all(place_.root / "qssr");
	store_.emplace(place_.root / "qssr", std::vector<KnownBuild> {}, Untested::Take, "abc123");
	MadeUp m;
	m.Start().Enter().Leave(0).Export(kInit).Enter().Call("Lacking0001").Leave(0).AnswersSize().MakesContexts();
	const Bytes file = m.File();
	std::ofstream(place_.root / "game" / kLibraryName, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
	ASSERT_EQ(store_->TakeFrom(place_.root / "game", How::GameStart).step, Taken::Step::Stored);
	const auto look = [&] {
		return LookEnd {WhyNoAnswer(Written([&](std::FILE* out) { (void)Check(*store_, Functions(), &Libs::Graphics::NativeGpu::WalkCall, "abc123", out, true); }))};
	};
	{ // The process has no place for it now: that says nothing of the library, and the next start of a game asks again.
		const auto other = Module::Load(QssrTest::Checked(Usual()), Functions());
		ASSERT_NE(other.module, nullptr) << other.error;
		EXPECT_NE(LookAtEach(*store_, "abc123", [] { return 8000L; }, look).find("it is loaded already"), std::string::npos);
		EXPECT_EQ(store_->Facts("abc123").copy, Copy::Unchecked);
	}
	EXPECT_EQ(LookAtEach(*store_, "abc123", [] { return 8000L; }, look), "");
	const auto facts = store_->Facts("abc123");
	EXPECT_TRUE(facts.copy == Copy::Refused && facts.untested == "without a name" && facts.detail.find("Kyty lacks") != std::string::npos) << facts.detail;
	EXPECT_NE(New().Start({.output = kOutput}, RoomForAll), "");
}
TEST(QssrLook, IsAnotherProcess) {
	Common::ChildLauncher::Start(0, nullptr);
	const Place place;
	const auto  program = [&](const std::string& body) {
        const auto path = place.root / "program";
        std::ofstream(path, std::ios::trunc) << "#!/bin/sh\n" << body << "\n";
        std::filesystem::permissions(path, std::filesystem::perms::owner_all);
        return LookInAnotherProcess(path.string());
	};
	EXPECT_EQ(program("echo \"$*\" > " + (place.root / "words").string() + "; exit 1").why, ""); // (a no is an answer)
	std::string words;
	std::getline(std::ifstream(place.root / "words"), words);
	EXPECT_EQ(words, "--qssr-check missing");
	// Its answer stays, so nothing of what the game was started with may bear on it.
	EXPECT_EQ(LookEnvironment({"HOME=/home/a", "KYTY_NATIVE_GPU_GEM=1", "KYTY_QSSR_STORE=1", "KYTY_QSSRX=1", "KYTY_QSSR=0", "LD_PRELOAD=/overlay.so", "HOMEX=1", "XDG_DATA_HOME=/data=1", "LD_LIBRARY_PATH="}),
	          (std::vector<std::string> {"HOME=/home/a", "KYTY_QSSR_STORE=1", "KYTY_QSSR=0", "XDG_DATA_HOME=/data=1", "LD_LIBRARY_PATH="}));
	setenv("KYTY_AGC_REFERENCE", "1", 1);
	EXPECT_EQ(program("echo \"$KYTY_AGC_REFERENCE.$HOME\" > " + (place.root / "gets").string()).why, "");
	unsetenv("KYTY_AGC_REFERENCE");
	std::string gets;
	std::getline(std::ifstream(place.root / "gets"), gets);
	EXPECT_EQ(gets, std::string(".") + (std::getenv("HOME") != nullptr ? std::getenv("HOME") : ""));
	const auto killed = program("kill -9 $$"), crashed = program("kill -11 $$"), none = LookInAnotherProcess((place.root / "none").string());
	EXPECT_TRUE(killed.why == "its process was ended by signal 9" && !killed.failed) << killed.why;
	EXPECT_TRUE(crashed.why == "it crashed (signal 11)" && crashed.failed) << crashed.why;
	EXPECT_TRUE(none.why.starts_with("its process could not be started: ") && !none.failed) << none.why;
	const auto states = program("echo 'start: failed: an import has \"no\" answer'; echo; exit 1");
	EXPECT_TRUE(states.why == "start: an import has 'no' answer" && !states.failed) << states.why;
}
// Two that do not end: one is at work all the time, the other gets nothing done, as beside a game that needs the whole processor.
TEST(QssrLook, WithoutAnEndCountsOnlyWithTheProcessor) {
	Common::ChildLauncher::Start(0, nullptr);
	const Place place;
	const auto  program = [&](const char* body, LookTime time) {
        const auto path = place.root / "program";
        std::ofstream(path, std::ios::trunc) << "#!/bin/sh\n" << body << "\n";
        std::filesystem::permissions(path, std::filesystem::perms::owner_all);
        return LookInAnotherProcess(path.string(), time);
	};
	const auto spins = program("while :; do :; done", {.most_ms = 1500, .own_ms = 200}), waits = program("sleep 30", {.most_ms = 1000, .own_ms = 200});
	EXPECT_TRUE(spins.why.starts_with("it did not end in 1 s, with ") && spins.failed) << spins.why;
	EXPECT_TRUE(waits.why == "it did not end in 1 s, with 0 s of the processor" && !waits.failed) << waits.why;
}
TEST(QssrLook, SaysWhyThereIsNoAnswer) {
	EXPECT_EQ(WhyNoAnswer(""), "");
	EXPECT_EQ(WhyNoAnswer("library: 1.2, checksum 00\nstart: done\n"), "");
	EXPECT_EQ(WhyNoAnswer("failed: known-builds.json is not there\n"), "known-builds.json is not there");
	EXPECT_EQ(WhyNoAnswer("skipped: no copy\n"), "no copy");
	EXPECT_EQ(WhyNoAnswer("weights: failed: a\nend: done\nanswers in state.json: failed: another Kyty has it"), "answers in state.json: another Kyty has it") << "the last one";
	EXPECT_EQ(WhyNoAnswer("start: done\n--- Build ---\nx\n--- Error ---\nno \"such\"\tthing in a.cpp:1\n"), "no 'such' thing in a.cpp:1");
	EXPECT_EQ(WhyNoAnswer("start: failed: " + std::string(1000, 'a')).size(), 160u);
}

// Too little memory is no refusal of the library's: the start waits for memory, as any other.
TEST_F(QssrHost, WithoutRoomThereIsNoOtherWay) {
	Host& host = New();
	int   asks = 0;
	EXPECT_EQ(host.Start(Smaller(true), [&](uint64_t) { return asks++, std::string("no room"); }), "no room");
	EXPECT_EQ(asks, 1);
	EXPECT_EQ(host.Now(), Phase::Off);
}
TEST_F(QssrHost, SmallerSizesThatCannotBe) {
	Host& host = New();
	for (const bool itself: {true, false}) {
		for (const Size bad: {Size {2561, 1440}, {2560, 1444}, {3840, 2168}, {0, 1440}}) {
			auto ask  = Smaller(itself);
			ask.makes = bad;
			EXPECT_EQ(host.Start(ask, RoomForAll), "it cannot make a picture of this size") << bad.w << "x" << bad.h;
		}
		auto larger   = Smaller(itself);
		larger.output = {1920, 1080};
		EXPECT_EQ(host.Start(larger, RoomForAll), "it cannot make a picture of this size");
	}
	// All of the output is neither way, whatever the switch says.
	Logged logged;
	auto   whole = Smaller(true);
	whole.makes  = kFull;
	EXPECT_EQ(host.Start(whole, RoomForAll), "");
	EXPECT_FALSE(host.Leaves().in_image);
	EXPECT_EQ(host.Leaves().size, kFull);
	EXPECT_EQ(TheFake().sizes + TheFake().creates, 0) << "the plain calls, as ever";
	EXPECT_TRUE(Has(LineOf("qssr_resize"), R"("way":"whole","asked":"whole","network":[3840,2160],"output":[3840,2160],"context_bytes_own":0,"context_bytes_kyty":8294400,"image_bytes":0)"))
	    << LineOf("qssr_resize");
}
TEST(OwnImage, TilesThatCoverIt) {
	using Picture::Gpu::TiledBytes;
	EXPECT_EQ(TiledBytes({2560, 1440}, 50), 15ull << 20u);
	EXPECT_EQ(TiledBytes({2560, 1440}, 71), 20ull * 23 << 16u);
	EXPECT_EQ(TiledBytes({128, 128}, 36), 1ull << 16u);
	EXPECT_EQ(TiledBytes({129, 128}, 36), 2ull << 16u);
	EXPECT_EQ(TiledBytes({128, 65}, 71), 2ull << 16u);
	EXPECT_EQ(TiledBytes({128, 128}, 1), 0u);
}

// ---- What it takes ----
TEST(QssrInputs, EachTroubleHasItsWords) {
	constexpr float kInfinity = std::numeric_limits<float>::infinity(), kNan = std::numeric_limits<float>::quiet_NaN();
	const auto      why       = [](const std::function<void(Inputs&)>& change) { return Trouble(With(change), kOutput); };
	EXPECT_EQ(Trouble(Good(), kOutput), "");
	EXPECT_EQ(why([](Inputs& in) { in.far_plane = kInfinity; }), "");
	EXPECT_EQ(why([](Inputs& in) { in.render = {384, 216}; }), ""); // a fifth
	EXPECT_EQ(why([](Inputs& in) { in.render = {383, 216}; }), "the picture is smaller than a fifth of the output");
	EXPECT_EQ(why([](Inputs& in) { in.render = {1280, 0}; }), "the picture is larger than the output, or empty");
	EXPECT_EQ(why([](Inputs& in) { in.render = {1928, 720}; }), "the picture is larger than the output, or empty");
	EXPECT_EQ(why([](Inputs& in) { in.motion_offset[1] = kNan; }), "a number is not finite");
	EXPECT_EQ(why([](Inputs& in) { in.near_plane = 0; }), "the camera's planes make no sense");
	EXPECT_EQ(why([](Inputs& in) { in.far_plane = 0.1f; }), "the camera's planes make no sense");
	EXPECT_EQ(why([](Inputs& in) { in.far_plane = kNan; }), "the camera's planes make no sense");
	EXPECT_EQ(why([](Inputs& in) { in.encoding = 3; }), "");
	EXPECT_EQ(why([](Inputs& in) { in.encoding = 4; }), "there is no such encoding of colours");
	EXPECT_EQ(why([](Inputs& in) { in.encoding = 1, in.auto_exposure = true; }), "encoded colours have no automatic exposure");
	EXPECT_EQ(why([](Inputs& in) { in.particle_bits = 1; }), "the particle mask has bits, but no image");
	EXPECT_EQ(why([](Inputs& in) { in.sharpness = 2; }), ""); // (not asked for)
	EXPECT_EQ(why([](Inputs& in) { in.sharpness = 2, in.sharpen = true; }), "the sharpness is not between 0 and 1");
	EXPECT_EQ(why([](Inputs& in) { in.sharpness = kNan, in.sharpen = true; }), "the sharpness is not between 0 and 1");
	EXPECT_EQ(why([](Inputs& in) { in.depth = {}; }), "the depth image is missing");
	EXPECT_EQ(why([](Inputs& in) { in.output = {}; }), "the output image is missing");
	EXPECT_EQ(why([](Inputs& in) { in.output = Image(1, {1912, 1080}, 71); }), "the output image is too small");
	EXPECT_EQ(why([](Inputs& in) { in.output = Image(1, kOutput, 22); }), "the output image has a format that it cannot write");
	EXPECT_EQ(why([](Inputs& in) { in.output[6] |= 1u << 21u; }), "the output image is compressed");
	EXPECT_EQ(why([](Inputs& in) { in.output[6] |= 3u << 20u; }), ""); // (a shader's writes through it keep that right)
	EXPECT_EQ(why([](Inputs& in) { in.color[6] |= 1u << 21u, in.depth[6] |= 1u << 21u, in.motion[6] |= 1u << 21u; }), ""); // (reading undoes it)
	EXPECT_EQ(why([](Inputs& in) { in.motion[3] |= 1u << 16u; }), "the motion image has more than one level or layer");
	EXPECT_EQ(why([](Inputs& in) { in.color = Image(1, {1280, 720}, 71); }), "the colour image is the output as well");
	EXPECT_EQ(why([](Inputs& in) { in.x = 1; }), "the colour image is smaller than the picture");
	EXPECT_EQ(why([](Inputs& in) { in.y = UINT32_MAX; }), "the colour image is smaller than the picture");
	EXPECT_EQ(why([](Inputs& in) { in.exposure = Image(9, {32, 32}, 77); }), "");

	for (const Size bad: {Size {0, 8}, {8, 0}, {1921, 1080}, {1920, 1084}, {3848, 2160}, {3840, 2168}}) EXPECT_NE(OutputTrouble(bad), "") << bad.w << "x" << bad.h;
	EXPECT_EQ(OutputTrouble({3840, 2160}), "");
}

TEST(QssrInputs, TheStructureSaysTheSame) {
	const Inputs in = With([](Inputs& i) {
		i.x = 3, i.y = 5;
		i.jitter = {0.25f, -0.5f}, i.motion_scale = {1280, 720}, i.motion_offset = {1, 2};
		i.pre_exposure = 2, i.far_plane = 50;
		i.exposure      = Image(9, {1, 1}, 77);
		i.particle_mask = Image(10, {1280, 720}, 1), i.particle_bits = 6;
		i.auto_exposure = true, i.sharpen = true, i.sharpness = 0.75f;
	});
	const auto p = ParametersOf(in, true);
	EXPECT_EQ(p.output, in.output.data());
	EXPECT_EQ(p.color, in.color.data());
	EXPECT_EQ(p.motion, in.motion.data());
	EXPECT_EQ(p.depth, in.depth.data());
	EXPECT_EQ(p.exposure, in.exposure.data());
	EXPECT_EQ(p.particle_mask, in.particle_mask.data());
	EXPECT_EQ(std::vector<uint32_t>({p.x, p.y, p.width, p.height}), std::vector<uint32_t>({3, 5, 1280, 720}));
	EXPECT_EQ(std::vector<float>({p.jitter[0], p.jitter[1], p.motion_scale[0], p.motion_scale[1], p.motion_offset[0], p.motion_offset[1]}),
	          std::vector<float>({0.25f, -0.5f, 1280, 720, 1, 2}));
	EXPECT_EQ(std::vector<float>({p.pre_exposure, p.depth_range[0], p.depth_range[1], p.sharpness}), std::vector<float>({2, 0.1f, 50, 0.75f}));
	EXPECT_EQ(p.flags, 0xbu); // never bit 2, motion at output size
	EXPECT_EQ(std::vector<int>({p.reset, p.reserved, p.encoding, p.particle_bits}), std::vector<int>({1, 0, 0, 6}));

	const auto plain = ParametersOf(With([](Inputs& i) { i.exposure = Image(9, {1, 1}, 77), i.encoding = 2, i.reversed_depth = false; }), false);
	EXPECT_EQ(plain.exposure, nullptr) << "encoded colours have their exposure in them";
	EXPECT_EQ(plain.particle_mask, nullptr);
	EXPECT_EQ(plain.flags, 0u);
	EXPECT_EQ(plain.reset, 0u);
}

// A packet as a title sends it that calls PSSR 2: 1920x1080 to 3840x2160, 16-bit floats, a 1x1 exposure image.
TEST(QssrInputs, APacketIsAPicture) {
	namespace Packet = Libs::Graphics::Pssr;
	Packet::Request   r {};
	Packet::Extension e {};
	const auto        put = [](uint32_t (&to)[8], const Inputs::Image& from) { std::copy(from.begin(), from.end(), std::begin(to)); };
	put(r.output, Image(1, {3840, 2160}, 71));
	put(r.input, Image(2, {1920, 1080}, 71));
	put(r.motion, Image(3, {1920, 1080}, 29));
	put(r.depth, Image(4, {1920, 1080}, 22));
	put(r.exposure, Image(5, {1, 1}, 77));
	r.width = 1920, r.height = 1080;
	r.jitter[0] = 0.125f, r.jitter[1] = -0.25f;
	r.motion_scale[0] = 1920, r.motion_scale[1] = 1080;
	r.pre_exposure   = 1;
	r.flags          = Packet::kReverseDepth | Packet::kReset;
	e.source         = static_cast<uint32_t>(Packet::Source::Mfsr2);
	e.title_flags    = Packet::kReverseDepth;
	e.depth_range[0] = 0.15f, e.depth_range[1] = std::numeric_limits<float>::infinity();
	e.issues         = Packet::kNonFiniteDepthRange; // (what libPsml says of an endless plane)

	const auto from = [&](Inputs* in) { return Picture::Adapters::Pssr::QssrInputs(r, e, in); };
	Inputs     in;
	ASSERT_EQ(from(&in), "");
	EXPECT_EQ(Trouble(in, {3840, 2160}), "");
	EXPECT_EQ(in.render, (Size {1920, 1080}));
	EXPECT_EQ(in.exposure, Image(5, {1, 1}, 77));
	EXPECT_EQ(in.motion, Image(3, {1920, 1080}, 29));
	EXPECT_EQ(in.jitter[1], -0.25f);
	EXPECT_EQ(in.motion_scale[0], 1920);
	EXPECT_TRUE(in.reversed_depth && !in.auto_exposure && !in.sharpen && std::isinf(in.far_plane));

	put(e.particle_mask, Image(6, {1920, 1080}, 1));
	e.particle_bits = 3, e.encoding = 0, e.motion_offset[0] = 0.5f, e.title_flags = 0xb, e.sharpness = 0.5f;
	ASSERT_EQ(from(&in), "");
	EXPECT_EQ(Trouble(in, {3840, 2160}), "");
	EXPECT_EQ(in.particle_bits, 3);
	EXPECT_EQ(in.particle_mask, Image(6, {1920, 1080}, 1));
	EXPECT_TRUE(in.motion_offset[0] == 0.5f && in.auto_exposure && in.sharpen && in.sharpness == 0.5f);

	const auto refused = [&](auto member, uint32_t value) {
		const auto kept = e;
		e.*member       = value;
		const auto why  = from(&in);
		e               = kept;
		return why;
	};
	EXPECT_EQ(refused(&Packet::Extension::title_flags, 0x5), "this game's motion data is at output size");
	EXPECT_NE(refused(&Packet::Extension::title_flags, 0x11), "");
	EXPECT_NE(refused(&Packet::Extension::issues, Packet::kDepthInvalid), "");
	EXPECT_NE(refused(&Packet::Extension::encoding, 256), "");
	EXPECT_NE(refused(&Packet::Extension::source, static_cast<uint32_t>(Packet::Source::Psml)), "");
}

// A packet of the older library: what of it is QSSR's, as the title's file says it, and what is refused.
TEST(QssrInputs, APacketOfTheOlderLibrary) {
	namespace Packet = Libs::Graphics::Pssr;
	Packet::Request   r {};
	Packet::Extension e {};
	const auto        put = [](uint32_t (&to)[8], const Inputs::Image& from) { std::copy(from.begin(), from.end(), std::begin(to)); };
	put(r.output, Image(1, {3840, 2160}, 36));
	put(r.input, Image(2, {2432, 1368}, 71));
	put(r.motion, Image(3, {2432, 1368}, 71));
	put(r.depth, Image(4, {2432, 1368}, 22));
	put(r.exposure, Image(5, {1, 1}, 77));
	put(e.particle_mask, Image(6, {2432, 1368}, 1));
	put(e.previous_depth, Image(7, {2432, 1368}, 22));
	r.width = 2432, r.height = 1368;
	r.jitter[0] = 0.25f, r.jitter[1] = -0.375f;
	r.motion_scale[0] = -2432, r.motion_scale[1] = -1368;
	r.pre_exposure       = 1;
	e.source             = static_cast<uint32_t>(Packet::Source::PsmlLegacy);
	e.motion_gamma       = 1;
	e.motion_offset[0]   = 0.375f, e.motion_offset[1] = -0.5f;
	e.previous_jitter[0] = -0.125f, e.previous_jitter[1] = 0.125f;
	e.depth_range[0]     = 0.1f, e.depth_range[1] = 10000;
	e.present            = Packet::kHasParticleMask | Packet::kHasPreviousDepth | Packet::kHasMotionOffset | Packet::kHasPreviousJitter | Packet::kHasDepthRange;
	const Packet::PacketForm form {.source = Packet::Source::PsmlLegacy, .standard_depth = true, .jitter_in_motion = true, .motion_gamma = 1, .mask_left_out = true, .previous_depth_left_out = true};

	const auto from = [&](Inputs* in, const Packet::PacketForm& as) { return Picture::Adapters::Pssr::QssrInputs(r, e, in, as); };
	Inputs     in;
	ASSERT_EQ(from(&in, form), "");
	EXPECT_EQ(Trouble(in, {3840, 2160}), "");
	EXPECT_EQ(in.motion_offset[0], 0.375f);
	EXPECT_EQ(in.motion_offset[1], -0.5f);
	EXPECT_EQ(in.motion_scale[0], -2432);
	EXPECT_EQ(in.particle_mask, Inputs::Image {}) << "a mask whose values nobody knows is no particle mask";
	EXPECT_EQ(in.particle_bits, 0);
	EXPECT_TRUE(!in.reversed_depth && !in.auto_exposure && in.near_plane == 0.1f && in.far_plane == 10000);

	const auto without = [&](auto change) {
		auto other = form;
		change(other);
		return from(&in, other);
	};
	EXPECT_NE(without([](auto& f) { f.mask_left_out = false; }), "");
	EXPECT_NE(without([](auto& f) { f.previous_depth_left_out = false; }), "");
	EXPECT_NE(without([](auto& f) { f.jitter_in_motion = false; }), "");
	EXPECT_NE(without([](auto& f) { f.standard_depth = false; }), "");
	EXPECT_NE(without([](auto& f) { f.motion_gamma = 0; }), "");
	EXPECT_NE(from(&in, {}), "") << "a title without such a file";
	r.flags = Packet::kReverseDepth, e.title_flags = Packet::kReverseDepth << 15u; // the flag's place in the older library
	ASSERT_EQ(without([](auto& f) { f.standard_depth = false; }), "");
	EXPECT_TRUE(in.reversed_depth);
	e.motion_offset[0] = 0.5f;
	EXPECT_EQ(without([](auto& f) { f.standard_depth = false; }), "the game's motion offset is not the change of its jitter");
}

TEST(QssrCheck, CountsWhatDiffers) {
	Bytes a(100, 0), b(100, 0);
	EXPECT_EQ(Compare(a, b), Difference {});
	b[10] = 1, b[12] = 1, b[28] = 1, b[45] = 1; // 16 apart is one place, 17 another
	EXPECT_EQ(Compare(a, b), (Difference {4, 2, 10, 45}));
}
TEST(QssrCheck, FindsWhereCommandsName) {
	constexpr uint64_t kAt = 0x900000000, kBytes = 0x100000;
	const auto         named = [&](std::vector<uint32_t> words) { return LowestNamed({reinterpret_cast<const uint8_t*>(words.data()), 4 * words.size()}, kAt, kBytes); };
	EXPECT_EQ(named({}), kBytes);
	EXPECT_EQ(named({0x40, 8, 0x40, 0xa}), kBytes); // other memory
	EXPECT_EQ(named({1, 0x40, 9}), 0x40u);
	EXPECT_EQ(named({0x40, 0x00100009}), 0x40u);           // of a buffer: a stride behind it
	EXPECT_EQ(named({0x9000300, 0x43800000}), 0x30000u);   // of an image: 256 bytes a step, its format behind it
	EXPECT_EQ(named({0x9000300, 0, 0x20000, 9}), 0x20000u);
	EXPECT_EQ(named({0x100000, 9}), kBytes); // its end is outside
}

} // namespace
