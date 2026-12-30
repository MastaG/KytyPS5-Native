// Frames of the game's that get no picture, though the generator works. They are no failure of its: it tells the stage of every one (Stage::Unusable), which alone
// decides by the pictures that come whether that is worth a word to the player, and whether the generator stays for the frames after them.
#pragma once
#include <cstdint>

namespace Picture::FrameGen {

enum class Unfit : uint8_t {
	Format,  // the generator does not take such pictures: sure from the first one on, until the game shows another kind (Stage::FramesAre)
	Guides,  // their depth and motion cannot be used: a loading screen, or all of the game's
	TooSlow, // the generated pictures come too late to be shown. As fast as the game is now: a menu can be too fast for them and the game itself not
};
[[nodiscard]] constexpr const char* Words(Unfit what) { // the player's
	switch (what) {
		case Unfit::Format: return "it can't use this game's picture format";
		case Unfit::Guides: return "this game's depth and motion can't be used";
		case Unfit::TooSlow: return "it can't keep up";
	}
	return "";
}
using TellUnusable = void (*)(Unfit what);

// What the end of a generator that ended by itself says about another one (Stage::Lost).
enum class Ended : uint8_t {
	ForGood, // nothing speaks for another try
	Late,    // it gave no answer in time: one after a while may
	Refused, // it did not take frames of this size: one for others may
};

// Guides that cannot be used are usual at a loading screen: told only from so many in a row on.
class UnusableGuides {
public:
	template <typename Tell>
	void Another(const Tell& tell) { // a TellUnusable, or what calls the stage
		if (m_in_a_row < kPatience) m_in_a_row++;
		if (m_in_a_row == kPatience) tell(Unfit::Guides);
	}
	void Over() { m_in_a_row = 0; }

	static constexpr int kPatience = 120;

private:
	int m_in_a_row = 0;
};

} // namespace Picture::FrameGen
