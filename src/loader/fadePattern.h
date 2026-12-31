#pragma once

// The pattern of see-through objects that fade between two detail levels, moved with the frame while one of Kyty's upscalers makes the picture
// (KYTY_FADE_PATTERN_ORDER=0: it stays in its place, as the title has it; also in play, by common/liveFlags.h, unless the title was started with 0).
//
// Such an object is drawn twice, each time with some pixels of every block of 2x2: a quarter, a half or three quarters of them, and the other draw has the rest.
// Which ones is a table of the title's by the level of the fade, a word a level with four bits a pixel. A title that never changes it draws the same pixels for as
// long as the object stands there, and an upscaler, which puts the frames together, keeps that as a mesh. Moved from frame to frame, each pixel gets its share.
//
// The order (Shift below) moves the whole block, so what the two draws have stays each other's rest. A move by a row changes the sides of the half level: every
// second frame, but for a change of step every 8 and every 32 frames. Half-width passes draw every second pixel, and the others in the next frame: with a change in
// every frame a pixel would always meet the same half of those. And without the steps a pattern of 4 or 8 frames locks to a round of 32 jitters: a jitter's place
// would always meet the same pixels, which leaves as much of the pattern as if it stood still. Over 128 frames each level has each pixel equally often, in even and
// odd frames alike, and over four rounds of 32 at each place of the round. With an odd round, the places and the 128 frames meet in every way.
//
// No frame gets two patterns. The title keeps a record of each of the two frames it works at, writes it once a frame, and picks it by the thread that asks. Where it
// writes one, generated code chooses the table for that frame, the switch between title and upscaler included; where the title takes the address of its table,
// generated code gives the one of the record that the title itself would pick there. The title's own table is never written.
//
// A frame is known by its number, which the title puts into the record, and by the record. When it writes the record again in the same frame, that is no new frame, and
// it keeps its table. The number alone does not tell: it can stand still over frames (01.003.001 has a way there without a new number, when its TAA has no jitter),
// but the two records take turns.
//
// The generated code and what it works with lie in the room behind the title's code (codeRoom.h). The title's code is changed before it runs and not again. Where it is,
// and the bytes there, is in the title's profile (`taa.fade_pattern`, beta/title-profiles). When one byte differs nothing is changed, and a line says why.

#include "graphics/picture/facts/titleProfile.h"
#include "loader/bytePatch.h"

#include <bit>
#include <cstdint>
#include <optional>
#include <string>

namespace Loader {
struct Program;
}

namespace Loader::FadePattern {

using Pattern = Picture::Facts::FadePattern;

inline constexpr uint32_t kFrames = 128; // then the order begins again
inline constexpr uint32_t kShifts = 4;

// How the block is moved in a frame: bit 0 by a column, bit 1 by a row. Pixel i (x + 2y) is drawn when the title's table has i ^ Shift.
constexpr uint32_t Shift(uint32_t frame) {
	const auto odd = [frame](uint32_t bits) { return static_cast<uint32_t>(std::popcount(frame % kFrames & bits)) & 1u; };
	return odd(0b0101010) * 2u ^ odd(0b1001101) * 3u;
}
// A word of the table, moved.
constexpr uint16_t Moved(uint16_t word, uint32_t shift) {
	uint32_t out = 0;
	for (uint32_t i = 0; i < 4; i++) out |= (word >> 4 * (i ^ shift) & 0xfu) << 4 * i;
	return static_cast<uint16_t>(out);
}

// What the generated code works with.
struct Work {
	uint64_t frame[2];  // for each record: the address of the table for its frame
	uint64_t record[2]; // the addresses of the records
	uint64_t last;      // the record written last
	uint64_t now;       // the address of its frame's table
	uint32_t number;    // its frame's number
	uint32_t frames;    // that the title has written a record for
	uint32_t moves;     // 0: the next frame gets the title's own table
	alignas(64) uint16_t table[kShifts][Pattern::kLevels];
	alignas(64) uint8_t shift[kFrames];
};

// Who makes the picture. One thread at a time.
class Follower {
public:
	Follower() = default;
	explicit Follower(Work* work): work_(work) {}

	// `upscaler`: one of Kyty's makes the picture, or is about to, and the pattern shall move for it. It counts from the next frame that the title begins. What there is to say, or "".
	std::string Follow(bool upscaler) {
		if (work_ == nullptr || upscaler == moves_) return {};
		moves_ = upscaler;
		__atomic_store_n(&work_->moves, upscaler ? 1u : 0u, __ATOMIC_RELAXED);
		const std::string from = " from the title's frame " + std::to_string(__atomic_load_n(&work_->frames, __ATOMIC_RELAXED) + 1);
		return upscaler ? "the pattern moves" + from + ", for Kyty's upscaler" : "the pattern stays in its place" + from;
	}

private:
	Work* work_  = nullptr;
	bool  moves_ = false;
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
// `wanted`: the switch.
Result Apply(const std::optional<Pattern>& pattern, bool wanted, const LoadedCode& code);

// For the title of this process, before its code runs. False: the title must not run (Failed).
// Unlike the jitters' order this one goes by who makes the picture alone, not by the way to the upscaler: with an upscaler on the packets of the title's PSSR, and on a PS5 Pro, the title
// draws these objects by the same table and records, always in the same pixels.
bool Setup(Program* program);
// Who makes the picture now (Follower::Follow). Any thread, also before Setup and without one: nothing happens then. Does next to nothing without a change.
void Follow(bool upscaler);

} // namespace Loader::FadePattern
