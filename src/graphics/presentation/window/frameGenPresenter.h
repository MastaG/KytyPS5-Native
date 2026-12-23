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
	explicit FrameGenPresenter(FrameGenHost host): m_common(std::move(host)), m_fixed(m_common), m_dynamic(m_common, m_fixed.Slots()) {}

	// A flip, after which a real frame still waiting is shown first. True: its frame is taken care of. False: the caller shows it as it is.
	bool Flip(std::span<const Presenter::Layer> layers);
	// The next six: Presenter::PresentPendingFrame, FixedRefresh, PendingSlotIn, PendingFrameIn, FrameGenTick and FrameGenDynamic.
	bool   ShowPending() { return m_dynamic.On() ? m_dynamic.ShowLater() : m_fixed.Slots().Empty() ? m_fixed.ShowPending() : m_fixed.Slots().ShowDue(!m_fixed.InSlots()); }
	bool   Tick(int slots, double lead, double shortest) { return m_fixed.Tick(slots, lead, shortest); }
	double SlotIn() { return m_dynamic.On() ? m_dynamic.In(false) : m_fixed.Slots().In(); }
	double PendingIn(double min_frame) {
		const double in = m_fixed.PendingIn(min_frame); // (it hears of the display in any case)
		return m_dynamic.On() ? m_dynamic.In(true) : in;
	}
	bool   Vblank();
	// The caller has shown a flip's frame as it is. For the pacing log only.
	void   ShownAsItIs();
	bool   Dynamic() const { return m_dynamic.On(); }

	// Real frames wait here for their vblank, maybe after frame generation went off.
	bool HoldsReal() const { return m_fixed.HoldsReal() || m_dynamic.HoldsReal(); }
	// Something else takes the main layer: nothing waits any more. `next` is the frame the caller puts there, null for none.
	void Leave(const Presenter::Frame* next);

private:
	// What may run now, by the stage: once a flip, so that maker and cadence are of one choice of the player's. What was made under another grant
	// goes, and with it the frames that waited for it.
	FrameGen::Grant TakeGrant();

	// Whether every vblank of the title's has a refresh for a picture of the dynamic cadence.
	bool DynamicRoom();

	FrameGenCommon  m_common;
	FixedFrameGen   m_fixed;
	DynamicFrameGen m_dynamic;
	Picture::FrameGen::Look m_look; // the last real frame's
	uint64_t                m_flips = 0; // for the log
	double                  m_too_long = 0; // the display's shortest frame for which there was none; 0: there is
};

} // namespace Libs::Graphics
