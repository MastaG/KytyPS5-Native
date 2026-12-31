// The HUD elements that go with the scene (step.h), as numbers: the shaders' constants, which two frames are held against each
// other, what is counted. No Vulkan.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/hud/memoryNeed.h"

#include <array>
#include <cstdint>
#include <string>

namespace Picture::FrameGen::Hud {

// What the player's switches ask for.
enum class Wish : uint8_t {
	Off,
	On,     // KYTY_FRAMEGEN_HUD_MOVES: each pass goes over the whole picture
	OnSkip, // ... and KYTY_FRAMEGEN_HUD_SKIP: each only where there is something for it. The pictures are the same to the bit
};
constexpr Wish WishFor(bool moves, bool skip) { return !moves ? Wish::Off : skip ? Wish::OnSkip : Wish::On; }

// How a generator tells HUD from scene, and how much of the real frame a pixel gets.
struct Limits {
	enum class Weigh : uint32_t { Mako, Fsr3Srgb, Fsr3Pq, Fsr3Linear };
	Weigh weigh = Weigh::Mako;
	float lo = 0, hi = 0; // of the difference between the two pictures, as they are encoded; hi: Mako's alone
	float peak = 1;       // Fsr3's MaxLuminance
};
// The difference that counts for an element: more than 2.5 steps of the format.
constexpr float StrongOf(bool ten_bit) { return 2.5f / (ten_bit ? 1023.0f : 255.0f); }

struct Motion { // the title's motion vectors as the guide buffer has them: two 16-bit floats a pixel
	uint64_t offset = 0; // bytes
	uint32_t pitch  = 0; // pixels
	Size     size {};
	float    scale[2] {}; // previous position = current + vector * scale, in pixels of that plane
};

struct Constants { // hudMoves.glsl
	int32_t  size[2] {}, grid[2] {}, motion_size[2] {};
	float    motion_way[2] {};
	uint32_t motion = 0, motion_row = 0;
	uint32_t cell = 0, turn = 0, step = 0;
	float    lo = 0, hi = 0;
	uint32_t weigh = 0;
	float    peak = 1, strong = 0, t = 0;
};
static_assert(sizeof(Constants) == 76);
Constants ConstantsFor(Size picture, bool ten_bit, const Limits& limits, const Motion& motion);

// Which half of the buffer is a frame's, and whether the elements in the other half are those of the frame just before it. A frame that is not looked at breaks
// the row: two frames apart an element has gone twice the way.
class Pair {
public:
	struct Turn {
		uint32_t turn    = 0;
		bool     follows = false;
	};
	Turn Looked(bool follows) { // `follows`: the generator makes pictures between the frame before and this one
		m_turn ^= 1u;
		m_moves  = follows && m_looked;
		m_looked = true;
		return {m_turn, m_moves};
	}
	void     Broken() { m_looked = m_moves = false; } // this frame was not looked at, or nothing of what was is there any more
	bool     Moves() const { return m_moves; }        // the last frame is one with the frame before it: its elements can be put where they are between the two
	uint32_t Now() const { return m_turn; }

private:
	uint32_t m_turn  = 0;
	bool     m_looked = false, m_moves = false;
};

// Elements since the start, by what became of them, and the rest of what the shaders count, in their order.
struct Counts {
	uint32_t still = 0, moved = 0, unlike = 0, alike = 0, edge = 0, large = 0, veil = 0, many = 0;
	uint32_t pairs = 0, left = 0, stray = 0, unused[5] {};
};
static_assert(sizeof(Counts) == kCountBytes);
std::string Text(const Counts& now, const Counts& before); // what came since, for the log

} // namespace Picture::FrameGen::Hud
