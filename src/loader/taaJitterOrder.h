#pragma once

// Another order of a title's jitters while one of Kyty's upscalers works at its TAA (KYTY_TAA_JITTER_ORDER, on; 0 leaves the title's code as it is).
//
// A title moves its picture by a part of a pixel in every frame, in a round of so many places. Where the round has an even number of frames, a place comes
// in every second frame only, or in the others only. A title that draws an effect in every second pixel, and in the next frame in the others, then has the same
// half of them at a place each time, and an upscaler keeps the difference between the halves as a pattern. With an odd round each place gets both.
//
// What to write is in the title's profile (`taa.jitter_order`, beta/title-profiles): one change of its code, with the round's length as a number in it, and two
// lengths, for Kyty's upscalers and for the title's own. The change is made before the title runs, with the title's own length. From then on that number alone
// follows who makes the picture (picture/run/notices.cpp says so, twice a second), so another upscaler or an automatic start needs no new start of the title.
//
// The number is changed while the title may be running over it. It is four aligned bytes, written with one store: a thread that runs the code takes the old
// length or the new one, whole (AMD64 Architecture Programmer's Manual, volume 2, 7.6.1: a single store within an aligned quadword needs no synchronisation with
// the processors that run the code). A program's code stays writable in Kyty (Memory::SetProgramMemoryProtection), so no page's rights are changed for it.
//
// A profile without the entry, or no profile: nothing happens and nothing is said. Else a line says what came of it, and one more what each change was. PSSR on a
// base console has an order of its own (pssrUnlock.h), and on a PS5 Pro the round has other lengths: neither is touched.

#include "graphics/picture/facts/titleProfile.h"
#include "loader/bytePatch.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>

namespace Loader {
struct Program;
}

namespace Loader::TaaJitterOrder {

using Order = Picture::Facts::JitterOrder;

// The number in the title's code. One thread at a time.
class Round {
public:
	Round() = default;
	Round(uint8_t* number, uint32_t upscaler, uint32_t own): number_(reinterpret_cast<uint32_t*>(number)), upscaler_(upscaler), own_(own), now_(own) {}

	// `upscaler`: one of Kyty's makes the picture, or is about to. What there is to say, or "".
	std::string Follow(bool upscaler) {
		const uint32_t to = upscaler ? upscaler_ : own_;
		if (number_ == nullptr || to == now_) return {};
		if (__atomic_load_n(number_, __ATOMIC_RELAXED) != now_) {
			number_ = nullptr;
			return "somebody else has changed the round's length: it stays as it is";
		}
		__atomic_store_n(number_, to, __ATOMIC_RELEASE);
		now_ = to;
		return "a round of " + std::to_string(to) + (upscaler ? " frames, for Kyty's upscaler" : " frames, for the game's own TAA");
	}

private:
	uint32_t* number_   = nullptr; // null: not Kyty's to change
	uint32_t  upscaler_ = 0, own_ = 0, now_ = 0;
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

inline Result Apply(const std::optional<Order>& order, const Start& start, const LoadedCode& code) {
	if (!order) return {};
	const auto own = [](const std::string& why) { return Result {Outcome::Own, "the game's own order stays: " + why, {}}; };
	if (!start.wanted) return own("KYTY_TAA_JITTER_ORDER=0");
	if (start.pssr_route) return own("the upscaler gets the game's PSSR inputs, not those of its TAA");
	if (start.pro_mode) return own("on a PS5 Pro its rounds have other lengths");
	auto patch = order->code;
	std::memcpy(patch.to + order->number_at, &order->own, sizeof(order->own));
	char at[16];
	std::snprintf(at, sizeof(at), "0x%x", patch.rva);
	switch (Look(code, patch)) {
		case PatchPlace::Fits: break;
		case PatchPlace::Written:
		case PatchPlace::Changed: return own(std::string("another patch changed the code at ") + at);
		case PatchPlace::OtherCode: return own(std::string("its code is another one at ") + at);
	}
	uint8_t* const number = code.text + patch.rva + order->number_at;
	if (reinterpret_cast<uintptr_t>(number) % sizeof(uint32_t) != 0) return own(std::string("the number is not aligned at ") + at);
	if (!Write(code, patch)) return {Outcome::Failed, "the instruction cache could not be flushed", {}};
	return {Outcome::Written,
	        "a round of " + std::to_string(order->own) + " frames, the game's own, and of " + std::to_string(order->upscaler) +
	            " while one of Kyty's upscalers runs (KYTY_TAA_JITTER_ORDER=0: the game's code as it is)",
	        Round(number, order->upscaler, order->own)};
}

// For the title of this process, before its code runs. `pssr_route`: that way is open. False: the title must not run (Failed).
bool Setup(Program* program, bool pssr_route);
// Who makes the picture now (Round::Follow). Any thread, also before Setup and without one: nothing happens then. Does next to nothing without a change.
void Follow(bool upscaler);

} // namespace Loader::TaaJitterOrder
