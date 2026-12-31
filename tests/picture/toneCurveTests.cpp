// adapters/tone: the Vanilla+ curve against numbers of another program, the fit into the game's own form in steps of a 10 bit HDR picture, and the block of
// settings: what is changed in it, what is refused, and that the copy points to itself. All numbers are made up.
#include "graphics/picture/adapters/tone/toneCurve.h"
#include "graphics/picture/adapters/tone/toneSettings.h"
#include "picture/check.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

using namespace Picture;
using namespace Picture::Adapters::Tone;

namespace {
double Pq(double nits) { // SMPTE ST 2084, in steps of a 10 bit picture
	const double y = std::pow(std::max(nits, 0.0) / 1e4, 0.1593017578125);
	return 1023 * std::pow((0.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375);
}
double Grey(double stops) { return 0.18 * std::pow(2.0, stops); }

Settings MadeUp() {
	Settings s;
	for (size_t i = 0; i < s.words.size(); i++) s.words[i] = std::bit_cast<uint32_t>(1000.0f + static_cast<float>(i));
	const auto put = [&s](size_t at, float v) { s.words[at] = std::bit_cast<uint32_t>(v); };
	put(67, 0.005f), put(68, 800.0f), put(69, 1.0f), put(71, 0.0f), put(72, 0.98f), put(77, 0.93f), put(83, 0.0f), put(90, 30.0f);
	s.words[70] = 1, s.words[75] = 4, s.words[78] = 0, s.words[79] = 0;
	s.ClearUnread();
	return s;
}
float At(const Settings& s, size_t word) { return std::bit_cast<float>(s.words[word]); }
} // namespace

PICTURE_TEST(ToneCurveIsVanillaPlus) {
	constexpr struct {
		double peak, reference, surround, nits[9]; // at -8, -6 .. 8 stops from the middle grey
	} kKnown[] {
	    {1000, 35, 0.9811, {0.00381155, 0.0390511, 0.407834, 4.03773, 35, 198.565, 488.484, 789.432, 993.907}},
	    {600, 35, 0.9811, {0.00381155, 0.0390511, 0.407834, 4.03773, 35, 188.807, 394.123, 542.391, 600}},
	    {1500, 50, 0.9811, {0.00540837, 0.0557669, 0.58262, 5.76819, 50, 284.924, 711.451, 1168.7, 1489.56}},
	    {400, 20, 1.0, {0.00187789, 0.0196055, 0.213893, 2.21325, 20, 112.704, 246.911, 351.001, 400}},
	};
	for (const auto& k: kKnown) {
		for (int i = 0; i < 9; i++) CHECK(std::abs(VanillaPlusNits(Grey(-8 + 2 * i), {k.peak, k.reference, k.surround}) / k.nits[i] - 1) < 1e-4);
	}
}

PICTURE_TEST(ToneCurveFitsTheGamesForm) {
	for (const double peak: {400.0, 600.0, 1000.0, 1500.0, 4000.0}) {
		for (const double reference: {20.0, 35.0, 50.0}) {
			for (const double surround: {0.9811, 1.0}) {
				const ScreenTone screen {peak, reference, surround};
				const auto       n = VanillaPlus(screen);
				CHECK(n);
				double worst = 0, before = 0;
				for (double stops = -14; stops <= 8.1; stops += 0.01) {
					const double made = NitsOf(*n, Grey(stops), surround);
					CHECK(made >= before * (1 - 1e-12)); // it never falls (but for the last bits of a double)
					before = made;
					worst  = std::max(worst, std::abs(Pq(made) - Pq(VanillaPlusNits(Grey(stops), screen))));
				}
				CHECK(worst < 1.5);
				CHECK(std::abs(NitsOf(*n, 0.18, surround) / reference - 1) < 0.01);
				CHECK(std::abs(NitsOf({n->low, n->high, n->min, n->mid, n->max, n->slope_low, n->slope_high, n->scale}, Grey(20), surround) / peak - 1) < 0.02);
			}
		}
	}
	CHECK(!VanillaPlus({30, 35, 1}));
	CHECK(!VanillaPlus({std::numeric_limits<double>::quiet_NaN(), 35, 1}));
}

PICTURE_TEST(ToneSettingsGetTheCurve) {
	const Settings from = MadeUp();
	CHECK(from.WhyNot() == Refused::No);
	const auto n = VanillaPlus(from.Screen());
	CHECK(n);
	const Settings to = from.With(*n);
	CHECK(At(to, 0) == static_cast<float>(n->low[0]) && At(to, 9) == static_cast<float>(n->low[9]) && At(to, 10) == static_cast<float>(n->high[0]));
	CHECK(At(to, 20) == static_cast<float>(n->min.x) && At(to, 25) == static_cast<float>(n->max.y) && At(to, 26) == static_cast<float>(n->slope_low));
	CHECK(to.words[70] == 0 && to.words[78] == 1);
	CHECK(std::abs(std::pow(At(to, 67) * At(to, 69), At(to, 72)) / 0.005 - 1) < 1e-3); // the same black on the screen
	for (size_t i = 28; i < to.words.size(); i++) {
		if (i != 67 && i != 69 && i != 70 && i != 78) CHECK(to.words[i] == from.words[i]); // the rest is the game's
	}
}

PICTURE_TEST(ToneSettingsAreRefused) {
	const auto refuses = [](size_t at, uint32_t word) {
		Settings s  = MadeUp();
		s.words[at] = word;
		return s.WhyNot() != Refused::No;
	};
	const auto f = [](float v) { return std::bit_cast<uint32_t>(v); };
	CHECK(refuses(75, 0) && refuses(70, 0) && refuses(70, 7) && refuses(71, f(0.5f)) && refuses(78, 1) && refuses(79, 1));
	CHECK(refuses(83, f(0.3f)) && refuses(68, f(50.0f)) && refuses(68, 0x7fc00000u) && refuses(83, 0x7fc00000u) && refuses(90, 0) && refuses(72, 0) && refuses(69, f(2.0f)));
	CHECK(!refuses(83, f(-1.0f)));
	Settings sdr = MadeUp(), boosted = MadeUp(); // (the two that the player can change)
	sdr.words[75] = 0, boosted.words[83] = f(0.3f);
	CHECK(sdr.WhyNot() == Refused::NotHdr && boosted.WhyNot() == Refused::ColourBoost);
}

PICTURE_TEST(ToneInputsAreRead) {
	alignas(16) Settings  settings = MadeUp();
	alignas(16) uint32_t  constants[16] {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 99, 98, 97, 96, 95};
	alignas(16) uint32_t  table[16] {};
	const Facts::ToneTable pass {.shader = 1, .user_data = 2, .bytes = 56, .settings = 0, .constants = 48, .constants_bytes = 44};
	const auto             point = [](uint32_t* at, const void* to, uint32_t top) {
        const auto va = reinterpret_cast<uint64_t>(to);
        at[0] = static_cast<uint32_t>(va), at[1] = static_cast<uint32_t>(va >> 32u) | top;
	};
	point(table, &settings, 376u << 16u), table[2] = 1, table[3] = 0x5204;
	for (uint32_t i = 4; i < 12; i++) table[i] = i;
	point(table + 12, constants, 0);
	uint32_t ud[16] {};
	point(ud + 2, table, 0);

	const auto in = ReadInputs(ud, 0xffff, pass);
	CHECK(in && in->settings == settings && in->constants[10] == 11 && in->constants[11] == 0 && in->table[11] == 11);
	CHECK(!ReadInputs(ud, 0x4, pass)); // half of the address is not known

	// The next frame's: the same in other memory, with other rubbish where the shader does not read.
	alignas(16) Settings other = settings;
	other.words[82] = 0xdeadbeef;
	point(table, &other, 376u << 16u);
	const auto next = ReadInputs(ud, 0xffff, pass);
	CHECK(next && next->SaysTheSame(*in, pass));
	other.words[68] = std::bit_cast<uint32_t>(600.0f);
	const auto changed = ReadInputs(ud, 0xffff, pass);
	CHECK(changed && !changed->SaysTheSame(*in, pass));
	other.words[68] = settings.words[68];
	table[5]        = 77; // another image
	const auto image = ReadInputs(ud, 0xffff, pass);
	CHECK(image && !image->SaysTheSame(*in, pass));

	point(table, &settings, 64u << 16u); // a structure of another size
	CHECK(!ReadInputs(ud, 0xffff, pass));
}
