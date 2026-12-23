// Frame generation in the presenter: every flip of the main picture alone passes here, and every vblank asks here what else is due. Below it
// are the two cadences, fixed 2x and dynamic; one of them works at a time.
#pragma once
#include "graphics/presentation/window/frameGenDynamic.h"
#include "graphics/presentation/window/frameGenFixed.h"

#include <cstdint>
#include <span>

namespace Libs::Graphics {

// Called with the presenter's lock (present_mutex).
class FrameGenPresenter final {
public:
	explicit FrameGenPresenter(FrameGenHost host): m_common(std::move(host)), m_fixed(m_common), m_dynamic(m_common) {}

	// A flip, after which a real frame still waiting is shown first. True: its frame is taken care of. False: the caller shows it as it is.
	bool Flip(std::span<const Presenter::Layer> layers);
	// The next four: Presenter::PresentPendingFrame, PendingFrameIn, FrameGenTick and FrameGenDynamic.
	bool   ShowPending() { return m_fixed.ShowPending(); }
	double PendingIn(double min_frame) { return m_fixed.PendingIn(min_frame); }
	bool   Vblank() { return m_dynamic.Vblank(); }
	bool   Dynamic() const { return m_dynamic.On(); }

	// Real frames wait here for their vblank, maybe after frame generation went off.
	bool HoldsReal() const { return m_fixed.HoldsReal() || m_dynamic.HoldsReal(); }
	// Something else takes the main layer: nothing waits any more. `next` is the frame the caller puts there, null for none.
	void Leave(const Presenter::Frame* next);

private:
	FrameGenCommon  m_common;
	FixedFrameGen   m_fixed;
	DynamicFrameGen m_dynamic;
	uint64_t        m_flips = 0; // for the log
};

} // namespace Libs::Graphics
