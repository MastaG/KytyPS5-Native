// FSR 3 frame generation on the presenter's own queue: AMD FidelityFX frame interpolation 3.1.6 and its optical flow (MIT), the Vulkan backend
// built from 3rdparty/fidelityfx (KYTY.md there), whose scatter passes Kyty pre-aggregates in LDS for the BC-250.
//
// The game's depth and motion vectors come from the native GPU path, copied at the game's upscaling into a buffer shared with the presenter
// (GuideSource::take); its camera from the same call. The colour is the real frame the presenter shows. Optical flow looks at a smaller picture.
//
// Fixed 2x: Begin and Record for each real frame; the presenter shows the generated one at the flip's vblank and the real one at the next.
// Dynamic (frames only for the vblanks the game misses): TakeGuides as a real frame arrives, Advance for each pair, Generate for each frame
// wanted between the two.
//
// All of it on the presenter's thread, but for the contexts and images: those are made where the stage's thread does errands (works.h), at the first frame and at
// each change of the frames' size, format or encoding, and until they are there every call answers false. What fails for good ends the generator (Health): it then only ever answers false, and holds no memory
// from the next Submitted on.
#pragma once
#include "graphics/picture/framegen/fsr3/front.h"
#include "graphics/picture/framegen/fsr3/images.h"
#include "graphics/picture/framegen/hud/rules.h"

#include <cstdint>
#include <functional>
#include <memory>

namespace Picture::FrameGen::Fsr3 {

class Generator final {
public:
	Generator(GraphicContext& graphics, const Setup& setup);
	~Generator(); // waits for the GPU
	Generator(const Generator&)            = delete;
	Generator& operator=(const Generator&) = delete;

	// The colour encoding of the frames that follow: PQ (BT.2100 HDR) or SDR. FSR reads them with that transfer function; a change makes its
	// contexts anew (and so drops the history) at the next frame.
	void SetHdr(bool pq);
	// Before each real frame: whether HUD elements go with the scene in the generated ones (hud/step.h).
	void SetHudMoves(Hud::Wish wish);

	// ---- Fixed 2x
	// Step 1, with `real` in TRANSFER_SRC_OPTIMAL: takes this flip's guides and copies what the interpolation reads. False when there is
	// nothing to interpolate with (no guides, unsupported frame): present `real` alone. Every true must be followed by Record in the same
	// command buffer.
	[[nodiscard]] bool Begin(vk::CommandBuffer command, const Target& real);
	// Step 2, with `real` in SHADER_READ_ONLY_OPTIMAL and `output` (same extent and format, storage usage) in GENERAL: records interpolation.
	// True when `output` will hold a frame to show before `real`; false at the start of a history (the frame only fills it) or on an error.
	[[nodiscard]] bool Record(vk::CommandBuffer command, const Target& real, const Target& output);

	// ---- Dynamic
	// A real frame's guides, taken when it arrives. They are the caller's until Advance has them; a set not used goes back (GuideSource::release).
	[[nodiscard]] bool TakeGuides(Guides* out, uint64_t boundary);
	// Makes (prev, real) the pair frames are generated between: stores `prev` (SHADER_READ_ONLY_OPTIMAL) as FSR's previous frame, copies
	// `real` (TRANSFER_SRC_OPTIMAL) for optical flow, prepares its guides and runs optical flow. `reset` (or no `prev`): the pair does not
	// follow the last one, and its first Generate only fills the history. The guides go back once the command buffer has completed
	// (Submitted, Retire), or at once on failure.
	[[nodiscard]] bool Advance(vk::CommandBuffer command, const Target* prev, const Target& real, const Guides& guides, bool reset);
	// One frame at `phase` (0 the pair's first frame, 1 its second) into `output` (GENERAL). False when it is not one to show.
	[[nodiscard]] bool Generate(vk::CommandBuffer command, const Target& real, const Target& output, float phase);

	// ---- Both
	// After the submission of such a command buffer, whatever was recorded: its tick, which retires the guides it read.
	void Submitted(uint64_t tick);
	// Every present: returns the guide sets whose copies have finished (`done(tick)`: that tick has completed).
	void Retire(const std::function<bool(uint64_t)>& done);
	// Drops the history: the next frame starts over (a pause, a skipped frame, a switch).
	void Reset();

	// Diagnostic (DumpSettings), after a Record or Generate that gave true: copies `real`, `output` and the guides to host memory when a dump
	// is due. True: wait for the submission, then DumpWrite.
	[[nodiscard]] bool DumpRecord(vk::CommandBuffer command, const Target& real, const Target& output);
	void               DumpWrite();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace Picture::FrameGen::Fsr3
