#include "graphics/picture/adapters/calibration/calibrator.h"

#include "picture/check.h"
#include "picture/taaGame.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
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
// Motion vectors that say `per_pixel` everywhere.
std::vector<float> Motion(Offset v) {
	std::vector<float> out;
	for (size_t i = 0; i < static_cast<size_t>(kPlane.w) * kPlane.h; i++) {
		out.push_back(static_cast<float>(v.x));
		out.push_back(static_cast<float>(v.y));
	}
	return out;
}
FramePair Pair(const std::vector<float>& before, const std::vector<float>& after, const std::vector<float>& motion, uint32_t factor = 1) {
	return {before.data(), after.data(), motion.data(), kPlane, kPlane.w, factor};
}
bool Near(double a, double b, double by) {
	return std::fabs(a - b) < by;
}

struct Pointer { // a guest address in two registers
	uint32_t lo, hi;
	explicit Pointer(const void* p): lo(static_cast<uint32_t>(reinterpret_cast<uint64_t>(p))), hi(static_cast<uint32_t>(reinterpret_cast<uint64_t>(p) >> 32u)) {}
};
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

PICTURE_TEST(CalibrationReadsConstants) {
	static float    buffer[1024], table[256];
	static uint32_t descriptors[8] {};
	for (size_t i = 0; i < 1024; i++) buffer[i] = static_cast<float>(i);
	for (size_t i = 0; i < 256; i++) table[i] = 1000.0f + static_cast<float>(i);
	const Pointer to_buffer(buffer), to_descriptors(descriptors), to_table(table);
	descriptors[4] = to_buffer.lo;
	descriptors[5] = to_buffer.hi | (16u << 16u); // the bits above the address
	descriptors[6] = 128;                         // its size
	const uint32_t           ud[32] = {to_descriptors.lo, to_descriptors.hi, to_table.lo, to_table.hi};
	const std::vector<Block> blocks = {{true, {0, {16}}}, {false, {2, {0}}}, {true, {6, {0}}}};
	const auto               read   = ReadConstants(ud, 0xf, blocks, 2048, -1.0f);
	CHECK(read && read->size() == 3 && (*read)[0].size() == 512 && (*read)[1].size() == 256 && (*read)[2].size() == 512);
	CHECK((*read)[0][31] == 31 && (*read)[0][32] == -1 && (*read)[1][255] == 1255 && (*read)[2][0] == -1);
	CHECK(!ReadConstants(ud, 0, blocks, 2048, 0));

	float v = 0;
	CHECK(ReadConstant(ud, 0xf, blocks[0], 700, &v) && v == 700 && ReadConstant(ud, 0xf, blocks[1], 3, &v) && v == 1003);
	CHECK(!ReadConstant(ud, 0xf, blocks[2], 0, &v) && !ReadConstant(ud, 0x3, blocks[1], 0, &v));
	table[3] = NAN;
	CHECK(!ReadConstant(ud, 0xf, blocks[1], 3, &v));
}

PICTURE_TEST(CalibrationSample) {
	const uint32_t        pitch = 8;
	std::vector<float>    in(pitch * 4, 1.0f), out(pitch * 4, 3.0f), depth(pitch * 4, 0.5f);
	std::vector<uint32_t> motion(pitch * 4, 0x3c00u | (0xc000u << 16u)); // 1, -2
	in[2]          = INFINITY;                                          // left out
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

// ---- The whole measurement ----
namespace {
struct Game {
	bool   by_picture = false;
	double brightness = 1.0; // of the TAA's output
	Offset by {1, 1};
	Offset camera {};

	// (the camera goes 3 elements right and 2 down a frame; the vectors are UV, previous minus current)
	PictureSample Picture(uint64_t frame) {
		camera.x += 3;
		camera.y += 2;
		const auto    jitter = JitterOf(static_cast<int>(frame));
		PictureSample s;
		s.frame          = frame;
		s.input          = Seen({camera.x - jitter.x, camera.y - jitter.y});
		s.input_mean     = 1;
		s.output_mean    = brightness;
		s.motion         = Motion({3.0 / kPlane.w, 2.0 / kPlane.h});
		s.size           = kPlane;
		s.pitch          = kPlane.w;
		s.render         = kPlane;
		s.depth_inverted = true;
		return s;
	}
	Constants Values(uint64_t frame) const { return ConstantsOf {.by = by, .exposure = brightness}(static_cast<int>(frame)); }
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
	CHECK(found && pictures % 15 == 0 && pictures >= 60); // three looks that agree, after enough pairs for one
	CHECK(found->jitter_x == 112 && found->jitter_y == 113 && found->jitter_kx == kPlane.w / 2.0 && found->jitter_ky == -(kPlane.h / 2.0));
	CHECK(!found->exposure && m.Seen().shifts > 16);
}

// ---- The calibrator: file, thread, state ----
PICTURE_TEST(CalibratorNotWanted) {
	Calibrator c(Calibrator::Options {});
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
	CHECK(second.Found() == nullptr); // not asked yet
	CHECK(!second.Measuring() && second.Found() != nullptr && second.Found()->jitter_x == 112 && second.Found()->motion.sx == 1);
	unlink(path.c_str());
}
