// Frame generation at the dynamic cadence: the real frames wait in a queue, and every vblank shows one of them or a picture generated between
// two (DynamicCadence says which).
#pragma once
#include "graphics/picture/framegen/dynamicCadence.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/pairs.h"
#include "graphics/presentation/window/frameGenCommon.h"

#include <cstddef>
#include <deque>

namespace Libs::Graphics {

class DynamicFrameGen final {
public:
	using Frame = Presenter::Frame;
	explicit DynamicFrameGen(FrameGenCommon& common): m_common(common) {}

	// A flip's real frame, under a grant for this cadence. True: it waits in the queue, and Vblank shows it. False: not a frame a picture can be
	// made from.
	bool Flip(Frame& real, const FrameGen::Grant& grant);
	// Every vblank, after its flips: shows what is due on it. False: nothing new.
	bool Vblank();
	// Another cadence, or none, from here on: what waits is given back as Flush does.
	void Stop();
	// Empties the queue: the newest frame is shown, the others go back.
	void Flush();

	[[nodiscard]] bool On() const { return m_on; } // since the last flip
	[[nodiscard]] bool HoldsReal() const { return !m_queue.empty(); }

private:
	struct Waiting {
		Frame*                        frame      = nullptr;
		bool                          has_guides = false; // `guides` is ours to give back (FgRelease) or to a generator
		Picture::FrameGen::GuideFrame guides {};
	};

	bool Give(vk::CommandBuffer command, FrameGen::Maker maker, Waiting& a, Waiting& b, bool follows);
	bool GiveFsr3(vk::CommandBuffer command, Frame& a, Waiting& b, bool follows);
	bool GiveMako(vk::CommandBuffer command, Frame& a, Waiting& b, bool follows);
	// The picture at `phase` between the pair the generator has; b is its second frame. False: not one to show.
	bool Generate(vk::CommandBuffer command, FrameGen::Maker maker, Frame& b, Frame& generated, float phase, bool& dumping);
	void Submit(FrameGen::Maker maker, bool dumping, Frame& a, Frame& b, Frame* generated);
	bool ShowDue(const Picture::FrameGen::DynamicCadence::Shows& due, Frame* generated);

	void Show(Frame& frame);
	void GiveBack(Frame* frame); // to the pool, unless it is on screen or in the queue
	void DropOldest(size_t n);
	void LogShown(int kind);

	FrameGenCommon&                   m_common;
	Picture::FrameGen::DynamicCadence m_cadence;
	Picture::FrameGen::PairChain      m_chain;
	std::deque<Waiting>               m_queue; // as many as the cadence counts, the newest last
	bool                              m_on     = false;
	FrameGen::Grant                   m_grant; // the last flip's
	double                            m_vblank = 0, m_content = 0; // for the pacing log: this vblank, and the content time on screen
};

} // namespace Libs::Graphics
