// The measurement as a whole, on a made-up game, and the calibrator around it.
#include "graphics/picture/adapters/calibration/calibrator.h"

#include "picture/check.h"
#include "picture/fakeShaders.h"
#include "picture/taaGame.h"
#include "picture/takenLock.h"

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

using namespace Picture;
using namespace Picture::Adapters::Calibration;
using namespace PictureTests;

// ---- The whole measurement ----
namespace {
struct Game {
	bool   by_picture = false;
	double brightness = 1.0; // of the TAA's output
	Offset by {1, 1};
	Offset step {3, 2}; // elements the camera goes right and down a frame
	int    period = 8;  // of the jitter
	Offset camera {};

	// (the vectors are UV, previous minus current)
	PictureSample Picture(uint64_t frame) {
		camera.x += step.x;
		camera.y += step.y;
		const auto    jitter = JitterOf(static_cast<int>(frame) % period);
		PictureSample s;
		s.frame          = frame;
		s.input          = Seen({camera.x - jitter.x, camera.y - jitter.y});
		s.input_mean     = 1;
		s.output_mean    = brightness;
		s.motion         = Motion({step.x / kPlane.w, step.y / kPlane.h});
		s.size           = kPlane;
		s.pitch          = kPlane.w;
		s.render         = kPlane;
		s.depth_inverted = true;
		return s;
	}
	Constants Values(uint64_t frame) const { return ConstantsOf {.by = by, .exposure = brightness}(static_cast<int>(frame) % period); }
	static std::vector<Block> Blocks() { return {{true, {12, {0}}}, {false, {8, {0}}}}; }
};
} // namespace

PICTURE_TEST(CalibrationMeasuresByConstants) {
	Measurement             m({Game::Blocks(), false});
	Game                    game {.brightness = 2.0};
	std::optional<Findings> found;
	uint64_t                frame = 0;
	while (!found && ++frame < 100) {
		m.AddConstants(frame, kPlane, game.Values(frame));
		found = m.AddPicture(game.Picture(frame));
	}
	CHECK(found && frame == 32);
	CHECK(found->jitter.buffer && found->jitter_x == 112 && found->jitter_y == 113 && found->jitter_units == Units::Pixels && found->jitter_kx == 0);
	CHECK(found->exposure && !found->exposure->block.buffer && found->exposure->dword == 2);
	CHECK(found->motion.sx == 1 && found->motion.sy == 1 && found->motion.units == Units::Uv && found->depth_inverted);
}

PICTURE_TEST(CalibrationLeavesOutDarkPictures) {
	Measurement             m({Game::Blocks(), false});
	Game                    game {.brightness = 2.0};
	std::optional<Findings> found;
	uint64_t                frame = 0;
	while (!found && ++frame < 100) {
		m.AddConstants(frame, kPlane, game.Values(frame));
		auto picture = game.Picture(frame);
		if (frame <= 10) picture.input_mean = 0;
		found = m.AddPicture(std::move(picture));
	}
	CHECK(found && frame == 42);
}

PICTURE_TEST(CalibrationMeasuresByPicture) {
	Measurement             m({Game::Blocks(), true});
	Game                    game {.by = {2.0 / kPlane.w, -2.0 / kPlane.h}};
	std::optional<Findings> found;
	uint64_t                frame = 0, pictures = 0;
	while (!found && ++frame < 200) {
		if (frame % 10 != 0) m.AddConstants(frame, kPlane, game.Values(frame)); // some cannot be read
		else m.AddConstants(frame, kPlane, std::nullopt);
		found = m.AddPicture(game.Picture(frame));
		pictures++;
	}
	CHECK(found && pictures == 60); // the third look that agrees; the first with enough pairs is at 30
	CHECK(found->jitter_x == 112 && found->jitter_y == 113 && found->jitter_kx == kPlane.w / 2.0 && found->jitter_ky == -(kPlane.h / 2.0));
	CHECK(!found->exposure && m.Seen().shifts > 16);
}

namespace {
// One measurement by the picture, a frame at a time.
struct ByPicture {
	Measurement             m {{Game::Blocks(), true}};
	Game                    game {.by = {2.0 / kPlane.w, -2.0 / kPlane.h}};
	std::optional<Findings> found {};
	uint64_t                frame = 0;

	void Frame(std::optional<Constants> constants, bool shows_shift = true) {
		frame++;
		m.AddConstants(frame, kPlane, std::move(constants));
		auto picture = game.Picture(frame);
		if (!shows_shift) picture.motion = Motion({NAN, NAN}); // (no element of it can be used)
		found = m.AddPicture(std::move(picture));
	}
	[[nodiscard]] Constants Next() const { return game.Values(frame + 1); }
};
} // namespace

PICTURE_TEST(CalibrationTwoThatFollowThePicture) {
	const auto verdict = [](double noise) { // a second pair of constants that follows the picture less well
		ByPicture b;
		while (!b.found && b.frame < 120) {
			auto       c = b.Next();
			const auto n = static_cast<int>(b.frame + 1);
			c[0][120]    = c[0][112] * 0.9f + static_cast<float>(noise * (Halton(n, 5) - 0.5) * b.game.by.x);
			c[0][121]    = c[0][113] * 0.9f + static_cast<float>(noise * (Halton(n, 7) - 0.5) * b.game.by.y);
			b.Frame(c);
		}
		return b.found;
	};
	CHECK(!verdict(0.2)); // both are as good: neither is taken
	const auto found = verdict(0.6);
	CHECK(found && found->jitter_x == 112 && found->jitter_y == 113);
}

PICTURE_TEST(CalibrationNeedsAClearFit) {
	const auto verdict = [](double noise) { // the only pair, with noise in it
		ByPicture b;
		while (!b.found && b.frame < 120) {
			auto       c = b.Next();
			const auto n = static_cast<int>(b.frame + 1);
			c[0][112] += static_cast<float>(noise * (Halton(n, 5) - 0.5) * b.game.by.x);
			c[0][113] += static_cast<float>(noise * (Halton(n, 7) - 0.5) * b.game.by.y);
			b.Frame(c);
		}
		return b.found.has_value();
	};
	CHECK(verdict(0.3) && !verdict(0.6));
}

PICTURE_TEST(CalibrationNeedsSixteenPairs) {
	const auto verdict = [](size_t pairs) {
		ByPicture b;
		while (b.frame < 40 && b.m.Seen().shifts < pairs) b.Frame(b.Next());
		CHECK(b.m.Seen().shifts == pairs && !b.found);
		while (!b.found && b.frame < 90) b.Frame(b.Next(), false);
		return b.found.has_value();
	};
	CHECK(!verdict(15) && verdict(16));
}

PICTURE_TEST(CalibrationComparesFramesFourApart) {
	const auto verdict = [](uint64_t apart) { // the constants can be read only so often, while the picture shows its shifts
		ByPicture b;
		b.game.period = 7; // (each of them is seen at every distance)
		while (b.frame < 100 && b.m.Seen().shifts < 17 * apart) b.Frame((b.frame + 1) % apart == 0 ? std::optional(b.Next()) : std::nullopt);
		while (!b.found && b.frame < 150) b.Frame(b.Next(), false);
		return b.found.has_value();
	};
	CHECK(verdict(4) && !verdict(5));
}

PICTURE_TEST(CalibrationWhatCountsAsStill) {
	const auto shifts = [](double vector, uint32_t factor = 1, uint32_t rows = kPlane.h) { // before the vectors' meaning is known
		ByPicture b;
		for (uint64_t frame = 1; frame <= 2; frame++) {
			b.game.step    = {0, 0};
			auto picture   = b.game.Picture(frame);
			picture.motion = Motion({0, vector});
			picture.factor = factor;
			if (frame == 2) {
				picture.size.h = rows;
				picture.input.resize(static_cast<size_t>(rows) * kPlane.w);
			}
			b.m.AddPicture(std::move(picture));
		}
		return b.m.Seen().shifts;
	};
	CHECK(shifts(0.009) == 1 && shifts(0.011) == 0);
	CHECK(shifts(0, 2) == 0);                // an element is more than a pixel: too coarse
	CHECK(shifts(0, 1, kPlane.h / 2) == 0); // the size changed
}

PICTURE_TEST(CalibrationLeavesOutFastFrames) {
	ByPicture b;
	while (b.frame < 40 && b.m.Seen().shifts < 3) b.Frame(b.Next()); // now the vectors can be read
	for (const Offset step: {Offset {11, 2}, Offset {2, 11}}) {
		b.game.step        = step;
		const size_t before = b.m.Seen().shifts;
		b.Frame(b.Next());
		CHECK(b.m.Seen().shifts == before + 1);
	}
	for (const Offset step: {Offset {13, 2}, Offset {2, 13}}) {
		b.game.step        = step;
		const size_t before = b.m.Seen().shifts;
		b.Frame(b.Next());
		CHECK(b.m.Seen().shifts == before);
	}
}

PICTURE_TEST(CalibrationKeepsTheNewestFrames) {
	Measurement m({Game::Blocks(), false});
	for (uint64_t frame = 1; frame <= 96; frame++) m.AddConstants(frame, kPlane, Game {}.Values(frame));
	CHECK(m.Seen().constants == 0); // (put down, and no more: a picture is what they are looked at with)
	CHECK(!m.AddPicture({}) && m.Seen().constants == 96);
	m.AddConstants(97, kPlane, Game {}.Values(97));
	CHECK(!m.AddPicture({}) && m.Seen().constants == 96);
}

PICTURE_TEST(CalibrationConstantsWaitForAPicture) { // the newest 96 of them, and each is taken once
	const LogLines log;
	Measurement    m({Game::Blocks(), false});
	Game           game;
	for (uint64_t frame = 1; frame <= 97; frame++) m.AddConstants(frame, kPlane, game.Values(frame));
	(void)m.AddPicture(game.Picture(96));
	m.AddConstants(98, kPlane, std::nullopt);
	for (int picture = 2; picture <= 120; picture++) (void)m.AddPicture({});
	CHECK(log.Count() == 1 && log.Has(0, "\"how\":\"progress\",\"frames\":1,\"snapshots\":96,\"ratios\":1,\"snapshot_failures\":1,\"ratio_rejects\":119,"));
}

// ---- The calibrator: file, thread, state ----
PICTURE_TEST(CalibratorNotWanted) {
	Calibrator c(Calibrator::Options {});
	CHECK(!c.Measuring() && c.Found() == nullptr);
	c.ReadFile();
	CHECK(!c.Measuring() && c.Found() == nullptr);
	c.AddPicture({});
	CHECK(c.Found() == nullptr);
}

PICTURE_TEST(CalibratorKeepsWhatItFound) {
	const std::string path = "/tmp/picture-calibration-" + std::to_string(getpid()) + ".json";
	unlink(path.c_str());
	static float  buffer[512], table[256];
	const Pointer to_buffer(buffer), to_table(table);
	uint32_t      descriptor[4] = {to_buffer.lo, to_buffer.hi, 0, 0};
	const Pointer to_descriptor(descriptor);
	uint32_t      ud[32] {};
	ud[12] = to_descriptor.lo, ud[13] = to_descriptor.hi, ud[8] = to_table.lo, ud[9] = to_table.hi;

	const auto options = [&path] {
		Calibrator::Options o;
		o.wanted       = true;
		o.rules.blocks = Game::Blocks();
		o.file         = {.path = path, .sha256 = "abc", .shader = 5};
		o.own_thread   = true;
		return o;
	};
	static auto& first = *new Calibrator(options()); // (its thread outlives this test)
	CHECK(first.Found() == nullptr && first.Measuring()); // nothing is known: not even whether there is a file
	first.ReadFile();
	CHECK(first.Found() == nullptr && first.Measuring());
	const auto soon = [](auto done) {
		for (int i = 0; i < 2000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return done();
	};
	Game game;
	for (uint64_t frame = 1; frame <= 120 && first.Found() == nullptr; frame++) {
		const auto values = game.Values(frame);
		std::memcpy(buffer, values[0].data(), values[0].size() * 4);
		std::memcpy(table, values[1].data(), values[1].size() * 4);
		first.AtDispatch(frame, ud, 0x3300, kPlane);
		std::this_thread::sleep_for(std::chrono::milliseconds(2)); // (the constants are read by another thread)
		first.AddPicture(game.Picture(frame));
	}
	CHECK(first.Found() != nullptr && !first.Measuring() && first.Found()->jitter_x == 112);
	CHECK(soon([&path] { return access(path.c_str(), F_OK) == 0; }));
	Calibrator second(options());
	CHECK(second.Found() == nullptr && second.Measuring()); // asking does not read it: the translator asks
	second.ReadFile();
	CHECK(!second.Measuring() && second.Found() != nullptr && second.Found()->jitter_x == 112 && second.Found()->motion.sx == 1);
	unlink(path.c_str());
	second.ReadFile();
	CHECK(second.Found() != nullptr); // once
}

namespace {
// Guest memory that only a read that may wait gets, and only once the test lets it go.
class HeldMemory {
public:
	HeldMemory() {
		S() = {};
		Gpu::SetGuestBacking({.copy = [](uint64_t va, void* to, size_t n) {
			                      std::unique_lock lock(Mutex());
			                      S().read.push_back(va);
			                      Changed().notify_all();
			                      Changed().wait(lock, [] { return !S().held; });
			                      std::memset(to, 0, n);
			                      return true;
		                      },
		                      .try_copy = [](uint64_t, void*, size_t) {
			                      std::lock_guard lock(Mutex());
			                      S().attempts++;
			                      return Gpu::GuestBacking::Try::NotNow;
		                      }});
	}
	~HeldMemory() { Gpu::SetGuestBacking({}); }
	HeldMemory(const HeldMemory&)            = delete;
	HeldMemory& operator=(const HeldMemory&) = delete;
	void        LetGo() {
		std::lock_guard lock(Mutex());
		S().held = false;
		Changed().notify_all();
	}
	[[nodiscard]] std::vector<uint64_t> Read(size_t n) const { // once there are n of them
		std::unique_lock lock(Mutex());
		Changed().wait_for(lock, std::chrono::seconds(5), [n] { return S().read.size() >= n; });
		return S().read;
	}
	[[nodiscard]] int Attempts() const {
		std::lock_guard lock(Mutex());
		return S().attempts;
	}

private:
	struct State {
		bool                  held = true;
		std::vector<uint64_t> read {};
		int                   attempts = 0;
	};
	static State& S() {
		static State state;
		return state;
	}
	static std::mutex& Mutex() {
		static std::mutex mutex;
		return mutex;
	}
	static std::condition_variable& Changed() {
		static std::condition_variable changed;
		return changed;
	}
};
constexpr uint64_t TableOf(uint64_t frame) { // (so low nothing is mapped)
	return 0x10000 + frame * 0x1000;
}
void Dispatch(Calibrator& c, uint64_t frame) {
	const uint32_t ud[16] = {static_cast<uint32_t>(TableOf(frame)), static_cast<uint32_t>(TableOf(frame) >> 32u)};
	c.AtDispatch(frame, ud, 0x3, kPlane);
}
Calibrator::Options OneTable(bool own_thread) {
	Calibrator::Options o;
	o.wanted       = true;
	o.rules.blocks = {{false, {0, {0}}}};
	o.own_thread   = own_thread;
	return o;
}
} // namespace

PICTURE_TEST(CalibratorReadsAtTheDispatchWithoutWaiting) {
	const HeldMemory memory;
	Calibrator       c(OneTable(false));
	Dispatch(c, 1);
	CHECK(memory.Attempts() == 0); // the file may still say all of it
	c.ReadFile();
	Dispatch(c, 1);
	CHECK(memory.Attempts() == 5 && memory.Read(0).empty()); // each size once
}

PICTURE_TEST(CalibratorsThreadWaitsAndTakesTheNewest) {
	HeldMemory   memory;
	static auto& c = *new Calibrator(OneTable(true)); // (its thread outlives this test)
	c.ReadFile();
	Dispatch(c, 1);
	CHECK(memory.Read(1) == std::vector {TableOf(1)});
	for (const uint64_t frame: {2, 3, 4}) Dispatch(c, frame); // while the thread waits; the dispatches do not
	memory.LetGo();
	CHECK((memory.Read(2) == std::vector {TableOf(1), TableOf(4)}) && memory.Attempts() == 0);
	Dispatch(c, 5);
	(void)memory.Read(3);
	std::this_thread::sleep_for(std::chrono::milliseconds(20)); // (2 and 3 do not come later)
	CHECK((memory.Read(0) == std::vector {TableOf(1), TableOf(4), TableOf(5)}));
}

PICTURE_TEST(CalibratorsThreadHasEveryRegister) { // the TAA can be a draw, whose constants may be named by a register above the sixteenth
	const auto high = [](bool own_thread) {
		auto options                 = OneTable(own_thread);
		options.rules.blocks[0].path = {.ud = 24, .offs = {0}};
		return options;
	};
	static auto& later = *new Calibrator(high(true)); // (its thread outlives this test)
	Calibrator   at_once(high(false));
	HeldMemory   memory;
	memory.LetGo();
	uint32_t ud[32] {};
	ud[24] = 0x30000;
	for (Calibrator* c: {&at_once, &later}) {
		c->ReadFile();
		c->AtDispatch(1, ud, 3u << 24u, kPlane);
	}
	CHECK(memory.Read(1) == std::vector<uint64_t> {0x30000} && memory.Attempts() == 5); // (the one at the dispatch tries five sizes)
}

PICTURE_TEST(CalibratorKnowsWhatWasNotRead) {
	Calibrator::Options o;
	o.wanted = true;
	o.rules  = {.blocks = {{false, {0, {0}}}, {false, {2, {0}}}}, .jitter_from_image = true};
	static auto& c = *new Calibrator(o); // (it writes its file later)
	Game         game {.by = {2.0 / kPlane.w, -2.0 / kPlane.h}};
	static float tables[2][256];
	const Pointer first(tables[0]), second(tables[1]);
	c.ReadFile();
	for (uint64_t frame = 1; frame <= 105 && c.Found() == nullptr; frame++) {
		const auto values = game.Values(frame);
		for (size_t i = 0; i < 2; i++) std::memcpy(tables[i], values[i].data(), values[i].size() * 4);
		uint32_t ud[16] = {first.lo, first.hi, second.lo, second.hi};
		if (frame % 3 == 0) ud[0] = 0x20000, ud[1] = 0; // the jitter's table is not readable: that is no jitter of 0
		c.AtDispatch(frame, ud, 0xf, kPlane);
		c.AddPicture(game.Picture(frame));
	}
	CHECK(c.Found() != nullptr && c.Found()->jitter_x == 112);
}
