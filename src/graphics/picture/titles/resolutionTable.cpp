#include "graphics/picture/titles/resolutionTable.h"

#include <algorithm>
#include <utility>

namespace Picture::Titles {

namespace {
constexpr int      kLastEntry   = 15;
constexpr uint32_t kLowestLines = LevelSize(kLastEntry).h; // 1080, the size of the last entry

bool IsRenderHeight(uint32_t lines) { return lines >= 360 && lines <= kFullLines; } // (anything else is memory not written yet)
int  LevelOfLines(uint32_t lines) {
	return lines >= kLowestLines && lines <= kFullLines && (kFullLines - lines) % 72 == 0 ? LevelOfOutput(static_cast<int>(lines)) : kNoLevel;
}
} // namespace

void ResolutionTable::Frame(const Place& place, int wanted, Size output, const OnBest& on_best) {
	const bool at_4k = output == kFullOutput;
	if (wanted > kLevelLowest) wanted = kNoLevel; // (a size between the steps is none that this game was seen to take)
	if (!at_4k) { // the game uses another table then, which nobody has looked up
		if (output != Size {} && wanted >= 0 && !told_other_output_) {
			told_other_output_ = true;
			LogJson("{\"event\":\"drs_level\",\"skipped\":\"output %ux%u: presets are mapped for 3840x2160 output\"}", output.w, output.h);
		}
		wanted = kNoLevel;
	}
	if (output != Size {} && asked_.exchange(false, std::memory_order_acq_rel)) StartLook(at_4k, output); // (not seen yet: asked for until it is)
	if (!at_4k) looking_ = false;
	if (looking_) wanted = Look(place, wanted, on_best);
	Watch(place.now[1], wanted);
	NoteClamp(place, wanted, on_best);
	Write(place, wanted);
}

void ResolutionTable::StartLook(bool at_4k, Size output) {
	if (!at_4k) {
		LogJson("{\"event\":\"render_resolution\",\"probe_skipped\":\"output %ux%u: the table is mapped for 3840x2160 output\"}", output.w, output.h);
		return;
	}
	look_frames_ = look_same_ = 0;
	look_lines_               = 0;
	looking_                  = true;
}

// Holds the game at 4K and waits until its size stands still: the mode's best. The frames meanwhile render at that size.
int ResolutionTable::Look(const Place& place, int wanted, const OnBest& on_best) {
	constexpr int  kSettles = 3, kSame = 3, kGivesUp = 40; // frames: before the size is looked at, it stays the same, at most
	const uint32_t lines = place.now[1];
	look_same_           = ++look_frames_ > kSettles && lines == look_lines_ ? look_same_ + 1 : 0;
	look_lines_          = lines;
	const bool steady    = look_same_ >= kSame;
	if (!steady && look_frames_ < kGivesUp) return 0;
	auto best  = Found(lines, *place.entry, steady);
	best.asked = true;
	wanted     = on_best(best);
	looking_ = false;
	return wanted;
}

ResolutionTable::Best ResolutionTable::Found(uint32_t lines, int entry, bool steady) {
	const Best best {lines, entry, LevelOfLines(lines), steady};
	if (best.level >= 0) best_ = best.level;
	return best;
}

// What the game renders at, for the menu.
void ResolutionTable::Watch(uint32_t lines, int wanted) {
	constexpr int kFrames = 900;
	if (IsRenderHeight(lines)) now_ = static_cast<int>(lines);
	if (wanted >= 0) { // held, or being looked at: nothing of this is its own choice
		own_        = {};
		own_frames_ = 0;
		lowest_ = highest_ = 0;
		return;
	}
	if (!IsRenderHeight(lines)) return;
	auto& [present, before] = own_;
	present.lowest          = present.lowest == 0 ? lines : std::min(present.lowest, lines);
	present.highest         = std::max(present.highest, lines);
	if (++own_frames_ >= kFrames) {
		before      = std::exchange(present, {});
		own_frames_ = 0;
	}
	lowest_  = static_cast<int>(before.lowest == 0 ? present.lowest : present.lowest == 0 ? before.lowest : std::min(present.lowest, before.lowest));
	highest_ = static_cast<int>(std::max(present.highest, before.highest));
}

// Held at an entry and still below it for a while: the player chose a graphics mode whose best is lower.
void ResolutionTable::NoteClamp(const Place& place, int wanted, const OnBest& on_best) {
	constexpr int  kFrames = 30;
	const uint32_t lines   = place.now[1];
	// Fewer lines than the table's are no clamp: memory not written yet, or a table nobody has looked up. A best that is known is not news.
	const bool below = !looking_ && lines >= kLowestLines && lines < LevelSize(wanted).h;
	if (!below || LevelOfOutput(static_cast<int>(lines)) == BestLevel()) {
		clamped_ = 0;
	} else if (++clamped_ == kFrames) {
		(void)on_best(Found(lines, *place.entry, true)); // (what it changes is written from the next frame on)
	}
}

// A level below the table takes the place of its last entry for as long as it is wanted.
void ResolutionTable::Write(const Place& place, int wanted) {
	const int last = std::max(wanted, kLastEntry);
	if (last != last_entry_) {
		const Size size                  = LevelSize(last);
		place.sizes[kLastEntry * 2]     = size.w;
		place.sizes[kLastEntry * 2 + 1] = size.h;
		last_entry_                     = last;
	}
	const int held = wanted < 0 ? -1 : std::min(wanted, kLastEntry);
	if (*place.held == held) return;
	const Size size = LevelSize(wanted);
	LogJson("{\"event\":\"drs_level\",\"was\":%d,\"now\":%d,\"level\":%d,\"size\":[%u,%u]}", *place.held, held, wanted, size.w, size.h);
	*place.held = held;
}

} // namespace Picture::Titles
