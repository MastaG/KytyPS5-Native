// What the generator has for one kind of frames: FidelityFX's contexts, the images it reads, the motion check. Made as an errand of the stage's thread
// (madeAside.h), for that compiles all their shaders; used on PRESENT.
#pragma once
#include "graphics/picture/framegen/fsr3/fidelityFx.h"
#include "graphics/picture/framegen/fsr3/frameInputs.h"
#include "graphics/picture/framegen/fsr3/motionCheck.h"
#include "graphics/picture/framegen/fsr3/report.h"
#include "graphics/picture/framegen/fsr3/settings.h"

#include <memory>

namespace Picture::FrameGen::Fsr3 {

class Works {
public:
	struct Wanted {
		vk::Extent2D frame, guides; // the guides': the largest there will be
		vk::Format   format  = vk::Format::eUndefined;
		bool         pq      = false;
		uint32_t     depth   = 0; // GuideSource::depth_flags
		bool         hudless = false; // the title has pictures without HUD
		bool         dynamic = false;
	};
	Works(GraphicContext& graphics, const Settings& settings, std::shared_ptr<Health> health);
	~Works(); // the GPU is done with it
	Works(const Works&)            = delete;
	Works& operator=(const Works&) = delete;

	[[nodiscard]] bool Make(const Wanted& wanted); // false: Health has the cause
	[[nodiscard]] bool Serves(const Wanted& wanted) const; // frames of another kind need others; the encoding of SDR is no matter
	[[nodiscard]] const Wanted& For() const { return for_; }

private:
	const Settings                settings_; // before those that hold a reference to it, as the next
	const std::shared_ptr<Health> health_;   // the generator's: that may have gone while this was made
	Wanted                        for_;

public:
	FidelityFx  ffx;
	FrameInputs inputs;
	MotionCheck check;
};

} // namespace Picture::FrameGen::Fsr3
