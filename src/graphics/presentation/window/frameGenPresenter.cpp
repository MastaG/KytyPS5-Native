#include "graphics/presentation/window/frameGenPresenter.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/presentation/makoModel.h"
#include "graphics/presentation/window/makoVariant.h"
#include "graphics/presentation/window/presentGpuTimes.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

namespace Libs::Graphics {

namespace MakoSwitches = Picture::Control::Mako;

void FrameGenPresenter::NewMako() { // a new generator gets its own try
	namespace Mako = Picture::FrameGen::Mako;
	if (MakoSwitches::LocalSelected()) {
		mako = Mako::MakeRuntime(graphic_ctx, present_scheduler, MakoSwitches::ReadRuntimeSettings());
	} else {
		auto settings    = MakoSwitches::ReadProgramSettings();
		settings.host    = MakoModel::HostPath();
		settings.package = MakoModel::HostPackage();
		mako             = Mako::MakeProgram(graphic_ctx, present_scheduler, std::move(settings));
	}
	if (mako_fail_told) Picture::Control::ClearFallback("framegen");
	mako_fail_told = false;
}

// (inventory C6/C7: MAKO FG is off until the variant or the setting changes; the generator logs the cause)
void FrameGenPresenter::MakoFailed() {
	if (mako_fail_told) return;
	mako_fail_told = true;
	Picture::Control::ReportFallback("framegen", NativeUpscaler::FrameGenName(NativeUpscaler::FrameGen()), "Off", "it could not start");
}

static void CountFgPresent(bool generated);
// Dynamic mode diagnostics, printed with the cadence line: ticks, ticks between two real frames (interpolation
// wanted), and why none was made (no guides for the pair, Advance failed, a priming generation).
static struct {
	uint64_t ticks, between, wanted, no_guides, advance_failed, advances, resets, priming, gaps[5], untagged, arrived;
} g_dyn {};

void FrameGenPresenter::Unref(Frame* f) {
	if (f != nullptr && f != layers[0].frame && f != fg_real && !Queued(f)) {
		frames.Release(f);
	}
}

void FrameGenPresenter::ShowFrame(Frame* f) {
	Frame* old = layers[0].frame;
	layers[0]  = {f, 0, false};
	if (old != f) {
		Unref(old);
	}
	Present();
}

// Leaves dynamic mode: the newest queued frame is shown, the rest go back (with their guides).
void FrameGenPresenter::FlushDynamic() {
	if (fg_reals.empty()) {
		return;
	}
	Frame* newest = fg_reals.back().frame;
	for (auto& r: fg_reals) {
		if (r.guides_ok) NativeUpscaler::FgRelease(r.guides.set); // (FSR 3's DropGuides, or MAKO FG's)
	}
	std::vector<Frame*> queued;
	for (auto& r: fg_reals) queued.push_back(r.frame);
	fg_reals.clear();
	fg_gaps.clear();
	dyn_need.clear();
	dyn_interval = 0;
	fg_pair_a = fg_pair_b = nullptr;
	Frame* previously_shown = layers[0].frame;
	const bool replaced = newest != previously_shown;
	if (replaced) ShowFrame(newest); // releases the previous layer after the queue was detached
	for (Frame* f: queued) {
		if (!replaced || f != previously_shown) Unref(f); // that queued layer was already released by ShowFrame
	}
}

static double SteadySec();
static void   MakoPaceLog(char kind, double value, int extra);

// KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick|smooth (read once; unset: smooth): how the dynamic cadence (FSR 3 and MAKO FG) decides what
// each vblank shows.
//  tick    a real frame's content time is the whole tick it arrived at, and the vblank shows the time (gap - 1) ticks
//          back, gap being the largest of the last 8 arrival gaps. A title a little under half the refresh rate
//          (PPSA38500: about 29 real frames a second on 60 ticks) arrives 2, 2, ... 2, 3 ticks apart: every 3 moves
//          the shown time one tick back (one vblank repeats its content) and, 8 frames later, one tick forward (one
//          vblank skips a tick of content): two hitches per slow frame.
//  smooth  a real frame's content time is where in the tick it arrived (a fraction), smoothed by the frames' own
//          interval, and the vblank shows a time a fixed latency back: the largest (arrival tick - time of the frame
//          before - 1) of the last 16 frames, raised at once and lowered by 0.02 tick per tick. Content then moves
//          one tick per tick, and the generated frame's place between its two real frames is whatever that asks for.
static bool DynSmooth() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_FRAMEGEN_DYNAMIC_CLOCK");
		const bool  b = v == nullptr || std::strcmp(v, "tick") != 0;
		if (!b) std::fprintf(stderr, "[frame generation] dynamic: the whole-tick content clock (KYTY_FRAMEGEN_DYNAMIC_CLOCK=tick; unset: smooth)\n");
		return b;
	}();
	return on;
}

// A flip's real frame in dynamic mode (`real` owned: busy). False: not this mode or not such a frame.
bool FrameGenPresenter::EnqueueDynamic(Frame& real) {
	if (!FrameGen::Dynamic() || !FrameGen::Active()) {
		if (fg_was_dynamic) {
			FlushDynamic();
			fg.reset(); // the 2x mode or none: its own generator, fresh
			if (mako != nullptr) mako->Reset(); // (MAKO FG's 2x: a new history)
			fg_was_dynamic = false;
		}
		return false;
	}
	if (real.blank || !(real.image.usage & vk::ImageUsageFlagBits::eSampled)) {
		return false;
	}
	// KYTY_FRAMEGEN=mako_dynamic: MAKO FG generates (Kyty's runtime, at the phase's time t; gaps.md G52), else FSR 3.
	const bool mk = FrameGen::Mako();
	if (!fg_was_dynamic) {
		fg.reset();
		if (mako != nullptr) mako->Reset();
		fg_was_dynamic = true;
	}
	if (mk) {
		fg.reset();
		// The variant row changed what runs (makoVariant.h): the generator is freed here and made anew below.
		if (const uint32_t e = MakoVariant::Epoch().load(std::memory_order_relaxed); e != mako_epoch) {
			if (mako != nullptr) {
				std::fprintf(stderr, "[MAKO FG] variant changed to %s during play: a new generator\n", MakoVariant::Value(MakoVariant::Current()));
				mako.reset();
			}
			mako_epoch = e;
		}
		if (mako == nullptr) {
			NewMako();
			if (!mako->CanDynamic()) {
				std::fprintf(stderr, "[MAKO FG] the dynamic cadence (KYTY_FRAMEGEN=mako_dynamic) needs Kyty's runtime "
				                     "(MAKO FG variant: a Kyty one): MAKO FG's program generates nothing at it\n");
			}
		}
		if (mako->Failed()) MakoFailed();
	} else {
		mako.reset();
		if (fg == nullptr) {
			fg = FrameGen::NewGenerator(graphic_ctx);
		}
	}
	FgReal r {&real, fg_tick + 1, false, {}};
	{ // its content time: where in the running tick it arrived, smoothed by the frames' interval (DynSmooth)
		const double raw  = dyn_period > 0 && dyn_tick_t > 0 ? static_cast<double>(fg_tick) + std::clamp((SteadySec() - dyn_tick_t) / dyn_period, 0.0, 1.0)
		                                                     : static_cast<double>(fg_tick + 1);
		const double step = raw - dyn_prev_raw;
		if (fg_reals.empty() || step <= 0 || step > 6.0) { // the first one, or after a pause: no interval yet
			r.time       = raw;
			dyn_interval = 0;
		} else {
			dyn_interval      = dyn_interval <= 0 ? step : dyn_interval + 0.1 * (step - dyn_interval);
			const double pred = fg_reals.back().time + dyn_interval;
			r.time            = std::max(fg_reals.back().time + 0.25, pred + 0.25 * (raw - pred));
			dyn_need.push_back(static_cast<double>(r.tick) - fg_reals.back().time - 1.0);
			while (dyn_need.size() > 16) dyn_need.pop_front();
		}
		dyn_prev_raw = raw;
	}
	g_dyn.arrived++;
	g_dyn.untagged += real.fg_boundary == 0 ? 1 : 0;
	r.guides_ok = mk ? !mako->Failed() && mako->TakeGuides(&r.guides, real.fg_boundary) : fg->TakeGuides(&r.guides, real.fg_boundary);
	if (!fg_reals.empty()) {
		fg_gaps.push_back(std::max<uint64_t>(1, r.tick - fg_reals.back().tick));
		while (fg_gaps.size() > 8) fg_gaps.pop_front();
	}
	fg_reals.push_back(r);
	while (fg_reals.size() > 4) { // (a stall: the oldest can no longer be shown)
		FgReal old = fg_reals.front();
		fg_reals.pop_front();
		if (old.guides_ok) NativeUpscaler::FgRelease(old.guides.set);
		Unref(old.frame);
	}
	return true;
}

// Once per vblank (VideoOut PresentThread, after its flips): presents what dynamic mode shows on this vblank.
bool FrameGenPresenter::DynamicTick() {
	fg_tick++;
	g_dyn.ticks++;
	const double tick_now = SteadySec();
	if (dyn_tick_t > 0) {
		if (const double dt = tick_now - dyn_tick_t; dt > 0.002 && dt < 0.1) dyn_period = dyn_period <= 0 ? dt : dyn_period + 0.05 * (dt - dyn_period);
	}
	dyn_tick_t = tick_now;
	// The pacing log (KYTY_MAKO_FG_PACE_LOG), per tick: T <t>, then C <content time in ticks> <0 real, 1 generated, 2
	// nothing new>: even motion is C rising by 1 per tick.
	const auto showed = [&](double content, int kind) {
		if (kind != 2) dyn_shown = content;
		MakoPaceLog('T', tick_now, -1);
		MakoPaceLog('C', dyn_shown, kind);
	};
	if (fg_reals.empty()) {
		return false;
	}
	const bool mk = FrameGen::Mako(); // (KYTY_FRAMEGEN=mako_dynamic: EnqueueDynamic made `mako`, not `fg`)
	if (fg != nullptr) {
		fg->Retire([&](uint64_t tick) { return present_scheduler.IsFree(tick); });
	}
	uint64_t gap = 1;
	for (const uint64_t g: fg_gaps) gap = std::max(gap, g);
	gap                 = std::min<uint64_t>(gap, 4);
	double     tau    = static_cast<double>(fg_tick - (gap - 1)); // the content time this vblank shows, in ticks
	const bool smooth = DynSmooth();
	if (smooth) {
		double want = 1.0;
		for (const double d: dyn_need) want = std::max(want, d);
		dyn_latency += std::clamp(std::min(want, 4.0) - dyn_latency, -0.02, 0.5);
		tau = static_cast<double>(fg_tick) - dyn_latency;
	}
	const auto when = [smooth](const FgReal& r) { return smooth ? r.time : static_cast<double>(r.tick); };
	// A: the newest real frame at or before tau; B: the one after it.
	size_t a = 0;
	for (size_t i = 0; i < fg_reals.size(); i++) {
		if (when(fg_reals[i]) <= tau) a = i;
	}
	while (a > 0) { // older frames can no longer be shown
		FgReal old = fg_reals.front();
		fg_reals.pop_front();
		a--;
		if (old.guides_ok) NativeUpscaler::FgRelease(old.guides.set);
		if (old.frame == fg_pair_a || old.frame == fg_pair_b) {
			// still the generator's pair: keep nothing (a later pair starts over if it does not follow)
		}
		Unref(old.frame);
	}
	FgReal&        A       = fg_reals[0];
	FgReal*        B       = fg_reals.size() >= 2 ? &fg_reals[1] : nullptr;
	CommandBuffer* command = nullptr;
	const bool     usable  = (mk ? mako != nullptr && !mako->Failed() && mako->CanDynamic() : fg != nullptr) && FrameGen::Active() && B != nullptr && A.frame->image.extent == B->frame->image.extent &&
	                    A.frame->image.format == B->frame->image.format && A.frame->source_flags == B->frame->source_flags;
	const vk::Extent2D extent = B != nullptr ? vk::Extent2D {B->frame->image.extent.width, B->frame->image.extent.height} : vk::Extent2D {};
	FrameGen::Target   bt {}, at {};
	if (B != nullptr) {
		bt = {B->frame->image.image, B->frame->image.format, extent, B->frame->image.usage, B->frame->fg_boundary, B->frame->IsLinear()};
		at = {A.frame->image.image, A.frame->image.format, extent, A.frame->image.usage, A.frame->fg_boundary, A.frame->IsLinear()};
	}
	// The generator follows every pair in order, as soon as its second frame is here, generating or not: optical flow
	// and FSR's history need each frame (a pair of back-to-back frames, which needs no generated frame, included).
	bool ready = B != nullptr && fg_pair_a == A.frame && fg_pair_b == B->frame;
	if (usable && !ready && !B->guides_ok) g_dyn.no_guides++;
	if (usable && !ready && B->guides_ok && mk) {
		// MAKO FG: each real frame into its history once, in order (A first when the pair does not follow the last one).
		command            = &present_scheduler.BeginCommand();
		const bool follows = fg_pair_b == A.frame;
		bool       in      = true;
		if (!follows) {
			mako->Reset();
			EnsureView(*A.frame);
			A.frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
			in = mako->RecordInputDynamic(command->Handle(),
			                              {A.frame->view, extent, A.frame->IsHdr(), A.frame->IsLinear(), A.frame->image.format, A.frame->fg_boundary},
			                              nullptr);
		}
		EnsureView(*B->frame);
		B->frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		if (in) {
			in = mako->RecordInputDynamic(command->Handle(),
			                              {B->frame->view, extent, B->frame->IsHdr(), B->frame->IsLinear(), B->frame->image.format, B->frame->fg_boundary},
			                              &B->guides); // (consumes the guides)
		} else {
			NativeUpscaler::FgRelease(B->guides.set);
		}
		ready = in && mako->Schedule();
		g_dyn.advances++;
		g_dyn.resets += follows ? 0 : 1;
		g_dyn.advance_failed += ready ? 0 : 1;
		B->guides_ok = false;
		fg_pair_a    = ready ? A.frame : nullptr;
		fg_pair_b    = ready ? B->frame : nullptr;
	} else if (usable && !ready && B->guides_ok) {
		command            = &present_scheduler.BeginCommand();
		const bool follows = fg_pair_b == A.frame;
		B->frame->Transit(command->Handle(), vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
		A.frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		fg->SetHdr(B->frame->IsHdr());
		ready = fg->Advance(command->Handle(), follows ? &at : nullptr, bt, B->guides, !follows);
		g_dyn.advances++;
		g_dyn.resets += follows ? 0 : 1;
		g_dyn.advance_failed += ready ? 0 : 1;
		B->guides_ok = false; // read (or released) by Advance
		fg_pair_a    = ready ? A.frame : nullptr;
		fg_pair_b    = ready ? B->frame : nullptr;
	}
	// What this vblank shows: the real frame at tau, a generated one between A and B, or the nearer real one.
	const double ta      = when(A), tb = B != nullptr ? when(*B) : ta;
	const bool   between = B != nullptr && tau > ta && tb > ta;
	const float  phase   = between ? static_cast<float>(std::min(1.0, (tau - ta) / (tb - ta))) : 0.0f;
	const bool  wanted  = between && phase > 0.08f && phase < 0.92f; // (near a real frame: that frame)
	if (between) {
		g_dyn.between++;
		g_dyn.wanted += wanted ? 1 : 0;
		g_dyn.gaps[std::min<uint64_t>(B->tick - A.tick, 4)]++;
	}
	Frame* generated = nullptr;
	bool   shown     = false;
	bool   dumping   = false;
	if (usable && ready && wanted) {
		if (command == nullptr) command = &present_scheduler.BeginCommand();
		generated        = frames.Acquire(extent, B->frame->image.format);
		generated->source_flags = B->frame->source_flags;
		generated->blank        = false;
		generated->fg_boundary  = 0;
		generated->Configure(graphic_ctx, extent, B->frame->image.format);
		generated->Transit(command->Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		if (mk) { // (MAKO FG reads its own history copies of A and B; its dumps are its own: KYTY_MAKO_FG_DUMP)
			EnsureView(*generated);
			shown = static_cast<bool>(generated->image.usage & vk::ImageUsageFlagBits::eStorage);
			if (shown) {
				mako->RecordOutputAt(command->Handle(),
				                     {generated->view, extent, B->frame->IsHdr(), B->frame->IsLinear(), generated->image.format, 0, generated->image.image},
				                     phase);
			}
		} else {
			B->frame->Transit(command->Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
			const FrameGen::Target ot {generated->image.image, generated->image.format, extent, generated->image.usage};
			shown   = (generated->image.usage & vk::ImageUsageFlagBits::eStorage) && fg->Generate(command->Handle(), bt, ot, phase);
			dumping = shown && fg->DumpRecord(command->Handle(), bt, ot);
		}
		generated->image.state = {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite, vk::ImageLayout::eGeneral};
	}
	if (command != nullptr) {
		const uint64_t tick = present_scheduler.Submit();
		if (mk) {
			mako->Submitted(tick);
		} else {
			fg->Submitted(tick);
		}
		if (dumping) { present_scheduler.Wait(tick); fg->DumpWrite(); }
		A.frame->present_tick = std::max(A.frame->present_tick, tick); // read by this submission
		B->frame->present_tick = std::max(B->frame->present_tick, tick);
		if (generated != nullptr) {
			generated->present_tick = tick;
		}
	}
	if (shown) {
		showed(A.time + static_cast<double>(phase) * (B->time - A.time), 1); // (in arrival time, whichever clock chose it)
		ShowFrame(generated);
		CountFgPresent(true);
		return true;
	}
	if (generated != nullptr) {
		g_dyn.priming++;
		frames.Release(generated);
	}
	Frame* real = !between || phase < 0.5f ? A.frame : B->frame;
	if (layers[0].frame == real) {
		showed(0, 2);
		return false;
	}
	showed(real == A.frame ? A.time : B->time, 0);
	ShowFrame(real);
	CountFgPresent(false);
	return true;
}

// Frame generation's cadence, every 5 s on stderr: generated and real frames presented.
static void CountFgPresent(bool generated) {
	static uint64_t gen = 0, real = 0;
	static auto     since = std::chrono::steady_clock::now();
	(generated ? gen : real)++;
	const auto now = std::chrono::steady_clock::now();
	if (const double s = std::chrono::duration<double>(now - since).count(); s >= 5.0) {
		std::fprintf(stderr, "[frame generation] %.1f s: %llu generated + %llu real presents (%.1f + %.1f per second)\n", s,
		             static_cast<unsigned long long>(gen), static_cast<unsigned long long>(real), gen / s, real / s);
		if (g_dyn.ticks != 0) {
			std::fprintf(stderr,
			             "[frame generation] dynamic: %llu ticks, %llu between frames (%llu wanted), gaps 1:%llu 2:%llu 3:%llu 4+:%llu; "
			             "%llu advances (%llu resets, %llu failed), %llu without guides, %llu priming; %llu frames, %llu untagged\n",
			             (unsigned long long)g_dyn.ticks, (unsigned long long)g_dyn.between, (unsigned long long)g_dyn.wanted,
			             (unsigned long long)g_dyn.gaps[1], (unsigned long long)g_dyn.gaps[2], (unsigned long long)g_dyn.gaps[3],
			             (unsigned long long)g_dyn.gaps[4], (unsigned long long)g_dyn.advances, (unsigned long long)g_dyn.resets,
			             (unsigned long long)g_dyn.advance_failed, (unsigned long long)g_dyn.no_guides, (unsigned long long)g_dyn.priming,
			             (unsigned long long)g_dyn.arrived, (unsigned long long)g_dyn.untagged);
			g_dyn = {};
		}
		gen = real = 0;
		since      = now;
	}
}

static double SteadySec();

// KYTY_MAKO_FG_DRAW_AHEAD (read once, on by default since 2026-12-18, 0 turns it off; MAKO FG's paced 2x only;
// PPSA38500: refreshes at the 8.33 ms minimum 36.9 -> 28.4 %, fps 47.39 against 47.62, n=3+3): the real frame's presenter pass
// (its swapchain image: the frame, the overlay layer, the system overlay) is drawn and submitted right after the
// generated frame is presented, queued behind the generated frame's own work, and at its time Present() only hands
// the image over (Shows). Without it the pass is submitted at that time and runs behind whatever the title queued
// since: in PPSA38500 the real frame reached the display 4.3 ms after Kyty presented it, against 2.4 ms from done for
// the generated frame (p50, n=1), and was then held the 8.33 ms minimum in 69 % of intervals. Skipped (the pass is
// drawn at its time as before) when no image can be had without waiting, for an animating system overlay, a direct
// flip, an HDR or size change. Uses the images drawn ahead outside frame generation (at most kAheadImages).
// KYTY_MAKO_FG_PACE_LEAD (read once, on by default since 2026-12-18, 0 turns it off; MAKO FG's paced 2x only; n=1): the real frame is asked for early by
// how late its Present() returned behind its time so far (smoothed, 0..2 ms; mako_lead), so it goes to the display at
// its time. Without it the present thread wakes at the time and then presents: in PPSA38500 Kyty's present returned
// 0.6-0.8 ms after the time (p50, 2026-12-18), and the real frame reached the display about 1 ms past midway.
static bool MakoPaceLead() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_MAKO_FG_PACE_LEAD");
		const bool  b = v == nullptr || *v == '\0' || v[0] == '1';
		if (b && MakoSwitches::Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: real frame asked for early by its measured lateness (KYTY_MAKO_FG_PACE_LEAD; 0 turns it off)\n");
		}
		return b;
	}();
	return on;
}

static bool MakoDrawAhead() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_MAKO_FG_DRAW_AHEAD");
		const bool  b = v == nullptr || *v == '\0' || v[0] == '1';
		if (b && MakoSwitches::Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: real frame's swapchain image drawn ahead (KYTY_MAKO_FG_DRAW_AHEAD; 0 turns it off)\n");
		}
		return b;
	}();
	return on;
}

// KYTY_MAKO_FG_PACE_LOG=<file> (diagnostic, read once, off by default): one line per MAKO FG pacing event, "<kind>
// <value>", times in CLOCK_MONOTONIC seconds (steady_clock), to line up with the kernel's vblank time stamps:
//  F <t>   a real frame taken for generation (TryMakoFrameGen)
//  G <t>   its generated frame presented (Present() returned)
//  D <t>   the generated frame seen done on the GPU (PendingFrameIn)
//  W <ms>  the real frame's wait from D
//  Q <t>   the present thread took the real frame (before Present())
//  R <t>   the real frame presented (Present() returned), followed by 1 on time or 0 early
//  T <t>, C <ticks> <kind>   the dynamic cadence, per tick: its time, then the content time shown (DynamicTick)
// At most 400000 lines; flushed every 256.
static void MakoPaceLog(char kind, double value, int extra) {
	static FILE* const file = [] {
		const char* path = std::getenv("KYTY_MAKO_FG_PACE_LOG");
		return path != nullptr && path[0] != '\0' ? std::fopen(path, "w") : nullptr;
	}();
	if (file == nullptr) {
		return;
	}
	static std::mutex mutex;
	static uint64_t   lines = 0;
	std::lock_guard   lock(mutex);
	if (lines >= 400000) {
		return;
	}
	if (extra >= 0) {
		std::fprintf(file, "%c %.6f %d\n", kind, value, extra);
	} else {
		std::fprintf(file, "%c %.6f\n", kind, value);
	}
	if (++lines % 256 == 0 || lines == 400000) {
		std::fflush(file);
	}
}

bool FrameGenPresenter::PresentPendingReal() {
	if (fg_real == nullptr) {
		if (fg_repeat && layers[0].frame != nullptr) {
			fg_repeat = false;
			Present();
			return true;
		}
		fg_repeat = false;
		return false;
	}
	CountFgPresent(false);
	auto& main = layers[0];
	if (main.frame != nullptr && main.frame != fg_real) {
		frames.Release(main.frame);
	}
	int          pace_on_time = -1;
	const double pace_due     = fg_gen_ready != 0 && fg_real_wait != 0 ? fg_gen_ready + fg_real_wait : 0;
	if (fg_real_wait != 0) { // (MAKO FG pacing: shown at its time, or early because the next flip came first)
		static uint64_t paced = 0, early = 0;
		const double    lead    = MakoPaceLead() ? mako_lead : 0.0;
		const bool      on_time = fg_gen_ready != 0 && SteadySec() >= fg_gen_ready + fg_real_wait - lead - 0.0005;
		MakoPaceLog('Q', SteadySec(), -1);
		pace_on_time            = on_time ? 1 : 0;
		(on_time ? paced : early)++;
		if ((paced + early) % 1200 == 0) {
			std::fprintf(stderr,
			             "[MAKO FG] pacing: %llu real frames at their time, %llu early (the next flip came first); interval %.1f ms, "
			             "generated frame done %.1f ms after its flip (smoothed); lead %.2f ms\n",
			             static_cast<unsigned long long>(paced), static_cast<unsigned long long>(early), mako_interval * 1000.0,
			             mako_latency * 1000.0, lead * 1000.0);
		}
	}
	main    = {fg_real, 0, false};
	fg_real = nullptr;
	fg_real_wait = 0;
	Present();
	if (pace_on_time >= 0) {
		const double done = SteadySec();
		MakoPaceLog('R', done, pace_on_time);
		if (MakoPaceLead() && pace_on_time == 1 && pace_due != 0) {
			// Asked for at due - lead; returned at `done`: move the lead by a tenth of what is left.
			mako_lead = std::clamp(mako_lead + 0.1 * (done - pace_due), 0.0, 0.002);
		}
	}
	return true;
}

// Called with present_mutex held and `real` this flip's main-bus frame (owned: busy).
bool FrameGenPresenter::TryFrameGen(Frame& real) {
	if (!FrameGen::Active() || FrameGen::Mako()) {
		fg.reset(); // off or paused: its FidelityFX contexts and images go (about 200 MB; RAM is scarce here)
	}
	if (!FrameGen::Active() || !FrameGen::Mako()) {
		mako.reset(); // (its program ends and the shared images go: about 3 frames' worth)
	}
	if (!FrameGen::Active()) {
		return false;
	}
	if (FrameGen::Mako()) {
		return TryMakoFrameGen(real);
	}
	if (fg == nullptr) {
		fg = FrameGen::NewGenerator(graphic_ctx);
	}
	static uint64_t fg_inputs = 0;
	if (++fg_inputs <= 3 || fg_inputs % 600 == 0) {
		std::fprintf(stderr, "[frame generation] input %llu: format=%u hdr=%u blank=%u usage=0x%x guides=%llu\n",
		             static_cast<unsigned long long>(fg_inputs), static_cast<unsigned>(real.image.format), real.IsHdr() ? 1u : 0u,
		             real.blank ? 1u : 0u, static_cast<unsigned>(static_cast<VkImageUsageFlags>(real.image.usage)),
		             static_cast<unsigned long long>(real.fg_boundary));
	}
	if (real.blank || !(real.image.usage & vk::ImageUsageFlagBits::eSampled)) {
		fg->Reset();
		return false;
	}
	fg->SetHdr(real.IsHdr());
	const vk::Extent2D extent {real.image.extent.width, real.image.extent.height};
	auto&              command = present_scheduler.BeginCommand();
	// (KYTY_PRESENT_GPU_TIMES) Frame generation's own GPU time: its inputs (Begin) and its interpolation (Record), the
	// diagnostic dump's copies left out. A frame Begin refuses leaves its record incomplete: counted as skipped.
	const uint32_t fg_ts = PresentGpuTimes::On() ? PresentGpuTimes::Get().Begin(graphic_ctx, command.Handle(), 2)
	                                             : PresentGpuTimes::kNone;
	real.Transit(command.Handle(), vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead);
	const FrameGen::Target source {real.image.image, real.image.format, extent, real.image.usage, real.fg_boundary, real.IsLinear()};
	Frame*                 generated = nullptr;
	bool                   shown     = false;
	bool                   dumping   = false;
	if (fg->Begin(command.Handle(), source)) {
		PresentGpuTimes::Get().Mark(command.Handle(), fg_ts, 1);
		generated        = frames.Acquire(extent, real.image.format);
		generated->source_flags = real.source_flags;
		generated->blank        = false;
		generated->fg_boundary  = 0;
		generated->Configure(graphic_ctx, extent, real.image.format);
		real.Transit(command.Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		generated->Transit(command.Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
		const FrameGen::Target output {generated->image.image, generated->image.format, extent, generated->image.usage};
		shown = (generated->image.usage & vk::ImageUsageFlagBits::eStorage) && fg->Record(command.Handle(), source, output);
		PresentGpuTimes::Get().Mark(command.Handle(), fg_ts, 2);
		dumping = shown && fg->DumpRecord(command.Handle(), source, output); // (diagnostic, KYTY_FRAMEGEN_DUMP)
		generated->image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
		                          vk::ImageLayout::eGeneral};
	}
	// (Submitted even when nothing was generated: the recorded transitions are the frames' tracked state.)
	const uint64_t tick = present_scheduler.Submit();
	fg->Submitted(tick);
	if (dumping) {
		present_scheduler.Wait(tick);
		fg->DumpWrite();
	}
	if (generated != nullptr) {
		generated->present_tick = tick;
	}
	if (!shown) {
		if (generated != nullptr) {
			frames.Release(generated);
		}
		fg_repeat = true; // (the caller presents `real` now; the next tick shows it again)
		return false;
	}
	auto& main = layers[0];
	if (main.frame != nullptr) {
		frames.Release(main.frame);
	}
	main = {generated, 0, false};
	Present();
	CountFgPresent(true);
	fg_real = &real;
	return true;
}

void FrameGenPresenter::EnsureView(Frame& frame) {
	if (frame.view != nullptr) {
		return;
	}
	vk::ImageViewCreateInfo view {};
	view.image            = frame.image.image;
	view.viewType         = vk::ImageViewType::e2D;
	view.format           = frame.image.format;
	view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	RequireVulkanSuccess(graphic_ctx.device.createImageView(&view, nullptr, &frame.view), "create frame image view");
}

// MAKO FG (picture/framegen/mako/generator.h): as TryFrameGen, the generated frame now and `real` at the next vblank. Two submissions:
// the real frame into the program's input (signalling its timeline), then, after the program was asked for the frame
// between it and the one before, the program's output into a presenter frame (waiting for the program on the GPU).
static double SteadySec() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool FrameGenPresenter::TryMakoFrameGen(Frame& real) {
	{
		// The real frames' interval (a gap over 250 ms, a pause or a load, starts over).
		const double now = SteadySec();
		const double gap = now - mako_last_real;
		mako_interval    = mako_last_real == 0 || gap > 0.25 ? 0 : mako_interval == 0 ? gap : 0.8 * mako_interval + 0.2 * gap;
		if (mako_interval == 0) mako_latency = 0;
		mako_last_real = now;
		fg_flip_t      = now;
		MakoPaceLog('F', now, -1);
	}
	// The variant row changed what runs (makoVariant.h): the generator is freed here and made anew below.
	if (const uint32_t e = MakoVariant::Epoch().load(std::memory_order_relaxed); e != mako_epoch) {
		if (mako != nullptr) {
			std::fprintf(stderr, "[MAKO FG] variant changed to %s during play: a new generator\n", MakoVariant::Value(MakoVariant::Current()));
			mako.reset();
		}
		mako_epoch = e;
	}
	if (mako == nullptr) NewMako();
	if (mako->Failed()) {
		MakoFailed();
		return false;
	}
	if (real.blank || !(real.image.usage & vk::ImageUsageFlagBits::eSampled)) {
		mako->Reset();
		return false;
	}
	const vk::Extent2D extent {real.image.extent.width, real.image.extent.height};
	Frame*             generated = frames.Acquire(extent, real.image.format);
	generated->source_flags      = real.source_flags;
	generated->blank             = false;
	generated->fg_boundary       = 0;
	generated->Configure(graphic_ctx, extent, real.image.format);
	if (!(generated->image.usage & vk::ImageUsageFlagBits::eStorage)) {
		frames.Release(generated);
		mako->Reset();
		return false;
	}
	EnsureView(real);
	EnsureView(*generated);
	const Picture::FrameGen::Mako::FrameRef source {real.view, extent, real.IsHdr(), real.IsLinear(), real.image.format, real.fg_boundary};
	auto&                        input = present_scheduler.BeginCommand();
	real.Transit(input.Handle(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	SubmitInfo     in_submit;
	const bool     recorded = mako->RecordInput(input.Handle(), source, &in_submit);
	const uint64_t in_tick  = present_scheduler.Submit(in_submit);
	mako->Submitted(in_tick);
	if (!recorded || !mako->Schedule()) {
		frames.Release(generated);
		// The first frame of a history only primes it: shown now and again at the next vblank, as a skipped FSR 3 one.
		fg_repeat = recorded && !mako->Failed();
		return false;
	}
	auto& output = present_scheduler.BeginCommand();
	generated->Transit(output.Handle(), vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eShaderWrite);
	SubmitInfo out_submit;
	mako->RecordOutput(output.Handle(), {generated->view, extent, real.IsHdr(), real.IsLinear(), generated->image.format, 0, generated->image.image}, &out_submit);
	generated->image.state = {vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite, vk::ImageLayout::eGeneral};
	const uint64_t tick    = present_scheduler.Submit(out_submit);
	mako->Submitted(tick);
	generated->present_tick = tick;
	auto& main              = layers[0];
	if (main.frame != nullptr) {
		frames.Release(main.frame);
	}
	main = {generated, 0, false};
	Present();
	MakoPaceLog('G', SteadySec(), -1);
	CountFgPresent(true);
	fg_real = &real;
	// Paced: half an interval from the generated frame's completion (mode 2 sets the midpoint once it is done, in
	// PendingFrameIn), at least a 120 Hz refresh, at most 50 ms.
	fg_real_wait = MakoSwitches::Paced() && mako_interval > 0 ? std::clamp(mako_interval * 0.5, mako_min_wait, 0.05) : 0;
	fg_gen_tick  = tick;
	fg_gen_ready = 0;
	if (fg_real_wait != 0 && MakoDrawAhead()) {
		DrawRealAhead(real);
	}
	return true;
}

double FrameGenPresenter::PendingFrameIn(double min_frame) {
	if (min_frame > 0) {
		const double w = std::clamp(min_frame + 0.0001, 0.004, 0.025);
		if (w != mako_min_wait && MakoSwitches::Selected()) {
			std::fprintf(stderr, "[MAKO FG] pacing: shortest wait %.2f ms (the display's shortest frame %.2f ms + 0.1)\n", w * 1000.0,
			             min_frame * 1000.0);
		}
		mako_min_wait = w;
	}
	if (fg_real == nullptr || fg_real_wait == 0) {
		return std::numeric_limits<double>::infinity();
	}
	const double now = SteadySec();
	if (fg_gen_ready == 0) {
		if (!present_scheduler.IsFree(fg_gen_tick)) {
			return 0.0005; // (asked again in 0.5 ms: the generated frame is still on the GPU)
		}
		fg_gen_ready = now;
		const double latency = now - fg_flip_t;
		if (MakoSwitches::PaceMode() == 2 && mako_latency > 0 && mako_interval > 0) {
			// Midway to the next generated frame: (interval + its latency - this latency) / 2, at least a 120 Hz refresh.
			fg_real_wait = std::clamp((mako_interval + mako_latency - latency) * 0.5, mako_min_wait, 0.05);
		}
		if (latency > 0 && latency < 0.1) {
			mako_latency = mako_latency == 0 ? latency : 0.9 * mako_latency + 0.1 * latency;
		}
		MakoPaceLog('D', now, -1);
		MakoPaceLog('W', fg_real_wait * 1000.0, -1);
	}
	return fg_gen_ready + fg_real_wait - (MakoPaceLead() ? mako_lead : 0.0) - now;
}

} // namespace Libs::Graphics
