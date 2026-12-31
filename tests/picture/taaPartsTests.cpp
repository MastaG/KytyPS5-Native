// The parts of the TAA adapter that need no pass: the jitter over the frames, the choice of two outputs, the depth of another pass, a TAA that is
// a draw, the passes that keep the game's TAA, and the classes of shaders.
#include "graphics/picture/adapters/taa/depthDonor.h"
#include "graphics/picture/adapters/taa/jitter.h"
#include "graphics/picture/adapters/taa/jitterRound.h"
#include "graphics/picture/adapters/taa/keepTaa.h"
#include "graphics/picture/adapters/taa/outputPick.h"
#include "graphics/picture/adapters/taa/rasterTaa.h"

#include "picture/check.h"
#include "picture/fakeShaders.h"
#include "picture/images.h"
#include "picture/taaGame.h"
#include "picture/takenLock.h"

#include <iterator>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

using namespace Picture;
using namespace Picture::Adapters::Taa;
using namespace PictureTests;

namespace {
Jitter Round(uint64_t call, uint64_t period) { // a sequence that repeats after `period` calls, no value twice in it
	const auto k = static_cast<float>(call % period);
	return {k / 64.0f, -k / 32.0f};
}
bool Same(const std::optional<Jitter>& a, Jitter b) {
	return a && a->x == b.x && a->y == b.y;
}
} // namespace

// ---- The jitter ----
PICTURE_TEST(TaaJitterOfARepeatingSequence) {
	for (const uint64_t period: {2, 8, 16, 19, 32}) {
		JitterSequence s;
		const uint64_t first = 100;
		for (uint64_t c = first; c < first + 2 * period - 1; c++) s.Add(c, Round(c, period));
		CHECK(!s.Predict(first + 2 * period - 1)); // two rounds are not complete
	}
	for (const uint64_t period: {2, 8, 16, 19, 32}) {
		JitterSequence s;
		const uint64_t gap = 100 + 2 * period;
		for (uint64_t c = 100; c < gap; c++) s.Add(c, Round(c, period));
		CHECK(Same(s.Predict(gap), Round(gap, period)));
		CHECK(Same(s.Predict(gap + 1), Round(gap + 1, period))); // the predicted one counts as seen
	}
	JitterSequence longer;
	for (uint64_t c = 0; c < 200; c++) longer.Add(c, Round(c, JitterRound::kLongest + 1));
	CHECK(!longer.Predict(200));
}

PICTURE_TEST(TaaJitterAfterAGap) {
	JitterSequence s;
	for (uint64_t c = 0; c < 40; c++) {
		if (c != 30) s.Add(c, Round(c, 8));
	}
	CHECK(!s.Predict(40)); // one of the last sixteen is not known
	for (uint64_t c = 40; c < 47; c++) s.Add(c, Round(c, 8));
	CHECK(Same(s.Predict(47), Round(47, 8)));
	s.Add(48, {0.5f, 0.5f}); // the sequence changes
	CHECK(!s.Predict(49) && !JitterSequence().Predict(3));
}

// ---- The jitters that Kyty has set ----
namespace {
using Facts::JitterSteps;
constexpr JitterSteps Kytys(uint32_t frames) { return {.frames = frames, .spread = true}; }
float Halton(uint32_t i, uint32_t base) {
	double part = 1, sum = 0;
	for (; i != 0; i /= base) part /= base, sum += part * (i % base);
	return static_cast<float>(sum);
}
Jitter HaltonOf(uint64_t frame, JitterSteps steps, Jitter sign) { return {sign.x * (Halton(steps.Of(frame) + 1, 2) - 0.5f), sign.y * (Halton(steps.Of(frame) + 1, 3) - 0.5f)}; }
Jitter R2Of(uint64_t frame, JitterSteps steps) {
	const auto part = [i = static_cast<float>(steps.Of(frame))](float step) { return i * step + 0.5f - std::floor(i * step + 0.5f) - 0.5f; };
	return {part(0.754878f), part(0.56984f)};
}
bool Close(const std::optional<Jitter>& a, Jitter b) { return a && std::fabs(a->x - b.x) < 1e-5f && std::fabs(a->y - b.y) < 1e-5f; }
} // namespace

// Ten frames behind a change every one is known that cannot be read, and as long as one round of the longest from then on, whichever way the title counts.
PICTURE_TEST(TaaJitterIsCalculated) {
	for (const uint32_t frames: {8u, 9u, 18u, 19u, 32u, 72u}) {
		for (const Jitter sign: {Jitter {1, 1}, Jitter {1, -1}, Jitter {-1, 1}, Jitter {-1, -1}}) {
			for (uint64_t start = 1000; start < 1000 + frames; start++) {
				const auto       place = [&](uint64_t call) { return HaltonOf(call, Kytys(frames), sign); };
				const auto       read  = [&](uint64_t call) { const Jitter p = place(call); return Jitter {p.x + 1e-4f, p.y - 1e-4f}; }; // (as far off as the logged ones)
				CalculatedJitter c;
				c.Begins(Kytys(frames), 1);
				uint64_t call = start;
				for (; call < start + 11; call++) c.Add(call, read(call));
				for (uint64_t n = 0; n < 72; n++) CHECK(Close(c.At(call + n), place(call + n)));
				CHECK(!c.At(call + 72));
				// The title has left out frames that were not counted: the first one that is read says where it is.
				const auto later = [&](uint64_t n) { return n + 5; };
				call += 40;
				c.Add(call, read(later(call)));
				CHECK(Close(c.At(call + 1), place(later(call + 1))) && Close(c.At(call + 9), place(later(call + 9))));
			}
		}
	}
}

// Of what is on its way from the former steps nothing is believed, and nothing is said of a title that has a sequence of its own.
PICTURE_TEST(TaaJitterIsCalculatedForKytysAlone) {
	for (const auto& [from, to]: {std::pair {32u, 18u}, {18u, 17u}, {18u, 72u}, {8u, 9u}}) {
		for (uint64_t change = 500; change < 500 + from; change++) {
			for (const uint64_t later: {0, 1, 3, 7}) {
				for (uint64_t missing = change; missing < change + 40; missing++) {
					const auto       place = [&](uint64_t call) { return HaltonOf(call, Kytys(call < change + later ? from : to), {1, -1}); };
					CalculatedJitter c;
					c.Begins(Kytys(from), 1);
					for (uint64_t call = change - 20; call < change; call++) c.Add(call, place(call));
					CHECK(Close(c.At(change), HaltonOf(change, Kytys(from), {1, -1})));
					c.Begins(Kytys(to), 1);
					for (uint64_t call = change; call < missing; call++) c.Add(call, place(call));
					const auto known = c.At(missing);
					CHECK(known.has_value() == (missing > change + 8) && (!known || Close(known, place(missing))));
				}
			}
		}
	}
	CalculatedJitter own, none;
	own.Begins(Kytys(32), 1); // the title has another sequence
	none.Begins(std::nullopt, 0);
	for (uint64_t call = 1; call < 200; call++) {
		CHECK(!own.At(call) && !none.At(call));
		own.Add(call, R2Of(call, {.frames = 8}));
		none.Add(call, HaltonOf(call, Kytys(32), {1, 1}));
	}
	for (uint64_t call = 200; call < 220; call++) own.Add(call, HaltonOf(call, Kytys(32), {1, 1})); // and has Halton's again
	CHECK(Close(own.At(220), HaltonOf(220, Kytys(32), {1, 1})));
	own.Add(220, R2Of(220, {.frames = 8})), own.Add(221, R2Of(221, {.frames = 8}));
	CHECK(!own.At(222));
}

// ---- The length of the round ----
namespace {
constexpr Size  k4K {3840, 2160};
constexpr auto  Lines = [](uint32_t h) { return Size {h * 16 / 9, h}; };
struct Rounds { // of a game whose own is 8, as the loader is told
	uint32_t length = 8;
	bool     spread  = false;
	int      changes = 0;
	bool     Take(const std::optional<JitterRound::Steps>& to) {
		if (to) CHECK(to->frames != length || to->spread != spread), length = to->frames, spread = to->spread, changes++;
		return to.has_value();
	}
	uint32_t Upscaling(Size render, Size output = k4K, uint32_t run = 1, uint32_t forced = 0) {
		Take(round.Upscaling({render, output, run}, 8, forced));
		return length;
	}
	JitterRound round;
};
} // namespace

// 8 x (output / render)^2, cut: never fewer than the game's own, and no longer than what three times the size asks for. NVIDIA's guide for DLSS has the same numbers.
PICTURE_TEST(TaaJitterRoundOfTheSizes) {
	for (const auto& [render, output, round]: {std::tuple {k4K, k4K, 8u}, {Size {3072, 1728}, k4K, 12u}, {Size {2880, 1620}, k4K, 14u}, {Size {2560, 1440}, k4K, 18u},
	                                           {Size {2304, 1296}, k4K, 22u}, {Size {2227, 1253}, k4K, 23u}, {Size {2176, 1224}, k4K, 24u}, {Size {2112, 1188}, k4K, 26u},
	                                           {Size {1920, 1080}, k4K, 32u}, {Size {1536, 864}, k4K, 50u}, {Size {1280, 720}, k4K, 72u}, {Size {1920, 1080}, Size {2560, 1440}, 14u},
	                                           {Size {1408, 792}, Size {2560, 1440}, 26u}, {Size {768, 432}, k4K, 72u}, {k4K, Size {1920, 1080}, 8u}}) {
		CHECK(JitterRound::For(render, output, 8) == round);
	}
	CHECK(JitterRound::For({1920, 1080}, k4K, 40) == 40 && JitterRound::For({}, k4K, 8) == 8 && JitterRound::For({1, 1}, {65535, 65535}, 8) == JitterRound::kLongest);
	for (uint32_t h = 300; h <= 2160; h++) {
		for (const uint32_t to: {1080u, 1440u, 2160u}) {
			const uint32_t round = JitterRound::For(Lines(h), Lines(to), 8);
			CHECK(round >= 8 && round <= JitterRound::kLongest && round <= JitterRound::For(Lines(h - 1), Lines(to), 8));
		}
	}
}

// Both sizes change in play, and who makes the picture: the steps of the moment, at once with another output or another run of the upscaler, and the game's own with its
// own TAA. An upscaler that asks for as many as the game's still has them in Kyty's order.
PICTURE_TEST(TaaJitterRoundInPlay) {
	Rounds r;
	CHECK(!r.round.Upscaling({}, 8, 0)); // (no frame yet: the game's own stay)
	CHECK(r.Upscaling({1920, 1080}) == 32 && r.spread && r.Upscaling({1920, 1080}, {2560, 1440}) == 14 && r.Upscaling({1920, 1080}) == 32);
	CHECK(!r.round.Upscaling({}, 8, 0)); // (between two runs: they stay)
	CHECK(r.Upscaling({2560, 1440}, k4K, 2) == 18 && r.Upscaling({1280, 720}, k4K, 2) == 72);
	CHECK(r.Take(r.round.GamesOwn(8)) && r.length == 8 && !r.spread && !r.round.GamesOwn(8));
	CHECK(r.Upscaling({2560, 1440}, k4K, 2) == 18 && r.changes == 7);
	CHECK(r.Upscaling({1920, 1080}, k4K, 2, 19) == 19 && r.Upscaling({1280, 720}, k4K, 3, 33) == 33); // (a trial's)
	CHECK(!Rounds().round.GamesOwn(8));
	Rounds same;
	CHECK(same.Upscaling(k4K) == 8 && same.spread && same.changes == 1 && same.Upscaling(k4K) == 8 && same.changes == 1);
	CHECK(same.Take(same.round.GamesOwn(8)) && !same.spread);
}

// A render size that moves all the time: small steps change nothing, a much smaller picture has its round at once and keeps it, and a size that stays has the rule's.
PICTURE_TEST(TaaJitterRoundOfAMovingSize) {
	Rounds r;
	CHECK(r.Upscaling(Lines(1188)) == 26);
	for (int i = 0; i < 200; i++) CHECK(r.Upscaling(Lines(i % 2 == 0 ? 1152 : 1224)) == 26); // 28 and 24
	CHECK(r.changes == 1);
	for (int i = 0; i < 200; i++) (void)r.Upscaling(Lines(i % 3 == 0 ? 1080 : 1440)); // 32 and 18
	CHECK(r.length == 26 && r.changes == 1); // (32 is not a quarter more)
	for (int i = 0; i < 200; i++) (void)r.Upscaling(Lines(i % 7 == 0 ? 864 : 1440)); // 50 and 18
	CHECK(r.length == 50 && r.changes == 2);
	for (unsigned i = 1; i < JitterRound::kLooks; i++) (void)r.Upscaling(Lines(1440));
	CHECK(r.Upscaling(Lines(1440)) == 18 && r.changes == 3);
	for (unsigned i = 1; i < JitterRound::kLooks; i++) CHECK(r.Upscaling(Lines(1368)) == 18); // 19
	CHECK(r.Upscaling(Lines(1368)) == 19 && r.changes == 4);
	for (unsigned i = 1; i < JitterRound::kLooks; i++) CHECK(r.Upscaling(Lines(1296)) == 19);
	CHECK(r.Upscaling(Lines(1296)) == 22 && r.changes == 5);

	// Whatever the sizes do, it gets shorter after getting longer only when kLooks have passed.
	Rounds   any;
	uint32_t before = any.length, state = 1;
	int      longer_at = -100;
	for (int i = 0; i < 20000; i++) {
		state = state * 1103515245u + 12345u;
		const uint32_t now = any.Upscaling(Lines(720 + (state >> 16u) % 21 * 72));
		if (now > before) longer_at = i;
		if (now < before) CHECK(i - longer_at >= static_cast<int>(JitterRound::kLooks));
		before = now;
	}
}

PICTURE_TEST(TaaJitterGuard) {
	JitterGuard g;
	CHECK(!g.Refuses({2.0f, -2.0f}) && !g.Lasting());
	const auto why = g.Refuses({1914.0f, 0.5f});
	CHECK(why == "the jitter read is 1914, 0.5 pixels, more than 2");
	for (int i = 0; i < 118; i++) CHECK(g.Refuses({3.0f, 3.0f}) == why); // the first one's reason, so that the log says it once
	CHECK(!g.Lasting() && g.Refuses({NAN, 0}) && g.Lasting());
	CHECK(!g.Refuses({0, 0}) && !g.Lasting());
	CHECK(g.Refuses({3.0f, 3.0f}) != why);
}

// ---- The output that is shown ----
PICTURE_TEST(TaaOutputPick) {
	for (const size_t history: {0u, 1u}) {
		OutputPick p;
		uint64_t   last[2] = {};
		for (uint64_t run = 0; run < 9; run++) {
			CHECK(!p.Decided() && p.Shown() == 0);
			const uint64_t now[2] = {0x1000 + run % 2, 0x2000 + run % 2}; // both take turns between two images
			p.Observe({now[0], now[1]}, last[history]);
			last[0] = now[0], last[1] = now[1];
		}
		CHECK(p.Decided() && p.Shown() == 1 - history);
	}
	OutputPick unclear;
	for (int run = 0; run < 40; run++) unclear.Observe({1, 2}, run % 5 == 0 ? 2 : 1);
	CHECK(!unclear.Decided());
	OutputPick unrelated;
	for (int run = 0; run < 40; run++) unrelated.Observe({1, 2}, 3);
	CHECK(!unrelated.Decided());
}

// ---- The depth of another pass ----
namespace {
struct Registers { // user data with an image from register `at` on
	uint32_t r[16] {}, have = 0;
	Registers(const Gpu::Texture& t, uint32_t at): have(0xffu << at) { std::memcpy(r + at, t.fields, 32); }
};
constexpr Size kSize {2560, 1440};
Gpu::Texture   Depth(uint64_t base, Size size = kSize) { return Image(size.w, size.h, kR32f, base); }
void           Samples(DepthDonor& d, const Gpu::Texture& t, uint32_t at = 0) {
    const Registers r(t, at);
    d.Dispatched(FakeShader(1), r.r, r.have);
}
} // namespace

PICTURE_TEST(TaaDepthDonor) {
	DepthDonor d;
	Samples(d, Depth(0x100000)); // nothing has written that yet
	d.Wrote(0x100000, kSize, 3);
	CHECK(!d.For(kSize)); // no descriptor
	Samples(d, Depth(0x100000), 5);
	CHECK(d.For(kSize) && d.For(kSize)->Base40() == 0x100000 && !d.For({1920, 1080}));
	d.Wrote(0x200000, kSize, 3);
	CHECK(!d.For(kSize)); // the newest one, and that has none
	Samples(d, Depth(0x200000), 8);
	CHECK(d.For(kSize)->Base40() == 0x200000);
	d.Wrote(0x100000, kSize, 3);
	CHECK(d.For(kSize)->Base40() == 0x100000);
	d.Wrote(0x300000, {1920, 1080}, 3); // another size does not count
	CHECK(d.For(kSize)->Base40() == 0x100000);
}

PICTURE_TEST(TaaDepthDonorRefusesOtherViews) {
	DepthDonor d;
	d.Wrote(0x100000, kSize, 3);
	Samples(d, Depth(0x100000, {2560, 1439}));
	Samples(d, Image(kSize.w, kSize.h, kR8, 0x100000));
	Gpu::Texture mip = Depth(0x100000);
	mip.fields[3] |= 1u << 12u; // begins at its second level
	Samples(d, mip);
	Registers half(Depth(0x100000), 0);
	half.have = 0x7f;
	d.Dispatched(FakeShader(1), half.r, half.have);
	CHECK(!d.For(kSize));
}

PICTURE_TEST(TaaDepthDonorForgetsTheOldest) {
	DepthDonor d;
	d.Wrote(0x100000, kSize, 3);
	Samples(d, Depth(0x100000));
	for (uint64_t i = 1; i < 16; i++) d.Wrote(0x100000 * (i + 1), {64, 64}, 3);
	CHECK(d.For(kSize));
	d.Wrote(0x100000 * 17, {64, 64}, 3); // the 17th
	CHECK(!d.For(kSize));
}

// ---- A TAA that is a draw ----
PICTURE_TEST(TaaRasterHistory) {
	const Facts::DrawHistory known {.first_register = 5, .format = kRgba16f};
	const Size               size {3840, 2160};
	uint32_t                 ud[32] {};
	const uint32_t           have = 0xffu << 5u;
	const auto               read = [&](const Gpu::Texture& t) { std::memcpy(ud + 5, t.fields, 32); };
	const auto               last = Image(3840, 2160, kRgba16f, 0x7000000);
	read(last);
	const auto written = WrittenHistory(ud, have, known, 0x120008000000ull, size);
	CHECK(written && written->Base40() == 0x120008000000ull && Gpu::SizeOf(*written) == size && written->fields[1] >> 8u == last.fields[1] >> 8u);
	CHECK(std::memcmp(written->fields + 2, last.fields + 2, 24) == 0); // but for the address the view it reads
	CHECK(!WrittenHistory(ud, have, known, 0, size) && !WrittenHistory(ud, have & ~(1u << 12u), known, 0x8000000, size));
	CHECK(!WrittenHistory(ud, have, known, 0x8000000, {2560, 1440}) && !WrittenHistory(ud, ~0u, {}, 0x8000000, size));
	read(Image(3840, 2160, kR32f, 0x7000000));
	CHECK(!WrittenHistory(ud, have, known, 0x8000000, size));
}

PICTURE_TEST(TaaRasterDrawAndReader) {
	RasterTaa          r;
	const Gpu::Texture result = Image(2560, 1440, kRgba16f, 0x100000), history = Image(2560, 1440, kRgba16f, 0x200000);
	uint32_t           ud[32] = {7, 8};
	CHECK(!r.AtReader(0x50, result) && !r.CanReplace(0x100000, kSize, history)); // no draw yet
	r.Drawn(ud, 3, 0x100000);
	const auto can = r.CanReplace(0x100000, kSize, history);
	CHECK(can && can->reader == 0x50 && can->result.Base40() == 0x100000);
	CHECK(!r.CanReplace(0x100000, {1920, 1080}, history) && !r.CanReplace(0x900000, kSize, history));
	const auto draw = r.AtReader(0x51, result);
	CHECK(draw && draw->ud[1] == 8 && draw->have == 3 && draw->history.Base40() == 0x200000);
	CHECK(!r.AtReader(0x51, result) && !r.CanReplace(0x100000, kSize, history)); // once
	r.Drawn(ud, 3, 0x100000);
	CHECK(r.CanReplace(0x100000, kSize, {})->reader == 0x51);
	CHECK(!r.AtReader(0x51, history)); // it reads another image: the draw is used up all the same
	CHECK(!r.AtReader(0x51, result));
	r.Drawn(ud, 3, 0x100000);
	CHECK(!r.AtReader(0x51, Image(2560, 1440, 10, 0x100000))); // a format Kyty's programs do not take
}

// ---- The passes that keep the game's TAA ----
PICTURE_TEST(TaaKeepRules) {
	const uint64_t both = FakeShader(1, 0xaa), hdr = FakeShader(2, 0xbb), other = FakeShader(3, 0xcc);
	CHECK(KeepTaa({.always = true}).NextFrame() && KeepTaa({.always = true}).Always() && !KeepTaa({.always = true}).Watching());
	CHECK(!KeepTaa({.passes = {0xaa}}).Watching() && !KeepTaa({.by_pass = true}).Watching()); // not wanted; nothing listed
	KeepTaa k({.by_pass = true, .passes = {0xaa}, .hdr_passes = {0xbb}});
	CHECK(k.Watching() && !k.NextFrame() && !k.Always());
	k.Saw(other, true, {.hdr = true});
	k.Saw(hdr, true, {.hdr = false});
	k.Saw(0, true, {});
	CHECK(!k.NextFrame());
	const auto keeps = [&k](uint64_t shader, bool dispatch, const KeepTaa::Now& now) { // (a loaded build host can stop the thread for 0.12 s)
		for (int i = 0; i < 20; i++) {
			k.Saw(shader, dispatch, now);
			if (k.NextFrame()) return true;
		}
		return false;
	};
	CHECK(keeps(hdr, true, {.hdr = true}));
	std::this_thread::sleep_for(std::chrono::milliseconds(130));
	CHECK(!k.NextFrame());
	CHECK(keeps(both, false, {}));
}

PICTURE_TEST(TaaKeepLogsEachPassOnce) {
	LogLines log;
	KeepTaa  k({.passes = {0xaa}, .log = true});
	k.Saw(FakeShader(1, 0xaa), true, {.hdr = true, .hdr_from_pass = true, .taa_runs = 12});
	k.Saw(FakeShader(2, 0xaa), true, {}); // the same code at another address
	k.Saw(FakeShader(3, 0xcc), false, {});
	k.Saw(FakeShader(3, 0xcc), false, {});
	CHECK(!k.NextFrame() && log.Count() == 2);
	CHECK(log.Has(0, "\"hash\":\"00000000000000aa\"") && log.Has(0, "\"kind\":\"dispatch\",\"hdr\":1,\"hdr_by\":\"final_pass\",\"listed\":\"both\",\"taa_frame\":12"));
	CHECK(log.Has(1, "\"kind\":\"draw\",\"hdr\":0,\"hdr_by\":\"video_out\",\"listed\":\"no\""));
	for (unsigned i = 0; i < 1100; i++) k.Saw(FakeShader(10 + i, 0x1000 + i), false, {});
	CHECK(log.Count() == 1024 + 1 && log.Has(1024, "keep_taa_candidate_log_full"));
}

// ---- Classes of shaders ----
PICTURE_TEST(ShaderClassesAskOnce) {
	Gpu::ShaderClasses<uint16_t> classes(3), others(3);
	int                     asked = 0;
	const auto              of    = [&asked](uint64_t, uint64_t hash) { return asked++, static_cast<uint16_t>(hash); };
	const uint64_t          a = FakeShader(1, 11), b = FakeShader(2, 22);
	CHECK(classes.Of(a, of) == 11 && classes.Of(a, of) == 11 && classes.Of(b, of) == 22 && asked == 2);
	CHECK(others.Of(a, [](uint64_t, uint64_t) { return uint16_t {5}; }) == 5 && classes.Of(a, of) == 11 && asked == 2); // no mix-up between two objects

	const uint64_t unread = UnreadableShader(3), never = FakeShader(4, 0);
	CHECK(!classes.Of(unread, of) && asked == 2);
	FakeShader(3, 33); // now it can be read
	CHECK(classes.Of(unread, of) == 33 && classes.Of(never, of) == 0 && classes.Of(never, of) == 0 && asked == 4);
	CHECK(classes.Of(a, of) == 11 && asked == 5); // the fourth address started the memory anew: every thread asks again
}

PICTURE_TEST(ShaderClassesWaitOnce) { // for a taken lock
	Gpu::ShaderClasses<uint16_t> classes(2);
	const auto              of = [](uint64_t, uint64_t hash) { return static_cast<uint16_t>(hash); };
	const uint64_t          a = UnreadableShader(1), b = UnreadableShader(2), c = UnreadableShader(3);
	const TakenLock         lock;
	const auto              attempts = [&](uint64_t shader) {
		const int before = lock.Attempts();
		CHECK(!classes.Of(shader, of));
		return lock.Attempts() - before;
	};
	CHECK(attempts(a) > 1 && attempts(a) == 1 && attempts(a) == 1);
	CHECK(attempts(b) > 1 && attempts(a) == 1 && attempts(c) > 1 && attempts(a) > 1); // (it remembers no more of these either)
}

PICTURE_TEST(ShaderClassesForgetReplacedCode) {
	Gpu::ShaderClasses<uint16_t> classes(100);
	int                     asked = 0;
	const auto              of    = [&asked](uint64_t, uint64_t hash) { return asked++, static_cast<uint16_t>(hash); };
	const uint64_t          a = FakeShader(1, 11), b = FakeShader(2, 22);
	CHECK(classes.Of(a, of) == 11 && classes.Of(b, of) == 22 && asked == 2);
	FakeShader(1, 33); // the game puts another one there, and says so
	Gpu::CodeCreated(a);
	CHECK(classes.Of(a, of) == 33 && classes.Of(a, of) == 33 && classes.Of(b, of) == 22 && asked == 3); // the others are still known
	FakeShader(1, 44);
	int other = 0; // another thread, whose own answers are as old
	std::thread([&] {
		CHECK(classes.Of(a, of) == 33);
		Gpu::CodeCreated(a);
		other = *classes.Of(a, of);
	}).join();
	CHECK(other == 44 && classes.Of(a, of) == 44 && asked == 4);
	FakeShader(1, 55);
	Gpu::CodeCreated(a);
	for (uint64_t i = 0; i < 1024; i++) Gpu::CodeCreated(0x10000 + i * 0x100); // more than are kept: all are looked at again
	CHECK(classes.Of(a, of) == 55 && classes.Of(b, of) == 22 && asked == 6);
}

// The table is as full as it gets, so that many stand beside the place they belong to: one that goes must not hide them.
PICTURE_TEST(ShaderClassesForgetOnlyWhatIsReplaced) {
	Gpu::ShaderClasses<uint16_t> classes(64);
	int                          asked = 0;
	const auto                   of    = [&asked](uint64_t, uint64_t hash) { return asked++, static_cast<uint16_t>(hash); };
	uint64_t                     at[64];
	for (unsigned i = 0; i < 64; i++) CHECK(classes.Of(at[i] = FakeShader(100 + i, 1000 + i), of) == 1000 + i);
	for (unsigned round = 1; round < 40; round++) {
		const unsigned gone[] = {round * 7 % 64, round * 29 % 64, round * 53 % 64};
		for (const unsigned i: gone) FakeShader(100 + i, 1000 * round + i), Gpu::CodeCreated(at[i]);
		const int before = asked;
		for (unsigned i = 0; i < 64; i++) {
			const uint16_t is = *classes.Of(at[i], [&](uint64_t, uint64_t hash) {
				CHECK(std::find(std::begin(gone), std::end(gone), i) != std::end(gone));
				return of(0, hash);
			});
			CHECK(is % 1000 == i && *classes.Of(at[i], of) == is);
		}
		CHECK(asked - before <= 3 && !classes.Cleared());
	}
}

// RECORD asks at every pass: whoever holds the lock, to look at a shader that is new, holds up nobody who asks for one that is known.
PICTURE_TEST(ShaderClassesKnownNeedNoLock) {
	Gpu::ShaderClasses<uint16_t> classes(4096);
	const auto                   of = [](uint64_t, uint64_t hash) { return static_cast<uint16_t>(hash); };
	uint64_t                     at[300]; // (more than a few answers beside the table would hold)
	for (unsigned i = 0; i < 300; i++) (void)classes.Of(at[i] = FakeShader(200 + i, 1 + i), of);
	const uint64_t    slow = FakeShader(600, 7);
	std::atomic<bool> looks {false}, done {false};
	std::thread       other([&] {
        (void)classes.Of(slow, [&](uint64_t, uint64_t) {
            looks = true;
            for (int i = 0; i < 5000 && !done; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return uint16_t {7};
        });
    });
	while (!looks) std::this_thread::yield();
	const auto from = std::chrono::steady_clock::now();
	for (unsigned i = 0; i < 300; i++) CHECK(classes.Of(at[i], of) == 1 + i);
	CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(4));
	done = true;
	other.join();
}

// While the game makes shaders, on a thread of its own, everybody reads the class of the code he asks for.
PICTURE_TEST(ShaderClassesReadWhileTheyChange) {
	Gpu::ShaderClasses<uint16_t> classes(256);
	const auto                   of = [](uint64_t, uint64_t hash) { return static_cast<uint16_t>(hash); };
	uint64_t                     at[200];
	for (unsigned i = 0; i < 200; i++) at[i] = FakeShader(700 + i, 1 + i);
	std::atomic<bool> stop {false};
	std::atomic<int>  wrong {0};
	std::thread       readers[2];
	for (auto& r: readers) {
		r = std::thread([&] {
			while (!stop) {
				for (unsigned i = 0; i < 200; i++) wrong += classes.Of(at[i], of) == 1 + i ? 0 : 1;
			}
		});
	}
	for (unsigned n = 0; n < 3000; n++) Gpu::CodeCreated(at[n * 13 % 200]); // (the same code again: each is thrown out and comes back)
	stop = true;
	for (auto& r: readers) r.join();
	CHECK(wrong == 0);
}
