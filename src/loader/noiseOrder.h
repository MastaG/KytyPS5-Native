#pragma once

// The order in which a title's noise changes with the frame, while one of Kyty's upscalers makes the picture: kFives32,
// or another by KYTY_NOISE_ORDER=1..5 (also in play, by common/liveFlags.h). KYTY_NOISE_ORDER=0: the title's own, and its code stays as it is.
//
// A title takes few samples a pixel for soft shadows and the like, and scatters them by a noise that it moves with a number of the frame. With the numbers one after
// the other the noise is the same picture, a little further in each frame: stripes that creep. An upscaler follows what moves, so some keep them as a detail of the
// ground. Numbers that jump have no such motion. A longer round alone creeps the same.
//
// The title writes the number into a record of the frame, once a frame, and all that goes by it reads it there: shaders' constants, numbers of single passes, the turns
// of masks. Generated code changes it before it is written, so all of them have the same one. Kyty counts the frames itself, since the title's number may begin
// again after eight; its last three bits stay the title's. Masks take the last two bits of the number, and passes of half the width the last one, which says the half
// that they draw: those go on as they do in the title with every order but kEight, which draws the same half four frames running. No number is above 31, the most that a title has itself (the round of its PSSR).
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
	kEight, // eight numbers, each time far from the last
	kLong,  // 32, one after the other
	kJump,  // 32, that jump
	kFives8,  // eight, each five after the last, from the start again behind the end
	kFives32, // 32, the same
	kOrders,
};
inline constexpr uint32_t kFrames = 32;

// The number for a frame.
constexpr uint8_t Number(uint32_t order, uint32_t frame) {
	// Found by a search over the title's noise: after 2, 3, 4, 8 and 16 frames about as even as the title's own order (0.29, 0.19, 0.14, 0.09, 0.05 left; its own 0.25, 0.17,
	// 0.16, 0.09, 0.09), and a frame matches the one before, moved by up to 8 pixels, by 0.11 of what it can (its own 0.86). Each number is its place's, modulo 4.
	constexpr uint8_t kJumps[kFrames] = {8, 29, 18, 11, 20, 17, 26, 23, 4, 25, 6, 3, 12, 9, 10, 31, 24, 5, 2, 19, 16, 13, 30, 27, 0, 21, 14, 7, 28, 1, 22, 15};
	constexpr uint8_t kEights[8]      = {0, 4, 2, 6, 1, 5, 3, 7};
	const uint32_t    i               = frame % kFrames;
	if (order == kEight) return kEights[i % 8];
	if (order == kFives8) return static_cast<uint8_t>(i * 5 % 8);
	if (order == kFives32) return static_cast<uint8_t>(i * 5 % 32);
	return order == kJump ? kJumps[i] : static_cast<uint8_t>(i);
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
	std::string Follow(bool upscaler, uint32_t wanted) {
		const uint32_t order = upscaler && wanted < kOrders ? wanted : kOwn;
		if (work_ == nullptr || order == order_) return {};
		order_ = order;
		__atomic_store_n(&work_->order, order, __ATOMIC_RELAXED);
		constexpr const char* kSays[kOrders] = {"the game's own", "eight that jump", "32 in a row", "32 that jump", "eight, in steps of five", "32, in steps of five"};
		return std::string("the numbers of the noise: ") + kSays[order] + ", from the title's frame " + std::to_string(__atomic_load_n(&work_->frames, __ATOMIC_RELAXED) + 1);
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
