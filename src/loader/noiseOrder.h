#pragma once

// The order in which a title's noise changes with the frame, while one of Kyty's upscalers makes the picture
// (KYTY_NOISE_ORDER=0: it stays the title's; also in play, by common/liveFlags.h, unless the title was started with 0).
//
// A title takes few samples a pixel for soft shadows and the like, and scatters them by a noise that it moves with a number of the frame. With the numbers one after
// the other the noise is the same picture, a little further in each frame: stripes that creep. An upscaler follows what moves, so some keep them as a detail of the
// ground. Numbers that jump have no such motion. A longer round alone creeps the same.
//
// The title writes the number into a record of the frame, once a frame, and all that goes by it reads it there: shaders' constants, numbers of single passes, the turns
// of masks. Generated code changes it before it is written, so all of them have the same one. Kyty counts the frames itself, since the title's number may begin
// again after eight; its last three bits stay the title's. Masks take the last two bits of the number, and passes of half the width the last one, which says the half
// that they draw: those go on as they do in the title. No number is above 31, the most that a title has itself (the round of its PSSR).
//
// The code and what it works with lie in the room behind the title's code (codeRoom.h). Where the title's is, and the bytes there, is
// in its profile (`taa.noise_step`, beta/title-profiles). When one byte differs nothing is changed, and a line says why.

#include "graphics/picture/facts/titleProfile.h"
#include "loader/bytePatch.h"

#include <cstdint>
#include <optional>
#include <string>

namespace Loader {
struct Program;
}

namespace Loader::NoiseOrder {

enum Order : uint32_t {
	kOwn,   // the title's
	kFives, // 32 numbers, each five after the last
	kOrders,
};
inline constexpr uint32_t kFrames = 32;

// The number for a frame.
constexpr uint8_t Number(uint32_t order, uint32_t frame) {
	// Eight that jump (0, 4, 2, 6, 1, 5, 3, 7) left as few stripes, but draw the same half four frames running; 32 in a row creep as the title's own do. Five is 1 modulo 4,
	// so the last two bits are the frame's.
	const uint32_t i = frame % kFrames;
	return static_cast<uint8_t>(order == kFives ? i * 5 % kFrames : i);
}

// What the generated code works with.
struct Work {
	uint32_t order;  // one of Order
	uint32_t frames; // counted; the last three bits are the title's number's
	alignas(64) uint8_t number[kOrders][kFrames];
};

// Which order. One thread at a time.
class Follower {
public:
	Follower() = default;
	explicit Follower(Work* work): work_(work) {}

	// `upscaler`: one of Kyty's makes the picture, or is about to. It counts from the next frame that the title begins. What there is to say, or "".
	std::string Follow(bool upscaler, bool wanted) {
		const uint32_t order = upscaler && wanted ? kFives : kOwn;
		if (work_ == nullptr || order == order_) return {};
		order_ = order;
		__atomic_store_n(&work_->order, order, __ATOMIC_RELAXED);
		return std::string("the numbers of the noise: ") + (order == kFives ? "32, in steps of five" : "the game's own") + ", from the title's frame " + std::to_string(__atomic_load_n(&work_->frames, __ATOMIC_RELAXED) + 1);
	}

private:
	Work*    work_  = nullptr;
	uint32_t order_ = kOwn;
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
	Follower    follower; // (Written)
};
// `wanted`: the switch is set.
Result Apply(const std::optional<Picture::Facts::NoiseStep>& step, bool wanted, const LoadedCode& code);

// For the title of this process, before its code runs. False: the title must not run (Failed).
bool Setup(Program* program);
// Who makes the picture now. Any thread, also before Setup and without one: nothing happens then. Reads the switch, which can change in play (common/liveFlags.h).
void Follow(bool upscaler);

} // namespace Loader::NoiseOrder
