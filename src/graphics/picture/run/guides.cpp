#include "graphics/picture/run/guides.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/guideCopy.h"
#include "graphics/picture/adapters/hud/displayTarget.h"
#include "graphics/picture/adapters/hud/hdrHud.h"
#include "graphics/picture/adapters/hud/hudless.h"
#include "graphics/picture/adapters/hud/ways.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/fallbackStore.h"
#include "graphics/picture/control/frameGenStatus.h"
#include "graphics/picture/control/fsr3Settings.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/framegen/guideLayout.h"
#include "graphics/picture/framegen/roleImages.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/framegen/stageState.h"
#include "graphics/picture/gpu/lateBuffer.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/status.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/frame.h"

namespace NativeUpscaler {

namespace {
// With MAKO FG the switch KYTY_MAKO_FG_GUIDE_LINES takes the place of the 720 lines: it builds its flow at the size of the guides. A 1080p render
// gets 960x540 at 720 and 1920x1080 at 1080 (guideLayout.h), which costs planes of 2.2 times the size and a flow tensor of 66 MB instead of 17.
uint32_t GuideLines(bool mako) {
	return Guides::GuideLines(g_title.Calibrating(), g_title.Profile().framegen.guide_lines, mako ? g_switches.framegen.mako_lines : 0u);
}
Guides::Choice FgChoiceOf(FrameGenMode m) {
	if (m == FrameGenMode::Off) return {};
	if (IsMako(m)) return {Guides::Maker::Mako, m == FrameGenMode::MakoDynamic, kEmulator.mako_variant()};
	return {Guides::Maker::Fsr3, m == FrameGenMode::Fsr3Dynamic};
}
} // namespace

Guides::Choice FgChoice() { return FgChoiceOf(g_choices.Now().framegen); }
// The guide planes. MAKO FG's program reads none, Kyty's runtime for its model (KYTY_MAKO_FG_VARIANT=flow or game: makoVariant.h) does.
bool FgReadsGuides(const Guides::Choice& c) {
	return c.maker == Guides::Maker::Fsr3 || (c.maker == Guides::Maker::Mako && Picture::Control::Mako::LocalSelected());
}

namespace {
bool FgGuidesWanted() { // by the player's choice, whether it may run now or not
	return FgReadsGuides(FgChoice()) || g_title.Calibrating();
}
// The guide buffer for a title that renders at most `render` and shows `output`. A profile with a calibration gets two more planes, for its
// luminance; with KYTY_FRAMEGEN_TRIM_CAL_PLANES=1 (dmorazasanchez, 4ef35f53: 45 MiB at 720 lines) only while it still measures.
Guides::GuideAsk FgGuideAsk(bool mako, Picture::Size render, Picture::Size output) {
	return {.render      = render,
	        .lines       = GuideLines(mako),
	        .sets        = Guides::kSets,
	        .planes      = (g_switches.framegen.trim_planes ? g_title.Calibrating() : g_title.Profile().calibration.has_value()) ? 4u : 2u,
	        .without_hud = Hud::HasWay(g_title.Profile()) ? output : Picture::Size {}};
}
// The most the title renders at: what the chosen preset fixes, else the output (its own dynamic resolution goes up to it).
Picture::Size FgRenderSize(Picture::Size output) {
	const auto level = Titles::LevelSize(g_choices.Now().level); // (presets apply to 4K output only: titles/resolutionTable.h)
	return output == Titles::kFullOutput && level.w != 0 ? level : output;
}
} // namespace

// The stage's hooks. `seen`: the output of the game's frames, 0 x 0 before the first.
Guides::Stage::Plan FgPlan(const Guides::Choice& choice, Picture::Size seen) {
	const bool    hud    = Hud::HasWay(g_title.Profile());
	Picture::Size output = seen != Picture::Size {} ? seen : Titles::kFullOutput;
	// (a picture without HUD is as large as the display, which can be larger than the output of the first frame)
	if (hud) output = {std::max(Titles::kFullOutput.w, output.w), std::max(Titles::kFullOutput.h, output.h)};
	Guides::Stage::Plan p;
	if (choice.maker == Guides::Maker::None || FgReadsGuides(choice)) p.guides = FgGuideAsk(choice.maker == Guides::Maker::Mako, FgRenderSize(output), output);
	if (choice.maker == Guides::Maker::None) p.guides->without_hud = {}; // (a calibration looks at the planes alone)
	p.generator = {.choice = choice, .program = choice.maker == Guides::Maker::Mako && !Picture::Control::Mako::LocalSelected(), .output = output, .without_hud = hud};
	if (choice.maker == Guides::Maker::Fsr3) p.generator.fsr3 = Control::ReadFsr3Settings(); // (as the presenter will for the generator)
	if (choice.maker == Guides::Maker::Mako && !p.generator.program) p.generator.mako = Control::Mako::ReadRuntimeSettings();
	if (hud && Hud::WaysFor(g_title.Profile(), {.upscaler_draws = CompositeRouteWanted(), .hdr = g_title.LastPassIsHdr(), .display_copies = true}).hdr) {
		p.more = Hud::BufferBytes(output); // (HdrHud's copy)
	}
	return p;
}
// The player's rows follow the stage's state.
void FgTell() {
	static std::mutex told;
	std::lock_guard   lock(told); // (before the state is read: of two threads with two changes the later one tells the later state)
	const auto        rows = Control::FrameGenShortfalls(g_fg_stage.Now(), FrameGenName(g_choices.Now().framegen), g_fg_stage.Trouble());
	Report("framegen", rows.failed);
	Report("framegen_pause", rows.waits);
}
bool FgWanted() { // it has leave to run: frames are copied for it
	return g_fg_stage.Runs();
}
// The guide buffer for the copies of this frame, for as long as they are written.
Gpu::LateBuffer::Use FgImagesFor(const Snapshot& s) {
	return FgGuidesWanted() ? g_fg_stage.GuidesFor(s.n.output) : Gpu::LateBuffer::Use {};
}
// This frame's depth and motion vectors for frame generation, and for a calibration. Caller holds g_mutex.
void FgEmit(Snapshot& s, uint32_t slot, unsigned& table, bool compute_ring, std::vector<uint32_t>& ib) {
	const GuideCopy::Needs needs {.title          = g_title.Profile(),
	                              .lines          = GuideLines(IsMako(g_choices.Now().framegen)),
	                              .depth_inverted = (FgDepthFlags() & kDepthInverted) != 0,
	                              .luminance      = g_title.Calibrating()};
	g_guide_copy.Emit(s, needs, slot, table, compute_ring, ib);
}

// From the worker: the boundary's EOP passed (the copies are in memory) or the boundary was abandoned.
void FgComplete(int k, bool reached) {
	const bool calibrating = g_title.Calibrating(); // (frame generation waits for it: the set is free again when it has been read)
	if (reached && calibrating) {
		if (auto sample = g_guide_copy.Sample(k)) g_title.Calibration().AddPicture(std::move(*sample));
	}
	if (!reached) {
		g_fg.sets.Lost(k);
	} else if (calibrating) {
		g_fg.sets.Drop(k);
	} else {
		g_fg.sets.Complete(k);
	}
}

// ---- frame generation's picture without HUD (graphics/picture/adapters/hud; its ways.h says which way a title has) ----
bool HudCopyRefused() { return g_hdr_hud.CopyState() == Gpu::LateBuffer::Phase::Failed; } // (not after a stop: that closes it)

namespace {
// The ways there are now, none while frame generation does not want the picture. While it is there, so is the buffer the picture goes to.
struct HudNow {
	Gpu::LateBuffer::Use images;
	Hud::Ways            ways;
	explicit HudNow(Gpu::LateBuffer::Use entered): images(std::move(entered)) {
		if (!images || !FgHudlessWanted()) return;
		ways = Hud::WaysFor(g_title.Profile(), {.upscaler_draws = CompositeRouteWanted(), .hdr = g_title.LastPassIsHdr(), .display_copies = g_switches.framegen.hudless_display});
	}
	HudNow(): HudNow(g_fg.Enter()) {}
};
} // namespace

// TakeComposite: `picture` is the upscaler's of frame `id`, which the title's last pass draws. (The title's own orientation: the pass's explicit
// U transform undoes the vertex shader's mirroring.)
void EmitHudless(const Gpu::Texture& picture, uint64_t id, std::vector<uint32_t>& ib, bool encoded) {
	if (const HudNow now; now.ways.upscaled) g_hudless.CopyUpscaled(g_title.Profile(), picture, id, encoded, ib);
}

bool FgHudlessWanted() {
	return FgWanted() && g_fg.HasPictures();
}
bool FgHudlessShaderMatch(uint64_t ps) {
	return FgHudlessWanted() && g_hudless.IsComposite(g_title.Profile(), ps, g_title.LastPassIsHdr());
}
bool FgHudlessDraw(uint64_t ps, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	const HudNow now;
	return now.ways.scene && g_hudless.CopyScene(g_title.Profile(), ps, ud, have, ib);
}
bool FgHudlessReplayDraw(uint64_t ps, const Hud::DisplayTarget& target, const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint32_t* first_register) {
	const HudNow now;
	if (!now.ways.replay || !FgHudlessShaderMatch(ps) || !g_hudless.EmptyHud(g_title.Profile(), target, ud, have, ib)) return false;
	*first_register = g_title.Profile().framegen.without_hud->hud_register;
	return true;
}
bool FgHudlessDisplayWanted(uint64_t ps) {
	const HudNow now;
	return now.ways.display && FgHudlessShaderMatch(ps) && g_hudless.ComesBeforeHud(g_title.Profile(), ps);
}
bool FgHudlessDisplayCopy(const Hud::DisplayTarget& target, std::vector<uint32_t>& ib) {
	const HudNow now;
	return (now.ways.replay || now.ways.display || now.ways.hdr) && g_hudless.CopyDisplay(g_title.Profile(), target, ib);
}
bool FgHdrReplayWanted() {
	return HudNow().ways.hdr;
}
bool FgHdrUiSnapshot(uint64_t ps, uint64_t target, uint32_t w, uint32_t h, uint32_t format, bool dcc, std::vector<uint32_t>& ib) {
	const HudNow now;
	return now.ways.hdr && g_hdr_hud.SaveScene(g_title.Profile(), ps, {.base = target, .size = {w, h}, .format = format, .dcc = dcc}, ib);
}
bool FgHdrUiBlendReplay(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib, uint64_t* cb_base) {
	*cb_base = FgHasHudless() ? g_hdr_hud.EmptyHud(g_title.Profile(), ud, have, ib) : 0;
	return *cb_base != 0;
}
bool FgHdrReplayDraw(const uint32_t* ud, uint32_t have, std::vector<uint32_t>& ib) {
	const HudNow now;
	return now.ways.hdr && g_hdr_hud.ReplaceScene(g_title.Profile(), ud, have, ib);
}

FrameGenMode FrameGen() {
	return g_choices.Now().framegen;
}
bool FgHasHudless() {
	return Hud::HasWay(g_title.Profile());
}
uint32_t FgDepthFlags() {
	uint32_t   flags      = 0;
	const bool calibrated = g_title.MeasuredFlags(&flags);
	return DepthFlags(g_title.Profile(), calibrated ? std::optional(flags) : std::nullopt,
	                  PssrFrameGen() ? std::optional(g_pssr_flags.load(std::memory_order_relaxed)) : std::nullopt);
}
bool FrameGenRuns() { return g_fg_stage.Now().state == Guides::State::Running; }
std::string FrameGenStatus() { return Control::FrameGenWaitsFor(g_fg_stage.Now()); }
int FrameGenCostMiB(FrameGenMode m) { return static_cast<int>(g_fg_stage.CostMiB(FgChoiceOf(m))); }
Guides::Grant FgAllowed() { return g_fg_stage.Allowed(FgChoice()); }
bool FgHold(const Guides::Grant& grant) { return g_fg_stage.Hold(grant); }
void FgLetGo() { g_fg_stage.LetGo(); }
void FgWorked() { g_fg_stage.Worked(); }
void FgWorks() { g_fg_stage.Works(); }
void FgBroke(const char* why) { g_fg_stage.Broke(why); }
void FgLost(const Guides::Grant& grant) { g_fg_stage.Lost(grant); }
void FgFramesAre(Picture::Size size) { g_fg_stage.FramesAre(size); }
int FgBufferFd(uint64_t* size, uint64_t* generation) {
	return g_fg.File(size, generation);
}

bool FgTake(uint64_t after, FgFrame* out, uint64_t want) {
	if (g_fg.Take(after, want, out)) return true;
	if (want == Picture::FrameGen::kNoGuides) return false; // (no miss: the flip has none)
	static Picture::FirstFew misses {12};
	if (misses()) {
		LogJson("{\"event\":\"framegen_miss\",\"want\":%llu,\"after\":%llu,\"last_boundary\":%llu,\"sets\":[%s]}", static_cast<unsigned long long>(want),
		        static_cast<unsigned long long>(after), static_cast<unsigned long long>(g_last_boundary.load()), g_fg.sets.Describe().c_str());
	}
	return false;
}
void FgRelease(int set) {
	g_fg.sets.Release(set);
}

namespace {
// The generators that work with PSSR: MAKO's in Kyty's own runtime, and FSR 3. Both take the packet's depth and motion.
bool PssrMakoFg() {
	return IsMako(g_choices.Now().framegen) && Picture::Control::Mako::LocalSelected() && g_title.PssrSession();
}
} // namespace

bool PssrFsr3Fg() {
	const auto m = g_choices.Now().framegen;
	return (m == FrameGenMode::Fsr3 || m == FrameGenMode::Fsr3Dynamic) && g_title.PssrSession();
}

bool PssrFrameGen() {
	return PssrMakoFg() || PssrFsr3Fg();
}

} // namespace NativeUpscaler
