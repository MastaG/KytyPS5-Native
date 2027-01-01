// The block of settings of a pass that makes a tone table with the ACES output transforms ("aces_settings_v1" in a title's profile), and what it is reached by.
#pragma once
#include <array>
#include <cstdint>
#include <optional>

#include "graphics/picture/adapters/tone/toneCurve.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/controlPage.h"

namespace Picture::Adapters::Tone {

inline constexpr uint32_t kSettingsBytes = 376, kLeastSettingsBytes = 368; // the structure's size; all that the shader reads of it

enum class Refused : uint8_t {
	No,
	NotHdr,
	OtherForm,   // the game uses another form of its curve
	ColourBoost, // and boosts colours in the table, by brightnesses that the shader knows in nits, before the scale
	OutOfRange,
};
const char* TextOf(Refused why); // for the log

struct Settings {
	std::array<uint32_t, kSettingsBytes / 4> words {};

	[[nodiscard]] ScreenTone Screen() const;
	// Why Kyty cannot give these a curve of its own.
	[[nodiscard]] Refused WhyNot() const;
	// The same with the numbers in it: the table that the pass then makes has the curve in place of the game's.
	[[nodiscard]] Settings With(const CurveNumbers& numbers) const;
	// Without the words that the shader does not read: the game leaves in them what was in its memory before.
	void ClearUnread();

	bool operator==(const Settings&) const = default;
};

struct Fitted { // a curve is worked out once for a screen, not for each change of the rest
	ScreenTone                  screen;
	std::optional<CurveNumbers> numbers; // nothing: there is none for it
};

struct Inputs { // all that the pass is told
	std::array<uint32_t, Facts::ToneTable::kMostTable / 4>     table {};
	std::array<uint32_t, Facts::ToneTable::kMostConstants / 4> constants {};
	Settings                                                   settings;

	// The game writes the same into other memory for every frame. So this leaves out where the parts lie.
	[[nodiscard]] bool SaysTheSame(const Inputs& other, const Facts::ToneTable& pass) const;
};
// Nothing: it cannot be read now, or it is not that kind of block.
std::optional<Inputs> ReadInputs(const uint32_t* ud, uint32_t have, const Facts::ToneTable& pass);
// A copy of it all in Kyty's memory, with the parts pointing to each other there: the address for the pair of registers pass.user_data.
uint64_t WriteInputs(const Gpu::ControlPage& page, uint32_t slot, const Inputs& inputs, const Facts::ToneTable& pass);

} // namespace Picture::Adapters::Tone
