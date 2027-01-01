// The tone curve that the player has chosen (Choices::tone_curve; it may change during play), for a title whose profile knows the pass that makes its tone table: that pass gets a copy of its
// settings with another curve in them (adapters/tone/). It works with every upscaler and with the game's own. Off, nothing here looks at a pass.
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "graphics/picture/adapters/tone/toneSettings.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/shaderClasses.h"
#include "graphics/picture/control/fallbacks.h"
#include "graphics/picture/run/answers.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"

namespace Picture::Run {

class ToneRoute {
public:
	ToneRoute(const Title& title, const Choices& choices, OwnPage& page): title_(title), choices_(choices), page_(page) {}

	void               Prepare(); // the page's memory: not on a thread that translates
	[[nodiscard]] bool Wanted() const;
	// RECORD, at a dispatch. True: it runs with `out`.
	bool Take(uint64_t shader, const uint32_t* ud, uint32_t have, ToneDispatch* out);
	// For the menu: the game's own curve runs in place of the chosen one. It lasts until the game's settings change, which the player can do.
	[[nodiscard]] std::optional<Control::Shortfall> NotAsAsked();

private:
	void Tell(Control::Because why, const char* text, const Adapters::Tone::Settings* settings);

	const Title&             title_;
	const Choices&           choices_;
	OwnPage&                 page_;
	Gpu::ShaderClasses<bool> is_pass_ {4096};

	std::mutex                            mutex_;
	std::optional<Adapters::Tone::Inputs> last_;      // what the game said the last time
	std::optional<Adapters::Tone::Fitted> fitted_;    // the curve for the last screen
	double                                seen_ = 0;  // when the pass came last, or the choice was first looked at; 0: the game's curve is chosen
	uint64_t                              made_ = 0;  // Kyty's table for it; 0: the game's own stays
	uint32_t                              slot_ = 0;  // of the page, a new one for every change: the GPU may still read the one before
	Control::Because                      why_ = Control::Because::None; // why the game's own stays
	std::optional<std::string>            told_;      // the last reason in the log; "": Kyty's runs
	FirstFew                              lines_ {24};
};

} // namespace Picture::Run
