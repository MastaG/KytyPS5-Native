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
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "graphics/picture/adapters/pssr/qssrInputs.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/upscale/qssr/dispatchLook.h"
#include "graphics/picture/upscale/qssr/host.h"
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
		const Bytes file = Usual().File();
		KnownBuild  build = Recognise(file, {}).build;
		build.build_text = "1.2.3.4 build 5";
		store_.emplace(place_.root / "qssr", std::vector {build});
		std::ofstream(place_.root / "game" / kLibraryName, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
		ASSERT_EQ(store_->TakeFrom(place_.root / "game", How::GameStart).step, Taken::Step::Stored);
		Checked(true);
	}
	void Checked(bool yes) { // as --qssr-check leaves it
		ASSERT_EQ(store_->KeepContextSizes(store_->Load().library->build.checksum, {.kyty = "abc123", .sizes = {}, .dispatch_rule = yes ? kDispatchRule : 0}), "");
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

	const auto state = place_.root / "qssr" / "state.json";
	std::filesystem::remove(state);
	std::filesystem::create_directories(state / "in the way");
	const std::string wrong = New().Start({.output = kOutput}, RoomForAll);
	EXPECT_EQ(wrong.rfind("the mark of this run cannot be written: ", 0), 0u) << wrong;
}

// None of its code runs before the look at its dispatch has been as it should be.
TEST_F(QssrHost, ACopyThatIsNotCheckedDoesNotRun) {
	Checked(false);
	const std::string why = "this copy has not passed its check yet (kyty_emulator --qssr-check)";
	EXPECT_EQ(New().Start({.output = kOutput}, RoomForAll), why);
	EXPECT_FALSE(store_->LastMark());
	std::filesystem::remove(place_.root / "qssr" / "state.json");
	EXPECT_EQ(host_->Start({.output = kOutput}, RoomForAll), why);
	Checked(true);
	EXPECT_EQ(host_->Start({.output = kOutput}, RoomForAll), "");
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
		EXPECT_EQ(start(other), "this copy has not passed its check yet (kyty_emulator --qssr-check)") << other;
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
