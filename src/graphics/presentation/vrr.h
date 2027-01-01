#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_VRR_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_VRR_H_

#include "graphics/presentation/screenRange.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string_view>

// Variable refresh. On a PS5 whose display runs VRR, a frame that a title flips with a vsync flip mode
// is shown as soon as it is ready instead of at the next tick of a fixed-rate vblank: the vblank comes
// with the frame, bounded only by the display's range. Without a frame to show, the output still
// refreshes (the display repeats the frame on screen). The title sees the same flip rate, flip
// status and events as at a fixed rate; only their times follow its frames.
namespace Libs::VideoOut::Vrr {

// All in seconds.
struct Timing {
	double period     = 0; // one vblank of the output mode (1 / vblank frequency)
	double min_frame  = 0; // the shortest time a picture stands on the display (1 / PictureHz); 0: not known
	double min_vblank = 0; // the shortest gap between two vblanks
	double max_hold   = 0; // the longest gap while a flip is pending (the display's lowest refresh)
	double hold       = 0; // the shortest time between two flips of the TV's port while frame generation at 2x holds the game (FrameGen::GameHeld); 0: none
	double cap        = 0; // the shortest time between two flips that the player allows, where vblanks cannot say it (CAP_40, CAP_UNLOCKED); 0: none
	bool   steady     = false; // Unlocked acts: the vblanks stay a period apart whatever is flipped, and the TV's port flips between them too
};

// The PS5's VRR range is 48 to 120 Hz (the screen's own: ScreenRange); two vblanks are at least a millisecond apart.
constexpr double MIN_REFRESH_HZ = 48.0;
constexpr double MIN_VBLANK_GAP = 0.001;

// The vblank rate a title gets. The configured rate (--vblank-frequency) says what the output can do. As on the console,
// a high rate (119 Hz or more) is only given to a title that asked for another output mode than the default one
// (sceVideoOutConfigureOutput with the 119.88 Hz mode); every other title gets 60 vblanks a second, also on a 120 Hz
// output. A title paced by vblanks that never asked for 120 Hz otherwise runs at twice its speed (Demon's Souls' intro
// video). Configured rates below 119 are given as they are. `always`: KYTY_VBLANK_HIGH_RATE=always with a rate set by
// hand (HighRateAlwaysApplies), the configured rate for every title, as before.
constexpr uint32_t HIGH_RATE_HZ    = 119;
constexpr uint32_t DEFAULT_RATE_HZ = 60;

// The output's rate. Not configured (no --vblank-frequency, or "auto"): the display's, as a console sees it: a display
// of 119 Hz or more (gamescope's refresh rate, DisplayHz) gives a 120 Hz output, any other display, or one whose rate is
// not known, a 60 Hz one. Configured: that rate.
constexpr uint32_t OutputHz(uint32_t configured_hz, bool automatic, uint32_t display_hz) {
	return !automatic ? configured_hz : (display_hz >= HIGH_RATE_HZ ? 120u : DEFAULT_RATE_HZ);
}

// Whether KYTY_VBLANK_HIGH_RATE=always applies: only to a rate set by hand. It keeps a title's pacing from before
// the output rate followed the display, when that rate was 60 unless set; with the display's rate (automatic) a title
// that never asked for 120 Hz would get 120 vblanks from a 120 Hz screen and flip twice as often (issue
// bc250-emulators #11: PPSA38500, a title default, at 60 fps with its movement sped up on a 120 Hz TV).
constexpr bool HighRateAlwaysApplies(bool always, bool automatic) {
	return always && !automatic;
}

constexpr uint32_t TitleVblankHz(uint32_t configured_hz, bool title_asked, bool always) {
	return configured_hz >= HIGH_RATE_HZ && !title_asked && !always ? DEFAULT_RATE_HZ : configured_hz;
}

// How many vblanks of the fastest port one of a port at `own_hz` lasts. A headset's port runs at 120 beside the TV's 60.
constexpr uint32_t TicksPerVblank(uint32_t fastest_hz, uint32_t own_hz) {
	return own_hz != 0 && fastest_hz > own_hz ? (fastest_hz + own_hz / 2) / own_hz : 1;
}

// The player's cap of 40 frames a second (KYTY_FLIP_RATE=40), beside 0 to 2 that count vblanks. 25 ms are no whole number of a title's 60 vblanks, but
// with VRR time holds a cap, and a screen of 120 Hz can show a picture for that long and another one computed for its second half.
constexpr int    CAP_40       = 3;
constexpr double CAP_40_FRAME = 1.0 / 40.0;
constexpr bool   Takes40(bool vrr, uint32_t display_hz) {
	return vrr && display_hz >= HIGH_RATE_HZ;
}
// The player's "Unlocked" (KYTY_FLIP_RATE=unlocked): the TV's port may flip up to 120 times a second while the title keeps its 60 vblanks. A title that waits for
// its flips alone then draws more; one that waits for vblanks, or counts them, stays at 60 and at its speed. (With 120 vblanks for all it would run at twice that.)
constexpr int    CAP_UNLOCKED       = 4;
constexpr double CAP_UNLOCKED_FRAME = 1.0 / 120.0;
enum class Unlocked { NotChosen, Acts, OwnHighRate, Screen, OutputRate, FrameLimit, FlipGroup, FrameGeneration }; // ... or what is in the way
struct UnlockedAsk {
	uint32_t title_hz         = 0; // TitleVblankHz: 120 in a title's own 120 Hz mode, and beside a headset's port
	bool     flip_group       = false; // another port's flips go out with the TV's (sceVideoOutSetFlipMaster): that port would leave its vblanks too
	uint32_t output_hz        = 0; // OutputHz: 60 with a rate of 60 set by hand
	uint32_t display_hz       = 0; // DisplayHz; 0: not known
	bool     frame_generation = false; // FrameGen::Enabled
	bool     vrr              = false; // Active
	double   pictures_hz      = 0;     // PictureHz: with gamescope's frame limit and the one of KytyLink's app
};
// Whether it acts, once it was chosen. Where it does not, the title gets what a cap of 60 (0) gives it. Nothing is guessed from the game's behaviour: these are the
// title's own output mode and ports, what gamescope or the window system says of the screen, and choices of the player's. What reads as a 120 Hz screen and is none: a limit
// nobody tells Kyty of (a desktop's own, or gamescope's with KYTY_DISPLAY_PACE=0). The pictures then wait in line, which holds the title back, and its vblanks
// are 60 all the same. VideoOutVrrTests has the table, VideoOutTitleTests that a title is told nothing else where it stays quiet.
// Of several the first is the one the player is told: the screen before what is chosen, and a frame limit before the rest, as it can leave less than 60.
constexpr Unlocked UnlockedActs(const UnlockedAsk& ask) {
	if (ask.title_hz >= HIGH_RATE_HZ) return Unlocked::OwnHighRate;
	if (ask.display_hz < HIGH_RATE_HZ) return Unlocked::Screen;
	if (ask.output_hz < HIGH_RATE_HZ) return Unlocked::OutputRate;
	// With VRR any time above a 60th of a second gains; at a fixed rate pictures are taken at 120 ticks a second, and all of them have to get through.
	const bool room = ask.vrr ? ask.pictures_hz > DEFAULT_RATE_HZ : ask.pictures_hz >= HIGH_RATE_HZ;
	if (!room) return Unlocked::FrameLimit;
	if (ask.flip_group) return Unlocked::FlipGroup;
	return ask.frame_generation ? Unlocked::FrameGeneration : Unlocked::Acts;
}
// Steady vblanks are counted from when they were due, so that the thread's lateness does not add up. One that comes later than this (the process stood still) is
// where the count begins again: what was missed is not made up for in a burst.
constexpr double STEADY_MOST_BEHIND = 0.1;
constexpr double SteadyVblank(double due, double now) {
	return now - due > STEADY_MOST_BEHIND ? now : due;
}
// The flip rate that stands for a cap: itself, or for CAP_40 none (0) where time holds it. Elsewhere the most frames in whole vblanks that are no more
// than 40: every third of 120 (the title's 120 Hz mode, 40 a second), every second of 60 (30).
constexpr int FlipRateOfCap(int cap, uint32_t vblank_hz, bool takes_40) {
	if (cap == CAP_UNLOCKED) return 0; // (every vblank: what holds where Unlocked does not act)
	if (cap != CAP_40) return cap;
	if (takes_40 && vblank_hz < HIGH_RATE_HZ) return 0;
	return vblank_hz <= 40 ? 0 : static_cast<int>((vblank_hz + 39) / 40) - 1;
}

// How many refreshes of the display a vblank of the title's lasts, at a fixed rate: 2 on a 120 Hz display at 60 vblanks a second. 1 where the one is no
// multiple of the other (60 on 90 or 144 Hz) or the display is not known.
constexpr int RefreshesPerVblank(uint32_t vblank_hz, double display_hz) {
	const int    n   = vblank_hz != 0 ? static_cast<int>(display_hz / vblank_hz + 0.5) : 0;
	const double off = static_cast<double>(n) * vblank_hz - display_hz;
	return n >= 2 && off <= n && -off <= n ? n : 1; // (119 is 120)
}

// How many pictures a second gamescope lets through of a display's `display_hz`, with its frame limit (`limit`, 0: none): its own arithmetic
// (steamcompmgr.cpp, steamcompmgr_should_vblank_window, 3.17.0). Where the display follows the pictures (`varies`) the limit itself, unless that is within
// 2 Hz of the display's rate; at a fixed rate one picture every so many whole refreshes, so 60 is 72 at 144 Hz.
constexpr double PictureHz(uint32_t display_hz, uint32_t limit, bool varies) {
	if (limit == 0 || limit >= display_hz || (varies && display_hz - limit < 2)) return display_hz;
	return varies ? static_cast<double>(limit) : static_cast<double>(display_hz) / (display_hz / limit);
}

// Of two limits the lower one that there is; 0: none.
constexpr uint32_t LowerLimit(uint32_t a, uint32_t b) {
	return a == 0 ? b : b == 0 ? a : std::min(a, b);
}
// The frame limit a player reads of, where fewer pictures than the display's own rate are let through (`pictures_hz`, PictureHz); 0: there is none. Whoever sets
// it: gamescope's own number where that is what limits (60, though a fixed 144 Hz display shows 72), else the pictures a second.
constexpr uint32_t LimitShown(uint32_t display_hz, uint32_t limit, bool varies, double pictures_hz) {
	if (pictures_hz <= 0 || pictures_hz > display_hz - 0.5) return 0;
	const double off = pictures_hz - PictureHz(display_hz, limit, varies);
	return limit != 0 && off < 0.5 && off > -0.5 ? limit : static_cast<uint32_t>(pictures_hz + 0.5);
}

inline Timing MakeTiming(uint32_t vblank_hz, double display_hz) {
	Timing t;
	t.period     = 1.0 / static_cast<double>(vblank_hz);
	t.min_frame  = display_hz > 0 ? 1.0 / display_hz : 0.0;
	t.min_vblank = MIN_VBLANK_GAP;
	t.max_hold   = 1.0 / MIN_REFRESH_HZ;
	return t;
}

// When a port's next flip may be shown, the previous one having been shown at `last_flip`: the flip
// rate still holds (a flip every flip_rate + 1 vblank periods at most, so a title capped at 30 stays at
// 30), and the display shows no frame shorter than its highest refresh allows.
inline double FlipDue(double last_flip, int flip_rate, const Timing& t) {
	return last_flip + std::max({static_cast<double>(flip_rate + 1) * t.period, t.min_frame, t.cap, t.hold});
}

// When the vblank after one at `last_vblank` comes. With a flip ready to be shown at `flip_due` (a
// large value when none is): then, but not sooner than min_vblank after the last vblank. Otherwise one
// period after the last vblank, as at a fixed rate; while a flip is pending (the title asked for it and
// its frame is not done) the output waits for it up to the display's lowest refresh.
// Steady vblanks come one period after the last whatever is flipped.
inline double NextVblank(double last_vblank, double flip_due, bool flip_pending, const Timing& t) {
	if (t.steady) return last_vblank + t.period;
	const double idle = last_vblank + (flip_pending ? std::max(t.period, t.max_hold) : t.period);
	return std::min(idle, std::max(flip_due, last_vblank + t.min_vblank));
}

// Whether flips are timed for VRR now. KYTY_VRR=1 turns it on, KYTY_VRR=0 off; otherwise it is on while
// gamescope reports VRR in use on its display (GAMESCOPE_VRR_FEEDBACK on the root window, read once a
// second, and followed as it changes). gamescope's root window is the one of KYTYPS5_ROOT_DISPLAY when
// set, otherwise of $DISPLAY, or of :0 when $DISPLAY (the game Xwayland) has no gamescope state. A
// title that pegs the output to a fixed rate (sceVideoOutVrrPegToFixedRate) gets the fixed rate until
// it unpegs.
[[nodiscard]] bool Active();
// gamescope has VRR in use on its display, whether flips are timed for it or not (KYTY_VRR=0, a title that pegs the output): its vblanks then follow
// the pictures.
[[nodiscard]] bool InUseOnDisplay();
// What the title is told of VRR (KYTY_VRR_TELL_TITLE, read once). A PS5 tells it: bit 0x10 of the output status' flags with the range behind them, bit 0x04 of the
// vblank status' flags, and an event when that changes. Titles read these to choose their own pacing.
//   clamped (default): what the screen's own range and the console's, 48 to 60 Hz or 48 to 120 in the 120 Hz mode, have in common. That is the console's where the screen
//   holds all of it, else a narrower one, which a title may not know: PPSA26344 takes any but the console's two for one of a 60 Hz output. Nothing in common, or a screen
//   whose range is not known (the log says so): that there is no VRR.
//   console (also 1): the console's range, whatever the screen's is.
//   off (also 0): that there is no VRR.
enum class Tell { Off, Clamped, Console };
constexpr bool TellKnown(std::string_view value) {
	return value.empty() || value == "console" || value == "1" || value == "clamped" || value == "off" || value == "0";
}
constexpr Tell TellFrom(std::string_view value) { // empty: not set; what is none of them counts as not set
	return value == "off" || value == "0" ? Tell::Off : value == "console" || value == "1" ? Tell::Console : Tell::Clamped;
}
[[nodiscard]] Tell Telling();
[[nodiscard]] inline bool TellsTitle() {
	return Telling() != Tell::Off;
}
// The bits and the range. From the code of titles that read them and one reading of a console (48, 60, 60 on a 120 Hz TV at 59.94 Hz; Adam Franke, PS5 13.40,
// AnyPS5 PR 7965); what a console gives in the 119.88 Hz mode is only known from the numbers a title compares with.
constexpr uint64_t OUTPUT_FLAG_VRR = 0x10;
constexpr uint8_t  VBLANK_FLAG_VRR = 0x04;
struct TitleRange {
	uint16_t min_hz = 0, max_hz = 0, output_hz = 0;
	[[nodiscard]] constexpr bool Vrr() const { return output_hz != 0; } // false: the title is told of no VRR
	bool                         operator==(const TitleRange&) const = default;
};
// ... for a screen that VRR is in use on, in a title's 60 Hz or 120 Hz mode. `display_hz`: the rate of the screen's mode, its highest under VRR (0: not known). A
// highest rate one below the mode's is the mode's (119.88).
constexpr TitleRange RangeFor(Tell tell, const ScreenRange& screen, uint32_t display_hz, bool high_rate) {
	const uint32_t hz = high_rate ? 120 : 60;
	if (tell == Tell::Console) return {static_cast<uint16_t>(MIN_REFRESH_HZ), static_cast<uint16_t>(hz), static_cast<uint16_t>(hz)};
	if (tell == Tell::Off || !screen.Known()) return {};
	uint32_t most = screen.max_hz != 0 ? screen.max_hz : hz;
	if (display_hz != 0) most = std::min(most, display_hz);
	if (most + 1 >= hz) most = hz;
	most                 = std::min(most, hz);
	const uint32_t least = std::max(static_cast<uint32_t>(MIN_REFRESH_HZ), uint32_t {screen.min_hz});
	if (least >= most) return {};
	return {static_cast<uint16_t>(least), static_cast<uint16_t>(most), static_cast<uint16_t>(hz)};
}
// What a title asking now is told: RangeFor while VRR is in use on the display (by gamescope's word; KYTY_VRR=1 counts only where gamescope has none), never with
// KYTY_VRR=0, nor beside a headset's port, whose vblanks are at a fixed rate. Unlike Active() it does not end when the title pegs the output: a title that finds VRR
// gone does not unpeg any more, and would stay at the fixed rate it only wanted for a while.
[[nodiscard]] TitleRange Told(bool high_rate);
// The display's refresh rate as gamescope reports it (GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK), its
// highest under VRR; without gamescope the one the window system names for the window's display
// (NoteWindowDisplayHz); 0 when neither is known.
[[nodiscard]] uint32_t DisplayHz();
// The pictures a second that reach it: DisplayHz, or less with gamescope's frame limit (GAMESCOPE_FPS_LIMIT on the same root window; Steam sets it, and others can). What is handed over
// beyond that waits in line. For when pictures are shown; the title is told the display's own rate.
[[nodiscard]] double   PictureHz();
[[nodiscard]] uint32_t FrameLimit(); // that limit; 0: none, or not looked at (ByDisplay)
// The pictures a second that KytyLink's app wants, while one is there that is no headset: its screen's, or fewer when the player said so; 0: none. It is a limit like
// gamescope's, for the title and for the TV as well: both show the same pictures, and an app that takes some of them only would show them unevenly. Set by link/host.cpp.
inline std::atomic<uint32_t> g_app_hz {0};
// A switch, read once: whether pictures are timed by what the display takes. KYTY_DISPLAY_PACE=0: as before that was known. The frame limit counts for
// nothing then, and at a fixed rate that is no multiple of the title's vblanks (60 on 90 or 144 Hz) the pictures of 2x go out at those vblanks and not at the
// display's refreshes. A game without frame generation is timed the same either way, but for one that VRR shows faster than the limit.
[[nodiscard]] bool     ByDisplay();
[[nodiscard]] bool     ByDisplayFrom(const char* value); // the variable's; null: not set
void                   NoteWindowDisplayHz(float hz); // any thread; 0: not known
constexpr uint32_t     KnownHz(uint32_t gamescope_hz, float window_hz) {
	return gamescope_hz != 0 ? gamescope_hz : window_hz > 0 ? static_cast<uint32_t>(window_hz + 0.5f) : 0; // (59.94: 60)
}
void                   SetPegged(bool pegged);
void                   NoteVblankHz(uint32_t hz); // the vblanks a second that the title has: the fixed rate it means when it pegs the output
// KYTY_VRR_PEG_DISPLAY=1 (default 0), read once: a title that pegs the output to a fixed rate has the screen leave VRR too, as on a console, until it unpegs:
// gamescope is asked to (GAMESCOPE_VRR_ENABLED on its root window). 0: only Kyty's own timing is fixed, the screen stays in VRR. That is the default because a
// title here does not always hold its rate: each late picture then waits for the next refresh, where VRR shows it at once.
// Not where the screen's rate is no multiple of the title's (60 on 144 Hz): a fixed rate is uneven there, and with VRR it is not. Not for a headset.
// While it lasts the property has HELD_MARK behind its 0. gamescope reads the first value only, and who else writes the property takes the mark away: then it is
// theirs, on or off, and stays. Who finds the mark without a game puts VRR back: the emulator as it ends, kytyps5-run.sh after a crash, else the next start.
constexpr uint32_t HELD_MARK  = 0x4b795452; // in decimal in kytyps5-run.sh, too
constexpr double   HOLD_AFTER = 0.3;        // seconds: titles peg and unpeg in one breath while a race begins
enum class HoldStep : uint8_t { None, Leave, Back, GiveUp };
struct HoldNow {
	bool                    wanted   = false; // the title has the output pegged, and the screen is to follow
	double                  stood    = 0;     // seconds since the title pegged or unpegged
	bool                    at_once  = false; // not wanted for another reason than the title's: back without the wait
	bool                    held     = false; // it was asked to leave, by Kyty
	bool                    ours     = false; // and nobody has written the property since
	bool                    given_up = false; // somebody has, during this peg
	bool                    in_use   = false; // VRR, as gamescope reports it
	std::optional<uint32_t> enabled;          // GAMESCOPE_VRR_ENABLED; gamescope can have VRR on without it (--adaptive-sync)
};
constexpr HoldStep HoldNext(const HoldNow& n) {
	if (n.held) {
		if (!n.ours) return HoldStep::GiveUp;
		return n.wanted || (n.stood < HOLD_AFTER && !n.at_once) ? HoldStep::None : HoldStep::Back;
	}
	return n.wanted && !n.given_up && n.stood >= HOLD_AFTER && n.in_use && n.enabled.value_or(1) != 0 ? HoldStep::Leave : HoldStep::None;
}
constexpr bool FixedRateFits(uint32_t display_hz, uint32_t vblank_hz) {
	return display_hz != 0 && vblank_hz != 0 && display_hz % vblank_hz == 0;
}
// A headset's port is on: its vblanks come at a fixed rate whatever the title does, and the TV's in step with them.
void                   SetHeadset(bool on);
// Starts reading gamescope's state, once (not without X). With KYTY_VRR=0 too: the display's rate decides whether a title is offered the 120 Hz output.
void Start();

} // namespace Libs::VideoOut::Vrr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_VRR_H_
