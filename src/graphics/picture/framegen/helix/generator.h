// HelixSR's frame generation (its nvngx_dlssg.dll, from the release that HLX FSR 4 and HLX DLSS come from), for titles whose profile gives depth and motion. The
// library makes its picture at half the frame's width and height and enlarges it.
//
// It runs in a program of its own (link.h), so its pictures come later: one is asked for, and copied into a frame once the program has made it. The CPU knows when that is (There).
// Nothing is submitted here that waits on the GPU for the program: a present behind such a submission would depend on a signal that is still to be given, and that is
// not allowed (VUID-vkQueuePresentKHR-pWaitSemaphores-03268): Mesa waits inside the present then, with the queue's lock held.
#pragma once
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/helix/settings.h"
#include "graphics/picture/framegen/hud/rules.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/picture/framegen/unusableFrames.h"

#include <cstdint>
#include <memory>

namespace Picture::FrameGen::Helix {

using Mako::FrameRef;

// PRESENT only. At most one picture is on its way: Copy or Drop comes before the next frame, picture or EndPair.
class Generator {
public:
	virtual ~Generator() = default;

	[[nodiscard]] virtual bool Failed() const = 0; // for good; it logs the cause itself
	[[nodiscard]] virtual Ended HowEnded() const = 0; // it has Failed: Late, if its program gave no answer in time and is to be tried again (Settings::patient)
	[[nodiscard]] virtual bool Ready() const  = 0; // false: it is not there yet, or has failed
	virtual void               Reset()        = 0; // the next frame begins a new history
	virtual void               SetHudMoves(Hud::Wish wish) = 0; // before each real frame

	// A real frame's guides, as it arrives; they are held until the frame is given, or go back by GuideSource::release.
	[[nodiscard]] virtual bool TakeGuides(GuideFrame* out, uint64_t boundary) = 0;
	// Records the copy of the game's next frame, in SHADER_READ_ONLY_OPTIMAL, into the program's images, and adds what the submission signals to `submit`. `guides`, its own, are used up. This can
	// wait on the CPU for the program, where the pair before was not ended in time. False: nothing was recorded, and the next frame begins a history.
	[[nodiscard]] virtual bool Give(vk::CommandBuffer command, const FrameRef& real, const GuideFrame& guides, Libs::Graphics::SubmitInfo* submit) = 0;
	// After that submission: asks for the picture at `t`, 0 the frame before and 1 this one. False: there is none to be had.
	[[nodiscard]] virtual bool Ask(float t) = 0;
	// Whether the program is through with all it was asked for. `wait`: it is on return (a program that hangs is given up after a second). When it has Failed there is no picture.
	[[nodiscard]] virtual bool There(bool wait) = 0;
	// Then: records it into `output`, in GENERAL, and adds what the submission signals.
	virtual void Copy(vk::CommandBuffer command, const FrameRef& output, Libs::Graphics::SubmitInfo* submit) = 0;
	virtual void Drop()                                                                                      = 0; // nobody wants it any more
	// No other picture of this pair will be asked for. The library needs one more in some cases, which nobody sees (moments.h), and the program makes it in the time until the next frame.
	virtual void EndPair() = 0;
	// The tick of every submission with what was recorded here.
	virtual void Submitted(uint64_t tick) = 0;
};

// `works`: once, when the first picture is being made. `unusable`: none can be made from these frames, and why.
[[nodiscard]] std::unique_ptr<Generator> MakeGenerator(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, Errands& errands, const GuideSource& guides,
                                                       void (*works)(), TellUnusable unusable, Settings settings);

} // namespace Picture::FrameGen::Helix
