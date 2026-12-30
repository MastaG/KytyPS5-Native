// What the two cadences of frame generation (frameGenFixed.h, frameGenDynamic.h) share: the presenter as they see it, the generators, what is
// counted and logged.
#pragma once
#include "graphics/picture/framegen/paceLog.h"
#include "graphics/picture/framegen/pairs.h"
#include "graphics/picture/framegen/realFramePace.h"
#include "graphics/picture/framegen/shownCounts.h"
#include "graphics/presentation/window/frameGen.h"
#include "graphics/presentation/window/presenterFrames.h"

#include <cstdint>
#include <functional>

namespace Libs::Graphics {

// What frame generation uses of the presenter, whose lock (present_mutex) is held at every call.
struct FrameGenHost {
	GraphicContext&                        graphics;
	CommandScheduler&                      scheduler;
	FramePool&                             frames;
	Presenter::Layer&                      main;       // the main bus's picture; its frame belongs to the layer
	std::function<void()>                  present;    // the layers go to the display
	std::function<void(Presenter::Frame&)> draw_ahead; // draws the swapchain image of a frame that is shown next
	Picture::FrameGen::PaceSettings        pace;
	enum class Room : uint8_t {
		There, // for generated pictures beside the game's frames
		None,  // the display takes too few
		Full,  // the game's own frames fill it (GameHold)
	};
	std::function<void(Room)>              room;
	std::function<void(double)>            hold; // each of the game's frames is to stand so long at least, in seconds; 0: as short as it likes
	std::function<double()>                vblank = [] { return 0.0; }; // between two of the title's vblanks as it has them now, in seconds; 0: not known
	std::function<double()>                work; // how long the GPU was at the game's work for its last flip, in seconds; 0: not known
	std::function<bool()>                  menu; // Kyty's menu is open: the game may be paused, and is quicker then than in play
	std::function<void(double)>            finished = [](double) {}; // the generated picture put up last was done on the GPU, at this time (MonoSec)
};

struct FrameGenCommon {
	explicit FrameGenCommon(FrameGenHost presenter);

	FrameGenHost                   host;
	FrameGen::Generators           generators;
	Picture::FrameGen::ShownCounts counts;
	Picture::FrameGen::PaceLog&    log;

	void PutUp(Presenter::Frame& frame); // on the main layer, whose frame goes back to the pool, and to the display. Not one that is StillComing
	void Release(Presenter::Frame* frame); // to the pool, once the GPU is done with it, also a generated one that is not there yet

	// Pictures that come later (FrameGen::Driver::PicturesCome).
	bool Bring(bool wait = false); // true: one is still being made
	bool StillComing(const Presenter::Frame& frame) { // it cannot be put up yet, or never: its generator has ended
		if (frame.coming != 0) (void)Bring();
		return frame.coming != 0;
	}
	void TooLate(Presenter::Frame* frame); // Release, for one whose turn is over; when it was StillComing the player may have to know
	void TellTooSlow();                    // the generator needs longer for a picture than there is time: told when none is shown for a while (Stage::Unusable)
	bool DrawAhead(Presenter::Frame& frame); // host.draw_ahead; false: not yet, it has still to come
	// A generated picture, to be asked for after its frame has gone.
	struct Made {
		uint64_t tick = 0, coming = 0;
	};
	[[nodiscard]] static Made Of(const Presenter::Frame& generated) { return {generated.present_tick, generated.coming}; }
	[[nodiscard]] bool        IsDone(const Made& made);
	void CountShown(bool generated); // and the line of every 5 seconds
};

namespace FrameGen {

[[nodiscard]] inline Picture::FrameGen::Look LookOf(const Presenter::Frame& f) {
	return {{f.image.extent.width, f.image.extent.height}, static_cast<uint32_t>(f.image.format), f.source_flags};
}

} // namespace FrameGen
} // namespace Libs::Graphics
