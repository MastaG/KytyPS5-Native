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
// A title can have more than one sequence of places in its code. Where its profile knows Halton's among them, an upscaler gets those (`Order::Places`): both FidelityFX and
// NVIDIA's guide for DLSS ask for them, and DLSS was trained with them. That is one byte more, written at the same time. A frame between the two stores has the one with the
// other: a place like any, which the upscaler is told as every frame's is.
//
// Where a title divides its count of frames by the number of steps, in every frame, its code jumps to a piece of Kyty's: that has the division with Kyty's number,
// and the order behind it. (Not where the title works the number out: it does that when it sets its TAA up, before an upscaler runs.) The piece lies in the last line
// of the page behind the title's code, which nothing of the title's uses. The title's code is changed before it runs, and with its own number and order at first. From
// then on one number follows who makes the picture and of what size (picture/run/notices.cpp asks twice a second), so another upscaler, an automatic start, another
// render size or another height of "Upscale to" needs no new start of the title.
//
// The number and the order are one value of four aligned bytes in that piece, written with one store: a thread that runs the code takes the old ones or the new
// ones, whole (AMD64 Architecture Programmer's Manual, volume 2, 7.6.1: a single store within an aligned quadword needs no synchronisation with the processors that
// run the code). A program's code stays writable in Kyty (Memory::SetProgramMemoryProtection), so no page's rights are changed for it.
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

// The value in the piece of code. One thread at a time.
class Round {
public:
	static constexpr uint32_t kSpread = 1u << 31u; // beside the number

	Round() = default;
	// `kind`: which sequence the title takes, null where Kyty does not change that.
	Round(uint8_t* value, uint32_t own, uint8_t* kind = nullptr, uint8_t halton = 0)
	    : value_(reinterpret_cast<uint32_t*>(value)), kind_(kind), own_kind_(kind != nullptr ? *kind : uint8_t {0}), halton_(halton), now_ {.frames = own} {}

	[[nodiscard]] uint32_t Own() const { return value_ != nullptr ? own_ : 0; }
	// What there is to say, or "". (Never no steps: the title divides by them.)
	std::string Set(Steps to, const std::string& why) {
		if (value_ == nullptr || to == now_ || to.frames == 0 || to.frames >= kSpread) return {};
		if (__atomic_load_n(value_, __ATOMIC_RELAXED) != Value(now_) || (kind_ != nullptr && __atomic_load_n(kind_, __ATOMIC_RELAXED) != Kind(now_))) {
			value_ = nullptr;
			return "somebody else has changed the steps: they stay as they are";
		}
		__atomic_store_n(value_, Value(to), __ATOMIC_RELEASE);
		if (kind_ != nullptr) __atomic_store_n(kind_, Kind(to), __ATOMIC_RELEASE);
		now_ = to;
		return std::to_string(to.frames) + " steps in " + (to.spread ? "Kyty's order" : "the game's order") + (to.spread && kind_ != nullptr ? " at Halton's places, " : ", ") + why;
	}
	static constexpr uint32_t Value(Steps steps) { return steps.frames | (steps.spread ? kSpread : 0u); }

private:
	[[nodiscard]] uint8_t Kind(Steps steps) const { return steps.spread ? halton_ : own_kind_; }

	uint32_t* value_    = nullptr; // null: not Kyty's to change
	uint8_t*  kind_     = nullptr;
	uint8_t   own_kind_ = 0, halton_ = 0;
	Steps     now_;
	uint32_t  own_      = now_.frames;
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
