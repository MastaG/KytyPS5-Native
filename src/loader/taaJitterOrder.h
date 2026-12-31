#pragma once

// The steps of a title's jitters while one of Kyty's upscalers works at its TAA: how many, and in which order (KYTY_TAA_JITTER_ORDER, on; 0 leaves the title's code
// as it is).
//
// A title moves its picture by a part of a pixel in every frame, in a round of so many steps. It also draws some effects in every second pixel, and in the next frame
// in the others. Where the round has an even number of steps, a step always meets the same half of those; that alone does no harm. It does where the steps of the even
// frames lie together, and those of the odd frames as well, which the usual sequences come to: a part of the pixel then sees one half only, and an upscaler keeps the
// difference between the halves as a pattern.
//
// So the steps come in another order (Step below): the even frames go through the first half of the title's sequence and the odd frames through the second. Each
// half is as evenly spread over the pixel as the sequence makes so many places, and all of them come once in a round. How many there are is the upscaler's to say
// (picture/adapters/taa/jitterRound.h has the rule). The idea of another order is dmorazasanchez's (docs/pssr-edges-diagnosis-20261214.md, for PSSR).
//
// A title can have more than one sequence of places in its code, and choose one when it sets its TAA up. Where its profile knows Halton's among them, an upscaler gets those in the
// place of the title's own (`Order::Places`): both FidelityFX and NVIDIA's guide for DLSS ask for them, and DLSS was trained with them. When the title has chosen another one, or none
// because it wants no jitter, all stays the title's.
//
// Where a title divides its count of frames by the number of steps, in every frame, its code jumps to a piece of Kyty's: for an upscaler that has the division with Kyty's
// number and the order behind it, else the division as the title has it, with the number that the title has there. (Kyty's number does not go where the title works its own
// out: it does that when it sets its TAA up, before an upscaler runs.) A second piece is where the title takes a frame's step for its place: there Halton's sequence comes
// in. Both lie in the room behind the title's code (codeRoom.h). The title's code is changed once, before it runs, and does what it did at first. From then on one word follows
// who makes the picture and of what size (picture/run/notices.cpp asks twice a second), so another upscaler, an automatic start, another render size or another height
// of "Upscale to" needs no new start of the title.
//
// That word is all that is written while the title runs, 32 aligned bits with one store: each piece reads it once and has the old steps and order or the new ones, whole.
// The two read it one after the other, so a frame in between can have a step of the one and a sequence of the other: a place like any, which the upscaler is told as every
// frame's is. Only step 0 of Halton's would be none (the corner), and a step 0 never gets Halton's.
//
// Where the code is, and its bytes, is in the title's profile (`taa.jitter_order`). A profile without the entry, or no profile: nothing happens and nothing is said.
// Else a line says what came of it, and one more what each change was. PSSR on a base console has an order of its own (pssrUnlock.h), and on a PS5 Pro the round has
// other lengths: neither is touched.

#include "graphics/picture/facts/titleProfile.h"
#include "loader/bytePatch.h"

#include <cstdint>
#include <optional>
#include <string>

namespace Loader {
struct Program;
}

namespace Loader::TaaJitterOrder {

using Order = Picture::Facts::JitterOrder;
using Steps = Picture::Facts::JitterSteps;

// The step of the title's sequence that frame `n` gets.
constexpr uint32_t Step(uint64_t n, Steps steps) {
	const auto step = static_cast<uint32_t>(n % steps.frames);
	return steps.spread ? (step % 2 == 0 ? step : step + steps.frames) / 2 : step;
}

// The word that the pieces of code read. One thread at a time.
class Round {
public:
	static constexpr uint32_t kSpread = 1u << 31u; // beside the number
	static constexpr uint32_t kOwn    = 0;         // the title's own steps, order and places, whatever they are

	Round() = default;
	// `places`: an upscaler gets Halton's.
	Round(uint32_t* word, uint32_t own, bool places): word_(word), own_(own), places_(places) {}

	[[nodiscard]] uint32_t Own() const { return word_ != nullptr ? own_ : 0; }
	// What there is to say, or "". (Never no steps: the title divides by them.)
	std::string Set(Steps to, const std::string& why) {
		if (word_ == nullptr || Value(to) == now_ || to.frames == 0 || to.frames >= kSpread) return {};
		if (__atomic_load_n(word_, __ATOMIC_RELAXED) != now_) {
			word_ = nullptr;
			return "somebody else has changed the steps: they stay as they are";
		}
		now_ = Value(to);
		__atomic_store_n(word_, now_, __ATOMIC_RELEASE);
		if (now_ == kOwn) return "the game's own steps, " + why;
		return std::to_string(to.frames) + " steps in Kyty's order" + (places_ ? " at Halton's places, " : ", ") + why;
	}
	static constexpr uint32_t Value(Steps steps) { return steps.spread ? steps.frames | kSpread : kOwn; }

private:
	uint32_t* word_   = nullptr; // null: not Kyty's to change
	uint32_t  own_    = 0;
	uint32_t  now_    = kOwn;
	bool      places_ = false;
};

// What is decided before.
struct Start {
	bool wanted     = true;  // the switch
	bool pssr_route = false; // an upscaler works on the packets of the title's PSSR
	bool pro_mode   = false;
};
enum class Outcome {
	Nothing, // the profile has no such entry
	Written,
	Own,    // the title's code stays as it is: `line` says why
	Failed, // written, and the instruction cache not flushed
};
struct Result {
	Outcome     outcome = Outcome::Nothing;
	std::string line;
	Round       round; // (Written)
};

Result Apply(const std::optional<Order>&, const Start&, const LoadedCode&);

// For the title of this process, before its code runs. `pssr_route`: that way is open. False: the title must not run (Failed).
bool Setup(Program* program, bool pssr_route);
// Round's two. Any thread, also before Setup and without one: there is no round to change then.
uint32_t OwnRound();
void     SetRound(Steps, const std::string& why);

} // namespace Loader::TaaJitterOrder
