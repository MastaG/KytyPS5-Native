#include "graphics/picture/control/frameRateCap.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "graphics/picture/control/statusLine.h"
#include "picture/check.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>
#include <utility>

using namespace Picture::Control;

namespace {
DisplayState At(int hz, int own_cap = -1, bool game_waits = false) {
	return {.refresh_hz = hz, .own_cap = own_cap, .game_waits = game_waits};
}
std::string Labels(const DisplayState& disp) {
	return CapLabel(-1, disp) + ", " + CapLabel(0, disp) + ", " + CapLabel(1, disp) + ", " + CapLabel(2, disp);
}
std::string Described(int cap, FrameGenMode framegen, const DisplayState& disp) {
	ImageSettings s;
	s.fps_cap  = cap;
	s.framegen = framegen;
	return CapDescription(s, disp);
}
DisplayState With(Unlocked unlocked, int hz = 60, int pictures_hz = 120) {
	DisplayState disp = At(hz);
	disp.unlocked     = unlocked;
	disp.pictures_hz  = pictures_hz;
	return disp;
}
// The option Unlocked as the menu and the plan file have it: its reason or note, in words.
std::string Said(int cap, const DisplayState& disp) {
	ImageSettings s;
	s.fps_cap        = cap;
	const Plan  plan = Resolve({}, s, disp, {});
	const auto& o    = plan.Row(RowKey::FpsCap).options[static_cast<size_t>(CapOption(kCapUnlocked))];
	CHECK(o.ok ? o.reason.empty() : o.note.empty() && !o.reason.empty());
	return (o.ok ? "ok: " : "off: ") + ReasonText(o.ok ? o.note : o.reason);
}
std::string Status(int cap, const DisplayState& disp) {
	ImageSettings s;
	s.fps_cap              = cap;
	const std::string line = StatusLine(Resolve({}, s, disp, {}), {}, s, disp);
	return line.substr(line.find("cap"));
}
} // namespace

PICTURE_TEST(FrameRateCapIsSaidInFramesASecondOfTheTitlesRate) {
	CHECK(Labels(At(60, 1)) == "Game (30 fps), 60 fps, 30 fps, 20 fps");
	CHECK(Labels(At(90, 0)) == "Game (90 fps), 90 fps, 45 fps, 30 fps");
	CHECK(Labels(At(120, 2)) == "Game (40 fps), 120 fps, 60 fps, 40 fps");
	// 59.94 and 119.88 Hz
	CHECK(Labels(At(59, 1)) == Labels(At(60, 1)) && Labels(At(119, 1)) == Labels(At(120, 1)));
	CHECK(CapFps(75, 1) == 38 && CapFps(144, 2) == 48 && CapFps(89, 0) == 89); // (rates set by hand)
}

PICTURE_TEST(FrameRateCapOfAGameThatSetNoneHasNoNumber) {
	CHECK(Labels(At(60)) == "Game, 60 fps, 30 fps, 20 fps");
}

PICTURE_TEST(FrameRateCapWithoutARateNamesBoth) {
	CHECK(Labels(At(0, 1)) == "Game, 60 fps (120 in 120 Hz mode), 30 fps (60 in 120 Hz mode), 20 fps (40 in 120 Hz mode)");
	CHECK(CapFps(0, 0) == 0);
	// The catalog's numbers, which Decky shows as they stand, are those of the two rates.
	for (int cap = 0; cap <= 2; cap++) {
		CHECK(CapLabel(cap, {}) == std::to_string(CapFps(60, cap)) + " fps (" + std::to_string(CapFps(120, cap)) + " in 120 Hz mode)");
	}
}

PICTURE_TEST(FrameRateCapFollowsTheRateInPlay) { // the title turns its 120 Hz mode on and off, and sets a cap of its own
	CHECK(Status(1, At(60)) == "cap 30 fps");
	CHECK(Status(1, At(120)) == "cap 60 fps");
	CHECK(Status(1, At(60)) == "cap 30 fps");
	CHECK(Status(-1, At(60)) == "cap: Game");
	CHECK(Status(-1, At(60, 1)) == "cap: Game (30 fps)");
	CHECK(Status(-1, At(120, 2)) == "cap: Game (40 fps)");
	CHECK(Status(0, {}) == "cap: 60 fps (120 in 120 Hz mode)");
}

PICTURE_TEST(FrameRateCapSaysThatTheGameKeepsItsSpeed) {
	DisplayState disp = At(60, 1);
	CHECK(Described(0, FrameGenMode::Off, disp).find("too fast") != std::string::npos);
	disp.keeps_speed = true;
	const std::string kept = "The most frames a second.";
	for (int cap = 0; cap <= kCap40; cap++) CHECK(Described(cap, FrameGenMode::Off, disp) == kept);
	CHECK(Described(-1, FrameGenMode::Off, disp) == "The limit the game sets itself.");
}

PICTURE_TEST(FrameRateCapKeepsItsValues) { // a menu file from before means the same
	const std::pair<const char*, int> values[] = {{"title", -1}, {"unlocked", kCapUnlocked}, {"0", 0}, {"40", kCap40}, {"1", 1}, {"2", 2}};
	for (const auto& [value, cap]: values) {
		CHECK(OptionIndex(RowKey::FpsCap, value) == CapOption(cap) && CapAt(CapOption(cap)) == cap);
		CHECK(std::string(OptionValue(RowKey::FpsCap, CapOption(cap))) == value);
	}
	CHECK(OptionCount(RowKey::FpsCap) == static_cast<int>(std::size(values)));
}

PICTURE_TEST(FrameRateCapOffers40WhereTheScreenCanShowIt) {
	const auto steps = [](const DisplayState& disp, int step) {
		std::string all;
		int         cap = -1;
		do {
			all += std::to_string(cap) + " ";
			cap = StepCap(cap, step, disp);
		} while (cap != -1);
		return all;
	};
	DisplayState vrr120 = At(60, 1), mode120 = At(120, 2);
	vrr120.takes_40 = mode120.takes_40 = true;
	CHECK(steps(vrr120, 1) == "-1 0 3 1 2 " && steps(vrr120, -1) == "-1 2 1 3 0 ");
	for (const DisplayState& disp: {At(60, 1), At(90), mode120, At(120, 2), DisplayState {}}) {
		CHECK(steps(disp, 1) == "-1 0 1 2 " && steps(disp, -1) == "-1 2 1 0 ");
	}
	// Kept from another screen: it says what runs, and stepping goes on from its place.
	CHECK(CapLabel(kCap40, vrr120) == "40 fps" && CapLabel(kCap40, mode120) == "40 fps" && CapLabel(kCap40, At(120)) == "40 fps" && CapLabel(kCap40, {}) == "40 fps");
	CHECK(CapLabel(kCap40, At(60)) == "40 fps (now 30 fps)" && CapLabel(kCap40, At(90)) == "40 fps (now 30 fps)" && Status(kCap40, At(60)) == "cap 40 fps (now 30 fps)");
	CHECK(StepCap(kCap40, 1, At(60)) == 1 && StepCap(kCap40, -1, At(60)) == 0);
	const auto option = [](int cap, const DisplayState& disp) {
		ImageSettings s;
		s.fps_cap = cap;
		return Resolve({}, s, disp, {}).Row(RowKey::FpsCap).options[static_cast<size_t>(CapOption(kCap40))];
	};
	CHECK(option(-1, vrr120).ok && option(kCap40, vrr120).ok && option(kCap40, mode120).ok && !option(0, mode120).ok);
	for (const int cap: {-1, 0, kCap40}) CHECK(!option(cap, At(60)).ok && option(cap, At(60)).reason == "no_40");
}

PICTURE_TEST(UnlockedSaysWhatHoldsIt) {
	// Chosen, and not chosen: what the row says, and what the option has with it.
	const struct {
		DisplayState disp;
		std::string  label, chosen, open;
	} cases[] = {
	    {With(Unlocked::Acts), "Unlocked", "ok: ", "ok: "},
	    {With(Unlocked::Screen, 60, 60), "Unlocked (now 60 fps)", "off: Needs a 120 Hz screen", "off: Needs a 120 Hz screen"},
	    {With(Unlocked::Screen, 60, 90), "Unlocked (now 60 fps)", "off: Needs a 120 Hz screen", "off: Needs a 120 Hz screen"},
	    {With(Unlocked::Output), "Unlocked (now 60 fps)", "off: Needs 120 Hz: Decky, Settings", "off: Needs 120 Hz: Decky, Settings"},
	    {With(Unlocked::FrameLimit, 60, 60), "Unlocked (now 60 fps)", "ok: 60 fps with a frame limit", "ok: 60 fps with a frame limit"},
	    {With(Unlocked::FrameLimit, 60, 72), "Unlocked (now 60 fps)", "ok: 60 fps with a frame limit", "ok: 60 fps with a frame limit"}, // (60 on a fixed 144 Hz screen)
	    {With(Unlocked::FrameLimit, 60, 40), "Unlocked (now 40 fps)", "ok: 40 fps with a frame limit", "ok: 40 fps with a frame limit"},
	    {With(Unlocked::FlipGroup), "Unlocked (now 60 fps)", "ok: 60 fps with a second picture", "ok: 60 fps with a second picture"},
	    {With(Unlocked::FrameGen), "Unlocked (now 60 fps)", "ok: 60 fps with frame generation", "ok: 60 fps with frame generation"},
	    {With(Unlocked::OwnRate, 120), "120 fps", "ok: ", "off: The game already runs at up to 120 fps"},
	    {With(Unlocked::OwnRate, 119), "120 fps", "ok: ", "off: The game already runs at up to 120 fps"},
	    {{}, "Unlocked", "off: Needs a 120 Hz screen", "off: Needs a 120 Hz screen"}, // (nothing known yet)
	};
	for (const auto& c: cases) {
		CHECK(CapLabel(kCapUnlocked, c.disp) == c.label && Said(kCapUnlocked, c.disp) == c.chosen);
		for (const int other: {-1, 0, 1}) CHECK(Said(other, c.disp) == c.open);
		// A choice where the screen can do it, whatever holds it now; and one that is kept is stepped away from, to its neighbours.
		const bool offered = c.open.starts_with("ok");
		CHECK(OffersUnlocked(c.disp) == offered);
		CHECK(StepCap(-1, 1, c.disp) == (offered ? kCapUnlocked : 0) && StepCap(0, -1, c.disp) == (offered ? kCapUnlocked : -1));
		CHECK(StepCap(kCapUnlocked, 1, c.disp) == 0 && StepCap(kCapUnlocked, -1, c.disp) == -1);
		CHECK(Status(kCapUnlocked, c.disp) == (c.label == "120 fps" ? "cap " : "cap: ") + c.label);
	}
}

PICTURE_TEST(UnlockedHasItsPlaceInTheRow) {
	DisplayState disp = With(Unlocked::Acts);
	disp.takes_40     = true;
	std::string all;
	int         cap = -1;
	do {
		all += CapLabel(cap, disp) + ", ";
		cap = StepCap(cap, 1, disp);
	} while (cap != -1);
	CHECK(all == "Game, Unlocked, 60 fps, 40 fps, 30 fps, 20 fps, ");
}

PICTURE_TEST(UnlockedSaysWhatItDoesToTheSpeed) {
	const std::string some = "Up to 120 fps. Some games stay at 60, some run too fast.", kept = "Up to 120 fps. The game keeps its normal speed.";
	for (const auto unlocked: {Unlocked::Acts, Unlocked::Screen, Unlocked::Output, Unlocked::FrameLimit, Unlocked::FlipGroup, Unlocked::FrameGen}) {
		DisplayState disp = With(unlocked);
		// Held: its reason stands alone.
		const bool acts = unlocked == Unlocked::Acts;
		CHECK(UnlockedHeldBy(disp).empty() == acts);
		CHECK(Described(kCapUnlocked, FrameGenMode::Off, disp) == (acts ? some : ""));
		disp.keeps_speed = true;
		CHECK(Described(kCapUnlocked, FrameGenMode::Off, disp) == (acts ? kept : ""));
	}
	// In the game's own 120 Hz mode it is what the option above 60 is.
	for (const bool keeps: {false, true}) {
		DisplayState disp = With(Unlocked::OwnRate, 120);
		disp.keeps_speed  = keeps;
		CHECK(Described(kCapUnlocked, FrameGenMode::Off, disp) == Described(0, FrameGenMode::Off, disp));
	}
	// Held by frame generation without the pacing, the game waits as with a cap of 60.
	DisplayState held = With(Unlocked::FrameGen);
	held.game_waits   = true;
	CHECK(Described(kCapUnlocked, FrameGenMode::Fsr3, held) == "With 2x the game draws at most 30.");
}

PICTURE_TEST(FrameRateCapSaysWhatTwoTimesLeavesOfIt) {
	const std::string row = RowDescription(RowKey::FpsCap), own = "The limit the game sets itself.";
	const std::string half = " With 2x the game draws at most ";
	for (const auto mode: {FrameGenMode::Fsr3, FrameGenMode::Mako, FrameGenMode::Lsfg}) {
		// The pictures are paced: the game draws as often as the cap says, and what the screen has no refresh for is a computed one.
		CHECK(Described(0, mode, At(60)) == row && Described(0, mode, At(120)) == row && Described(-1, mode, At(60, 0)) == own);
		// KYTY_FRAMEGEN_PACE=0 at a fixed refresh rate: the game waits.
		CHECK(Described(0, mode, At(60, -1, true)) == row + half + "30.");
		CHECK(Described(0, mode, At(120, -1, true)) == row + half + "60.");
		CHECK(Described(-1, mode, At(60, 0, true)) == own + half + "30.");
		CHECK(Described(1, mode, At(60, -1, true)) == row);  // 30 of the game's and 30 computed fit into 60
		CHECK(Described(-1, mode, At(60, 1, true)) == own);  // the same, by the game's own cap
		CHECK(Described(-1, mode, At(60, -1, true)) == own); // not known
		CHECK(Described(0, mode, At(0, -1, true)) == row);   // not known
	}
	for (const auto mode: {FrameGenMode::Off, FrameGenMode::Fsr3Dynamic, FrameGenMode::MakoDynamic}) {
		CHECK(Described(0, mode, At(60, -1, true)) == row);
	}
}

// What a player reads in the menu and on the game's page counts in frames a second.
PICTURE_TEST(CatalogCountsNothingInRefreshes) {
	const auto plain = [](const char* text) {
		std::string t = text != nullptr ? text : "";
		std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return t.find("vblank") == std::string::npos && t.find("flip") == std::string::npos && t.find("refresh") == std::string::npos;
	};
	for (const auto& r: Catalog::kRows) {
		CHECK(plain(r.label) && plain(r.description));
		for (int i = 0; i < r.option_count; i++) CHECK(plain(r.options[i].label) && plain(r.options[i].description) && plain(r.options[i].keeps_speed));
	}
	for (const auto& r: Catalog::kReasons) CHECK(plain(r.text));
}
