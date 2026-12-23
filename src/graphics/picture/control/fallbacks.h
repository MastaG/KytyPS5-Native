// A choice that does not run as asked: the list of them, and the sentences that say so. Nothing falls back silently: the status line names what
// runs, FallbackText says why, the plan file lists it for Decky, and the menu shows a notice when Kyty reports one.
#pragma once
#include "graphics/picture/control/optionRows.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Picture::Control {

struct Fallback {
	std::string row;            // the catalog's row key ("upscaler", "render", ...), a part of one ("framegen_pause"), or "hdr", "present_mode"
	std::string asked, running; // as the player reads them ("HLX FSR 4.1.2 Full", "Game's own")
	std::string why;            // as text for the player, without a final full stop
	std::string source;         // "start" (found by the run script) or "kyty" (reported while running)
	bool        waits = false;  // it ends by itself or at the next start
};
constexpr size_t kMaxFallbacks = 16;

// The run script's KYTY_FALLBACKS: entries "row|asked|running|why" separated by ';' (it keeps '|' and ';' out of the fields).
// Malformed entries are skipped; at most kMaxFallbacks; source "start".
std::vector<Fallback> ParseFallbacks(const char* v);
// Kyty's own at run time (any thread): one per row (a newer report replaces it), at most kMaxFallbacks (the oldest goes), source "kyty".
// Each change bumps FallbackRevision and writes one line to stderr. ClearFallback: the row runs as asked again.
void                  ReportFallback(const std::string& row, const std::string& asked, const std::string& running, const std::string& why,
                                     bool waits = false);
void                  ClearFallback(const std::string& row);
std::vector<Fallback> Fallbacks();
unsigned              FallbackRevision();
// The start's and Kyty's, Kyty's winning for a row both name; at most kMaxFallbacks.
std::vector<Fallback> MergeFallbacks(const std::vector<Fallback>& start, const std::vector<Fallback>& kyty);

// One fallback as every place on screen says it: "X isn't running. Using Y instead: why.", with nothing in its place "X isn't running: why.",
// a size "Y is used instead of X: why.", and one that does not last "X is waiting: why." or "X is starting."
std::string FallbackText(const Fallback& f);
// The first two of FallbackText, then "And N more." A frame generation that failed is not also listed as waiting.
std::vector<std::string> FallbackLines(const std::vector<Fallback>& all);
// Whether it lasts: the Home menu then shows it in a dialog and sets its row back to what runs. Not one that waits, nor a paused frame generation.
bool FallbackLasting(const Fallback& f);
// What the fallback leaves running on the Upscaler row, by name.
std::string UpscalerRunning(const Fallback& f);
// What runs on row `k`, for the menu's "Now: ...": its lasting fallback's, else `chosen` (the option in use); "" while it waits.
std::string RunningName(const std::vector<Fallback>& all, RowKey k, const std::string& chosen);
// The catalog row a fallback belongs to; RowKey::Count for one that no row of the menu chooses ("hdr", "present_mode").
RowKey FallbackRow(const std::string& row);
// The menu-file value of what runs, for the rows where it follows from the fallback's text: {true, value}. {false, ""}: not known here
// (Upscaler: the caller knows the names).
std::pair<bool, std::string> FallbackRunningValue(const Fallback& f);

} // namespace Picture::Control
