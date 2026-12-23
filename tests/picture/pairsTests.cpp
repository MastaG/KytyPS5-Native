// Which generator works (generatorChoice.h), which pairs it gets (pairs.h), and what is said of it all (shownCounts.h, paceLog.h, the switches).
#include "graphics/picture/control/cadenceSwitches.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/paceLog.h"
#include "graphics/picture/framegen/pairs.h"
#include "graphics/picture/framegen/shownCounts.h"
#include "picture/check.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>
#include <utility>

using namespace Picture::FrameGen;

namespace {
constexpr uint64_t kA = 11, kB = 12, kC = 13; // three frames
constexpr Look kLook {{3840, 2160}, 64, 4};

PairFrame F(uint64_t id, bool guides = true, Look look = kLook) {
	return {id, look, guides};
}
std::string FileText(const std::string& path) {
	std::ifstream in(path);
	return {std::istreambuf_iterator<char>(in), {}};
}
} // namespace

PICTURE_TEST(GeneratorChoiceOf) {
	CHECK((Choose(true, Maker::Fsr3, false) == Choice {Maker::Fsr3, false}) && (Choose(true, Maker::Mako, true) == Choice {Maker::Mako, true}));
	CHECK((Choose(false, Maker::Mako, true) == Choice {})); // off or paused: no generator, and no cadence that keeps frames waiting
	CHECK(ChangeFor(false, 3, 3) == Change::Make && ChangeFor(false, 2, 3) == Change::Make);
	CHECK(ChangeFor(true, 3, 3) == Change::Keep && ChangeFor(true, 2, 3) == Change::Renew && ChangeFor(true, 4, 3) == Change::Renew);
}

PICTURE_TEST(PairsInOrder) {
	PairChain  chain;
	const auto a = F(kA), b = F(kB), c = F(kC);
	CHECK(chain.Judge(true, a, nullptr) == Pairing::Alone);
	CHECK(chain.Judge(true, a, &b) == Pairing::StartsOver); // the first pair
	chain.Given(kA, kB);
	CHECK(chain.Judge(true, a, &b) == Pairing::Held);
	CHECK(chain.Judge(true, b, &c) == Pairing::Follows);
	CHECK(chain.Judge(true, a, &c) == Pairing::StartsOver); // the frame between was given up
	chain.Given(kB, kC);
	CHECK(chain.Judge(true, a, &b) == Pairing::StartsOver && chain.Judge(true, b, &c) == Pairing::Held);
	chain.Forget();
	CHECK(chain.Judge(true, b, &c) == Pairing::StartsOver && chain.Judge(true, c, &a) == Pairing::StartsOver);
	CHECK(MustBeGiven(Pairing::Follows) && MustBeGiven(Pairing::StartsOver) && !MustBeGiven(Pairing::Held) && !MustBeGiven(Pairing::NoGuides));
}

PICTURE_TEST(PairsKnownByNumber) { // the pool hands out an object again: the frame in it is another one, and frames between are missing
	PairChain chain;
	chain.Given(kA, kB);
	const auto again = F(kB + 40), next = F(kB + 41);
	CHECK(chain.Judge(true, again, &next) == Pairing::StartsOver);
}

PICTURE_TEST(PairsRefused) {
	PairChain  chain;
	const auto a = F(kA);
	const auto unlike = [&](Look look) {
		const auto b = F(kB, true, look);
		return chain.Judge(true, a, &b) == Pairing::Unlike;
	};
	CHECK(unlike({{1920, 2160}, 64, 4}) && unlike({{3840, 1080}, 64, 4}) && unlike({{3840, 2160}, 37, 4}) && unlike({{3840, 2160}, 64, 0}) && !unlike(kLook));
	const auto bare = F(kB, false);
	CHECK(chain.Judge(true, a, &bare) == Pairing::NoGuides);
	const auto bare_a = F(kA, false), b = F(kB);
	CHECK(chain.Judge(true, bare_a, &b) == Pairing::StartsOver); // only the second frame's guides are read
	CHECK(chain.Judge(false, a, &b) == Pairing::NoGenerator);
	chain.Given(kA, kB);
	CHECK(chain.Judge(true, a, &bare) == Pairing::Held && chain.Judge(false, a, &b) == Pairing::NoGenerator); // its guides went with the pair
}

PICTURE_TEST(PairsAsBefore) { // the old conditions, for every state there is
	constexpr uint64_t ids[] = {kA, kB, kC, 0};
	for (int n = 0; n < 4 * 4 * 3 * 3 * 16; n++) {
		const uint64_t pair_a = ids[n % 4], pair_b = ids[n / 4 % 4], a = ids[n / 16 % 3], b = ids[n / 48 % 3];
		const int  bits = n / 144;
		const bool generator = bits & 1, has_b = bits & 2, guides = bits & 4, alike = bits & 8;
		PairChain  chain;
		chain.Given(pair_a, pair_b);
		const PairFrame first {a, kLook, true}, second {b, alike ? kLook : Look {}, guides};
		const Pairing   p = chain.Judge(generator, first, has_b ? &second : nullptr);

		const bool usable = generator && has_b && alike;
		const bool ready  = has_b && pair_a == a && pair_b == b;
		CHECK((p == Pairing::NoGuides) == (usable && !ready && !guides));
		CHECK(MustBeGiven(p) == (usable && !ready && guides));
		CHECK((p == Pairing::Held) == (usable && ready));
		CHECK(!MustBeGiven(p) || (p == Pairing::Follows) == (pair_b == a));
	}
}

PICTURE_TEST(ShownCountsLine) {
	ShownCounts c;
	CHECK(c.Shown(true, 100.0).empty()); // the first one starts the time
	for (int i = 0; i < 9; i++) CHECK(c.Shown(i % 2 == 0, 100.0 + 0.5 * i).empty());
	CHECK(c.Shown(false, 104.999).empty());
	CHECK(c.Shown(true, 105.0) == "[frame generation] 5.0 s: 7 generated + 5 real presents (1.4 + 1.0 per second)\n");
	c.dynamic = {.vblanks = 1, .between = 2, .wanted = 3, .apart = {90, 4, 5, 6, 7}, .pairs = 8, .started_over = 9, .refused = 10, .no_guides = 11, .not_shown = 12, .frames = 13, .unknown = 14};
	CHECK(c.Shown(true, 109.9).empty() && c.dynamic.vblanks == 1);
	CHECK(c.Shown(false, 115.0) == "[frame generation] 10.0 s: 1 generated + 1 real presents (0.1 + 0.1 per second)\n"
	                               "[frame generation] dynamic: 1 ticks, 2 between frames (3 wanted), gaps 1:4 2:5 3:6 4+:7; 8 advances (9 resets, 10 failed), "
	                               "11 without guides, 12 priming; 13 frames, 14 untagged\n");
	CHECK(c.dynamic.vblanks == 0 && c.dynamic.unknown == 0);
	CHECK(c.Shown(true, 120.0) == "[frame generation] 5.0 s: 1 generated + 0 real presents (0.2 + 0.0 per second)\n"); // both counted anew
}

PICTURE_TEST(PaceLogLines) {
	const std::string path  = std::filesystem::temp_directory_path() / ("kyty-pace-" + std::to_string(::getpid()));
	const auto        lines = [&path] {
		const std::string text = FileText(path);
		return static_cast<uint64_t>(std::count(text.begin(), text.end(), '\n'));
	};
	{
		PaceLog off("");
		off.Line('F', 1);
		PaceLog log(path);
		CHECK(!std::filesystem::exists(path)); // made with the first line
		log.Line('F', 12.3456789);
		log.Line('R', 12.5, 0);
		log.Line('C', -1.25, 2);
	}
	CHECK(FileText(path) == "F 12.345679\nR 12.500000 0\nC -1.250000 2\n");
	{
		PaceLog log(path);
		for (int i = 0; i < 256; i++) log.Line('T', i);
		CHECK(FileText(path).ends_with("T 255.000000\n")); // on disk already
		for (uint64_t i = 256; i < PaceLog::kLines + 10; i++) log.Line('T', 1);
		CHECK(lines() == PaceLog::kLines); // the last one is on disk too
	}
	CHECK(lines() == PaceLog::kLines); // and there is no other
	std::filesystem::remove(path);
	PaceLog nowhere("/nonexistent/directory/log");
	nowhere.Line('F', 1);
	nowhere.Line('F', 1);
}

PICTURE_TEST(CadenceSwitchValues) {
	using Picture::Control::DynamicClockSmoothFrom;
	CHECK(DynamicClockSmoothFrom(nullptr) && DynamicClockSmoothFrom("") && DynamicClockSmoothFrom("smooth") && !DynamicClockSmoothFrom("tick"));
	static const char* value = nullptr;
	static const char* asked = nullptr;
	const auto         env   = [](const char* name) {
		asked = name;
		return value;
	};
	for (const auto& [meaning, name]: {std::pair {Picture::Control::Mako::PaceLeadFrom, "KYTY_MAKO_FG_PACE_LEAD"}, {Picture::Control::Mako::DrawAheadFrom, "KYTY_MAKO_FG_DRAW_AHEAD"}}) {
		const auto is = [&](const char* v) {
			value = v;
			return meaning(env);
		};
		CHECK(is(nullptr) && is("") && is("1") && !is("0") && !is("off") && std::string(asked) == name);
	}
}
