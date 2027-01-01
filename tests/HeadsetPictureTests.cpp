// What a title gives the headset to show (libs/hmd2Picture.h), and where a flat picture goes in the eyes' image
// (graphics/presentation/headsetLayout.h). The structures are those PPSA01317 passed (run of 2026-12-27).
#include "../tools/headset-app/handDrive.h"
#include "libs/audioMix.h"
#include "libs/hapticShape.h"
#include "libs/headsetPad.h"
#include "graphics/presentation/headsetLayout.h"
#include "graphics/presentation/headsetLenses.h"
#include "graphics/presentation/headsetPresses.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/headsetShake.h"
#include "graphics/presentation/overlayChange.h"
#include "graphics/presentation/vrInput.h"
#include "libs/hmd2Picture.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <unistd.h>
#include <vector>

using namespace Libs::Hmd2;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what, int line) {
	if (!ok) {
		std::printf("FAILED line %d: %s\n", line, what);
		g_failed++;
	}
}
#define CHECK(x) Check((x), #x, __LINE__)

// The registered layer: two layers of one 2400x2040 array, both with DCC.
SceHmd2ReprojectionSource Registered() {
	SceHmd2ReprojectionSource s {};
	s.layerType               = 0x10;
	const uint32_t words[16] = {0x1203c000, 0xc3200000, 0x01fdc257, 0xd1b00fac, 0,          0x00700000, 0x207b0000, 0x00120017,
	                            0x1203c000, 0xc3200000, 0x01fdc257, 0xd1b00fac, 0x00010001, 0x00700000, 0x207b0000, 0x00120017};
	std::memcpy(s.data, words, sizeof(words));
	return s;
}

// The layer of a flip that shows the film: one 3840x2160 texture in the same memory.
SceHmd2ReprojectionSettingHead Film() {
	SceHmd2ReprojectionSettingHead s {};
	s.layerType             = 0x12;
	const uint32_t words[8] = {0x1203c000, 0xc3200000, 0x021bc3bf, 0x91b00fac, 0, 0x00700000, 0x207b0000, 0x00120017};
	std::memcpy(s.textures[0], words, sizeof(words));
	s.textures[1][0] = 0x92; // the sampler: not a texture
	s.textures[1][1] = 0x00fff000;
	return s;
}

void Pictures() {
	const char*         why = nullptr;
	ReprojectionPicture p;
	const auto          reg = Registered();
	CHECK(ReadReprojectionPicture(reg.layerType, reg.data, p, &why));
	CHECK(p.count == 2 && p.stereo && p.width == 2400 && p.height == 2040);
	// The right eye keeps its layer and its DCC.
	CHECK(p.textures[1][4] == 0x00010001 && p.textures[1][6] == 0x207b0000 && p.textures[1][7] == 0x00120017);
	CHECK(p.pixel_format != 0);

	const auto film = Film();
	CHECK(ReadReprojectionPicture(film.layerType, film.textures, p, &why));
	CHECK(p.count == 1 && !p.stereo && p.width == 3840 && p.height == 2160);
	CHECK(p.textures[1][0] == 0); // the sampler was not taken for a texture

	// Two separate textures.
	auto two = Registered();
	two.data[8] += 0x26000;
	two.data[12] = 0;
	CHECK(ReadReprojectionPicture(two.layerType, two.data, p, &why) && p.count == 2 && p.textures[1][0] == two.data[8]);
	// One texture for both eyes: they are side by side in it.
	auto one = Registered();
	std::memcpy(&one.data[8], &one.data[0], 32);
	CHECK(ReadReprojectionPicture(one.layerType, one.data, p, &why) && p.count == 1 && p.stereo);

	// Refused, with a reason and no picture.
	auto bad = Registered();
	bad.data[10] = 0x021bc3bf;
	why          = nullptr;
	CHECK(!ReadReprojectionPicture(bad.layerType, bad.data, p, &why) && why != nullptr && p.count == 0);
	bad         = Registered();
	bad.data[0] = 0;
	bad.data[1] &= ~0xffu;
	why = nullptr;
	CHECK(!ReadReprojectionPicture(bad.layerType, bad.data, p, &why) && why != nullptr);
	why = nullptr;
	CHECK(!ReadReprojectionPicture(0x11, reg.data, p, &why) && why != nullptr);
}

void Flips() {
	FlipPictures        flips;
	ReprojectionPicture a, b, out;
	a.width = 1;
	b.width = 2;
	// Given ahead, three flips deep, as the title does; each flip gets its own.
	flips.Set(2, 3, a);
	flips.Set(0, 4, b);
	CHECK(flips.Take(0, 4, out) && out.width == 2);
	CHECK(flips.Take(2, 3, out) && out.width == 1);
	CHECK(!flips.Take(2, 3, out)); // once
	CHECK(!flips.Take(2, 4, out)); // another flip's
	// Given again before the flip: the last one holds.
	flips.Set(1, 5, a);
	flips.Set(1, 5, b);
	CHECK(flips.Take(1, 5, out) && out.width == 2 && !flips.Take(1, 5, out));
	flips.Set(1, 6, a);
	flips.Clear(); // the port was closed
	CHECK(!flips.Take(1, 6, out));
	// Never taken: the oldest goes, the last 32 stay.
	for (int i = 0; i < 100; i++) {
		a.width = static_cast<uint32_t>(i);
		flips.Set(i % 3, i, a);
	}
	CHECK(!flips.Take(67 % 3, 67, out));
	CHECK(flips.Take(68 % 3, 68, out) && out.width == 68);
	CHECK(flips.Take(99 % 3, 99, out) && out.width == 99);
}

void FlatRect() {
	using namespace Libs::Vr;
	constexpr EyeTangents fov {1.428f, 0.916f, 1.244f, 1.244f};
	const auto            l = FlatPictureRect(0, 3840, 2160, 2000, 2040, fov, 0.0315f);
	const auto            r = FlatPictureRect(1, 3840, 2160, 2000, 2040, fov, 0.0315f);
	// The eyes mirror each other, each inside its half, with the picture's shape.
	CHECK(l.x0 > 0 && l.x1 <= 2000 && r.x0 >= 2000 && r.x1 < 4000);
	CHECK(std::abs((2000 - l.x1) - (r.x0 - 2000)) <= 1 && std::abs(l.x0 - (4000 - r.x1)) <= 1);
	CHECK(l.y0 == r.y0 && l.y1 == r.y1 && std::abs((l.y0 + l.y1) / 2 - 1020) <= 1);
	const float per_x = 2000.0f / (1.428f + 0.916f);
	const float per_y = 2040.0f / (2 * 1.244f);
	CHECK(std::abs((l.x1 - l.x0) / per_x / ((l.y1 - l.y0) / per_y) - 16.0f / 9.0f) < 0.01f);
	// The eyes meet: seen from its eye, each centre lies half the eye distance inwards at the picture's distance.
	const float left_centre  = (l.x0 + l.x1) / 2.0f / per_x - 1.428f;
	const float right_centre = (r.x0 + r.x1 - 4000) / 2.0f / per_x - 0.916f;
	CHECK(std::abs(left_centre - 0.0315f / FLAT_DISTANCE_M) < 0.002f && std::abs(right_centre + 0.0315f / FLAT_DISTANCE_M) < 0.002f);
}

// What a title learns of the headset.
// Each picture goes out with the head it was drawn for, also when three are under way.
void Heads() {
	using namespace Libs::Vr;
	HeadReadings heads;
	const auto   at = [](float x, uint64_t state) { return HeadReading {{true, {0.0f, 0.0f, 0.0f, 1.0f}, {x, 0.0f, 0.0f}}, {}, state}; };
	CHECK(!heads.Find(0));
	heads.Keep(7, at(1.0f, 1));
	heads.Keep(8, at(2.0f, 2));
	heads.Keep(9, at(3.0f, 3));
	CHECK(heads.Find(7)->state == 1 && heads.Find(8)->state == 2 && heads.Find(9)->pose.position[0] == 3.0f);
	heads.Keep(8, at(2.5f, 4)); // asked again: drawn for the last answer
	CHECK(heads.Find(8)->state == 4 && heads.Find(7)->state == 1);
	for (int64_t i = 100; i < 132; i++) {
		heads.Keep(i, at(0.0f, static_cast<uint64_t>(i)));
	}
	// The order of PPSA01317: the reading for the next picture comes before the flip of this one.
	// A second look for a time that has passed is not what the picture was drawn for; but one with an argument used again gets its own.
	HeadReadings again;
	again.Keep(3, at(1.0f, 1), 5000000, true);
	again.Keep(3, at(2.0f, 2), 5008000, false);
	CHECK(again.Find(3)->state == 1);
	again.Keep(3, at(3.0f, 3), 5130000, false); // this title never asks for a time to come
	CHECK(again.Find(3)->state == 3);
	again.Keep(3, at(4.0f, 4), 5131000, true);
	CHECK(again.Find(3)->state == 4);
	again.Keep(4, at(5.0f, 5), 5131000, false);
	CHECK(again.Find(4)->state == 5);

	HeadReadings title;
	title.Keep(PictureOfReading(0, 6524), at(1.0f, 25541));
	title.Keep(PictureOfReading(0, 6525), at(2.0f, 25543));
	CHECK(title.Find(6524)->state == 25541 && title.Find(6525)->state == 25543);
	CHECK(PictureOfReading(9, 6525) == 9);
	CHECK(!heads.Find(7) && heads.Find(100)->state == 100 && heads.Find(131)->state == 131);
}

void Optics() {
	using namespace Libs::Vr;
	VrOptics o;
	CHECK(o.out == FOV_TAN_OUT && o.eye_offset_m == EYE_OFFSET_M);
	// Each eye sees further outwards; the right eye a little less.
	const float left[4] = {1.4f, 0.9f, 1.1f, 1.2f}, right[4] = {0.95f, 1.3f, 1.15f, 1.1f};
	CHECK(CombineEyes(left, right, 0.066f, o));
	CHECK(o.out == 1.4f && o.in == 0.95f && o.top == 1.15f && o.bottom == 1.2f && std::abs(o.eye_offset_m - 0.033f) < 1e-6f);
	// Nonsense changes nothing.
	const float none[4] = {};
	CHECK(!CombineEyes(none, none, 0.063f, o) && !CombineEyes(left, right, 0.0f, o) && o.out == 1.4f);
	// Straight ahead, 30 degrees to the right (about -y) and 30 degrees up (about +x).
	const auto near = [](const VrGaze& g, float x, float y, float z) {
		return g.valid && std::abs(g.direction[0] - x) < 1e-5f && std::abs(g.direction[1] - y) < 1e-5f && std::abs(g.direction[2] - z) < 1e-5f;
	};
	const float s = std::sin(0.2617994f), c = std::cos(0.2617994f);
	CHECK(near(GazeOf({true}), 0.0f, 0.0f, -1.0f));
	CHECK(near(GazeOf({true, {0.0f, -s, 0.0f, c}}), 0.5f, 0.0f, -0.8660254f));
	CHECK(near(GazeOf({true, {s, 0.0f, 0.0f, c}}), 0.0f, 0.5f, -0.8660254f));
	CHECK(!GazeOf({}).valid);
}

// The tables that undo a title's foveation.
void Spread() {
	// Dense in the middle: the texture's middle half holds the picture's middle quarter.
	std::vector<float> columns(2400), rows(2040);
	const auto         fill = [](std::vector<float>& t) {
		for (size_t i = 0; i < t.size(); i++) {
			const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(t.size());
			t[i]          = u < 0.375f ? u * 0.25f / 0.375f : u < 0.625f ? 0.25f + (u - 0.375f) * 2.0f : 1.0f - (1.0f - u) * 0.25f / 0.375f;
		}
	};
	fill(columns);
	fill(rows);
	CHECK(ValidSpreadTable(columns));
	const auto describe = [](const std::vector<float>& t, uint32_t (&w)[8]) {
		const uint64_t at = reinterpret_cast<uint64_t>(t.data());
		const uint32_t n  = static_cast<uint32_t>(t.size()) - 1u;
		w[0] = static_cast<uint32_t>(at >> 8u);
		w[1] = static_cast<uint32_t>((at >> 40u) & 0xffu) | (0x016u << 20u) | ((n & 3u) << 30u);
		w[2] = n >> 2u;
		w[3] = 0x80000004u;
	};
	// (a descriptor holds an address in units of 256 bytes)
	std::vector<float> memory(2 * 2560 + 64);
	auto*              base = reinterpret_cast<float*>((reinterpret_cast<uint64_t>(memory.data()) + 255u) & ~255ull);
	std::copy(columns.begin(), columns.end(), base);
	std::copy(rows.begin(), rows.end(), base + 2560);
	SceHmd2ReprojectionSettingVr3d layer {};
	layer.head.layerType = 0x10;
	layer.foveated       = 1;
	const auto put       = [&](const float* t, size_t n, uint32_t (&w)[8]) {
		std::vector<float> dummy(n);
		describe(dummy, w);
		const uint64_t at = reinterpret_cast<uint64_t>(t);
		w[0]              = static_cast<uint32_t>(at >> 8u);
		w[1]              = (w[1] & ~0xffu) | static_cast<uint32_t>((at >> 40u) & 0xffu);
	};
	for (auto& eye: layer.spread) {
		put(base, columns.size(), eye.textures[0]);
		put(base + 2560, rows.size(), eye.textures[1]);
	}
	const char* why = nullptr;
	// The layer is given before the picture is drawn: the tables still hold an earlier picture's, or nothing.
	std::fill(base, base + columns.size(), 0.0f);
	const auto source = FindSpreadTables(layer, &why);
	CHECK(source && why == nullptr);
	CHECK(source && ReadSpreadTables(*source, &why) == nullptr && why != nullptr);
	why = nullptr;
	std::copy(columns.begin(), columns.end(), base); // drawn: what is there at the flip counts
	const auto t = source ? ReadSpreadTables(*source, &why) : nullptr;
	CHECK(t != nullptr && why == nullptr && t->columns[0] == columns && t->rows[1] == rows);
	base[100] = 0.9f; // a later picture's: what was read stays
	CHECK(t != nullptr && t->columns[0] == columns);
	CHECK(source && ReadSpreadTables(*source, &why) == nullptr && why != nullptr); // now it runs backwards
	base[100]      = columns[100];
	why            = nullptr;
	layer.foveated = 0;
	CHECK(!FindSpreadTables(layer, &why) && why == nullptr);
	layer.foveated = 1;
	// As long as the link carries them, and as long for one eye as for the other.
	const auto wide = [&](size_t left, size_t right) {
		auto l = layer;
		put(base, left, l.spread[0].textures[0]);
		put(base, right, l.spread[1].textures[0]);
		why              = nullptr;
		const auto found = FindSpreadTables(l, &why);
		CHECK(found.has_value() == (why == nullptr));
		return found.has_value();
	};
	CHECK(wide(4096, 4096) && !wide(4097, 4097) && !wide(16384, 16384) && !wide(2400, 2396));
	why                            = nullptr;
	layer.spread[1].textures[0][1] = 0; // another format
	CHECK(!FindSpreadTables(layer, &why) && why != nullptr);
	// Another size: the same places, within a pixel's worth.
	std::vector<float> out(1728);
	ResampleSpreadTable(columns, out);
	bool near = true;
	for (size_t i = 0; i < out.size(); i++) {
		const float u    = (static_cast<float>(i) + 0.5f) / 1728.0f;
		const float want = u < 0.375f ? u * 0.25f / 0.375f : u < 0.625f ? 0.25f + (u - 0.375f) * 2.0f : 1.0f - (1.0f - u) * 0.25f / 0.375f;
		near             = near && std::abs(out[i] - want) < 0.0006f;
	}
	CHECK(near && ValidSpreadTable(out));
	std::vector<float> same(2400);
	ResampleSpreadTable(columns, same);
	bool exact = true;
	for (size_t i = 0; i < same.size(); i++) {
		exact = exact && std::abs(same[i] - columns[i]) < 1e-5f;
	}
	CHECK(exact);
}

// Both foveated eyes side by side in one registered texture, as PPSA01556 registers them.
void SpreadSideBySide() {
	const auto registered = Registered();
	SceHmd2ReprojectionSourceVr3d layer {};
	std::memcpy(&layer, &registered, offsetof(SceHmd2ReprojectionSourceVr3d, foveated));
	std::memcpy(layer.textures[1], layer.textures[0], sizeof(layer.textures[0]));
	const auto source = [&] {
		auto s = registered;
		std::memcpy(static_cast<void*>(&s), &layer, sizeof(layer));
		return s;
	};
	const char* why = nullptr;
	CHECK(!FindSpreadTables(source(), &why) && why == nullptr); // not foveated
	layer.foveated = 1;
	CHECK(!FindSpreadTables(source(), &why) && why != nullptr); // tables without an address
	alignas(256) static float memory[4][64];
	for (int eye = 0; eye < 2; eye++) {
		for (int way = 0; way < 2; way++) {
			auto&          w  = layer.spread[eye].textures[way];
			const uint64_t at = reinterpret_cast<uint64_t>(memory[2 * eye + way]);
			w[0]              = static_cast<uint32_t>(at >> 8u);
			w[1]              = static_cast<uint32_t>((at >> 40u) & 0xffu) | (0x016u << 20u) | (3u << 30u);
			w[2]              = 63u >> 2u;
			w[3]              = 0x80000004u;
			for (int i = 0; i < 64; i++) {
				memory[2 * eye + way][i] = static_cast<float>(i) / 63.0f;
			}
		}
	}
	why              = nullptr;
	const auto found = FindSpreadTables(source(), &why);
	CHECK(found && why == nullptr && found->at[1][1].data() == memory[3]);
	if (!found) {
		return;
	}
	ReprojectionPicture p;
	const auto          s = source();
	CHECK(ReadReprojectionPicture(s.layerType, s.data, p, &why) && p.count == 1 && p.stereo && p.width == 2400);
	// The columns are counted over the eye's half.
	const auto near = [](float a, float b) { return std::abs(a - b) < 1e-5f; };
	p.spread        = ReadSpreadTables(*found, &why);
	CHECK(p.spread != nullptr && why == nullptr);
	if (p.spread == nullptr) {
		return;
	}
	CHECK(near(p.spread->columns[0][63], 1.0f) && near(p.spread->columns[1][0], 0.0f) && near(p.spread->columns[1][21], 21.0f / 63.0f) && near(p.spread->rows[1][63], 1.0f));
	const auto two = SeparateEyes(p);
	CHECK(two.count == 2 && two.width == 1200 && two.height == p.height && two.textures[1] == two.textures[0] && two.stereo);
	CHECK(near(two.spread->columns[0][0], 0.0f) && near(two.spread->columns[0][63], 0.5f) && near(two.spread->columns[1][0], 0.5f) && near(two.spread->columns[1][63], 1.0f));
	CHECK(two.spread->rows[0] == p.spread->rows[0] && p.count == 1 && near(p.spread->columns[0][63], 1.0f)); // (the picture itself is as it was)
	for (int i = 0; i < 64; i++) {
		memory[0][i] *= 0.5f;
	}
	CHECK(ReadSpreadTables(*found, &why) == nullptr && why != nullptr); // half of the eye is no table
	// Nothing to take apart.
	p.spread = nullptr;
	CHECK(SeparateEyes(p).count == 1 && SeparateEyes(p).width == 2400);
	const auto each = Registered();
	CHECK(ReadReprojectionPicture(each.layerType, each.data, p, &why) && SeparateEyes(p).count == 2 && SeparateEyes(p).width == 2400);
	// The field of view of a layer without textures lies elsewhere.
	SceHmd2ReprojectionParamVr3d said {};
	said.layerType        = 0x10;
	const float fov[2][4] = {{1.4f, 0.9f, 1.2f, 1.1f}, {0.9f, 1.4f, 1.2f, 1.1f}};
	std::memcpy(said.fov, fov, sizeof(fov));
	const auto drawn = DrawnFieldOfView<SceHmd2ReprojectionParamVr3d>(&said);
	CHECK(drawn && drawn->out == 1.4f && drawn->in == 0.9f && drawn->top == 1.2f && drawn->bottom == 1.1f);
	said.layerType = 0x12;
	CHECK(!DrawnFieldOfView<SceHmd2ReprojectionParamVr3d>(&said));
}

// Haptic sound as strength and frequency: tones keep theirs, a knock is felt at once and ends, silence is silence.
void HapticShape() {
	const auto play = [](Libs::Haptics::Shaper& s, float hz, float volume, float seconds, double& phase) {
		Libs::Haptics::Touch t;
		std::vector<float>   piece(256 * 2);
		for (int k = 0; k < static_cast<int>(seconds * 48000 / 256); k++) {
			for (size_t i = 0; i < 256; i++) {
				phase += 6.283185307 * static_cast<double>(hz) / 48000;
				piece[i * 2] = volume * static_cast<float>(std::sin(phase));
			}
			t = s.Add(piece.data(), 256, 2, 48000);
		}
		return t;
	};
	for (const float hz: {40.0f, 80.0f, 160.0f, 300.0f}) {
		Libs::Haptics::Shaper s;
		double                phase = 0;
		const auto            t     = play(s, hz, 0.5f, 0.3f, phase);
		CHECK(std::abs(t.hz / hz - 1.0f) < 0.15f);
		CHECK(t.strength > 0.2f && t.strength < 0.55f);
	}
	Libs::Haptics::Shaper s;
	double                phase = 0;
	CHECK(play(s, 100, 0.0f, 0.1f, phase).strength == 0.0f);
	phase            = 1.5; // near its top: a knock
	const auto knock = play(s, 60, 0.8f, 0.006f, phase);
	CHECK(knock.strength > 0.3f);
	CHECK(play(s, 60, 0.0f, 0.1f, phase).strength < 0.02f); // over within a tenth of a second
	(void)play(s, 60, 11.0f, 0.05f, phase); // far over full scale: no longer felt after it than any other
	CHECK(play(s, 60, 0.0f, 0.06f, phase).strength < 0.05f);
	std::vector<float> standing(4800 * 2, 0.7f);
	for (int k = 0; k < 10; k++) {
		(void)s.Add(standing.data(), 4800, 2, 48000);
	}
	CHECK(s.Add(standing.data(), 4800, 2, 48000).strength < 0.02f); // an offset is not felt
	// A knock of 12 ms at the start of a piece is felt as strongly however long the piece is.
	for (const size_t count: {256, 512, 1024, 2048}) {
		std::vector<float> long_one(8192, 0.0f);
		for (size_t i = 0; i < 576; i++) {
			long_one[i] = static_cast<float>(std::sin(6.283185307 * 150.0 * static_cast<double>(i) / 48000));
		}
		Libs::Haptics::Shaper one;
		float                 most = 0.0f;
		for (size_t at = 0; at + count <= long_one.size(); at += count) {
			most = std::max(most, one.Add(long_one.data() + at, count, 1, 48000).strength);
		}
		CHECK(most > 0.9f);
	}
	// A sample that is no number costs itself only.
	std::vector<float>    broken(256, 0.0f);
	Libs::Haptics::Shaper after;
	broken[100] = std::numeric_limits<float>::quiet_NaN();
	broken[101] = std::numeric_limits<float>::infinity();
	CHECK(after.Add(broken.data(), 256, 1, 48000).strength == 0.0f);
	phase = 0;
	CHECK(std::abs(play(after, 100, 0.5f, 0.1f, phase).hz - 100.0f) < 15.0f && play(after, 100, 0.5f, 0.1f, phase).strength > 0.2f);
}

// Knocks and hum of a motor (tools/headset-app/handDrive.h), as the app drives it: once for each picture of the headset.
void HandDrives() {
	struct Ran {
		std::vector<double> knocks; // when each began, ms
		float               first = 0.0f;  // how strong the first push was
		double              push_ms = 0.0; // and until when it lasted, by what the motor is told
		float               last = 0.0f;   // what runs at the end
		float               most_later = 0.0f; // after the first knock and its pause
	};
	const auto run = [](double hz, double ms, auto strength) {
		HandDrive drive;
		Ran       out;
		for (double now = 0.0; now < 499.0; now += 1000.0 / hz) { // (it has been still for a while)
			CHECK(drive.Next(0.0f, now) == 0.0f);
		}
		double before = drive.knock;
		for (int i = 0; i * 1000.0 / hz < ms; i++) {
			const double now   = 500.0 + i * 1000.0 / hz;
			const float  motor = drive.Next(strength(now - 500.0), now);
			if (drive.knock != before) {
				before = drive.knock;
				out.knocks.push_back(now);
				out.first = out.knocks.size() == 1 ? motor : out.first;
			}
			if (out.knocks.size() == 1 && now - out.knocks[0] < HandDrive::APART_MS) {
				out.push_ms = motor > 0.0f ? now - out.knocks[0] + drive.run_ms : out.push_ms;
			} else if (!out.knocks.empty()) {
				out.most_later = std::max(out.most_later, motor);
			}
			out.last = motor;
		}
		return out;
	};
	for (const double hz: {72.0, 90.0, 120.0}) {
		// A menu's tick (PPSA01317): one push of 25 ms at 0.80. The player has approved it: it stays.
		const auto tick = run(hz, 1000, [](double t) { return t < 12.0 ? 1.0f : 0.0f; });
		CHECK(tick.knocks.size() == 1 && std::abs(tick.first - 0.80f) < 1e-6f && std::abs(tick.push_ms - 25.0) < 1e-6 && tick.most_later == 0.0f);
		// A knock that lasts is a longer push, but still one.
		const auto lasts = run(hz, 1000, [](double t) { return t < 60.0 ? 1.0f : 0.0f; });
		CHECK(lasts.knocks.size() == 1 && std::abs(lasts.push_ms - 45.0) < 1e-6);
		// A tone that starts suddenly: a knock, then its hum, not a second knock when the pause is over.
		for (const float level: {0.3f, 0.5f, 0.8f, 1.0f}) {
			const auto tone = run(hz, 2000, [level](double) { return level; });
			CHECK(tone.knocks.size() == 1 && tone.last > HandDrive::FLOOR && tone.last <= HandDrive::CEILING && tone.most_later <= HandDrive::CEILING);
		}
		// What rises clearly above it is a knock again.
		CHECK(run(hz, 1000, [](double t) { return t < 300.0 ? 0.3f : 1.0f; }).knocks.size() == 2);
		// Knocks in quick turns: never closer than 66 ms, and none is left out that comes slower.
		const auto fast = run(hz, 2000, [](double t) { return std::fmod(t, 30.0) < 12.0 ? 1.0f : 0.0f; });
		bool       apart = fast.knocks.size() > 10;
		for (size_t i = 1; i < fast.knocks.size(); i++) {
			apart = apart && fast.knocks[i] - fast.knocks[i - 1] > HandDrive::APART_MS;
		}
		CHECK(apart);
		CHECK(run(hz, 1990, [](double t) { return std::fmod(t, 200.0) < 15.0 ? 1.0f : 0.0f; }).knocks.size() == 10);
		// Silence ends the hum.
		CHECK(run(hz, 1000, [](double t) { return t < 500.0 ? 0.8f : 0.0f; }).last == 0.0f);
	}
}

// How the headset's controllers shake (headsetShake.h).
void Shakes() {
	Libs::Vr::HeadsetShake shake;
	const auto             still = [](const Libs::Vr::HeadsetShake::Hands& v) { return v.left == 0.0f && v.right == 0.0f; };
	CHECK(still(shake.Now(true, 1000)));
	shake.Motor(0, 1.0f, 1000);
	shake.Motor(1, 0.5f, 1000);
	const auto v = shake.Now(true, 60000); // held
	CHECK(v.left == 1.0f && v.right == 0.5f && v.left_hz == 64.0f && v.right_hz == 180.0f);
	CHECK(still(shake.Now(false, 2000)));   // taken off
	CHECK(!still(shake.Now(true, 2100)));
	CHECK(still(shake.Now(true, 66500)));   // a title that never ends it
	shake.Sound({0.75f, 120.0f}, {}, 70000);
	const auto sound = shake.Now(true, 70059);
	CHECK(sound.left == 0.75f && sound.left_hz == 120.0f && sound.right == 0.0f);
	CHECK(still(shake.Now(true, 70060)));
}

// The last headset's lenses, for a title that asks before one is there.
void Lenses() {
	namespace fs   = std::filesystem;
	const fs::path folder = fs::temp_directory_path() / ("headset_lenses_test." + std::to_string(getpid()));
	const auto     file   = (folder / "headset-lenses").string();
	const auto     near   = [](const Libs::Vr::VrOptics& a, const Libs::Vr::VrOptics& b) {
		return std::abs(a.out - b.out) < 1e-4f && std::abs(a.in - b.in) < 1e-4f && std::abs(a.top - b.top) < 1e-4f && std::abs(a.bottom - b.bottom) < 1e-4f && std::abs(a.eye_offset_m - b.eye_offset_m) < 1e-4f;
	};
	const Libs::Vr::VrOptics first {1.4f, 0.9f, 1.1f, 1.2f, 0.032f}, second {1.5f, 0.9f, 1.1f, 1.2f, 0.033f};
	fs::remove_all(folder);
	Libs::Vr::LensFile lenses(file);
	CHECK(!lenses.Load());
	lenses.Keep(first, 1000); // no folder: tried again, but not at every picture
	fs::create_directories(folder);
	lenses.Keep(first, 5999);
	CHECK(!lenses.Load());
	lenses.Keep(first, 6000);
	CHECK(lenses.Load() && near(*lenses.Load(), first));
	fs::remove(file);
	lenses.Keep(first, 7000); // nothing new
	CHECK(!lenses.Load());
	lenses.Keep(second, 7001);
	CHECK(lenses.Load() && near(*lenses.Load(), second));
	for (const char* damaged: {"", "1.4 0.9 1.1", "1.4 0.9 1.1 1.2 nan\n", "9 0.9 1.1 1.2 0.064\n", "text\n"}) {
		FILE* f = std::fopen(file.c_str(), "w");
		CHECK(f != nullptr);
		if (f != nullptr) {
			std::fputs(damaged, f);
			std::fclose(f);
		}
		CHECK(!lenses.Load());
	}
	fs::remove_all(folder);
}

// What was drawn counts, not what the headset has by now: PPSA01317 keeps the field of view of its start.
void DrawnFieldOfView() {
	SceHmd2ReprojectionSettingVr3d layer {};
	layer.head.layerType = 0x10;
	const float drawn[2][4] = {{1.376f, 0.839f, 1.0f, 1.1f}, {0.839f, 1.376f, 1.0f, 1.1f}};
	std::memcpy(layer.fov, drawn, sizeof(drawn));
	Libs::Vr::HeadReading last;
	last.optics = {1.68f, 1.22f, 1.72f, 1.18f, 0.035f};
	last.state  = 7;
	const auto fov   = DrawnFieldOfView(&layer);
	const auto taken = [](const Libs::Vr::VrOptics& o, float eyes) { return o.out == 1.376f && o.in == 0.839f && o.top == 1.0f && o.bottom == 1.1f && o.eye_offset_m == eyes; };
	CHECK(fov.has_value());
	auto reading                = last;
	reading.optics.eye_offset_m = 0.031f;
	reading.state               = 5;
	CHECK(Libs::Vr::ShownFor(reading, last, fov).state == 5 && taken(Libs::Vr::ShownFor(reading, last, fov).optics, 0.031f));
	// Also when it is not known which head pose the picture was drawn for,
	CHECK(Libs::Vr::ShownFor(std::nullopt, last, fov).state == 7 && taken(Libs::Vr::ShownFor(std::nullopt, last, fov).optics, 0.035f));
	// and when both eyes lie side by side in one texture.
	auto one = Registered();
	std::memcpy(&one.data[8], &one.data[0], 32);
	std::memcpy(layer.head.textures, one.data, sizeof(layer.head.textures));
	ReprojectionPicture picture;
	const char*         why = nullptr;
	CHECK(ReadReprojectionPicture(layer.head.layerType, layer.head.textures, picture, &why) && picture.count == 1 && picture.stereo && DrawnFieldOfView(&layer).has_value());
	// Without one, or with nothing that can be, the headset's stay. A flat layer has none (and is shorter: nothing behind its head is read).
	CHECK(Libs::Vr::ShownFor(reading, last, std::nullopt).optics.out == 1.68f);
	layer.fov[0][2] = 0.0f;
	CHECK(!DrawnFieldOfView(&layer));
	std::memcpy(layer.fov, drawn, sizeof(drawn));
	layer.fov[1][0] = 0.9f; // the eyes do not mirror each other
	CHECK(!DrawnFieldOfView(&layer));
	const auto film = Film();
	CHECK(!DrawnFieldOfView(&film));
}

// The layers of a picture of PPSA01556 as it registers them and as it gives them for a flip (trace of 2026-12-28).
SceHmd2ReprojectionSource RegisteredPanel() {
	SceHmd2ReprojectionSource s {};
	s.layerType             = 0x11;
	const uint32_t words[8] = {0x00200000, (56u << 20u) | (3u << 30u), (1919u >> 2u) | (1079u << 14u), 0x91b00fac, 0, 0x00700000, 0, 0};
	std::memcpy(s.data, words, sizeof(words));
	return s;
}
SceHmd2ReprojectionParamVr3d EyesParam(uint32_t source) {
	SceHmd2ReprojectionParamVr3d p {};
	p.layerType           = 0x10;
	p.source              = source;
	const float    fov[2][4]  = {{1.376f, 0.839f, 1.0f, 1.0f}, {0.839f, 1.376f, 1.0f, 1.0f}};
	const uint32_t part[2][4] = {{2000, 2040, 0, 0}, {2000, 2040, 2000, 0}};
	std::memcpy(p.fov, fov, sizeof(fov));
	std::memcpy(p.part, part, sizeof(part));
	p.position[1]    = -0.09f;
	p.orientation[1] = 0.1003f;
	p.orientation[3] = 0.99496f;
	p.blend          = source == 0 ? 100 : 1;
	return p;
}
SceHmd2ReprojectionParamPanel PanelParam(uint32_t source) {
	SceHmd2ReprojectionParamPanel p {};
	p.layerType           = 0x11;
	p.source              = source;
	const uint32_t part[4] = {1920, 1080, 0, 0};
	std::memcpy(p.part, part, sizeof(part));
	p.blend          = 2;
	p.metres[0]      = 3.2f;
	p.metres[1]      = 1.8f;
	p.position[2]    = -2.0f;
	p.orientation[3] = 1.0f;
	return p;
}

void Layers() {
	const char*       why = nullptr;
	ReprojectionLayer layer;
	// As registered.
	CHECK(ReadRegisteredLayer(RegisteredPanel(), 2, layer, &why) && why == nullptr);
	CHECK(layer.type == 0x11 && layer.source == 2 && layer.width == 1920 && layer.height == 1080 && layer.textures[0] == layer.textures[1] && layer.textures[0][0] == 0x00200000 && !layer.spread_from);
	auto eyes = Registered();
	CHECK(ReadRegisteredLayer(eyes, 4, layer, &why) && layer.type == 0x10 && layer.textures[1][4] == 0x00010001);
	const auto refused = [&](auto source, auto&& change) {
		change(source);
		ReprojectionLayer out;
		why           = nullptr;
		const bool no = !ReadRegisteredLayer(source, 1, out, &why);
		return no && why != nullptr && out.type == 0;
	};
	CHECK(refused(RegisteredPanel(), [](auto& s) { s.layerType = 0x13; }) && refused(RegisteredPanel(), [](auto& s) { s.layerType = 0x12; }));
	CHECK(refused(RegisteredPanel(), [](auto& s) { s.data[0] = 0; }));                                         // no address
	CHECK(refused(RegisteredPanel(), [](auto& s) { s.data[1] = (s.data[1] & ~(0x1ffu << 20u)) | 71u << 20u; })); // half floats
	CHECK(refused(RegisteredPanel(), [](auto& s) { s.data[3] = 0x81b00facu; }) && refused(RegisteredPanel(), [](auto& s) { s.data[3] = 0x90000facu; })); // 1D, linear
	CHECK(refused(RegisteredPanel(), [](auto& s) { s.data[2] |= 0xfffu; }));                                   // 16384 wide
	CHECK(refused(Registered(), [](auto& s) { s.data[10] += 1; }));                                             // eyes of two sizes

	// As given for a flip.
	const auto first = EyesParam(0);
	const auto panel = PanelParam(1);
	why              = nullptr;
	CHECK(ReadLayerParam(&panel, first, layer, &why) && why == nullptr && layer.source == 1 && layer.blend == 2 && layer.metres[0] == 3.2f && layer.pose.position[2] == -2.0f && layer.pose.orientation[3] == 1.0f);
	CHECK(layer.part[0] == (std::array<uint32_t, 4> {0, 0, 1920, 1080}) && layer.part[1] == layer.part[0]);
	const auto second = EyesParam(4);
	CHECK(ReadLayerParam(&second, first, layer, &why) && layer.type == 0x10 && layer.blend == 1 && layer.part[1] == (std::array<uint32_t, 4> {2000, 0, 2000, 2040}));
	const auto wrong = [&](auto param, auto&& change, const SceHmd2ReprojectionParamVr3d* under = nullptr) {
		change(param);
		ReprojectionLayer out;
		why           = nullptr;
		const bool no = !ReadLayerParam(&param, under != nullptr ? *under : first, out, &why);
		return no && why != nullptr && out.type == 0;
	};
	constexpr float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
	for (const float bad: {nan, inf, -inf, 1e9f, -1e9f}) {
		CHECK(wrong(panel, [&](auto& p) { p.metres[1] = bad; }) && wrong(panel, [&](auto& p) { p.position[0] = bad; }) && wrong(panel, [&](auto& p) { p.orientation[2] = bad; }));
	}
	CHECK(wrong(panel, [](auto& p) { p.metres[0] = 0.0f; }) && wrong(panel, [](auto& p) { p.metres[0] = -1.0f; }) && wrong(panel, [](auto& p) { p.orientation[3] = 0.0f; }));
	CHECK(wrong(panel, [](auto& p) { p.blend = 3; }) && wrong(second, [](auto& p) { p.blend = 100; }) && wrong(panel, [](auto& p) { p.layerType = 0x13; }) && wrong(panel, [](auto& p) { p.layerType = 0x12; }));
	CHECK(wrong(second, [](auto& p) { p.orientation[1] = 0.2f; }) && wrong(second, [](auto& p) { p.fov[0][0] = 1.2f; }));
	auto flat      = first;
	flat.layerType = 0x12;
	CHECK(wrong(panel, [](auto&) {}, &flat));

	// Both together: what is named is shown, in the order it is named.
	ReprojectionPicture registered, given, out;
	for (uint32_t i = 1; i <= 4; i++) {
		CHECK(ReadRegisteredLayer(i == 4 ? Registered() : RegisteredPanel(), i, registered.layers[registered.layer_count++], &why));
		registered.layers[i - 1].bytes = 1000 + i;
	}
	const auto give = [&](const auto& param) { CHECK(ReadLayerParam(&param, first, given.layers[given.layer_count++], &why)); };
	const auto join = [&] {
		out = {};
		why = nullptr;
		JoinLayers(given, registered, out, &why);
	};
	join();
	CHECK(out.layer_count == 0 && why == nullptr);
	give(PanelParam(3));
	give(PanelParam(1));
	auto small       = EyesParam(4);
	small.part[0][0] = small.part[1][0] = 1200;
	small.part[1][2]                    = 1200;
	give(small);
	join();
	CHECK(why == nullptr && out.layer_count == 3 && out.layers[0].source == 3 && out.layers[1].source == 1 && out.layers[2].source == 4);
	CHECK(out.layers[0].bytes == 1003 && out.layers[0].width == 1920 && out.layers[0].metres[0] == 3.2f && out.layers[0].blend == 2 && out.layers[2].part[1][0] == 1200 && out.layers[2].textures[1][4] == 0x00010001);
	const auto left_out = [&](auto&& change, uint32_t of = 0) {
		const auto was = given;
		const auto had = registered;
		change(given.layers[of], registered);
		join();
		given      = was;
		registered = had;
		return out.layer_count == 2 && why != nullptr;
	};
	CHECK(left_out([](auto& l, auto&) { l.source = 0; }) && left_out([](auto& l, auto&) { l.source = 9; }) && left_out([](auto& l, auto&) { l.source = 4; })); // not there, or of another type
	CHECK(left_out([](auto& l, auto&) { l.part[1][2] = 1921; }) && left_out([](auto& l, auto&) { l.part[0][3] = 0; }) && left_out([](auto& l, auto&) { l.part[0] = {0xffffffffu, 0, 2, 2}; }));
	CHECK(left_out([](auto&, auto& r) { r.spread_from.emplace(); }, 2)); // the first 3D layer is foveated, the second is not
	given.layer_count = 1000; // (never more than there is room for)
	join();
	CHECK(out.layer_count == 3);
}

// The sound for the headset: the output's streams in turn, period after period.
void Mix() {
	Libs::Audio::StreamMixer        mixer;
	std::vector<std::vector<float>> out;
	int                             last_rate = 0;
	const auto                      done      = [&](std::span<const float> s, int rate) { out.emplace_back(s.begin(), s.end()); last_rate = rate; };
	const int                       a = 0, b = 0, c = 0;
	uint64_t                        at = 1000000; // us
	const std::vector<float>        stereo {0.25f, -0.25f, 0.5f, -0.5f};
	std::vector<float>              eight(16, 0.0f);
	eight[0] = 0.25f, eight[2] = 0.2f, eight[3] = 1.0f, eight[5] = 0.1f; // front left, centre, LFE, back right of the first sample
	mixer.Add(&a, stereo.data(), 2, 2, 48000, at, done);
	mixer.Add(&b, eight.data(), 2, 8, 48000, at, done);
	CHECK(out.empty()); // the period is not over
	mixer.Add(&a, stereo.data(), 2, 2, 48000, at, done);
	CHECK(out.size() == 1 && out[0].size() == 4 && last_rate == 48000);
	const auto near = [](float x, float y) { return std::abs(x - y) < 1e-4f; };
	CHECK(near(out[0][0], 0.5f + 0.2f * 0.70711f) && near(out[0][1], -0.25f + 0.3f * 0.70711f) && near(out[0][2], 0.5f) && near(out[0][3], -0.5f));
	mixer.Add(&b, stereo.data(), 2, 2, 44100, at, done); // another rate: a new period
	CHECK(out.size() == 2 && near(out[1][0], 0.25f));
	const std::vector<float> loud {0.9f, 0.9f}, mono {0.9f};
	mixer.Clear();
	// A stream that opens beside another is asked first: its first period belongs with the other's next one, not with the last.
	const auto few = out.size();
	std::vector<float> ones(960, 0.25f), twos(960, 0.5f);
	mixer.Add(&a, ones.data(), 480, 2, 48000, at, done);
	at += 10000;
	mixer.Add(&c, twos.data(), 480, 2, 48000, at, done);
	mixer.Add(&a, ones.data(), 480, 2, 48000, at + 50, done);
	CHECK(out.size() == few + 1 && near(out.back()[0], 0.25f));
	at += 10000;
	mixer.Add(&c, twos.data(), 480, 2, 48000, at, done);
	CHECK(out.size() == few + 2 && near(out.back()[0], 0.75f));
	at += 5000000; // what a stream left behind when it closed is not played seconds later
	mixer.Add(&a, ones.data(), 480, 2, 48000, at, done);
	CHECK(out.size() == few + 2);
	mixer.Clear();
	const std::vector<float> lfe {0.0f, 0.0f, 1.0f, 0.2f, 0.4f}; // 4.1: the third is the LFE
	mixer.Add(&a, lfe.data(), 1, 5, 48000, at, done);
	mixer.Add(&a, lfe.data(), 1, 5, 48000, at, done);
	CHECK(near(out.back()[0], 0.2f * 0.70711f) && near(out.back()[1], 0.4f * 0.70711f));
	mixer.Clear();
	out.resize(2);
	mixer.Add(&a, loud.data(), 1, 2, 48000, at, done);
	mixer.Add(&b, mono.data(), 1, 1, 48000, at, done);
	mixer.Add(&a, loud.data(), 1, 2, 48000, at, done);
	CHECK(out.size() == 3 && out[2].size() == 2 && near(out[2][0], 1.0f) && near(out[2][1], 1.0f)); // held at full scale
}

// An output as SDL has one: it asks its streams in rounds, one that was opened later first. Each stream says which round it is, in a digit of its own.
struct Output {
	static constexpr uint64_t PERIOD = 10000; // us
	static constexpr int      BASE   = 32;
	Libs::Audio::StreamMixer  mixer;
	static constexpr float    WHOLE  = 1048576; // BASE to the power of four: a float has them all
	const float               streams[4] = {};
	std::vector<int>          order; // the streams, by their number
	uint64_t                  at = 1000000;
	int                       round = 0;
	std::vector<std::array<int, 4>> out; // the round of each stream in each period that came, -1: it is not in it

	void Say(int which) {
		const std::vector<float> in(480, static_cast<float>((round % (BASE - 1) + 1) * std::pow(BASE, which) / WHOLE));
		mixer.Add(&streams[which], in.data(), 480, 1, 48000, at, [this](std::span<const float> s, int) {
			int all = static_cast<int>(std::lround(s[0] * WHOLE));
			auto& one = out.emplace_back();
			for (int& digit: one) {
				digit = all % BASE - 1;
				all /= BASE;
			}
		});
	}
	// `held`: the thread stops for so long before the stream at that place of the order; `waits`: until the next round.
	void Round(size_t place = 0, uint64_t held = 0, uint64_t waits = PERIOD) {
		for (size_t n = 0; n < order.size(); n++) {
			at += (n == place ? held : 0) + 20;
			Say(order[n]);
		}
		round++;
		at += waits;
	}
	// From the period `from` on each is one round of all the streams that there are, and none is left out.
	[[nodiscard]] bool Whole(size_t from = 0) const {
		for (size_t n = from; n < out.size(); n++) {
			for (const int which: order) {
				if (out[n][static_cast<size_t>(which)] != out[n][static_cast<size_t>(order[0])] || (n > from && out[n][static_cast<size_t>(which)] != (out[n - 1][static_cast<size_t>(which)] + 1) % (BASE - 1))) {
					return false;
				}
			}
		}
		return out.size() > from;
	}
};

// The output's thread is held up now and then, and it says nothing about which streams belong together (G619).
void MixHeldUp() {
	for (const size_t place: {1u, 2u}) {
		for (const uint64_t held: {4000u, 6000u, 14000u, 40000u, 550000u}) {
			for (const uint64_t waits: {Output::PERIOD, uint64_t {100}}) { // afterwards the output waits as ever, or is behind and asks again at once
				Output o;
				o.order = {2, 1, 0};
				for (int n = 0; n < 20; n++) {
					n % 5 == 3 ? o.Round(place, held, waits) : o.Round();
				}
				const bool whole = o.Whole() && o.out.size() == 19;
				if (!whole) {
					std::printf("held up for %d us before stream %zu, then %d us to the next round: %zu periods of 19\n", static_cast<int>(held), place, static_cast<int>(waits), o.out.size());
				}
				CHECK(whole);
			}
		}
	}
	uint32_t   seed = 1;
	const auto next = [&seed](uint32_t below) { return (seed = seed * 1664525u + 1013904223u) / 65536u % below; };
	Output     any; // held up at any place, for any time, and behind now and then
	any.order = {2, 1, 0};
	any.Round();
	any.Round();
	for (int n = 0; n < 20000; n++) {
		any.Round(next(3), next(4) == 0 ? next(60000) : 0, next(4) == 0 ? 0 : Output::PERIOD);
	}
	CHECK(any.Whole() && any.out.size() == 20001);
}

// The streams change, or it is not known yet which one is asked first.
void MixOrder() {
	Output o;
	o.order = {0};
	o.Round();
	o.Round();
	o.order = {1, 0};
	o.Round();
	o.order = {2, 1, 0};
	o.Round();
	o.Round();
	CHECK(o.out.size() == 4 && o.out[1] == (std::array {1, -1, -1, -1}) && o.out[2] == (std::array {2, 2, -1, -1}) && o.out[3] == (std::array {3, 3, 3, -1})); // each is there from its first round on
	// Several are opened between two rounds, while the output waits or while it is behind; and the thread is held up before one of them.
	const auto at_once = [](const std::vector<int>& all, uint64_t waits, size_t place, uint64_t held) {
		Output p;
		p.order = {0};
		p.Round();
		p.Round();
		p.Round(0, 0, waits);
		p.order = all;
		p.Round(place, held);
		for (int n = 0; n < 7; n++) {
			p.Round();
		}
		return p;
	};
	for (const auto& all: {std::vector {1, 0}, std::vector {2, 1, 0}, std::vector {3, 2, 1, 0}}) {
		for (const uint64_t waits: {Output::PERIOD, uint64_t {100}}) {
			const auto p = at_once(all, waits, 0, 0);
			CHECK(p.Whole(3) && p.out.size() == 10 && p.out[2] == (std::array {2, -1, -1, -1}));
		}
		for (size_t place = 1; place < all.size(); place++) { // (an extra period may come, but then it is right)
			CHECK(at_once(all, Output::PERIOD, place, 14000).Whole(6));
		}
	}
	const auto closes = [](std::vector<int> left, int gone, int again) { // one goes; and another one may get its address so many rounds later
		Output p;
		p.order = {2, 1, 0};
		for (int n = 0; n < 4; n++) {
			p.Round();
		}
		p.order = left;
		for (int n = 0; n < 6; n++) {
			if (n == again) {
				p.mixer.Forget(&p.streams[gone]);
				p.order.insert(p.order.begin(), gone);
			}
			p.Round();
		}
		p.order = left;
		return p.Whole() && p.out.size() == 9 && (again < 0 || p.out.back()[static_cast<size_t>(gone)] == p.out.back()[static_cast<size_t>(left[0])]);
	};
	for (const int again: {-1, 0, 1, 3}) {
		CHECK(closes({1, 0}, 2, again) && closes({2, 0}, 1, again) && closes({2, 1}, 0, again));
	}

	Output late; // it begins to listen in the middle of a round
	late.order = {2, 1, 0};
	late.Say(1);
	late.Say(0);
	late.round++;
	late.at += Output::PERIOD;
	for (int n = 0; n < 5; n++) {
		late.Round();
	}
	CHECK(late.Whole(1) && late.out.size() == 5);
	Output held; // and is held up at once: an extra period may come, but then it is right
	held.order = {2, 1, 0};
	held.Round(1, 14000);
	for (int n = 0; n < 8; n++) {
		held.Round();
	}
	CHECK(held.Whole(3));
	Output two; // two are opened at once, and the one that is asked second begins to play later
	two.order = {0};
	two.Round();
	two.Round();
	two.order = {2, 0};
	two.Round();
	two.order = {2, 1, 0};
	for (int n = 0; n < 8; n++) {
		two.Round();
	}
	CHECK(two.Whole(5));
	Output turned; // the output becomes another one, and SDL turns the order round
	turned.order = {2, 1, 0};
	for (int n = 0; n < 5; n++) {
		turned.Round();
	}
	turned.order = {0, 1, 2};
	for (int n = 0; n < 20; n++) {
		turned.Round();
	}
	CHECK(turned.Whole(14));
}

// Kyty's overlay for a headset app (overlayChange.h): its size, what changed, the messages and when they go.
void OverlaySizes() {
	using Libs::Vr::OverlaySizeFor;
	using Size = Libs::Vr::OverlaySize;
	CHECK((OverlaySizeFor(1920, 1080) == Size {1920, 1080}));
	CHECK((OverlaySizeFor(1280, 800) == Size {1280, 800})); // never larger than it was laid out
	CHECK((OverlaySizeFor(3840, 2160) == Size {1920, 1080}));
	CHECK((OverlaySizeFor(2560, 1440) == Size {1920, 1080}));
	CHECK((OverlaySizeFor(3440, 1440) == Size {1920, 804}));
	CHECK((OverlaySizeFor(0, 1080) == Size {}) && (OverlaySizeFor(1920, 0) == Size {}));
	const auto tall = OverlaySizeFor(1000, 100000);
	CHECK(tall.height == Libs::Vr::Link::MAX_OVERLAY_SIZE && tall.width == 41);
	CHECK((OverlaySizeFor(100000, 10) == Size {1920, 1}));
}

void OverlayChanges() {
	using Libs::Vr::ChangedPart;
	using Part = Libs::Vr::OverlayPart;
	const Libs::Vr::OverlaySize size {37, 23};
	std::vector<uint8_t>        a(size_t {size.width} * size.height * 4, 7), b = a;
	const auto                  touch = [&](uint32_t x, uint32_t y, uint32_t byte) { b[(size_t {y} * size.width + x) * 4 + byte] ^= 1; };
	CHECK(!ChangedPart(a.data(), b.data(), size));
	touch(5, 9, 3); // one bit of one pixel's alpha
	CHECK((ChangedPart(a.data(), b.data(), size) == Part {5, 9, 1, 1}));
	touch(30, 4, 0);
	touch(12, 20, 1);
	CHECK((ChangedPart(a.data(), b.data(), size) == Part {5, 4, 26, 17}));
	touch(0, 0, 0);
	touch(36, 22, 2);
	CHECK((ChangedPart(a.data(), b.data(), size) == Part {0, 0, 37, 23}));
	// Against the plain way, for pictures with a few changed pixels.
	uint32_t seed = 1;
	const auto next = [&seed](uint32_t below) { return (seed = seed * 1664525u + 1013904223u) / 65536u % below; };
	for (int round = 0; round < 500; round++) {
		b = a;
		uint32_t x0 = size.width, y0 = size.height, x1 = 0, y1 = 0;
		for (uint32_t n = 1 + next(4); n != 0; n--) {
			const uint32_t x = next(size.width), y = next(size.height);
			b[(size_t {y} * size.width + x) * 4 + next(4)] = 9;
			x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x + 1), y1 = std::max(y1, y + 1);
		}
		CHECK((ChangedPart(a.data(), b.data(), size) == Part {x0, y0, x1 - x0, y1 - y0}));
	}
}

void OverlayMessages() {
	using Part = Libs::Vr::OverlayPart;
	const Libs::Vr::OverlaySize hd {1920, 1080}, small {1280, 720};
	Libs::Vr::OverlayOrder      order;
	uint64_t                    last = 0;
	const auto                  in_turn = [&last](const std::vector<Libs::Vr::Link::Overlay>& messages) {
        for (const auto& m: messages) {
            CHECK(m.number == ++last);
            CHECK(m.part_width != 0 && m.part_height != 0 && m.x + m.part_width <= m.width && m.y + m.part_height <= m.height);
            CHECK(m.reserved == 0);
        }
        return messages.size();
	};
	CHECK(!order.Gone() && !order.Shows() && order.Whole(hd)); // nothing was shown: nothing to take away
	// The first is the whole, in one message, whatever is said to have changed.
	auto m = order.Show(hd, Part {3, 3, 4, 4}, false);
	CHECK(in_turn(m) == 1 && m[0].width == 1920 && m[0].height == 1080 && m[0].x == 0 && m[0].y == 0 && m[0].part_width == 1920 && m[0].part_height == 1080 && m[0].wants_input == 0);
	CHECK(order.Shows() && !order.Whole(hd) && order.Whole(small));
	CHECK(order.Show(hd, std::nullopt, false).empty());
	m = order.Show(hd, Part {100, 50, 300, 40}, true);
	CHECK(in_turn(m) == 1 && m[0].x == 100 && m[0].y == 50 && m[0].part_width == 300 && m[0].part_height == 40 && m[0].wants_input == 1);
	// Only what it is for changed.
	m = order.Show(hd, std::nullopt, false);
	CHECK(in_turn(m) == 1 && m[0].part_width == 1 && m[0].part_height == 1 && m[0].wants_input == 0);
	// A large part goes in bands that lie under each other without a gap.
	m = order.Show(hd, Part {0, 7, 1920, 1000}, false);
	CHECK(in_turn(m) > 1);
	uint32_t y = 7;
	for (const auto& band: m) {
		CHECK(band.y == y && band.x == 0 && band.part_width == 1920 && size_t {band.part_width} * band.part_height * 4 <= Libs::Vr::OverlayOrder::BAND_BYTES);
		y += band.part_height;
	}
	CHECK(y == 1007);
	// Another size is whole again.
	m = order.Show(small, std::nullopt, true);
	CHECK(in_turn(m) == 1 && m[0].width == 1280 && m[0].part_width == 1280 && m[0].part_height == 720 && m[0].wants_input == 1);
	// It goes away once; what comes next is whole.
	const auto gone = order.Gone();
	CHECK(gone && gone->number == ++last && gone->width == 0 && gone->height == 0 && gone->part_width == 0 && gone->wants_input == 0);
	CHECK(!order.Gone() && order.Whole(small));
	m = order.Show(small, Part {1, 1, 1, 1}, false);
	CHECK(in_turn(m) == 1 && m[0].part_width == 1280 && m[0].part_height == 720);
	// Beyond the link's limits: nothing, and what was shown stays.
	CHECK(order.Show({4097, 100}, std::nullopt, false).empty() && order.Show({100, 4097}, std::nullopt, false).empty() && order.Show({0, 5}, std::nullopt, false).empty());
	CHECK(!order.Whole(small));
	CHECK(in_turn(order.Show({4096, 4096}, std::nullopt, false)) == 1);
}

void OverlayTurns() {
	for (const double hz: {48.0, 59.94, 60.0, 90.0, 120.0, 144.0}) {
		Libs::Vr::OverlayPace pace;
		int                   taken = 0;
		for (int i = 0; i < static_cast<int>(hz * 10.0); i++) {
			const auto now = static_cast<int64_t>(i * 1000000.0 / hz) + (i % 3 - 1) * 700; // (vblanks do not come to the microsecond)
			if (pace.Due(now)) {
				pace.Taken(now);
				taken++;
			}
		}
		CHECK(taken <= 301 && taken >= (hz < 50.0 ? 235 : 280));
	}
	Libs::Vr::OverlayPace pace; // 2 MB: not again for a fifth of a second
	pace.Taken(0);
	pace.Sent(10000, 2000000);
	CHECK(!pace.Due(209000) && pace.Due(210000));
	pace.Taken(210000);
	pace.Sent(211000, 1000); // a small one changes nothing
	CHECK(!pace.Due(243000) && pace.Due(244000));
}

// What was pressed while the app was away counts once it was let go.
void ComeBack() {
	using namespace Libs::Vr;
	HandsComeBack     come_back;
	VrControllerInput hands[2];
	const auto        state = [&](bool back, uint32_t left, uint32_t right, float trigger, bool left_on = true, bool right_on = true) {
        if (back) {
            come_back = {};
        }
        hands[0] = hands[1] = {};
        hands[0].connected   = left_on;
        hands[1].connected   = right_on;
        hands[0].buttons     = left;
        hands[0].stick_x     = 0.5f;
        hands[1].buttons     = right;
        hands[1].stick_click = (right & VR_BUTTON_STICK) != 0;
        hands[1].trigger     = trigger;
        come_back.Step(hands);
        SenseButtons(hands);
	};
	state(true, VR_BUTTON_Y, VR_BUTTON_A | VR_BUTTON_STICK, 1.0f);
	CHECK(hands[0].connected && hands[0].buttons == 0 && !hands[0].secondary && hands[0].stick_x == 0.5f);
	CHECK(hands[1].buttons == 0 && !hands[1].primary && !hands[1].stick_click && hands[1].trigger == 0.0f);
	state(false, VR_BUTTON_Y | VR_BUTTON_UP, VR_BUTTON_A, 0.0f); // another one counts at once, the held ones wait on
	CHECK(hands[0].buttons == VR_BUTTON_UP && hands[0].secondary && hands[1].buttons == 0 && !hands[1].primary);
	state(false, 0, VR_BUTTON_A, 0.8f); // the trigger and the stick were let go
	CHECK(hands[1].trigger == 0.8f && !hands[1].primary);
	state(false, VR_BUTTON_Y, 0, 0.0f);
	CHECK(hands[0].buttons == VR_BUTTON_Y && hands[0].secondary);
	state(false, 0, VR_BUTTON_A, 0.0f);
	CHECK(hands[1].buttons == VR_BUTTON_A && hands[1].primary);
	// An app that starts: no controllers at first, then the left one, then the right one, whose Menu is Options on the left.
	state(true, 0, 0, 0.0f, false, false);
	state(false, 0, 0, 0.0f, false, false);
	state(false, VR_BUTTON_Y, 0, 0.0f, true, false);
	CHECK(hands[0].buttons == 0 && !hands[0].secondary);
	state(false, VR_BUTTON_Y, VR_BUTTON_A | VR_BUTTON_MENU, 1.0f);
	CHECK(hands[0].buttons == 0 && !hands[0].secondary && !hands[0].menu && hands[1].buttons == 0 && !hands[1].primary && hands[1].trigger == 0.0f);
	state(false, VR_BUTTON_Y, 0, 0.0f);
	state(false, VR_BUTTON_Y, VR_BUTTON_A | VR_BUTTON_MENU, 1.0f);
	CHECK(hands[0].buttons == 0 && hands[0].menu && hands[1].buttons == (VR_BUTTON_A | VR_BUTTON_MENU) && hands[1].primary && hands[1].trigger == 1.0f);
	// One that comes for the first time much later: the same.
	state(true, VR_BUTTON_X, 0, 0.0f, true, false);
	state(false, 0, 0, 0.0f, true, false);
	state(false, VR_BUTTON_X, VR_BUTTON_A, 0.0f);
	CHECK(hands[0].buttons == VR_BUTTON_X && hands[0].primary && hands[1].buttons == 0 && !hands[1].primary);
}

// The grip that a hand rests on is not held until it is pressed, and the cross of the left hand has both of its buttons twice.
void RestingAndCross() {
	using namespace Libs::Vr;
	VrControllerInput in;
	in.squeeze = 0.35f;
	in.felt    = VR_PART_GRIP | VR_PART_TRIGGER | VR_PART_A;
	CHECK(HandPressed(in) == 0); // (nor is a finger that rests somewhere a press)
	in.second = 1.0f;
	CHECK(HandPressed(in) == HAND_SQUEEZE);
	HandWithout(in, HAND_SQUEEZE);
	CHECK(in.second == 0.0f && in.squeeze == 0.0f && in.felt != 0);
	in.squeeze = 0.45f;
	CHECK(HandPressed(in) == HAND_SQUEEZE);
	for (const auto& [button, lower]: {std::pair {VR_BUTTON_LEFT, true}, std::pair {VR_BUTTON_DOWN, true}, std::pair {VR_BUTTON_X, true}, std::pair {VR_BUTTON_UP, false},
	                                   std::pair {VR_BUTTON_RIGHT, false}, std::pair {VR_BUTTON_Y, false}}) {
		VrControllerInput hands[2];
		hands[button == VR_BUTTON_X || button == VR_BUTTON_Y ? 1 : 0].buttons = button;
		SenseButtons(hands);
		CHECK(hands[0].primary == lower && hands[0].secondary == !lower && !hands[1].primary && !hands[1].secondary);
	}
}

// Menu and View: together they are Kyty's, alone the title's, a little later.
void MenuAndView() {
	using namespace Libs::Vr;
	constexpr uint64_t WAIT = MenuPresses::WAIT_MS;
	constexpr uint32_t MENU = VR_BUTTON_MENU, VIEW = VR_BUTTON_VIEW;
	// What a title that reads at `at` gets, with these buttons down. `state`: the headset's time of them, when the link is behind.
	const auto read = [](MenuPresses& presses, uint64_t at, uint32_t left, uint32_t right, bool stick = false, uint32_t has = MENU | VIEW, uint64_t state = 0) {
		VrControllerInput hands[2];
		hands[0].connected   = true;
		hands[0].at_ms = hands[1].at_ms = state != 0 ? state : at;
		hands[0].buttons     = left;
		hands[1].buttons     = right;
		hands[0].menu        = ((left | right) & MENU) != 0;
		hands[0].stick_click = stick;
		hands[0].has         = has;
		presses.Step(at, hands);
		CHECK(hands[0].menu == ((hands[0].buttons & MENU) != 0) && (hands[1].buttons & (MENU | VIEW)) == 0 && hands[0].stick_click == stick);
		return hands[0].buttons | hands[1].buttons;
	};
	for (const uint32_t first: {MENU, VIEW}) {
		const uint32_t second = first ^ (MENU | VIEW);
		// The other one follows within the wait, also when the title sees both only after it: neither, until both were let go.
		for (const uint64_t after: {uint64_t {1}, WAIT - 1, WAIT + 40}) {
			MenuPresses p;
			CHECK(read(p, 1000, first, VR_BUTTON_A) == VR_BUTTON_A); // (the others at once)
			CHECK(read(p, 1000 + after, first, second) == 0);
			CHECK(read(p, 1300, first, second) == 0 && read(p, 1310, 0, second) == 0 && read(p, 1500, 0, second) == 0 && read(p, 1510, 0, 0) == 0);
			CHECK(read(p, 1600, first, 0) == 0 && read(p, 1600 + WAIT, first, 0) == first); // the next press counts
		}
		// Alone and held: after the wait, until it is let go. The other one much later opens the menu and is not the title's.
		MenuPresses p;
		CHECK(read(p, 1000, 0, first) == 0 && read(p, 1000 + WAIT - 1, 0, first) == 0 && read(p, 1000 + WAIT, 0, first) == first);
		CHECK(read(p, 1200, second, first) == first && read(p, 1210, 0, 0) == 0);
		// Alone and shorter than the wait: as soon as it was let go, for as long as it was held, and in one reading at least.
		CHECK(read(p, 1300, 0, first) == 0 && read(p, 1330, 0, 0) == first && read(p, 1359, 0, 0) == first && read(p, 1360, 0, 0) == 0);
		CHECK(read(p, 1400, 0, first) == 0 && read(p, 1410, 0, 0) == first && read(p, 1450, 0, 0) == 0);
		CHECK(read(p, 1500, 0, first) == 0 && read(p, 1500, 0, 0) == first && read(p, 1500, 0, 0) == 0);
		// One after the other is not together.
		CHECK(read(p, 1600, 0, first) == 0 && read(p, 1620, 0, 0) == first && read(p, 1630, second, 0) == first && read(p, 1650, 0, 0) == second);
		// The title did not read for a while: nothing comes out late.
		CHECK(read(p, 2000, 0, first) == 0 && read(p, 2001 + MenuPresses::FORGET_MS, 0, 0) == 0);
		// Held through such a pause it is one press: given before, it goes on; waiting, it is given now.
		CHECK(read(p, 4000, 0, first) == 0 && read(p, 4000 + WAIT, 0, first) == first && read(p, 14000, 0, first) == first && read(p, 14010, 0, first) == first && read(p, 14020, 0, 0) == 0);
		CHECK(read(p, 15000, 0, first) == 0 && read(p, 25000, 0, first) == first && read(p, 25010, 0, 0) == 0);
		// Neither that opened the menu comes out after one.
		CHECK(read(p, 26000, first, second) == 0 && read(p, 36000, first, 0) == 0 && read(p, 36000 + WAIT, first, 0) == 0 && read(p, 36200, 0, 0) == 0);
		// The headset goes while one waits.
		CHECK(read(p, 40000, 0, first) == 0);
		VrControllerInput gone[2];
		p.Step(40010, gone);
		CHECK(gone[0].buttons == 0 && !gone[0].menu && read(p, 40020, 0, 0) == 0);
	}
	// The link stalls: the wait stands still. A press that was let go before it lasts as long as it was held, not as long as the stall.
	const auto stalled = [&read](MenuPresses& presses, uint64_t at, uint64_t state, uint32_t left, uint32_t right) { return read(presses, at, left, right, false, MENU | VIEW, state); };
	{
		MenuPresses p;
		CHECK(read(p, 1000, VIEW, 0) == 0 && stalled(p, 1100, 1000, VIEW, 0) == 0 && stalled(p, 1400, 1000, VIEW, 0) == 0);
		CHECK(stalled(p, 1410, 1040, VIEW, MENU) == 0 && stalled(p, 1500, 1130, VIEW, 0) == 0 && stalled(p, 1510, 1140, 0, 0) == 0);
		CHECK(stalled(p, 1600, 1200, VIEW, 0) == 0 && stalled(p, 1700, 1199 + WAIT, VIEW, 0) == 0 && stalled(p, 1710, 1200 + WAIT, VIEW, 0) == VIEW);
		CHECK(stalled(p, 1800, 1300, 0, 0) == 0);
		CHECK(stalled(p, 1900, 1400, VIEW, 0) == 0 && stalled(p, 1910, 1430, 0, 0) == VIEW && stalled(p, 1939, 1430, 0, 0) == VIEW && stalled(p, 1940, 1430, 0, 0) == 0);
	}
	// The headset's clock, at 72 states a second: it goes with this machine's, and a stall counts for one state, whether what was held up comes
	// at once or one state first. View waits through that, and Menu, 50 ms after it, finds it waiting.
	for (const uint64_t rest: {0, 10}) {
		HeadsetClock clock;
		(void)clock.Step(5000);
		const uint64_t start = clock.Step(5014);
		CHECK(clock.Step(5028) == start + 14 && clock.Step(5028) == start + 14);
		MenuPresses p;
		CHECK(stalled(p, 5030, start + 14, VIEW, 0) == 0);
		CHECK(stalled(p, 5330, clock.Step(5328), VIEW, 0) == 0); // the first after 300 ms
		uint64_t at = 0;
		for (int i = 0; i < 3; i++) {
			at = clock.Step(5328 + rest);
		}
		CHECK(at == start + 14 + HeadsetClock::MOST_MS + rest && stalled(p, 5340, at, VIEW, MENU) == 0);
	}
	// Without View the left stick stands for it, with View it does not.
	MenuPresses p;
	CHECK(read(p, 1000, MENU, 0, false, MENU) == 0 && read(p, 1040, MENU, 0, true, MENU) == 0 && read(p, 1200, MENU, 0, true, MENU) == 0);
	CHECK(read(p, 1300, 0, 0) == 0);
	CHECK(read(p, 1400, MENU, 0, true) == 0 && read(p, 1400 + WAIT, MENU, 0, true) == MENU);
}

// The dead zone and the triggers' ends of the headset's controllers.
void HandShape() {
	using Libs::Controller::ShapeHand;
	Libs::Vr::VrControllerInput hand;
	hand.connected = true;
	hand.stick_x   = 0.123f;
	hand.stick_y   = -0.077f;
	hand.trigger   = 0.301f;
	const auto shaped = [&hand](int zone, int start, int end) {
		auto h = hand;
		ShapeHand(h, zone, start, end);
		return h;
	};
	for (const auto& [zone, start, end]: {std::array {-1, -1, -1}, std::array {0, 0, 100}}) {
		const auto h = shaped(zone, start, end);
		CHECK(h.stick_x == 0.123f && h.stick_y == -0.077f && h.trigger == 0.301f); // to the last bit
	}
	auto h = shaped(20, -1, -1);
	CHECK(h.stick_x == 0.0f && h.stick_y == 0.0f && h.trigger == 0.301f);
	h = shaped(-1, 40, -1);
	CHECK(h.trigger == 0.0f && h.stick_x == 0.123f);
	CHECK(shaped(-1, -1, 50).trigger > 0.59f && shaped(-1, -1, 50).trigger < 0.61f);
	hand.stick_x = -1.0f;
	hand.stick_y = 0.0f;
	hand.trigger = 0.85f;
	h            = shaped(30, 10, 80);
	CHECK(h.stick_x == -1.0f && h.stick_y == 0.0f && h.trigger == 1.0f); // the rim and a full pull
}

void LinkWords() {
	using namespace Libs::Vr;
	const auto is = [](const char* env, bool asked, int port) {
		const auto p = LinkPortFrom(env);
		return p.asked == asked && p.port == port;
	};
	CHECK(is(nullptr, false, 0) && is("", false, 0) && is("0", false, 0));
	CHECK(is("1", true, Link::DEFAULT_PORT) && is("1024", true, 1024) && is("41234", true, 41234) && is("65535", true, 65535));
	// Asked for, and no port: not the same as not asked, or a title would be told of a headset nobody has.
	CHECK(is("80", true, 0) && is("65536", true, 0) && is("-1", true, 0) && is("on", true, 0) && is("5290x", true, 0));
	CHECK(LinkAppName("Steam Frame") == "Steam Frame" && LinkAppName("").empty());
	CHECK(LinkAppName("a\nb\x1b[0m") == "ab[0m");
	CHECK(LinkAppName(std::string(63, 'x').c_str()) == std::string(32, 'x'));
	CHECK(LinkAppName((std::string(31, 'x') + "\xc3\xa4").c_str()) == std::string(31, 'x')); // (not half a letter)
	CHECK(LinkAppName((std::string(30, 'x') + "\xc3\xa4y").c_str()) == std::string(30, 'x') + "\xc3\xa4");
}

} // namespace

int main() {
	ComeBack();
	RestingAndCross();
	MenuAndView();
	HandShape();
	LinkWords();
	Pictures();
	Flips();
	FlatRect();
	Heads();
	Optics();
	Spread();
	SpreadSideBySide();
	Mix();
	MixHeldUp();
	MixOrder();
	DrawnFieldOfView();
	Layers();
	HapticShape();
	HandDrives();
	Shakes();
	Lenses();
	OverlaySizes();
	OverlayChanges();
	OverlayMessages();
	OverlayTurns();
	std::printf(g_failed == 0 ? "headset picture tests passed\n" : "headset picture tests: %d failed\n", g_failed);
	return g_failed == 0 ? 0 : 1;
}
