// Frame generation's copy of a frame's depth and motion vectors: which images it takes, the commands, and the numbers that go with it.
//
// It runs right after the game's TAA (or in its place), with any upscaler. The programs read the game's images through the game's own T#s, so
// the hardware undoes the tiling and compression, and write them reduced into a set of the guide buffer (framegen/roleImages.h).
#pragma once
#include <cstdint>
#include <optional>

#include "graphics/picture/adapters/calibration/pictureSample.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/gpu/emit.h"

namespace Picture::Adapters {
using Facts::TitleProfile;

// What the generators are told of the depth image: FidelityFX's flags of its frame interpolation, shifted to bits 0 and 1.
inline constexpr uint32_t kDepthInverted = 1, kDepthInfinite = 2;
// From the best source there is: `packet`, the upscaler flags of a PSSR packet, in which the game says it itself; `calibrated`, those a
// calibration has measured; those of the profile, or its word on the depth alone; else the convention nearly every game has.
uint32_t DepthFlags(const TitleProfile& title, std::optional<uint32_t> calibrated, std::optional<uint32_t> packet);

// The numbers of the copy in set `set`, for the size it was reduced to.
FrameGen::GuideFrame NumbersOf(const CapturedFrame& frame, const TitleProfile& title, const FrameGen::GuideLayout& layout, int set, uint32_t factor);

class GuideCopy {
public:
	struct Needs {
		const TitleProfile& title;
		uint32_t            lines          = 0;     // the most a plane may have now (FrameGen::GuideLines)
		bool                depth_inverted = true;  // the largest value is the nearest one
		bool                luminance      = false; // the TAA is being calibrated: it compares the brightness of its input and its output
	};
	GuideCopy(const Gpu::ControlPage& page, FrameGen::RoleImages& images): page_(page), images_(images) {}

	enum class Took : uint8_t {
		Copied,
		NotThisOne, // it has none, as in a menu, or not of one size; or no set is free
		NotTaken,   // the game's depth and motion are there, but of a kind that the programs do not take
	};
	// RECORD, with the images Ready. Adds the copy to `out` and notes the set in `frame`; without a set nothing was added (said in the log a few
	// times). The descriptors take two of the frame's own tables: `slot` is the frame's, `next_table` the first one free, moved on.
	Took Emit(CapturedFrame& frame, const Needs& needs, uint32_t slot, unsigned& next_table, bool compute_ring, Gpu::Words& out);

	// The frame worker, once the GPU has made the copies of `set`: what a calibration takes from them. Nothing: they have no luminance.
	[[nodiscard]] std::optional<Calibration::PictureSample> Sample(int set);

private:
	void                      LogUnreadable(const CapturedFrame& frame);
	void                      LogSizes(const CapturedFrame& frame);
	FrameGen::LuminancePlanes EmitLuminance(const CapturedFrame& frame, int set, uint32_t factor, bool compute_ring, Gpu::Words& out);

	const Gpu::ControlPage& page_;
	FrameGen::RoleImages&   images_;
	FirstFew                unreadable_ {3}, motion_ {3}, sizes_ {3};
};

} // namespace Picture::Adapters
