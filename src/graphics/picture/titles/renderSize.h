// The size the game renders at: the sizes Kyty can ask for, which of them a choice comes to, and the ones that were fixed before the start.
//
// The sizes are levels, steps of 128x72 down from 3840x2160. A game whose resolution controller is mapped has a table of the first 16
// (resolutionTable.h), and Kyty goes on below it in the same steps. Lines: a height; its width is always 16:9.
//
// A size that Kyty sets elsewhere can lie between those steps (67 % of 1440 lines, a title's own mode table). It gets a number behind the levels when it is set
// (LevelToSet), and is a level like the others from then on, but for its order: whoever wants to know which is larger asks for the size.
#pragma once
#include "graphics/picture/base/base.h"
#include "loader/renderResolution.h"

#include <atomic>
#include <cstdint>

namespace Loader::RenderModeTable {
struct Info;
}

namespace Picture::Titles {

constexpr int kFullLines   = 2160; // level 0, and the output of a console at 4K
constexpr int kLevelLowest = RenderResolution::kLevelLowest;
constexpr int kNoLevel     = -1; // the game chooses

Size           SizeBetween(int level); // of a number behind kLevelLowest; {0, 0}: nobody has it
constexpr Size LevelSize(int level) { // outside the levels: {0, 0}
	if (level < 0) return {};
	if (level > kLevelLowest) return SizeBetween(level);
	return {3840u - 128u * static_cast<uint32_t>(level), 2160u - 72u * static_cast<uint32_t>(level)};
}
constexpr Size kFullOutput = LevelSize(0); // the only output the levels and presets are known for
// The level below 4K with exactly this size, else kNoLevel.
int LevelOfSize(Size size);
// The same for a size that is set, and never for one that is only seen: one between the steps gets its number. kNoLevel: nothing, 4K or more, or no number is left
// (kSizesBetween of them, for as long as the game runs). Any thread, no lock.
constexpr int kSizesBetween = 64;
int           LevelToSet(Size size);
bool          CanBeSet(Size size);          // whether LevelToSet finds one, without giving it a number
void          NumberSizesBetween(bool on); // off: only the steps are levels (KYTY_UPSCALER_ANY_SIZE)
// The level of an output of this height: the top one an upscaler with that output takes.
constexpr int LevelOfOutput(int lines) { return (kFullLines - lines) / 72; }

// A render size by its ratio to the output.
enum class Preset : int { Dynamic = 0, Dlaa, UltraQuality, Quality, Balanced, Performance, UltraPerformance, Custom, Count };
const char* PresetName(Preset preset);

// Who sets the render size here.
struct Sizing {
	bool table      = false; // Kyty can, while the game runs: its resolution controller is mapped
	bool at_start   = false; // it was set before the start and holds until the next one
	int  plan_lines = kFullLines; // at_start: the output height that size was chosen for
	[[nodiscard]] bool Known() const { return table || at_start; }
};
using RenderResolution::ReducedOutput; // an output below 4K that an upscaler of Kyty's can fill (the player's Upscale to), else 0
// The output an upscaler fills: one of those when it is Kyty's and the player asks for it, else the game's own.
int TargetLines(bool kyty_upscaler, int output_h, int games_own);
// The level a preset comes to at a target. kNoLevel for Dynamic and Custom, and for every preset where nobody can set the size.
int LevelOfPreset(Preset preset, int target_lines, const Sizing& sizing);
// The preset with this level at the target, else Custom.
Preset PresetOfLevel(int level, int target_lines, const Sizing& sizing);

// The sizes the render mode table (loader/renderModeTable.h) wrote at this start, as levels. A game whose TAA writes at its render size gets
// nothing from an upscaler in the TAA's place: with such a size it takes the picture before the game's last pass instead.
struct WrittenLevels {
	int         first = kNoLevel, second = kNoLevel; // of the Performance mode (or of all modes), of the Cinematic mode
	const char* why = "";                            // what does not apply, for the log
};
// `last_pass`: the profile names a TAA and a last pass. `start_plan`: a render preset plan decides the size.
WrittenLevels LevelsWritten(bool last_pass, bool start_plan, const Loader::RenderModeTable::Info& table);

// The one of them the upscaler is laid out for. The game changes it by changing its graphics mode.
class WrittenSize {
public:
	explicit WrittenSize(const WrittenLevels& levels);
	[[nodiscard]] int  Now() const { return now_.load(std::memory_order_acquire); } // kNoLevel: none was written
	[[nodiscard]] bool TwoModes() const;
	void               Rewrite(const WrittenLevels& levels); // others are written in play
	// A frame of `seen` came. True, once a change: it is the other written level, and the one in use from now on.
	bool Follow(int seen);

private:
	static constexpr uint32_t Packed(const WrittenLevels& l) { return static_cast<uint32_t>(l.first + 1) << 16u | static_cast<uint32_t>(l.second + 1); }
	[[nodiscard]] WrittenLevels Levels() const;
	std::atomic<uint32_t>       levels_; // both, each one up
	std::atomic<int>            now_;
};

// For a title with presets that are set before the start (a plan): whether the next start gives the size that belongs to the present choice.
// A plan is applied when an upscaler of Kyty's is chosen, and always when the preset is the player's own. 0: this start has it already. 1: the
// size is a preset's and the game's own upscaler is chosen. 2: the other way round.
int RestartForSize(bool plan_applied, bool players_own, bool kyty_upscaler);

} // namespace Picture::Titles
