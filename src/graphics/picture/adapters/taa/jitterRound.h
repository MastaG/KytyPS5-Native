// How many steps a game's jitters have while one of Kyty's upscalers makes a larger picture of the game's: by both sizes, as they are at that moment.
// loader/taaJitterOrder.h gives the game that number, and the order in which they come.
//
// The rule is FidelityFX's, 8 x (output / render)^2 cut to a whole number: so many samples come to a pixel of the output as without upscaling. An even number needs
// that other order: in the game's own a step always comes in even frames or always in odd ones, as the halves of its half-width passes do.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/titleProfile.h"

namespace Picture::Adapters::Taa {

// The last frame that an upscaler has taken: what it makes of what the game has drawn.
struct UpscaledSizes {
	Size     render, output;
	uint32_t run = 0; // the upscaler's (Upscale::Machine::generation); 0: it has taken none yet
};

// Asked twice a second. A new run of the upscaler and another output have their round at once. A render size can move all the time (a game's dynamic
// resolution), so there the smallest picture of the last kLooks counts, 4 s: when it asks for a round that is a quarter longer or shorter, the round follows, else it
// stays. It gets longer at once then, and shorter only when the smaller picture has not come for 4 s. A size that has stayed for so long has the very round of the rule.
class JitterRound {
public:
	using Steps = Facts::JitterSteps;
	static constexpr uint32_t kLongest = Facts::JitterOrder::kLongest;
	static constexpr unsigned kLooks   = 8;

	// Never fewer than the game's own.
	static uint32_t For(Size render, Size output, uint32_t own) {
		const uint64_t drawn = uint64_t {render.w} * render.h, made = uint64_t {output.w} * output.h;
		const uint64_t rule = drawn != 0 ? 8 * made / drawn : 0;
		return static_cast<uint32_t>(std::min<uint64_t>(kLongest, std::max<uint64_t>(rule, own)));
	}

	// The new steps, where they are others than before. The first are the game's own. `forced`: KYTY_TAA_JITTER_ROUND; 0: by the sizes.
	std::optional<Steps> Upscaling(const UpscaledSizes& now, uint32_t own, uint32_t forced) {
		if (now.run == 0) return std::nullopt; // (it stays until a frame has shown the sizes)
		const uint32_t asked = For(now.render, now.output, own);
		if (now.run != seen_.run || now.output != seen_.output) asked_.fill(asked);
		asked_[looks_++ % kLooks] = asked;
		seen_                     = now;
		const auto [least, most]  = std::ranges::minmax(asked_);
		const uint32_t length     = steps_.frames != 0 ? steps_.frames : own;
		const bool     near       = 4 * most <= 5 * length && 4 * most >= 3 * length;
		return Become({.frames = forced != 0 ? forced : near && least != most ? length : most, .spread = true}, own);
	}
	// The game's own picture.
	std::optional<Steps> GamesOwn(uint32_t own) {
		seen_ = {};
		return Become({.frames = own}, own);
	}

private:
	std::optional<Steps> Become(Steps steps, uint32_t own) {
		const bool same = steps == (steps_.frames != 0 ? steps_ : Steps {.frames = own});
		steps_          = steps;
		return same ? std::nullopt : std::optional(steps);
	}

	Steps                        steps_; // none: the game's own still
	UpscaledSizes                seen_;
	std::array<uint32_t, kLooks> asked_ {}; // by the last looks
	unsigned                     looks_ = 0;
};

} // namespace Picture::Adapters::Taa
