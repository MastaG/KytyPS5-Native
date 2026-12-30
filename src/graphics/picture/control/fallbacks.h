// A choice that does not run as asked, and the sentences that say so. Nothing falls back silently: the status line names what runs, FallbackText
// says why, the plan file lists it for Decky, and the menu shows a notice when a part of Kyty reports one (fallbackStore.h).
#pragma once
#include "graphics/picture/control/optionRows.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Picture::Control {

struct Fallback {
	std::string row;            // the catalog's row key ("upscaler", "render", ...), a part of one ("framegen_pause"), or "hdr", "present_mode", "framegen_hud", "present_queue", "present_priority"
	std::string asked, running; // as the player reads them ("HLX FSR 4.1.2 Full", "Game's own"); `asked` empty: `running` says all of it, as a sentence
	std::string why;            // as text for the player, without a final full stop
	std::string source;         // "start" (found by the run script) or "kyty" (reported while running)
	bool        waits = false;  // it ends by itself or at the next start
	bool        keeps = false;  // it lasts, but the choice is right: the depth and motion of the frames so far (a loading screen's) were in its way. The menu does not set the row back
};
constexpr size_t kMaxFallbacks = 16;
// `running` of a frame generation with nothing to do: the game's own frames fill the display. Nothing is wrong, unlike "paused".
inline constexpr const char* kFrameGenIdle = "idle";
// The row "present_queue", as a sentence (`running`): Kyty's own GPU queue had to be left while the title runs. There is a notice, the player has just seen it stutter. It says
// what was measured, that the GPU had no room: whether the title, a generator or an upscaler takes it is not known.
inline constexpr const char* kQueueShared        = "The GPU is full. Kyty's pictures share the game's GPU queue for now";
inline constexpr const char* kQueueSharedForGood = "The GPU is full. Kyty's pictures share the game's GPU queue until the game is closed";

// The run script's KYTY_FALLBACKS: entries "row|asked|running|why" separated by ';' (it keeps '|' and ';' out of the fields); with "|waits" behind it
// Fallback::waits is true: the choice stays the player's.
// Malformed entries are skipped; at most kMaxFallbacks; source "start".
std::vector<Fallback> ParseFallbacks(const char* v);
// The start's and Kyty's own (fallbackStore.h), Kyty's winning for a row both name; at most kMaxFallbacks.
std::vector<Fallback> MergeFallbacks(const std::vector<Fallback>& start, const std::vector<Fallback>& kyty);

// One fallback as every place on screen says it: "X isn't running. Using Y instead: why.", with nothing in its place "X isn't running: why.",
// a size "Y is used instead of X: why.", without a choice behind it "Y: why.", and one that does not last "X is waiting: why.", "X is paused: why." or "X is starting."
std::string FallbackText(const Fallback& f);
// The first two of FallbackText, then "And N more." A frame generation that failed is not also listed as waiting.
std::vector<std::string> FallbackLines(const std::vector<Fallback>& all);
// Whether it lasts: the Home menu then shows it in a dialog and sets its row back to what runs. Not one that waits, nor a paused frame generation.
bool FallbackLasting(const Fallback& f);
// What the fallback leaves running on the Upscaler row, by name.
std::string UpscalerRunning(const Fallback& f);
// What runs on row `k`, for the menu's "Now: ...": its lasting fallback's, else `chosen` (the option in use); "" while it waits.
std::string RunningName(const std::vector<Fallback>& all, RowKey k, const std::string& chosen);
// The fallback that row `k` stands under, a failure before a pause; null: it runs as asked.
const Fallback* FallbackOf(const std::vector<Fallback>& all, RowKey k);
// The word beside the row's value, "paused", "idle", "starting" or "not running", and the line below it, short: why, or what runs in its place.
struct RowState {
	std::string word, below;
};
RowState RowStateOf(const Fallback& f);
// What the performance overlay's line ends in: "FG paused", "Game's own upscaler", or "FG idle", which is no trouble. Empty: both run as asked.
struct OverlayMark {
	std::string text;
	bool        trouble = true;
	bool        operator==(const OverlayMark&) const = default;
};
std::vector<OverlayMark> OverlayMarks(const std::vector<Fallback>& all);
// The catalog row a fallback belongs to; RowKey::Count for one that no row of the menu chooses ("hdr", "present_mode", "framegen_hud", "present_queue", "present_priority").
RowKey FallbackRow(const std::string& row);
// The title of the short notice that tells of one without a row in the menu; null: it gets none (the start's HDR: the run script said it).
const char* NoticeTitle(const Fallback& f);
// The menu-file value of what runs, for the rows where it follows from the fallback's text: {true, value}. {false, ""}: not known here
// (Upscaler: the caller knows the names).
std::pair<bool, std::string> FallbackRunningValue(const Fallback& f);

} // namespace Picture::Control
