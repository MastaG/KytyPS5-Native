// A choice that does not run as asked, and the sentences that say so. Nothing falls back silently: the status line names what runs, FallbackText
// says why, the plan file lists it for Decky, and the menu shows a notice when a part of Kyty reports one (fallbackStore.h).
//
// Code decides by the state, the reason's code and the value of what runs. The texts beside them are for the player and the log: nothing reads them back.
#pragma once
#include "graphics/picture/control/fallbackReasons.h"
#include "graphics/picture/control/optionRows.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/upscale/qssr/copyFacts.h"

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Picture::Control {

enum class FallbackState : uint8_t {
	Off,       // it lasts, until another choice or start
	Paused,    // it ends by itself, or at the next start
	NotNeeded, // nothing is wrong: the game's own frames fill the display, and frame generation has nothing to do
	Starting,  // the first start of it: no word of a reason
};
const char*   StateKey(FallbackState s); // "off", "paused", "not_needed", "starting", as in the plan file
// Why. `detail` is what the catalog's text has as {x}.
struct Cause {
	Because     code = Because::None;
	std::string detail {};
	bool        operator==(const Cause&) const = default;
};
std::string WhyText(const Cause& cause);   // as sentences, without the last full stop: a row's details, the log; "" for None
std::string BriefText(const Cause& cause); // in two or three words, for after a colon: "no memory"
// What stands in the way of QSSR by what is known of Kyty's copy and its last run. `again`: when a run began that did not end in order, and that it may start after
// (QssrSwitches::again). None: nothing.
Cause       AgainstCopy(const Upscale::Qssr::CopyFacts& facts, const std::string& again);
std::string ReasonOf(const Cause& cause);  // the same as an option's reason (optionRows.h, "because:"); "" for None
Because     BecauseOf(const std::string& code); // None: not one of the catalog's

// What runs in place of the choice: the menu-file value of an option of the row ("game", "hlx_fsr4", "off", "fixed:1080"; output: "2160" for 4K), or one of these;
// "": it has none, or nothing runs in its place.
inline constexpr const char* kPlain       = "plain"; // upscaler: plain scaling, where there is no upscaler of the game's to go back to
inline constexpr const char* kNothingYet  = "none";  // upscaler: before the first picture
inline constexpr const char* kSwitchedOff = "off";   // framegen, and upscaler where nothing takes its place
struct Runs {
	std::string value {}, name {}; // name: as the player reads it ("Game"); "": a pause
};
Runs RunsAs(UpscalerKind upscaler);
Runs RunsAs(FrameGenMode framegen);

// One row of the menu that does not run as asked, as Kyty's parts report it.
struct Shortfall {
	std::string   asked {}; // Fallback::asked
	Runs          runs {};
	Cause         why {};
	FallbackState state = FallbackState::Off;
	bool          keeps = false; // Fallback::keeps
};

struct Fallback {
	std::string   row;            // the catalog's row key ("upscaler", "render", ...), a part of one ("framegen_pause"), or "hdr", "present_mode", "framegen_hud", "present_queue", "present_priority"
	std::string   asked, running; // as the player reads them ("HLX FSR 4.1.2 Full", "Game"); `asked` empty: `running` says all of it; `running` empty: nothing runs in its place
	std::string   why;            // WhyText, or what the run script says
	std::string   brief;          // BriefText; "": nothing is known
	std::string   source;         // "start" (found by the run script) or "kyty" (reported while running)
	FallbackState state = FallbackState::Off;
	bool          keeps = false;  // it lasts, but the choice is right: the depth and motion of the frames so far (a loading screen's) were in its way. The menu does not set the row back
	Because       code  = Because::None;
	std::string   value {};       // Runs::value
	bool          operator==(const Fallback&) const = default;
};
Fallback AsFallback(const std::string& row, const Shortfall& s); // source "kyty"
constexpr size_t kMaxFallbacks = 16;
// The row "present_queue", as a sentence (`running`): Kyty's own GPU queue had to be left while the title runs. There is a notice, the player has just seen it stutter. It says
// what was measured, that the GPU had no room: whether the title, a generator or an upscaler takes it is not known.
inline constexpr const char* kQueueShared        = "The GPU is full. Kyty's pictures share the game's GPU queue for now";
inline constexpr const char* kQueueSharedForGood = "The GPU is full. Kyty's pictures share the game's GPU queue until the game is closed";

// The run script's KYTY_FALLBACKS: entries "row|asked|running|why|state|value|code" separated by ';' (it keeps '|' and ';' out of the fields). state: "off", or
// "paused" for one that comes by itself at another start: the choice stays the player's. value: Fallback::value. A code that is not the catalog's is None.
// Malformed entries are skipped; at most kMaxFallbacks; source "start".
std::vector<Fallback> ParseFallbacks(const char* v);
// The start's and Kyty's own (fallbackStore.h), Kyty's winning for a row both name; at most kMaxFallbacks.
std::vector<Fallback> MergeFallbacks(const std::vector<Fallback>& start, const std::vector<Fallback>& kyty);

// One fallback in a line: "B, not A: reason", with nothing in its place "A off: reason", one that does not last "A paused: reason" (or "not needed", "starting"),
// without a choice behind it "What happens: reason".
std::string FallbackText(const Fallback& f);
// The same for each that no row on the page shows (`has_row`): there the row says it.
std::vector<std::string> FallbackLines(const std::vector<Fallback>& all, const std::function<bool(RowKey)>& has_row);
// What the menu's dialog says of a lasting one: its title, "Upscaler: Game", and why, "Not A. Reason as sentences."
struct FallbackNews {
	std::string title, why;
};
FallbackNews NewsOf(const Fallback& f);
// What the menu offers for an upscaler that has failed, or would have to follow a run that did not end in order: the player's presses, never Kyty's (Changes::TryAgain).
// `on_pssr`: the game's PSSR path, which has no upscaler of the game's to go back to; there FSR 3.1 (Kyty) can be chosen instead, which needs no files.
struct UpscalerOffer {
	bool again = false, fsr3 = false;
};
UpscalerOffer OfferOf(const Fallback& f, bool on_pssr, UpscalerKind now); // `now`: what is in use, Kyty's pick included. Not FSR 3.1 where it is that: it would only pin it
// Whether it lasts: the Home menu then shows it in a dialog and sets its row back to what runs. Not one that waits, nor a paused frame generation.
bool FallbackLasting(const Fallback& f);
// It lasts, and another one runs in its place, but only until something passes: memory that is short, a server that is late, a copy that is being looked at, a render size above "Upscale to". Its row and
// the overlay say so all the time, and there is no dialog in the middle of the game for it, as there is none for one that waits.
bool ComesBack(const Fallback& f);
// What the fallback leaves running on the Upscaler row, by name.
std::string UpscalerRunning(const Fallback& f);
// What runs on row `k`, for the menu's "Now: ...": its lasting fallback's, else `chosen` (the option in use); "" while it waits.
std::string RunningName(const std::vector<Fallback>& all, RowKey k, const std::string& chosen);
// The fallback that row `k` stands under, a failure before a pause; null: it runs as asked.
const Fallback* FallbackOf(const std::vector<Fallback>& all, RowKey k);
// The word beside the row's value, "paused", "not needed", "starting" or "off" ("makes 4K" on the Upscale to row), and beside that the reason in a few words (what runs in its place where none
// is known). `why`: the reason as sentences, for the row's details; "": none.
struct RowState {
	std::string word, below, why;
};
RowState RowStateOf(const Fallback& f);
// What the performance overlay's line ends in: "FG paused: limit 30", "Upscaler off: files missing", or "FG not needed", which is no trouble.
// What runs instead is in the picture line beside it. Empty: both run as asked.
struct OverlayMark {
	std::string text;
	bool        trouble  = true;
	bool        no_added = false; // frame generation adds no pictures now
	bool        operator==(const OverlayMark&) const = default;
};
std::vector<OverlayMark> OverlayMarks(const std::vector<Fallback>& all);
// The catalog row a fallback belongs to; RowKey::Count for one that no row of the menu chooses ("hdr", "present_mode", "framegen_hud", "present_queue", "present_priority").
RowKey FallbackRow(const std::string& row);
// The title of the short notice that tells of one without a row in the menu; null: it gets none (the start's HDR: the run script said it).
const char* NoticeTitle(const Fallback& f);
// The menu-file value of what runs, for the rows that are set back to it: {true, value}. {false, ""}: not known here
// (Upscaler: the caller knows the names).
std::pair<bool, std::string> FallbackRunningValue(const Fallback& f);

} // namespace Picture::Control
