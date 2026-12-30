// Frame generation at the dynamic cadence: the real frames wait in a queue, and every vblank shows one of them or a picture generated between
// two (DynamicCadence says which).
#pragma once
#include "graphics/picture/framegen/dynamicCadence.h"
#include "graphics/picture/framegen/gpuLatency.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/pairs.h"
#include "graphics/presentation/window/frameGenCommon.h"
#include "graphics/presentation/window/frameGenSlots.h"

#include <cstddef>
#include <deque>

namespace Libs::Graphics {

class DynamicFrameGen final {
public:
	using Frame = Presenter::Frame;
	DynamicFrameGen(FrameGenCommon& common, FrameGenSlots& slots): m_common(common), m_slots(slots) {}

	// A flip's real frame, under a grant for this cadence. True: it waits in the queue, and Vblank shows it. False: not a frame a picture can be
	// made from.
	bool Flip(Frame& real, const FrameGen::Grant& grant);
	// Every vblank, after its flips: shows what is due on it. False: nothing new.
	bool Vblank();
	// A generated picture is not done when it is asked for. All pictures go out so much after their vblank as it usually needs, or a real one would come
	// early beside it: seconds until one does (infinite: none waits), and that one. `follows`: with VRR; at a fixed refresh rate it is a whole number of
	// refreshes, none where the GPU is fast enough for the next one.
	double In(bool follows);
	bool   ShowLater();
	// Another cadence, or none, from here on: what waits is given back as Flush does.
	void Stop();
	// Empties the queue: the newest frame is shown, the others go back.
	void Flush();

	[[nodiscard]] bool On() const { return m_on; } // since the last flip
	[[nodiscard]] double Period() const { return m_cadence.Period(); } // of the title's vblanks, in seconds; 0: not known
	[[nodiscard]] bool HoldsReal() const { return !m_queue.empty() || !m_later.empty(); }

private:
	static constexpr int    kRealAlone = 60;
	static constexpr double kLongest   = 2; // vblanks that the pictures are held back at most; SlotPace has the same limit, in refreshes
	static constexpr size_t kMost      = 4; // so many wait at most: each keeps 32 MiB at 4K
	struct Waiting {
		Frame*                        frame      = nullptr;
		bool                          has_guides = false; // `guides` is ours to give back (FgRelease) or to a generator
		Picture::FrameGen::GuideFrame guides {};
	};

	bool Give(vk::CommandBuffer command, Waiting& a, Waiting& b, bool follows);
	// The picture at `phase` between the pair the generator has; b is its second frame. False: not one to show.
	bool Generate(vk::CommandBuffer command, Frame& b, Frame& generated, float phase);
	void Submit(Frame& a, Frame& b, Frame* generated);
	bool ShowDue(const Picture::FrameGen::DynamicCadence::Shows& due, Frame* generated);
	[[nodiscard]] double Delay() const;

	struct Later {
		Frame* frame     = nullptr;
		bool   generated = false;
		double due       = 0;
		bool   to_draw   = false; // ahead of its time, once it has come
	};
	void Show(Frame& frame);
	void GiveBack(Frame* frame); // to the pool, unless it is on screen, in the queue or in the list
	[[nodiscard]] bool Waits(const Frame* frame) const; // it is in the list: no frame is in it twice
	[[nodiscard]] vk::CommandBuffer Begin(); // on a queue that the generator can work on
	static Picture::FrameGen::PairFrame AsPair(const Waiting& w);
	void GivePassed(size_t passed); // the pairs among the oldest that go, to a generator that wants them
	void DropOldest(size_t n);
	void LogShown(int kind);

	FrameGenCommon&                   m_common;
	Picture::FrameGen::DynamicCadence m_cadence;
	Picture::FrameGen::PairChain      m_chain;
	std::deque<Waiting>               m_queue; // as many as the cadence counts, the newest last
	FrameGenSlots&                    m_slots;
	std::deque<Later>                 m_later;     // the next one first
	Picture::FrameGen::GpuLatency     m_latency;   // of the generated pictures
	FrameGenCommon::Made              m_made;      // the last one
	double                            m_asked = 0; // its vblank; 0: it is done
	int                               m_real_alone = 0; // real frames in a row
	bool                              m_follows = false;
	bool                              m_on     = false;
	FrameGen::Grant                   m_grant; // the last flip's
	double                            m_vblank = 0, m_content = 0; // for the pacing log: this vblank, and the content time on screen
};

} // namespace Libs::Graphics
