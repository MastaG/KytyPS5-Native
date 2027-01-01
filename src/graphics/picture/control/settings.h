// The player's choices for the picture: one value, where it comes from at the start, and what a change of it comes to.
//
// The menu file and the environment give the start (switches.h), the Home menu changes it during play. Every reader takes the whole value, so
// it never sees a new upscaler with the old render size.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/control/optionValues.h"
#include "graphics/picture/titles/renderSize.h"
#include "loader/renderResolution.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace Picture::Control {

using Titles::Preset;

// Nothing: it is none of the keys the menu file and the launcher write.
std::optional<Preset> PresetOfKey(const std::string& key);

// What the menu sets at once.
struct Settings {
	UpscalerKind upscaler  = UpscalerKind::Game;
	Preset       preset    = Preset::Dynamic;
	int          level     = Titles::kNoLevel; // the render size (titles/renderSize.h)
	int          output_h  = 0;                // the upscaler's output in lines (RenderResolution::kReducedOutputs), 0 the game's
	int          sharpness = -1;               // of the upscaler, in tenths; -1: what the game asks for
	friend bool  operator==(const Settings&, const Settings&) = default;
};
// What the player asks to change of them. What is not set was not asked for and stays as it is by then: the game can have taken another render size since the
// player looked.
struct Change {
	struct RenderSize {
		Preset preset = Preset::Dynamic;
		int    level  = Titles::kNoLevel; // what the preset comes to now (Choices::LevelOf)
	};
	std::optional<UpscalerKind> upscaler {};
	std::optional<RenderSize>   render {};
	std::optional<int>          output_h {};
	[[nodiscard]] Settings      Of(Settings now) const;
};
// KYTY_TONE_CURVE, and the Tone curve row in its options' order: the curve that brings the scene's light onto an HDR screen, where the title's profile knows the pass for it.
enum class ToneCurve : uint8_t {
	Game,
	VanillaPlus, // vanilla_plus: adapters/tone/toneCurve.h
};

struct Choices: Settings {
	FrameGenMode framegen  = FrameGenMode::Off;
	ToneCurve    tone_curve = ToneCurve::Game;
	int          despeckle = 1; // before the upscaler: 0 off, 1 single pixels, 2 bright pairs too
	// The Render resolution row. `level` is what it came to.
	RenderResolution::Kind row       = RenderResolution::Kind::Default;
	int                    row_value = 0;
	[[nodiscard]] RenderResolution::Choice Row() const { return {row, row_value}; }
	friend bool                            operator==(const Choices&, const Choices&) = default;
};
// The output that these settings' levels and presets are counted down from, in lines: 4K, or the player's "Upscale to". A level is a step below a 4K output,
// whatever this game's is (titles/renderSize.h).
int LevelTarget(const Settings& s);
// The output its upscaler fills where nothing stands in the way of "Upscale to", in lines. `games_own`: that of the game's own.
int TargetLines(const Settings& s, int games_own);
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
	// It was asked for, and a switch does not allow it: the game's own is `upscaler` then. Because::None: none was refused.
	UpscalerKind                refused     = UpscalerKind::Game;
	Cause                       refused_why {};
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
	bool           framegen_chosen       = false; // the player has chosen since the game began: the start has no word in it any more
	std::function<bool(UpscalerKind)> library_missing = [](UpscalerKind) { return false; }; // asked only of one with a stand-in: it looks for the file
};
struct Start {
	Choices      choices;
	UpscalerKind stood_in_for       = UpscalerKind::Game; // was asked for, its library is missing, and its stand-in takes its place; Game: none
	FrameGenMode refused_framegen   = FrameGenMode::Off; // was asked for, and runs at the dynamic cadence: this title takes no other (AtTitleCadence)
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
// The log's line about the start; `now`: the choices in use after it.
void LogStart(const Start& start, const Choices& now);

// ---- A change during play ----
struct ChangeFacts {
	Titles::Sizing sizing {};
	int            written_level = Titles::kNoLevel;
	int            live_level    = Titles::kNoLevel; // sized_live: the size that is set in play
	bool           sized_live    = false;
	int            best_level    = Titles::kNoLevel;
	bool           any_render_size = false; // the upscaler that runs takes pictures of any (Run::Upscaler::TakesAnyRenderSize): a level is no reason to begin it again
};
struct Changed {
	Choices next;                   // sharpness is not touched: it depends on who sharpens
	bool    other_upscaler = false;
	bool    other_images   = false; // what a running upscaler was laid out for no longer holds
};
Changed ChangeTo(const Choices& now, const Settings& asked, const ChangeFacts& facts);
// The settings with another row that names a size, or none; all else as it is.
Settings WithRow(const Choices& now, const RenderResolution::Choice& row, const ChangeFacts& facts);
// The game's best level has been found: a row that is a share of it comes to a level now. None: it stays at the level that it has.
std::optional<Settings> AtBestLevel(const Choices& now, const ChangeFacts& facts);

} // namespace Picture::Control
