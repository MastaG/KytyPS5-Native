// Frames of the game's that a generator can make nothing from, though it works itself. They are no failure of its: it keeps all it has, and tells the stage of
// every one (Stage::Unusable), which alone decides by the pictures that come whether that is worth a word to the player.
#pragma once

namespace Picture::FrameGen {

using TellUnusable = void (*)(const char* why);

// The player's words.
inline constexpr const char* kFormatNotTaken  = "it can't use this game's picture format";
inline constexpr const char* kGuidesNotUsable = "this game's depth and motion can't be used";
inline constexpr const char* kTooSlow         = "it can't keep up"; // its pictures come too late to be shown

// Guides that cannot be used are usual at a loading screen: told only from so many in a row on.
class UnusableGuides {
public:
	template <typename Tell>
	void Another(const Tell& tell) { // a TellUnusable, or what calls the stage
		if (m_in_a_row < kPatience) m_in_a_row++;
		if (m_in_a_row == kPatience) tell(kGuidesNotUsable);
	}
	void Over() { m_in_a_row = 0; }

	static constexpr int kPatience = 120;

private:
	int m_in_a_row = 0;
};

} // namespace Picture::FrameGen
