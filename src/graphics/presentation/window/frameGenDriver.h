// One generator as the presenter drives it, whichever it is: how it is given the game's frames and gives its pictures, at both cadences (frameGenFixed.h,
// frameGenDynamic.h). A generator of picture/framegen/ is fitted to it by a file of its own here: frameGenFsr3.cpp, frameGenMako.cpp, frameGenLsfg.cpp.
#pragma once
#include "common/assert.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/framegen/errands.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/unusableFrames.h"
#include "graphics/presentation/window/presenterFrames.h"

#include <array>
#include <cstdint>
#include <memory>

namespace Libs::Graphics {
struct SubmitInfo;
} // namespace Libs::Graphics

namespace Libs::Graphics::FrameGen {

// A generator reads frames through a sampler, and a blank one shows nothing of the game.
[[nodiscard]] inline bool CanBeInput(const Presenter::Frame& f) {
	return !f.blank && static_cast<bool>(f.image.usage & vk::ImageUsageFlagBits::eSampled);
}
[[nodiscard]] inline bool CanBeOutput(const Presenter::Frame& f) {
	return static_cast<bool>(f.image.usage & vk::ImageUsageFlagBits::eStorage);
}
[[nodiscard]] inline vk::Extent2D ExtentOf(const Presenter::Frame& f) {
	return {f.image.extent.width, f.image.extent.height};
}
// A frame of the pool for a generated picture to go with `real`: its size, format and encoding.
Presenter::Frame& NewGenerated(GraphicContext& graphics, FramePool& frames, const Presenter::Frame& real);
Presenter::Frame& NewGenerated(GraphicContext& graphics, FramePool& frames, const Presenter::Frame& real, vk::Extent2D extent);

// Made for one grant of the stage's, and freed before the next. Present thread only, with the presenter's lock.
class Driver {
public:
	using Frame = Presenter::Frame;
	explicit Driver(CommandScheduler& scheduler): scheduler_(scheduler) {}
	virtual ~Driver() = default;
	KYTY_CLASS_NO_COPY(Driver);

	[[nodiscard]] virtual bool Failed() const { return false; } // it has ended by itself, and makes no picture any more
	[[nodiscard]] virtual Picture::FrameGen::Ended HowEnded() const { return Picture::FrameGen::Ended::ForGood; } // ... and what that says about another one
	[[nodiscard]] virtual bool Ready() const { return true; }   // false: it is not there yet, or has failed; it is given no frame then
	[[nodiscard]] virtual bool CanDynamic() const { return true; }
	// It records what a compute queue does not run (a blit). The same answer as long as it lives.
	[[nodiscard]] virtual bool NeedsGraphicsQueue() const { return true; }
	// The next frame begins a new history.
	virtual void Reset() = 0;
	// Every flip and vblank: guides whose copies the GPU has finished go back.
	virtual void Retire() {}

	// ---- 2x ----
	struct Between {
		Frame* picture = nullptr; // between `real` and the frame before it, submitted (its present_tick); null: none
		bool   given   = false;   // `real` was given to the generator all the same: a flip that waits for its picture waits for this one too
		bool   behind  = false;   // it was not: the generator is still busy with the last one, and nobody waits for it
	};
	virtual Between Generate(Frame& real) = 0;

	// ---- Dynamic ----
	// A real frame's guides, as it arrives. False: it has none.
	virtual bool TakeGuides(Picture::FrameGen::GuideFrame* out, uint64_t boundary) = 0;
	// Makes (a, b) the pair that pictures are made between. `guides` are b's: they are read, or go back. `follows`: a was the last pair's second one.
	virtual bool Give(vk::CommandBuffer command, Frame& a, Frame& b, const Picture::FrameGen::GuideFrame& guides, bool follows) = 0;
	// The picture at `phase` between them into `generated`, which is in use (Use) and in the layout for it. False: not one to show.
	virtual bool GenerateAt(vk::CommandBuffer command, Frame& b, Frame& generated, float phase) = 0;
	// For BeginCommand, where the graphics queue records it: Named only of a generator whose own images and buffers no other queue touches.
	[[nodiscard]] virtual CommandScheduler::Behind Behind() const { return CommandScheduler::Behind::All; }
	// The submission of such a command buffer, whatever was recorded.
	void Submitted(uint64_t tick) {
		for (; used_n_ != 0; used_n_--) used_[used_n_ - 1]->present_tick = tick;
		Sent(tick);
	}
	// Before anything is recorded with a frame: the commands wait for what touched it last, and are the last from now on.
	void Use(Frame& f) {
		scheduler_.Needs(f.present_tick);
		for (size_t i = 0; i < used_n_; i++) {
			if (used_[i] == &f) return;
		}
		EXIT_IF(used_n_ == used_.size());
		used_[used_n_++] = &f;
	}

	// Pairs that no vblank shows the time between are given to it all the same.
	[[nodiscard]] virtual bool WantsEveryPair() const { return false; }
	// What the submission with the last pair signals.
	virtual void AddTo(SubmitInfo* /*submit*/) {}

	// ---- A generator in a program of its own whose end only the CPU knows ----
	// Nothing of such a picture is submitted before the program has made it: a present behind that would wait inside the driver, with the queue's lock. The picture has a number
	// in its frame until it is there (Frame::coming), and is put in by Bring. There is at most one.
	[[nodiscard]] virtual bool PicturesCome() const { return false; }
	// At the dynamic cadence, in place of GenerateAt: after the pair's submission, and with no command buffer open.
	virtual bool Ask(Frame& /*generated*/, float /*phase*/) { return false; }
	// Puts the picture in if it is there; `wait`: waits for it. With no command buffer open. True: it is still being made. False: it is in, or there will be none, because the
	// program has ended: the frame keeps its number then.
	virtual bool Bring(bool /*wait*/) { return false; }
	// `generated` goes back to the pool: nothing is put into it.
	virtual void Forget(Frame& /*generated*/) {}
	// The GPU is through with that picture, or it was forgotten and the program is.
	[[nodiscard]] virtual bool IsMade(uint64_t /*number*/) { return true; }
	// The vblanks between the pair's two frames are over.
	virtual void EndPair() {}

protected:
	virtual void Sent(uint64_t tick) = 0; // Submitted, for the generator

private:
	CommandScheduler&     scheduler_;
	std::array<Frame*, 3> used_ {}; // since the last submission: a pair and the picture between them
	size_t                used_n_ = 0;
};

struct DriverParts {
	GraphicContext&             graphics;
	CommandScheduler&           scheduler;
	FramePool&                  frames;
	Picture::FrameGen::Errands& errands; // the grant's
};
std::unique_ptr<Driver> MakeFsr3Driver(const DriverParts& parts); // null in a build without the upscaler
std::unique_ptr<Driver> MakeMakoDriver(const DriverParts& parts);
std::unique_ptr<Driver> MakeLsfgDriver(const DriverParts& parts);
std::unique_ptr<Driver> MakeXefgDriver(const DriverParts& parts);
std::unique_ptr<Driver> MakeHelixDriver(const DriverParts& parts);

} // namespace Libs::Graphics::FrameGen
