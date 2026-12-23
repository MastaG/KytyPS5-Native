// The player's choices for the picture: one value, where it comes from at the start, and what a change of it comes to.
//
// The menu file and the environment give the start (switches.h), the Home menu changes it during play. Every reader takes the whole value, so
// it never sees a new upscaler with the old render size.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/titles/renderSize.h"
#include "loader/renderResolution.h"

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

namespace Picture::Control {

using Titles::Preset;

// The numbers of both are in menu files and logs: new ones go to the end.
enum class UpscalerKind : int {
	Game    = 0, // the game's own
	Hlx     = 1, // HLX FSR 4, in the helper (upscale/helperProcess.h)
	HlxDlss = 2, // HLX DLSS, in the helper
	Fsr3    = 3, // FidelityFX FSR 3.1, in this process
	HlxFull = 4, // HLX FSR 4 with its larger network, in the helper
	Count
};
enum class FrameGenMode : int {
	Off         = 0,
	Fsr3        = 1, // one generated frame for each real one; the game runs at half the refresh rate
	Fsr3Dynamic = 2, // only for the refreshes the game misses
	Mako        = 3, // MAKO FG by Eugenio Segala, as Fsr3
	MakoDynamic = 4, // the same, as Fsr3Dynamic
	Count
};
constexpr bool IsMako(FrameGenMode mode) { return mode == FrameGenMode::Mako || mode == FrameGenMode::MakoDynamic; }

// As the menu shows them.
const char* UpscalerName(UpscalerKind upscaler);
const char* FrameGenName(FrameGenMode mode);
// As the menu file and the launcher write them. Anything unknown is the game's own, or Off.
UpscalerKind          UpscalerOfKey(const std::string& key);
FrameGenMode          FrameGenOfKey(const std::string& key);
std::optional<Preset> PresetOfKey(const std::string& key);

// What the menu sets at once.
struct Settings {
	UpscalerKind upscaler  = UpscalerKind::Game;
	Preset       preset    = Preset::Dynamic;
	int          level     = Titles::kNoLevel; // the render size (titles/renderSize.h)
	int          output_h  = 0;                // the upscaler's output: 1800 or 1440 lines, 0 the game's
	int          sharpness = -1;               // of the upscaler, in tenths; -1: what the game asks for
	friend bool  operator==(const Settings&, const Settings&) = default;
};
struct Choices: Settings {
	FrameGenMode framegen  = FrameGenMode::Off;
	int          despeckle = 1; // before the upscaler: 0 off, 1 single pixels, 2 bright pairs too
	// The Render resolution row. `level` is what it came to.
	RenderResolution::Kind row       = RenderResolution::Kind::Default;
	int                    row_value = 0;
	[[nodiscard]] RenderResolution::Choice Row() const { return {row, row_value}; }
	friend bool                            operator==(const Choices&, const Choices&) = default;
};
// The output its upscaler fills, in lines.
int TargetLines(const Settings& s);
// The same as a size, when the game's output is `output`. Only a fixed render size at 4K has an output of its own.
Size TargetSize(const Settings& s, Size output);
// The level the row comes to; `best_level`: the best the game's graphics mode allows, kNoLevel when it is not known.
int RowLevel(const RenderResolution::Choice& row, int target_lines, int best_level);

// The choices in use. Any thread; no lock.
class PlayerChoices {
public:
	explicit PlayerChoices(const Choices& first);
	[[nodiscard]] Choices Now() const;
	// `change` edits a copy, and may run more than once when another thread was faster.
	template <class F>
	void Change(F change) {
		uint64_t before = packed_.load(std::memory_order_acquire);
		for (;;) {
			Choices c = Unpack(before);
			change(c);
			if (packed_.compare_exchange_weak(before, Pack(c), std::memory_order_acq_rel, std::memory_order_acquire)) return;
		}
	}

private:
	static uint64_t Pack(const Choices& c);
	static Choices  Unpack(uint64_t bits);

	std::atomic<uint64_t> packed_;
};

// ---- The start ----
// What the menu file and the environment ask for. Not set: the choice stays as it is.
struct StartChoices {
	std::optional<UpscalerKind> upscaler {};
	bool                        automatic          = false; // the game's own until its input is proven, then `automatic_upscaler`
	UpscalerKind                automatic_upscaler = UpscalerKind::Hlx; // (only with `automatic`)
	std::optional<int>          output_h {};
	std::optional<Preset>       preset {};
	std::optional<std::string>  row {}; // Render resolution, as RenderResolution::Parse reads it
	std::optional<FrameGenMode> framegen {};
	bool                        framegen_when_slow = false; // only when the game misses its frame rate (automaticStart.h)
	std::optional<int>          level {};                   // an experiment: goes over the preset and the row
	bool                        hlx_by_mode = false;        // KYTY_NATIVE_UPSCALER=hlx: goes over `upscaler`
};
// What this title and this PC make of it.
struct StartFacts {
	Titles::Sizing sizing {};
	int            written_level         = Titles::kNoLevel; // the size this start was made with (titles/renderSize.h, WrittenSize)
	bool           dynamic_framegen_only = false;
	bool (*full_missing)()               = nullptr; // the files of HlxFull are not here
};
struct Start {
	Choices      choices;
	bool         full_missing       = false; // HlxFull was asked for; Hlx, which takes the same input, stands in for it
	bool         framegen_dynamic   = false; // the fixed cadence was asked for and is not possible here
	bool         find_best          = false; // the row is a share of the mode's best size, which has to be found first
	bool         automatic          = false; // the upscaler waits: choices.upscaler is the game's own, and this will start
	UpscalerKind automatic_upscaler = UpscalerKind::Hlx;
	bool         framegen_waits     = false; // and frame generation: choices.framegen is Off, and this will start
	FrameGenMode automatic_framegen = FrameGenMode::Off;
	bool         sets_framegen      = false; // choices.framegen is the start's word, not only what it was
};
// `now`: the choices so far. Logs what it leaves out.
Start StartWith(const Choices& now, const StartChoices& asked, const StartFacts& facts);
// Puts it into the choices in use. What the start does not decide stays as it is there: the menu may have changed it since `now`.
void TakeStart(const Start& start, Choices* c);

// ---- A change during play ----
struct ChangeFacts {
	Titles::Sizing sizing {};
	int            written_level = Titles::kNoLevel;
	int            best_level    = Titles::kNoLevel;
};
struct Changed {
	Choices next;                   // sharpness is not touched: it depends on who sharpens
	bool    other_upscaler = false;
	bool    other_images   = false; // what a running upscaler was laid out for no longer holds
};
Changed ChangeTo(const Choices& now, const Settings& asked, const ChangeFacts& facts);
// The settings with another row that names a size, or none; all else as it is.
Settings WithRow(const Choices& now, const RenderResolution::Choice& row, const ChangeFacts& facts);
// The game's best level has been found: a row that is a share of it comes to a level now. Nothing while an upscaler runs, which would have to
// start again for another size: the row then holds from the next start.
std::optional<Settings> AtBestLevel(const Choices& now, bool upscaler_runs, const ChangeFacts& facts);

} // namespace Picture::Control
