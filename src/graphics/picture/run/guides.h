// What frame generation takes from the game's frames: which generator is chosen and what it needs, its stage (framegen/stage.h, which owns when it runs
// and its memory), and the copies of depth and motion that a frame leaves for it.
//
// RECORD has the copies written into its commands, with the frames' lock held (Frames), because GuideCopy has none; the frame worker says when the GPU has
// made them; PRESENT takes and gives back sets, and drives the stage. The stage and the images have locks of their own; there is none here. Any thread that
// changes the stage's state tells the player (Tell).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/framegen/unusableFrames.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/lateBuffer.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/emulator.h"
#include "graphics/picture/run/ownPage.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/convention.h"

namespace Picture::Run {

class Guides {
public:
	// `facts`: what the stage is told of the upscaler and the frames, on its own thread.
	Guides(Title& title, Choices& choices, OwnPage& page, const Emulator& emulator, std::function<FrameGen::Stage::Facts()> facts);
	Guides(const Guides&)            = delete;
	Guides& operator=(const Guides&) = delete;

	// ---- The player's choice ----
	[[nodiscard]] FrameGen::Choice ChoiceOf(Control::FrameGenMode mode) const;
	[[nodiscard]] FrameGen::Choice Chosen() const { return ChoiceOf(choices_.Now().framegen); }
	void ScreenIs(Size size) { screen_.store(uint64_t {size.w} << 32u | size.h, std::memory_order_relaxed); }
	[[nodiscard]] bool             ReadsGuides(const FrameGen::Choice& choice) const; // MAKO FG's own program reads none, LSFG a picture without the HUD
	// It stands still without a frame's guides.
	[[nodiscard]] bool NeedsGuides() const { return ReadsGuides(Chosen()) && !Of(Chosen().maker).only_hudless; }
	// It works with PSSR's packets, whose depth and motion it takes: every one that reads guides does.
	[[nodiscard]] bool ForPackets() const { return title_.PssrSession() && ReadsGuides(Chosen()); }
	[[nodiscard]] bool WantsLiveFov() const { return ForPackets() && Of(Chosen().maker).live_fov; }

	FrameGen::Stage&                     Stage() { return stage_; }
	[[nodiscard]] const FrameGen::Stage& Stage() const { return stage_; }
	[[nodiscard]] FrameGen::Stage::Plan  PlanFor(const FrameGen::Choice& choice, Size output) const; // Stage::Hooks::plan

	// ---- RECORD, the frames' lock held ----
	// The guide buffer for the copies of a frame with this output, for as long as they are written.
	[[nodiscard]] Gpu::LateBuffer::Use ImagesFor(Size output);
	// The frame's depth and motion for frame generation, and for a calibration (GuideCopy::Emit).
	void Emit(Adapters::CapturedFrame& frame, uint32_t slot, unsigned& table, bool compute_ring, Gpu::Words& out);
	void PacketFlags(uint32_t flags) { packet_flags_.store(flags, std::memory_order_relaxed); } // of the last packet meant for the upscaler

	void Withdraw(int set, uint64_t frame); // those commands never went to the GPU

	// ---- The frame worker ----
	void Complete(int set, bool reached); // the copies are in memory; or they were given up

	// ---- PRESENT ----
	// The guides of a flip (RoleImages::Take). `passed`: the newest frame that the GPU has passed, for the log's line about a miss.
	bool                   Take(uint64_t after, uint64_t want, FrameGen::GuideFrame* out, uint64_t passed);
	void                   Release(int set) { images_.sets.Release(set); }
	[[nodiscard]] uint32_t DepthFlags() const; // what the game's depth is like: Adapters::kDepthInverted, kDepthInfinite

	// ---- Whoever needs the images themselves ----
	FrameGen::RoleImages&                     Images() { return images_; }
	[[nodiscard]] const FrameGen::RoleImages& Images() const { return images_; }

private:
	[[nodiscard]] uint32_t           Lines(bool mako) const;
	[[nodiscard]] FrameGen::GuideAsk AskFor(bool mako, Size output) const;
	void                             Tell();

	Title&          title_;
	Choices&        choices_;
	const Emulator& emulator_;

	FrameGen::RoleImages     images_;
	Adapters::GuideCopy      copy_;
	FrameGen::UnusableGuides not_taken_; // (RECORD alone)
	FrameGen::Stage          stage_;
	std::atomic<unsigned> changes_ {0}; // of the stage's state that have not been told yet; not 0: a thread is at it
	std::atomic<uint64_t> screen_ {0};
	std::atomic<uint32_t> packet_flags_ {Upscale::kInverted};
	FirstFew             misses_ {12};
};

} // namespace Picture::Run
