// From the game's TAA to its last pass, when the upscaler works at the last pass.
//
// The images that an upscaler needs are named by the TAA, the scene it is to upscale by the last pass, much later in the same frame: then the
// scene has all its effects and only the UI is missing. In between, the TAA's images are kept here, and the last pass gets them only if they
// belong to the same frame: a frame whose TAA ran as always shows the game's own picture.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/missedFrames.h"
#include "graphics/picture/adapters/temporalChecks.h"

namespace Picture::Adapters::Composite {

// Which of the TAA's images are in the upscaler's own before the last pass comes, so that it must read them there: the game uses their memory
// for something else in between.
struct Copies {
	bool guides = false; // depth and motion
	bool mask   = false;
};
// Those that can be copied; `mask`: if the game has one, the upscaler is to get it.
Copies PossibleCopies(const CapturedFrame& s, const Planes& have, bool mask);
// Whether depth and motion can be copied, and they and the colour have the upscaler's formats and fit whole. `colour_in_place`: the upscaler reads the colour where
// the game has it.
bool ExactCopies(const CapturedFrame& s, const Planes& have, bool colour_in_place);

// Not synchronised, SceneResolved apart: the frames' lock is held.
class Handover {
public:
	// The TAA runs. That of the scene: what an earlier run has left is another frame's. Its shader can also run for another image, which changes
	// nothing, unless no run for the scene comes in that frame: the scene has another size then.
	void NextRun(bool of_scene);
	// That run is through, dropped or not (`kept`), and the last pass may take its images.
	void Arm(std::shared_ptr<const CapturedFrame> taa, Copies copies, bool kept);

	// After Arm of a TAA that runs: the pass that puts scene and effects together may read its input, the raw scene, instead of its result.
	void OfferRawScene(const Gpu::Texture& scene) { s_.raw_offered = true, s_.raw = scene, turn_++; }
	// The frame whose raw scene that pass may read; null: none, or it has got it. RawSceneTaken: it reads it, so the last pass's scene has the jitter.
	[[nodiscard]] const CapturedFrame* RawScene() const { return s_.raw_offered ? s_.taa.get() : nullptr; }
	[[nodiscard]] const Gpu::Texture&  RawImage() const { return s_.raw; } // that scene: the TAA's input itself, or Kyty's copy of it
	void                               RawSceneTaken();

	// The last pass's scene is what the game's TAA wrote: every pixel is where it would be without jitter.
	[[nodiscard]] bool SceneResolved() const { return resolved_.load(std::memory_order_relaxed); }
	[[nodiscard]] bool Armed() const { return s_.taa != nullptr; }

	struct Pass { // the last pass
		uint64_t     packet = 0, shader = 0;
		Gpu::Texture scene {};
		uint64_t     scene_at = 0;
		int          level    = 0; // of the render size
		// The images must be this frame's own copies, another size or level starts a new history, and the camera is the live one.
		bool         strict         = false;
		bool         display_scene  = false; // the scene has display colours
		uint32_t     upscaler_flags = 0;     // that it was made with
	};
	// The frame for the upscaler; it has no id yet. Nothing: no TAA of this frame's was handed over, or not one that fits.
	std::optional<CapturedFrame> Take(const Pass& pass, const UpscalerImages& upscaler, double now);
	// The upscaler has got the frame of the last Take: the next one follows it.
	void HandedOver() { s_.last = s_.next, turn_++; }
	// The last pass is through, whatever it got: nothing is left for another.
	void PassEnds();

	struct Counts {
		uint64_t frames = 0, resets = 0;
	};
	[[nodiscard]] Counts   Strict() const { return s_.strict; } // frames taken by the strict rules
	[[nodiscard]] uint64_t ArmedId() const { return s_.taa != nullptr ? s_.taa->id : 0; }
	[[nodiscard]] uint64_t GuidesOf() const { return s_.copies.guides ? s_.copies_of : 0; }
	// All that it knows: commands that are thrown away are written once more from where they began (run/written.h). Turn: a number for each change.
	struct State {
		std::shared_ptr<const CapturedFrame> taa;        // the run that the last pass may take
		uint64_t                             frames = 0; // of the scene: a gap in those that were handed over is a frame that the upscaler has missed
		bool                                 scene_ran = false, other_ran = false; // since the last pass before
		Copies                               copies;
		uint64_t                             copies_of = 0; // the frame they were made in
		bool                                 resolved  = false; // as SceneResolved
		bool                                 raw_offered = false; // as RawScene, for the frame in `taa`
		Gpu::Texture                         raw {};              // as RawImage
		double                               time      = 0; // of the last frame taken
		History                              last, next;
		BelievedGap                          gaps; // (without the strict rules: with them it is known how often the TAA runs)
		Counts                               strict;
	};
	[[nodiscard]] const State& Now() const { return s_; }
	[[nodiscard]] uint64_t     Turn() const { return turn_; }
	void                       PutBack(const State& state);

	[[nodiscard]] uint64_t MaskOf() const { return s_.copies.mask ? s_.copies_of : 0; }

private:
	bool UseCopies(CapturedFrame& s, const UpscalerImages& upscaler, bool strict) const;
	void ApplyStrict(CapturedFrame& s, const Pass& pass, double elapsed);

	State             s_;
	std::atomic<bool> resolved_ {false};
	uint64_t          turn_ = 0;
};

} // namespace Picture::Adapters::Composite
