// Frame generation in the presenter: which picture a vblank shows, the generators' life, and what they record.
#pragma once
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/framegen/mako/generator.h"
#include "graphics/presentation/window/frameGen.h"
#include "graphics/presentation/window/presenterFrames.h"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>

namespace Libs::Graphics {

// What it uses of the presenter, whose lock (present_mutex) is held at every call.
struct FrameGenHost {
	GraphicContext&                      graphics;
	CommandScheduler&                    scheduler;
	FramePool&                           frames;
	std::array<Presenter::Layer, 2>&     layers;
	std::function<void()>                present;         // shows the layers
	std::function<void(Presenter::Frame&)> draw_real_ahead; // the swapchain image of a frame that is shown next
};

struct FrameGenPresenter {
	using Frame = Presenter::Frame;
	explicit FrameGenPresenter(FrameGenHost h)
	    : graphic_ctx(h.graphics), present_scheduler(h.scheduler), frames(h.frames), layers(h.layers), host(std::move(h)) {}

	// Frame generation 2x (window/frameGen.h): a flip shows the generated frame and leaves its real frame
	// here for the next VideoOut tick (PresentPendingReal), one vblank later.
	bool TryFrameGen(Frame& real);
	bool TryMakoFrameGen(Frame& real);
	void NewMako();
	void MakoFailed();
	void EnsureView(Frame& frame);
	bool PresentPendingReal();
	// Dynamic frame generation (FrameGen::Dynamic): real frames are queued as they arrive, on vblank ticks; each tick
	// shows the content of `tick - (M - 1)`, M the longest recent gap between real frames in ticks: a real frame
	// when one is there, else one generated at that point between the two around it. 60 real frames a second
	// (M = 1) show as they come; 30 (M = 2) is 2x; 20 (M = 3) 3x; 45 fills every third vblank.
	struct FgReal {
		Frame*                  frame = nullptr;
		uint64_t                tick  = 0;
		bool                    guides_ok = false;
		NativeUpscaler::FgFrame guides {};
		double                  time = 0; // its content time in ticks, a fraction (DynSmooth: EnqueueDynamic)
	};
	bool EnqueueDynamic(Frame& real);
	bool DynamicTick();
	void FlushDynamic();
	void ShowFrame(Frame* f); // makes `f` the main layer and presents it
	void Unref(Frame* f);     // back to the pool unless queued or shown
	bool Queued(const Frame* f) const {
		for (const auto& r: fg_reals) {
			if (r.frame == f) return true;
		}
		return false;
	}
	void DropPendingReal() {
		if (fg_real != nullptr) {
			frames.Release(fg_real);
			fg_real = nullptr;
		}
	}
	double PendingFrameIn(double min_frame);

	GraphicContext&                  graphic_ctx;
	CommandScheduler&                present_scheduler;
	FramePool&                       frames;
	std::array<Presenter::Layer, 2>& layers;
	FrameGenHost                     host;
	void                             Present() { host.present(); }
	void                             DrawRealAhead(Frame& real) { host.draw_real_ahead(real); }

	std::unique_ptr<FrameGen::Generator> fg;
	std::unique_ptr<Picture::FrameGen::Mako::Generator> mako; // KYTY_FRAMEGEN=mako (one at a time with fg)
	uint32_t                                 mako_epoch     = 0;     // MakoVariant::Epoch() `mako` was made at
	bool                                     mako_fail_told = false; // its failure was reported (once per generator)
	Frame*                               fg_real = nullptr;
	std::deque<FgReal>                   fg_reals;            // dynamic: arrived real frames, the newest last
	std::deque<uint64_t>                 fg_gaps;             // their recent arrival gaps, in ticks
	uint64_t                             fg_tick   = 0;       // DynamicTick count
	// The dynamic cadence's content clock (DynSmooth): when the last tick was and how long a tick is, the real frames'
	// interval and last arrival in ticks, the latency each recent frame needed, and the latency in use (ticks).
	double             dyn_tick_t = 0, dyn_period = 0, dyn_interval = 0, dyn_prev_raw = 0, dyn_latency = 1.0;
	std::deque<double> dyn_need;
	double             dyn_shown = 0; // the content time on screen (the pacing log's C line)
	const Frame*                         fg_pair_a = nullptr; // the pair the generator holds (last Advance)
	const Frame*                         fg_pair_b = nullptr;
	bool                                 fg_was_dynamic = false;
	// A flip frame generation could not pair (no guides yet, a history reset): shown again at the next tick
	// all the same, so the title keeps the 2x cadence (half the refresh rate) and stays paired from then on.
	bool                                 fg_repeat = false;
	// MAKO FG pacing (MakoSwitches::Paced): fg_real waits fg_real_wait seconds (0: not paced) from the moment the
	// generated frame shown ahead of it is done on the GPU (fg_gen_tick free, seen at fg_gen_ready), so both reach the
	// screen about half a real-frame interval apart; mako_interval is that interval, smoothed.
	double                               fg_real_wait = 0;
	double                               fg_gen_ready = 0;
	uint64_t                             fg_gen_tick  = 0;
	double                               mako_interval = 0;
	double                               mako_last_real = 0;
	// Pace mode 2: when the current flip came (fg_flip_t) and the generated frame's latency from its flip to done on
	// the GPU, smoothed (mako_latency). The real frame goes midway between this generated frame (done at fg_gen_ready)
	// and the next one, predicted at fg_flip_t + mako_interval + mako_latency.
	double                               fg_flip_t    = 0;
	double                               mako_latency = 0;
	// KYTY_MAKO_FG_PACE_LEAD=1: how much earlier than its time the real frame is asked for, so that Present() has
	// returned at that time (wake-up and Present() itself); smoothed from each paced real frame, 0..2 ms.
	double                               mako_lead    = 0;
	// The real frame's shortest wait behind the generated one: the display's shortest frame plus 0.1 ms (so the
	// generated frame is never cut to less than a refresh), from Vrr::Timing::min_frame; 8.4 ms until it is known.
	double                               mako_min_wait = 0.0084;
};

} // namespace Libs::Graphics
