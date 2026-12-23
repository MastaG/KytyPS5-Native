#include "graphics/picture/adapters/calibration/calibrator.h"

#include "picture/check.h"
#include "picture/taaGame.h"
#include "picture/takenLock.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

using namespace Picture;
using namespace Picture::Adapters::Calibration;
using namespace PictureTests;

namespace {
constexpr Size kRender {3840, 2160};

std::vector<Constants> Frames(int n, const ConstantsOf& of) {
	std::vector<Constants> out;
	for (int f = 0; f < n; f++) out.push_back(of(f));
	return out;
}
FramePair Pair(const std::vector<float>& before, const std::vector<float>& after, const std::vector<float>& motion, uint32_t factor = 1) {
	return {before.data(), after.data(), motion.data(), kPlane, kPlane.w, factor};
}
bool Near(double a, double b, double by) {
	return std::fabs(a - b) < by;
}
} // namespace

PICTURE_TEST(CalibrationJitterByConstants) {
	const struct {
		Units  units;
		Offset by;
	} kCases[] = {{Units::Pixels, {1, 1}}, {Units::Uv, {1.0 / 3840, 1.0 / 2160}}, {Units::Ndc, {2.0 / 3840, -2.0 / 2160}}};
	for (const auto& c: kCases) {
		const auto found = FindJitter(Frames(32, {.by = c.by}), kRender);
		CHECK(found && found->block == 0 && found->dword == 112 && found->units == c.units);
	}
	CHECK(FindJitter(Frames(16, {}), kRender) && !FindJitter(Frames(15, {}), kRender));
	CHECK(!FindJitter(Frames(32, {.by = {0, 1}}), kRender) && !FindJitter(Frames(32, {.by = {3, 3}}), kRender)); // one axis; too large
	auto frames = Frames(32, {.by = {0.4, 0.4}});
	CHECK(FindJitter(frames, kRender));
	for (auto& f: frames) f[0][112] += 0.2f; // not centred
	CHECK(!FindJitter(frames, kRender));
	frames = Frames(32, {});
	frames[5][0].resize(100); // a frame of another shape
	CHECK(!FindJitter(frames, kRender));
}

PICTURE_TEST(CalibrationJitterIsASequence) {
	const auto found = [](int period, int hold) { // each of `period` values for `hold` frames
		std::vector<Constants> frames;
		for (int f = 0; f < 32; f++) {
			const int i = (f / hold) % period + 1;
			frames.push_back(ConstantsOf {}(f));
			frames.back()[0][112] = static_cast<float>(Halton(i, 2) - 0.5);
			frames.back()[0][113] = static_cast<float>(Halton(i, 3) - 0.5);
		}
		return FindJitter(frames, kRender).has_value();
	};
	CHECK(found(8, 1) && !found(8, 2));
	CHECK(found(4, 1) && !found(3, 1));
	CHECK(found(25, 1) && !found(26, 1)); // of 32: too many different ones are noise

	auto frames = Frames(32, {});
	for (auto& f: frames) f[0][60] = f[0][112] - 0.05f, f[0][61] = f[0][113] - 0.05f;
	CHECK(FindJitter(frames, kRender)->dword == 112); // the better centred of two
}

PICTURE_TEST(CalibrationExposure) {
	std::vector<Constants> frames;
	std::vector<double>    ratios, ones(32, 1.0);
	for (int f = 0; f < 32; f++) {
		const double exposure = 2.0 + 0.5 * std::sin(f * 0.2);
		frames.push_back(ConstantsOf {.exposure = exposure}(f));
		ratios.push_back(exposure * (1.0 + 0.01 * std::sin(f * 1.7))); // measured to one part in a hundred
	}
	const auto found = FindExposure(ratios, frames);
	CHECK(found && !found->none && found->block == 1 && found->dword == 2);
	const auto none = FindExposure(ones, frames);
	CHECK(none && none->none);
	for (double& r: ratios) r *= 1.2; // nothing follows that
	CHECK(!FindExposure(ratios, frames) && !FindExposure({2, 2}, {frames[0], frames[1]}));

	const auto of = [&frames](size_t n, double first, double rest) { // the ratios: `first` in n frames, then `rest`
		std::vector<double> r(n, first);
		r.resize(frames.size(), rest);
		return FindExposure(r, frames);
	};
	CHECK(of(32, 1.03, 0)->none && !of(32, 1.1, 0));
	CHECK(of(28, 1, 1.5)->none && !of(27, 1, 1.5)); // (the constants that are 1 are no exposure)
	CHECK(!of(16, 1.06, 0.98));                     // one on average
	for (const double r: {0.945, 0.955, 1.045, 1.05, 1.06}) CHECK(!of(32, r, 0)); // a little brighter or darker: no constant says so
	for (auto& f: frames) f[1][2] = 2;
	CHECK(of(27, 2, 3) && !of(26, 2, 3));
	for (auto& f: frames) f[1][2] = 1.05f; // as near to 1 as that, but it is one
	const auto close = of(16, 1.045, 1.06);
	CHECK(close && !close->none && close->block == 1 && close->dword == 2);
	for (auto& f: frames) f[1][2] = 1.025f;
	CHECK(!of(32, 1.06, 0)); // nearer than 1 is, but not twice as near
	for (auto& f: frames) f[1][2] = 1.1f;
	CHECK(of(28, 1.1, 0.7) && !of(27, 1.1, 0.7)); // four frames of 32 may be far off
	for (auto& f: frames) f[1][2] = 1.05f;
	frames[3][1][2] = 0; // (of no use in one frame)
	CHECK(of(32, 1.05, 0));
}

PICTURE_TEST(CalibrationMotionVotes) {
	const Offset moved {6, -3}; // elements the content goes from one frame to the next
	const auto   before = Seen({0, 0}), after = Seen({-moved.x, -moved.y});
	const Size   render {kPlane.w * 3, kPlane.h * 3};
	for (const Convention truth: {Convention {-1, -1, Units::Uv}, Convention {1, -1, Units::Pixels}, Convention {1, 1, Units::Ndc}}) {
		const auto  motion = Motion({-moved.x * 3 / truth.ScaleX(render.w), -moved.y * 3 / truth.ScaleY(render.h)});
		MotionVotes votes;
		for (int i = 0; i < 3; i++) votes.Add(MotionErrors(Pair(before, after, motion, 3), render));
		CHECK(!votes.Verdict() && votes.Votes() == 3); // four are needed
		votes.Add(MotionErrors(Pair(before, after, motion, 3), render));
		const auto found = votes.Verdict();
		CHECK(found && found->sx == truth.sx && found->sy == truth.sy && found->units == truth.units);
	}
	CHECK(MotionErrors(Pair(before, before, Motion({0, 0}), 3), render).empty()); // nothing moves

	// Moving is what goes an element or more, in at least one convention, and has detail; 2000 such pixels are needed, of every second one.
	const auto counted = [&](const std::vector<float>& picture, double elements, uint32_t columns) {
		auto motion = Motion({elements / kPlane.w, 0});
		for (size_t i = 0; i < picture.size(); i++) {
			if (i % kPlane.w >= columns) motion[i * 2] = NAN;
		}
		return !MotionErrors(Pair(picture, picture, motion), kPlane).empty();
	};
	auto faint = before;
	for (float& v: faint) v = 0.5f + 0.001f * v;
	CHECK(counted(before, 1.1, kPlane.w) && !counted(before, 0.9, kPlane.w) && !counted(faint, 1.1, kPlane.w));
	CHECK(counted(before, 1.1, 46) && !counted(before, 1.1, 40));

	std::vector<double> clear(Conventions().size() + 1, 1.0), other = clear, close = clear;
	clear[2] = other[5] = 0.5;
	close[2]            = 0.93; // of the second best, which is half of no motion
	close.back()        = 2.0;
	MotionVotes votes;
	for (int i = 0; i < 6; i++) votes.Add(clear);
	votes.Add(close); // no clear winner: no vote
	CHECK(votes.Pairs() == 7 && votes.Votes() == 6);
	votes.Add(other);
	votes.Add(other);
	CHECK(votes.Verdict()); // six of eight
	votes.Add(other);
	CHECK(!votes.Verdict());
}

PICTURE_TEST(CalibrationDepth) {
	std::vector<float> reversed(10000), forward(10000);
	for (size_t i = 0; i < reversed.size(); i++) {
		reversed[i] = i % 10 < 7 ? 0.003f : 0.4f;
		forward[i]  = 1.0f - reversed[i];
	}
	CHECK(DepthInverted(reversed.data(), reversed.size()) == true && DepthInverted(forward.data(), forward.size()) == false);
	CHECK(!DepthInverted(reversed.data(), 1000) && !DepthInverted(nullptr, 0)); // too few
	const std::vector<float> middle(10000, 0.11f), other(10000, 0.89f), view(10000, 120.0f);
	for (const size_t tenths: {3, 4}) { // a third has to lie there
		std::vector<float> far0(10000, 0.5f), far1 = far0;
		for (size_t i = 0; i < far0.size(); i++) {
			if (i % 10 < tenths) far0[i] = 0.05f, far1[i] = 0.95f;
		}
		CHECK(DepthInverted(far0.data(), far0.size()).has_value() == (tenths == 4) && DepthInverted(far1.data(), far1.size()).has_value() == (tenths == 4));
	}
	CHECK(!DepthInverted(middle.data(), middle.size()) && !DepthInverted(other.data(), other.size()) && !DepthInverted(view.data(), view.size()));
}

PICTURE_TEST(CalibrationShift) {
	const Offset change {0.3, -0.2};
	const auto   still = Motion({0, 0});
	const auto   before = Seen({0, 0}), after = Seen({-change.x, -change.y});
	const auto   shift = ShiftWhereStill(Pair(before, after, still), 0.01f);
	CHECK(shift && Near(shift->dx, change.x, 0.02) && Near(shift->dy, change.y, 0.02));
	const auto scaled = ShiftWhereStill(Pair(before, after, still, 2), 0.01f);
	CHECK(scaled && Near(scaled->dx, 2 * shift->dx, 1e-9) && Near(scaled->dy, 2 * shift->dy, 1e-9));
	CHECK(!ShiftWhereStill(Pair(before, after, Motion({0.02, 0})), 0.01f));
	CHECK(!ShiftWhereStill(Pair(before, Seen({-1.8, 0}), still), 0.01f)); // more than a jitter
	const std::vector<float> flat(before.size(), 0.5f);
	CHECK(!ShiftWhereStill(Pair(flat, flat, still), 0.01f));

	// The camera goes 4 elements right as well; the vectors, in pixels, say where a pixel was.
	const auto moved  = Seen({4 - change.x, -change.y});
	const auto motion = Motion({4, 0});
	const auto rest   = ShiftAfterMotion(Pair(before, moved, motion), 1, 1, 12);
	CHECK(rest && Near(rest->dx, change.x, 0.03) && Near(rest->dy, change.y, 0.03));
	CHECK(!ShiftAfterMotion(Pair(before, moved, motion), 1, 1, 3.9)); // faster than allowed
}

PICTURE_TEST(CalibrationShiftNeedsPixels) {
	const auto before = Seen({0, 0}), after = Seen({0.2, 0.2});
	const auto found  = [&](uint32_t still_columns) {
		auto motion = Motion({1, 1});
		for (size_t i = 0; i < before.size(); i++) {
			if (i % kPlane.w < still_columns) motion[i * 2] = motion[i * 2 + 1] = 0;
		}
		return ShiftWhereStill(Pair(before, after, motion), 0.01f);
	};
	uint32_t columns = 1;
	while (columns < kPlane.w && !found(columns)) columns++;
	CHECK(columns < kPlane.w && found(columns)->n >= 4000 && found(columns)->n < 4000 + kPlane.h);

	auto half = before; // without detail in its lower half
	std::fill(half.begin() + static_cast<ptrdiff_t>(half.size() / 2), half.end(), 0.5f);
	CHECK(ShiftWhereStill(Pair(half, half, Motion({0, 0})), 0.01f)->n <= half.size() / 2 + kPlane.w);
}

namespace {
// Darker by `by` from row `from` on, counted as the measurement sees brightness: v / (v + 0.18).
std::vector<float> Darker(std::vector<float> picture, double by, uint32_t from) {
	for (size_t i = static_cast<size_t>(from) * kPlane.w; i < picture.size(); i++) {
		const double p = picture[i] / (picture[i] + 0.18) - by;
		picture[i]     = static_cast<float>(0.18 * p / (1 - p));
	}
	return picture;
}
// Diagonal stripes, with `across` times as strong ones across them.
std::vector<float> Stripes(double across, Offset camera) {
	std::vector<float> out;
	for (uint32_t y = 0; y < kPlane.h; y++) {
		for (uint32_t x = 0; x < kPlane.w; x++) {
			const double u = x + camera.x, v = y + camera.y;
			out.push_back(static_cast<float>(0.5 + 0.05 * (std::sin((u + v) * 0.3) + across * std::sin((u - v) * 0.3))));
		}
	}
	return out;
}
} // namespace

PICTURE_TEST(CalibrationShiftAndBrightness) {
	const Offset change {0.3, -0.2};
	const auto   still = Motion({0, 0});
	const auto   before = Seen({0, 0}), after = Seen({-change.x, -change.y});
	const auto   shift  = [&](const std::vector<float>& to) { return ShiftWhereStill(Pair(before, to, still), 0.01f); };
	const auto   right  = [&](const std::optional<Shift>& s, double by) { return s && Near(s->dx, change.x, by) && Near(s->dy, change.y, by); };
	CHECK(right(shift(Darker(after, 0.1, 0)), 0.02)); // the whole picture: an exposure
	// A part of it: up to 0.15 it is taken for a change of the picture, above it something else happened there.
	const uint32_t all = shift(before)->n;
	CHECK(shift(Darker(before, 0.14, kPlane.h / 2))->n > all - 2 * kPlane.w && shift(Darker(before, 0.16, kPlane.h / 2))->n < all / 2 + kPlane.w);
	CHECK(right(shift(Darker(after, 0.2, kPlane.h / 2)), 0.04)); // (the border between the two is an edge of its own)
}

PICTURE_TEST(CalibrationShiftNeedsDetailBothWays) {
	const auto shift = [still = Motion({0, 0})](double across) {
		const auto before = Stripes(across, {0, 0}), after = Stripes(across, {-0.3, 0.2});
		return ShiftWhereStill(Pair(before, after, still), 0.01f);
	};
	CHECK(!shift(0) && !shift(0.1));
	CHECK(shift(0.13) && Near(shift(0.13)->dx, 0.3, 0.03) && Near(shift(0.13)->dy, -0.2, 0.03));
}

PICTURE_TEST(CalibrationShiftLeavesOutEdges) {
	const auto before = Seen({0, 0}), after = Seen({4, 0});
	for (const size_t axis: {0, 1}) {
		const auto shift = [&](float apart) { // the vectors of neighbouring columns, by that many elements
			auto motion = Motion({4, 0});
			for (size_t i = 0; i < before.size(); i += 2) motion[i * 2 + axis] += apart;
			return ShiftAfterMotion(Pair(before, after, motion), 1, 1, 12);
		};
		CHECK(shift(0.04f) && !shift(0.06f));
	}
}

PICTURE_TEST(CalibrationJitterByPicture) {
	const Offset           by {2.0 / 1920, -2.0 / 1080}; // clip space
	std::vector<Constants> before, after;
	std::vector<Shift>     shifts;
	const auto             of = [&by](int f) {
        auto c = ConstantsOf {.by = by}(f);
        c[1][8]  = c[0][112]; // the same pair again, one below the other in a matrix
        c[1][12] = c[0][113];
        return c;
	};
	for (int f = 1; f <= 20; f++) {
		before.push_back(of(f - 1));
		after.push_back(of(f));
		const auto a = JitterOf(f - 1), b = JitterOf(f);
		shifts.push_back({.dx = (b.x - a.x) * 0.4, .dy = (b.y - a.y) * 0.4, .n = 5000}); // detail reads short
	}
	const auto fits = FitJitter(before, after, shifts, {1920, 1080});
	CHECK(!fits.empty() && fits[0].block == 0 && fits[0].x == 112 && fits[0].y == 113 && fits[0].pairs == 20);
	CHECK(fits[0].kx == 960 && fits[0].ky == -540 && Near(fits[0].fit_kx, 384, 1) && Near(fits[0].Score(), 1, 1e-6));
	CHECK(fits.size() == 1); // the copy is no second candidate
	for (auto* frames: {&before, &after}) {
		for (auto& f: *frames) f[0][112] = 0;
	}
	const auto column = FitJitter(before, after, shifts, {1920, 1080});
	CHECK(column.size() == 1 && column[0].block == 1 && column[0].x == 8 && column[0].y == 12);
	shifts.resize(11);
	before.resize(11);
	after.resize(11);
	CHECK(FitJitter(before, after, shifts, {1920, 1080}).empty());
}

namespace {
// Frame pairs whose picture moves by `follows` times what the jitter does; the constants are the jitter times `by`.
struct Pairs {
	std::vector<Constants> before, after;
	std::vector<Shift>     shifts;
	Pairs(int n, Offset follows, Offset by = {1, 1}) {
		for (int f = 1; f <= n; f++) {
			before.push_back(ConstantsOf {.by = by}(f - 1));
			after.push_back(ConstantsOf {.by = by}(f));
			const auto a = JitterOf(f - 1), b = JitterOf(f);
			shifts.push_back({.dx = (b.x - a.x) * follows.x, .dy = (b.y - a.y) * follows.y, .n = 5000});
		}
	}
	[[nodiscard]] std::vector<JitterFit> Fits() const { return FitJitter(before, after, shifts, {1920, 1080}); }
	[[nodiscard]] bool                   Found() const { return !Fits().empty() && Fits()[0].x == 112 && Fits()[0].Score() > 0.9; }
};
} // namespace

PICTURE_TEST(CalibrationJitterInAUnit) {
	CHECK(Pairs(16, {0.4, 0.4}).Found());
	for (const Offset wrong: {Offset {0.04, 0.4}, Offset {0.4, 0.04}, Offset {1.7, 0.4}, Offset {0.4, 1.7}}) CHECK(!Pairs(16, wrong).Found()); // the picture moves too little or too much for these constants
	CHECK(!Pairs(16, {0.4, 0.4}, {0.5, 0.5}).Found() && !Pairs(16, {0.4, 0.4}, {2, 2}).Found()); // too small or too large in pixels, too large in all else
}

PICTURE_TEST(CalibrationPairsThatCount) {
	for (const int still: {4, 5}) { // of 16, in which neither the constants nor the picture changed
		Pairs p(16, {1, 1});
		for (int i = 0; i < still; i++) {
			const auto k = static_cast<size_t>(i);
			p.before[k]  = p.after[k];
			p.shifts[k]  = {.n = 5000};
		}
		CHECK(p.Found() == (still == 4));
	}
	Pairs unread(16, {1, 1}); // the block could not be read in two of the frames
	for (const size_t k: {3, 9}) std::fill(unread.after[k][0].begin(), unread.after[k][0].end(), NAN);
	CHECK(unread.Found() && unread.Fits()[0].pairs == 14);
	Pairs noise(20, {1, 1});
	for (int f = 1; f <= 20; f++) {
		const auto k = static_cast<size_t>(f - 1);
		for (const size_t at: {40, 41}) {
			const int base      = at == 40 ? 5 : 7;
			noise.before[k][0][at] = static_cast<float>(Halton(f, base) - 0.5);
			noise.after[k][0][at]  = static_cast<float>(Halton(f + 1, base) - 0.5);
		}
	}
	CHECK(noise.Fits().size() == 1); // what follows the picture by chance is no candidate
}

PICTURE_TEST(CalibrationFilterWeightIsNoJitter) {
	const auto fits = [](Offset mean) { // the mean of the two constants, by their spread
		std::vector<Constants> before, after;
		std::vector<Shift>     shifts;
		Offset                 sum, squares;
		for (int f = 0; f < 8; f++) {
			const auto j = JitterOf(f);
			sum.x += j.x / 8, sum.y += j.y / 8, squares.x += j.x * j.x / 8, squares.y += j.y * j.y / 8;
		}
		const Offset add {mean.x * std::sqrt(squares.x - sum.x * sum.x) - sum.x, mean.y * std::sqrt(squares.y - sum.y * sum.y) - sum.y};
		const auto   of = [&add](int f) {
			auto c = ConstantsOf {}(f);
			c[0][112] += static_cast<float>(add.x);
			c[0][113] += static_cast<float>(add.y);
			return c;
		};
		for (int f = 1; f <= 16; f++) {
			before.push_back(of(f - 1));
			after.push_back(of(f));
			const auto a = JitterOf(f - 1), b = JitterOf(f);
			shifts.push_back({.dx = b.x - a.x, .dy = b.y - a.y, .n = 5000});
		}
		return FitJitter(before, after, shifts, {1920, 1080});
	};
	CHECK(fits({0.55, 0.55}).size() == 1 && fits({0.55, 0.55})[0].kx == 1 && fits({-0.55, -0.55}).size() == 1);
	CHECK(fits({0.65, 0}).empty() && fits({0, 0.65}).empty() && fits({2, 2}).empty());
}

PICTURE_TEST(CalibrationReadsConstants) {
	static float    buffer[1024], table[256];
	static uint32_t descriptors[8] {};
	for (size_t i = 0; i < 1024; i++) buffer[i] = static_cast<float>(i);
	for (size_t i = 0; i < 256; i++) table[i] = 1000.0f + static_cast<float>(i);
	const Pointer to_buffer(buffer), to_descriptors(descriptors), to_table(table);
	descriptors[4] = to_buffer.lo;
	descriptors[5] = to_buffer.hi | (16u << 16u) | (3u << 30u); // 16 bytes a record, and the bits above that
	descriptors[6] = 8;                                         // records
	const uint32_t           ud[32] = {to_descriptors.lo, to_descriptors.hi, to_table.lo, to_table.hi};
	const std::vector<Block> blocks = {{true, {0, {16}}}, {false, {2, {0}}}, {true, {6, {0}}}};
	const auto               read   = ReadConstants(ud, 0xf, blocks, 2048, -1.0f);
	CHECK(read && read->size() == 3 && (*read)[0].size() == 512 && (*read)[1].size() == 256 && (*read)[2].size() == 512);
	CHECK((*read)[0][31] == 31 && (*read)[0][32] == -1 && (*read)[1][255] == 1255 && (*read)[2][0] == -1);
	CHECK(!ReadConstants(ud, 0, blocks, 2048, 0));
	const auto floats_read = [&](uint32_t stride, uint32_t records) {
		descriptors[5] = to_buffer.hi | (stride << 16u);
		descriptors[6] = records;
		const auto all = ReadConstants(ud, 0xf, blocks, 2048, -1.0f);
		return std::count_if(all->front().begin(), all->front().end(), [](float v) { return v != -1.0f; });
	};
	CHECK(floats_read(0, 128) == 32 && floats_read(4, 32) == 32 && floats_read(16, 128) == 512 && floats_read(16, 0x40000000) == 512);

	float v = 0;
	CHECK(ReadConstant(ud, 0xf, blocks[0], 700, &v) && v == 700 && ReadConstant(ud, 0xf, blocks[1], 3, &v) && v == 1003);
	CHECK(!ReadConstant(ud, 0xf, blocks[2], 0, &v) && !ReadConstant(ud, 0x3, blocks[1], 0, &v));
	table[3] = NAN;
	CHECK(!ReadConstant(ud, 0xf, blocks[1], 3, &v));
}

// The translating thread reads them, so each size is tried once: a second attempt on a taken lock costs 1.5 ms.
PICTURE_TEST(CalibrationNeverWaitsForConstants) {
	static const uint32_t descriptor[4] = {0x20000, 0, 0, 0}; // (nothing is mapped there)
	const Pointer         to_descriptor(descriptor);
	const uint32_t        ud[32] = {0x30000, 0, to_descriptor.lo, to_descriptor.hi};
	const Block           table {false, {0, {0}}}, buffer {true, {2, {0}}};
	{
		const TakenLock lock;
		CHECK(!ReadConstants(ud, 0xf, {table}, 2048, 0) && lock.Attempts() == 5); // 1024 bytes, 512 ... 64
	}
	{
		const TakenLock lock;
		CHECK(!ReadConstants(ud, 0xf, {buffer}, 2048, 0) && lock.Attempts() == 1 + 8); // its descriptor; 2048 bytes ... 16
	}
}

PICTURE_TEST(CalibrationSample) {
	const uint32_t        pitch = 8;
	std::vector<float>    in(pitch * 4, 1.0f), out(pitch * 4, 3.0f), depth(pitch * 4, 0.5f);
	std::vector<uint32_t> motion(pitch * 4, 0x3c00u | (0xc000u << 16u)); // 1, -2
	in[2]          = INFINITY;                                          // left out
	in[0]          = 65504;                                             // (as is a half that ran over)
	in[4]          = 1000;                                              // beside the plane
	const auto s   = SampleOf({.frame = 9, .input = in.data(), .output = out.data(), .depth = depth.data(), .motion = motion.data(), .input_size = {4, 4},
	                           .output_size = {4, 2}, .depth_size = {4, 4}, .motion_size = {4, 4}, .pitch = pitch, .factor = 2, .render = {8, 8}});
	CHECK(s.frame == 9 && s.input_mean == 1 && s.output_mean == 3 && s.input.size() == 32 && s.motion.size() == 64);
	CHECK(s.motion[0] == 1 && s.motion[1] == -2 && !s.depth_inverted && s.factor == 2 && (s.size == Size {4, 4}));
}

// ---- The file ----
PICTURE_TEST(CalibrationFileThereAndBack) {
	const FindingsFile whose {.path = "", .sha256 = "abc", .shader = 0x0123456789abcdefull};
	Findings           f;
	f.jitter       = {true, {12, {0, 16}}};
	f.jitter_x     = 46;
	f.jitter_y     = 50;
	f.jitter_units = Units::Ndc;
	f.exposure     = {.block = {false, {2, {656, 0}}}, .dword = 7};
	f.motion       = {1, -1, Units::Pixels};
	f.depth_inverted = false;
	const std::string text = TextOf(f, whose);
	const auto        back = FindingsOf(text, whose, false);
	CHECK(back && TextOf(*back, whose) == text);
	CHECK(back->jitter.buffer && back->jitter.path.offs == f.jitter.path.offs && back->jitter_y == 50 && back->jitter_units == Units::Ndc);
	CHECK(back->exposure && !back->exposure->block.buffer && back->exposure->dword == 7 && back->motion.sy == -1 && !back->depth_inverted);
	CHECK(!FindingsOf(text, {.sha256 = "abd", .shader = whose.shader}, false) && !FindingsOf(text, {.sha256 = "abc", .shader = 1}, false));
	CHECK(!FindingsOf(text, whose, true)); // the jitter was not measured in the picture
	CHECK(!FindingsOf("", whose, false) && !FindingsOf("[]", whose, false) && !FindingsOf(text.substr(0, text.size() / 2), whose, false));
	std::string no_y = text; // (files of the first kind have only the first dword)
	no_y.replace(no_y.find("dword_y"), 7, "dword_z");
	CHECK(FindingsOf(no_y, whose, false)->jitter_y == 47);
	std::string no_units = text;
	no_units.replace(no_units.find("\"ndc\""), 5, "\"cm\"");
	CHECK(!FindingsOf(no_units, whose, false));
}

#ifdef KYTY_TITLE_PROFILES
PICTURE_TEST(CalibrationFilesOfTheTitles) {
	const struct {
		const char* name;
		const char* sha256;
		uint64_t    shader;
		bool        by_picture;
	} kFiles[] = {{"PPSA38500-01.002.001-4a8b2d1dc72d", "4a8b2d1dc72d7f8320b98a61293cd9a0aad3a99d61b375e4a99e436afc13f3b1", 0xbe611ec637b50b49ull, true},
	              {"PPSA03671-01.001.005-3f15c99ec93a", nullptr, 0x4392398e1aad9cf5ull, false}};
	for (const auto& file: kFiles) {
		const std::string path = std::string(KYTY_TITLE_PROFILES "/") + file.name + ".calibration.json";
		std::ifstream     in(path);
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		const auto        at     = text.find("\"sha256\": \"") + 11;
		const std::string sha256 = file.sha256 != nullptr ? file.sha256 : text.substr(at, 64);
		const auto        found  = Load({.path = path, .sha256 = sha256, .shader = file.shader}, file.by_picture);
		CHECK(found && CreationFlags(*found, true) == 0x79);
		if (file.by_picture) CHECK(found->jitter_kx == -960 && found->jitter_ky == 540 && found->jitter_x == 24 && found->jitter_y == 25 && !found->jitter.buffer);
	}
}
#endif

PICTURE_TEST(CalibrationFlags) {
	Findings f;
	CHECK(CreationFlags(f, false) == 0x79);
	f.depth_inverted = false;
	CHECK(CreationFlags(f, false) == 0x61 && CreationFlags(f, true) == 0x79);
}
