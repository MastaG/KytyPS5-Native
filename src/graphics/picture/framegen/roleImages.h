// The images frame generation reads, and who has which: the guide buffer with its sets of planes (depth and motion of a frame) and its pictures
// without HUD (guideLayout.h says where they lie).
//
// A set goes round like this: RECORD reserves one and writes the copies into the frame's commands; MARK reports that the GPU has made them;
// PRESENT takes the set of the frame it shows and gives it back when the generator has read it.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/guideLayout.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/lateBuffer.h"

namespace Picture::FrameGen {

// A game may be two frames ahead of the flip that shows one, further with an upscaler behind it, and with a changing frame rate a set is held
// from its flip until the generator has read it. With 4 every other frame took the set of one that was still to be shown.
inline constexpr int kSets = Gpu::kGuideSets;

// While a TAA is calibrated: the luminance of its colour input and of its output, in planes 2 and 3 of the frame's set.
struct LuminancePlanes {
	uint64_t in_off = 0, out_off = 0;
	uint32_t in_w = 0, in_h = 0, out_w = 0, out_h = 0;
	bool     valid = false;
};

class GuideSets {
public:
	enum class State : uint8_t { Free, Queued, Complete, Held };
	struct Set {
		State           state = State::Free;
		GuideFrame      frame {};
		LuminancePlanes luminance {};
	};

	// RECORD: a set for the copies of frame `seq`; -1: none. When all are busy the oldest complete one is taken from its frame, which is then
	// shown without generated ones. Never the newest: its flip may still be on the way.
	int Reserve(uint64_t seq);
	// RECORD: the copies are in the frame's commands. `frame.set` is the reserved one.
	void Record(const GuideFrame& frame, const LuminancePlanes& luminance);
	// The newest frame that was recorded, 0 before the first: what the game draws after its TAA belongs to this frame. Any thread.
	[[nodiscard]] uint64_t Newest() const { return newest_.load(std::memory_order_acquire); }

	void Complete(int set); // the GPU has made the copies
	void Drop(int set);     // they will not be made, or nobody will show them: the set is free again

	// PRESENT: the set of frame `want`, or with 0 (not known) the newest one; in both cases only one after `after`. Complete sets of older
	// frames are freed, they will never be shown. Give it back with Release. kNoGuides: none, and none is freed (it says nothing about which
	// frame is shown, and the next flip may want one that waits).
	bool Take(uint64_t after, uint64_t want, GuideFrame* out);
	void Release(int set);

	[[nodiscard]] Set         At(int set) const;
	[[nodiscard]] std::string Describe() const; // [state,frame] of each, for the log

private:
	void Move(int set, State from, State to);

	mutable std::mutex     mutex_;
	std::array<Set, kSets> sets_ {};
	uint64_t               recycled_ = 0; // how often a complete set was wanted for another frame
	std::atomic<uint64_t>  newest_ {0};
};

// Which frame's picture without HUD each of the kSets places holds. They are used in turn: a picture is written when the game draws its last
// pass, and is there by the frame's flip.
class HudPictures {
public:
	struct Found {
		int  index = -1;
		Size size {};
	};
	// RECORD
	[[nodiscard]] uint64_t Last() const; // the frame of the last one written, 0 before the first
	[[nodiscard]] bool     Has(uint64_t frame) const { return Last() == frame; } // one a frame is enough
	int                Begin();                   // the next place; nobody finds a picture there before End
	void               End(int index, uint64_t frame, Size size);
	// PRESENT
	[[nodiscard]] std::optional<Found> Of(uint64_t frame) const;

private:
	struct Place {
		uint64_t frame = 0; // 0: none
		Size     size {};
	};
	mutable std::mutex       mutex_;
	std::array<Place, kSets> places_ {};
	unsigned                 next_ = 0;
	uint64_t                 last_ = 0;
};

// The buffer with both. One for the process, made once and for good: no title and no size gets another.
class RoleImages {
public:
	[[nodiscard]] Gpu::LateBuffer::Phase State() const { return buffer_.State(); }
	[[nodiscard]] bool                   Ready() const { return buffer_.Ready(); }
	[[nodiscard]] bool                   HasPictures() const { return Ready() && layout_.hud_bytes != 0; }
	// Starts to make it, on a thread of its own. RECORD; once. `before` runs first there (the control buffer, which allocates too).
	void MakeSoon(const GuideAsk& ask, bool (*before)());

	// The rest is valid once Ready.
	[[nodiscard]] const GuideLayout&      Layout() const { return layout_; }
	[[nodiscard]] const Gpu::OwnedBuffer& Buffer() const { return buffer_.Buffer(); }

	// GuideSets::Take, with the frame's picture without HUD if there is one.
	bool Take(uint64_t after, uint64_t want, GuideFrame* out);

	GuideSets   sets;
	HudPictures pictures;

private:
	GuideLayout     layout_ {}; // written before the making thread starts
	Gpu::LateBuffer buffer_;
};

} // namespace Picture::FrameGen
