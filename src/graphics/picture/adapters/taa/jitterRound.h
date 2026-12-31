// How many frames a round of a game's jitters has while one of Kyty's upscalers makes a larger picture of the game's: by both sizes, as they are at that moment.
// loader/taaJitterOrder.h gives the game that number.
//
// The rule is FidelityFX's, 8 x (output / render)^2 cut to a whole number: so many samples come to a pixel of the output as without upscaling. An even round
// then gets one frame more: in an even one each place comes in every second frame alone, and a game's half-width passes draw every second pixel by turns as well,
// so the upscaler keeps the difference between the halves as a pattern.
//
// Why one more and not one less, by calculation (a pattern of full strength, 1 to 3 times the size, a 3x3 gather, 6 % of each new frame): both leave 0.000 of the
// pattern, where 8 frames leave 0.47, and 0.04 without upscaling. The flicker is much the same, 0.10 to 0.18, and at 1.5 times the size better with one more (0.107 for
// 19, 0.131 for 17). The farthest sample is as near, or nearer. And one less would be fewer than the rule asks for, without upscaling fewer than the game's own 8.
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
	static constexpr uint32_t kLongest = Facts::JitterOrder::kLongest;
	static constexpr unsigned kLooks   = 8;

	// Never fewer than the game's own.
	static uint32_t For(Size render, Size output, uint32_t own) {
		const uint64_t drawn = uint64_t {render.w} * render.h, made = uint64_t {output.w} * output.h;
		const uint64_t rule = drawn != 0 ? 8 * made / drawn : 0;
		return static_cast<uint32_t>(std::min<uint64_t>(kLongest, std::max<uint64_t>(rule, own) | 1u));
	}

	// The new length, where it is another one than before. The first is the game's own. `forced`: KYTY_TAA_JITTER_ROUND; 0: by the sizes.
	std::optional<uint32_t> Upscaling(const UpscaledSizes& now, uint32_t own, uint32_t forced) {
		if (now.run == 0) return std::nullopt; // (it stays until a frame has shown the sizes)
		const uint32_t asked = For(now.render, now.output, own);
		if (now.run != seen_.run || now.output != seen_.output) asked_.fill(asked);
		asked_[looks_++ % kLooks] = asked;
		seen_                     = now;
		const auto [least, most]  = std::ranges::minmax(asked_);
		const uint32_t length     = Now(own);
		const bool     near       = 4 * most <= 5 * length && 4 * most >= 3 * length;
		return Become(forced != 0 ? forced : near && least != most ? length : most, own);
	}
	// The game's own picture.
	std::optional<uint32_t> GamesOwn(uint32_t own) {
		seen_ = {};
		return Become(own, own);
	}

private:
	[[nodiscard]] uint32_t  Now(uint32_t own) const { return length_ != 0 ? length_ : own; }
	std::optional<uint32_t> Become(uint32_t length, uint32_t own) {
		const bool same = length == Now(own);
		length_         = length;
		return same ? std::nullopt : std::optional(length);
	}

	uint32_t                     length_ = 0; // 0: the game's own still
	UpscaledSizes                seen_;
	std::array<uint32_t, kLooks> asked_ {}; // by the last looks
	unsigned                     looks_ = 0;
};

} // namespace Picture::Adapters::Taa
