// The game's own resolution controller, for a title whose profile says where it is: how the player's level gets into it, and what comes back.
//
// Every frame the controller takes one entry of a table of 16 sizes, for a 4K output: the entry it chooses itself, or the one a word in its
// memory holds it at. Asked for more than its graphics mode allows it takes the best the mode allows, and nothing says which that is but the
// size it then renders at.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/titles/renderSize.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>

namespace Picture::Titles {

class ResolutionTable {
public:
	// In the game's memory.
	struct Place {
		volatile uint32_t*       sizes; // 16 times width, height
		volatile int32_t*        held;  // the entry it is held at; -1: it chooses
		const volatile uint32_t* now;   // the width and height it renders at
		const volatile int32_t*  entry; // the one they came from
	};
	// What the game made of a level its mode does not allow.
	struct Best {
		uint32_t lines  = 0;
		int      entry  = 0;
		int      level  = kNoLevel; // kNoLevel: not a size of the table
		bool     steady = false;    // false: the size kept changing for as long as was waited
	};
	// Told on the game's thread. Answers the level wanted from now on.
	using OnBest = std::function<int(const Best&)>;

	// Once a frame, on the game's thread, before the controller runs. `wanted`: a level, or kNoLevel. `output`: {0, 0} until one has been seen.
	void Frame(const Place& place, int wanted, Size output, const OnBest& on_best);

	// Any thread from here on.
	void               FindBest() { asked_.store(true, std::memory_order_release); } // looks for the mode's best level in the next frames
	[[nodiscard]] bool Finding() const { return looking_.load() || asked_.load(); }
	[[nodiscard]] int  BestLevel() const { return best_.load(std::memory_order_relaxed); } // the last one found, else kNoLevel
	struct Lines {                                                                         // 0: not known
		int now    = 0;
		int lowest = 0, highest = 0; // the game's own choice in the last 900 to 1800 frames
	};
	[[nodiscard]] Lines Seen() const { return {now_.load(), lowest_.load(), highest_.load()}; }

private:
	struct Range {
		uint32_t lowest = 0, highest = 0; // 0: none
	};
	void StartLook(bool at_4k, Size output);
	int  Look(const Place& place, int wanted, const OnBest& on_best);
	void Watch(uint32_t lines, int wanted);
	void NoteClamp(const Place& place, int wanted, const OnBest& on_best);
	void Write(const Place& place, int wanted);
	Best Found(uint32_t lines, int entry, bool steady);

	std::atomic<bool> asked_ {false}, looking_ {false};
	std::atomic<int>  best_ {kNoLevel};
	std::atomic<int>  now_ {0}, lowest_ {0}, highest_ {0};

	// The game's thread alone.
	bool                 told_other_output_ = false;
	int                  look_frames_ = 0, look_same_ = 0; // of the present look
	uint32_t             look_lines_ = 0;
	std::array<Range, 2> own_ {};         // the game's own sizes: the present 900 frames, the 900 before
	int                  own_frames_ = 0; // of the present 900
	int                  clamped_    = 0; // frames in a row below the level it is held at
	int                  last_entry_ = 15; // the level whose size stands in the table's last entry
};

} // namespace Picture::Titles
