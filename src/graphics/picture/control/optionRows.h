// The catalog's rows and options by key (beta/image-options.json, compiled in as imageOptionsCatalog.h), and the words for a reason code and for
// when a change applies. Every place that shows an option asks here, so the Home menu, the plan file and Decky say the same.
#pragma once
#include <cstdint>
#include <string>

namespace Picture::Control {

// The catalog's rows, in its order (image_pipeline_tests compares the names).
enum class RowKey : uint8_t {
	Render,
	RenderValue,
	Lowest,
	Upscaler,
	Source,
	Sharpen,
	Despeckle,
	ToneCurve,
	FrameGen,
	Output,
	FpsCap,
	HlxBackend,
	HelixSize,
	MakoVariant,
	RealDrawAhead,
	MakoHudMask,
	RealPaceLead,
	ProMode,
	Count
};
constexpr int kRowCount = static_cast<int>(RowKey::Count);

const char* RowName(RowKey k);  // the catalog key ("render", ...)
const char* RowLabel(RowKey k); // "Render resolution", ...
const char* RowGroup(RowKey k); // "graphics", "display", "advanced"
const char* RowDescription(RowKey k);
int         OptionCount(RowKey k);
const char* OptionValue(RowKey k, int i); // the menu-file value ("" past the end)
const char* OptionLabel(RowKey k, int i);
const char* OptionDescription(RowKey k, int i);
const char* OptionKeepsSpeed(RowKey k, int i); // the description for a game that keeps its speed at any frame rate; "": it has none of its own
const char* OptionMissing(RowKey k, int i); // the reason code when its own files are not on this PC; "": it has none of its own
int         OptionIndex(RowKey k, const std::string& value); // -1: none

// The env file wins over the menu file, so a row it sets is greyed and shows its value.
// The rows whose menu key is in `keys` (comma-separated: the run script's KYTY_ENV_FILE_KEYS), as bits 1 << RowKey.
unsigned EnvSetRows(const char* keys);
// `value` (that of the row's environment variable) when the row is in `env_set` and the value is not empty, else null.
const char* EnvRowValue(unsigned env_set, RowKey k, const char* value);

// When a change of a row takes effect: at once, with Apply, or at the next start of the game.
enum class When : uint8_t { Live, Apply, NextStart };
const char* WhenText(When w);
const char* WhenKey(When w); // as in the plan file

// Why an option is off, as a code of the catalog's `reasons`; some carry a part after a colon:
//   needs:<row>=<value>       another row must have that value first
//   not_with:<row>=<value>    another row's value blocks it
//   missing:<what>            files that are not on this PC
// Or what the memory there is now means for one that is not off (optionRoom.h):
//   memory_waits:+<MiB>       it starts by itself once there is that much more
//   memory_size:+<MiB>        so does the upscaler, at this size
//   memory_fits:<row>=<height>[,<row>=<height>]   with these there would be room now
//   memory_instead:<row>=<value>   what runs now is off too until then
//   because:<code>[:<x>]      one of the catalog's fallback_reasons, for what would stop it once it is chosen: the player reads the same before and after
// Or what holds the cap Unlocked:
//   unlocked_limit:<fps>      a frame limit, that lets so many through
// The hint for a code ("Needs Upscaler: Game"); an unknown code is returned as it is.
std::string ReasonText(const std::string& code);
// Whether the reason is another choice of the player's (needs, not_with, a size below the render size): the option comes back with a change there.
bool        OfAnotherChoice(const std::string& code);

} // namespace Picture::Control
