#include "graphics/picture/run/frames.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/renderSize.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/frameFit.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/adapters/taa/rasterTaa.h"
#include "graphics/picture/adapters/testCopies.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/turns.h"
#include "graphics/picture/framegen/generatorChoice.h"
#include "graphics/picture/framegen/stage.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/emit.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/gpu/lateBuffer.h"
#include "graphics/picture/memory/lentMemory.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/run/workerHooks.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/titles/startPlan.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/imageLayout.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/sharedImages.h"

namespace NativeUpscaler {

namespace {
using Gpu::ProgramId;

bool ActiveWindow() { // (under g_mutex)
	static Control::Turns turns(g_switches.diagnostics.ab_seconds);
	return turns.Ours(MonoSec());
}
} // namespace

// ---- From a frame that a pass or a packet asked for to the work that is put into the game's commands (picture/adapters) ----
UpscalerImages RunsImages() {
	return {g_layout.region, g_layout.hlx};
}

namespace {
AdmissionFacts AdmissionNow() {
	AdmissionFacts f;
	f.chosen  = g_choices.Upscales();
	f.checked = g_title.Verified();
	f.run     = g_session.Now();
	// (which of a title's two last passes it draws decides how the upscaler is told about colours)
	f.starts_later = g_title.Profile().LastPassHasHdr() && g_choices.UpscalesAtLastPass() && !g_title.LastPassSeen();
	return f;
}
} // namespace

Admission AskRun(const Snapshot& s, const AdmissionFacts& f) {
	const Admission answer = Admit(f);
	// (on a thread of its own: an allocation on the translator could wait behind GPU work that waits for the commands it still owes)
	if (answer == Admission::Starts) (void)g_session.Start(ChosenNetwork, [copy = s] { return MakeRoom(copy) && InitDevice(copy); });
	return answer;
}

namespace {
FitRules RulesNow(const Snapshot& s) {
	const TitleProfile& P = g_title.Profile();
	return {.motion_rebuilt   = P.RebuildsMotion(),
	        .motion_in_rgba   = P.TaaIsDraw(),
	        .scene_format     = P.LastPassHasTable() ? g_title.LastPassScene().scene_format : 0u,
	        .masks_optional   = P.taa || s.stage == kPssrStage,
	        .output_as_target = g_fit_out_extent.load()};
}
void NoteMisfit(const FrameFit::TooSmall& t) {
	FitMisfit(t.output, t.need.w, t.need.h, t.have.w, t.have.h);
}
FrameFit FitNow(Snapshot& s) {
	SetExtents(s);
	return CheckFit(s, g_layout.region, RulesNow(s));
}
// Asked once a frame, of a running upscaler. What does not fit is noted: the images may have to grow, or the player to be told.
bool FitsRunning(Snapshot& s) {
	const FrameFit fit = FitNow(s);
	if (fit.too_small && g_fit.On()) NoteMisfit(*fit.too_small);
	if (fit.inputs_ok) g_fit.Fitted();
	return fit.ok;
}

// (without the switch the game's upscaler runs although its picture is replaced, to compare the two)
bool SkipWanted() {
	return g_switches.game_fsr3.skip && g_choices.Upscales();
}
// Whether the upscaler takes this frame: answered at the first of its passes, and kept so that the others agree. Its images are known by then,
// and are looked at here: a pass that was left out does not come back when the last one finds that they do not fit. g_mutex is held.
bool Decide(Snapshot& s) {
	if (s.use_hlx < 0) {
		AdmissionFacts f = AdmissionNow();
		if (Admit(f) == Admission::Takes) {
			f.in_window = s.stage == kLastPassStage || ActiveWindow(); // (asked at its TAA: LastPassCanTake)
			f.size_fits = s.n.render.w <= g_layout.region[kColor].w && s.n.render.h <= g_layout.region[kColor].h;
		}
		const Admission answer = AskRun(s, f);
		if (answer == Admission::TooLarge) NoteMisfit(WholeColour(s, g_layout.region));
		s.use_hlx = answer == Admission::Takes && FitsRunning(s) ? 1 : 0;
		g_misfits.Note(s.use_hlx == 1 || (answer != Admission::Takes && answer != Admission::TooLarge));
		// The game's upscaler gets its memory back when it is really wanted, not while a helper restarts for another network.
		if (s.use_hlx == 0 && g_pool.Away() && Upscale::GameUpscales(g_session.Now(), f.chosen)) PoolTakeSoon();
	}
	if (s.use_hlx == 1) g_session.NoteUse(); // (its first passes are gone, so it must get to its last)
	return s.use_hlx == 1;
}
bool Takes(Snapshot& s, Mode mode) {
	if (s.stage == kPssrStage) return mode == Mode::Hlx && g_session.Running();
	if (mode == Mode::Off || g_title.Calibrating() || !OutputsDecided()) return false;
	if (mode == Mode::Hlx) return Decide(s);
	// (a test mode: its buffer is there for good)
	return AskRun(s, {.chosen = true, .checked = true, .run = g_session.Now()}) == Admission::Takes && ActiveWindow();
}

// The game's upscaler has lent its memory, and Kyty's does not take the frame. Nothing would write the output then, and what the game draws
// over it (rain, particles) would pile up for seconds: the scene is stretched into it.
bool InsertStandIn(const std::shared_ptr<Snapshot>& s, const WriterChoice& choice, FrameTables& at, Boundary* out) {
	Decide(*s); // (asks for the memory when the game's upscaler is wanted again)
	out->id            = s->id;
	out->skip_dispatch = choice.drop_pass;
	if (choice.guides) g_guides.Emit(*s, at.slot, at.used, at.compute_ring, out->before);
	if (g_page.Page().Ready() && CanStretchScene(*s)) {
		const auto& output = s->res[kOutput].t;
		const Picture::Size size = Gpu::SizeOf(output);
		EmitPlainScale(out->before, at, at.Take(2), s->res[kColor].t, s->n.render, output, size);
		static std::atomic<uint64_t> n {0};
		if (n.fetch_add(1) % 300 == 0) {
			LogJson("{\"event\":\"stand_in\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"count\":%llu}",
			        static_cast<unsigned long long>(s->id), s->n.render.w, s->n.render.h, size.w, size.h, static_cast<unsigned long long>(n.load()));
		}
	}
	if (choice.guides && s->fg_set >= 0) {
		s->gated = false;
		OweFrame(s);
	}
	return true;
}

// Only the copies for frame generation, which are in `out` already: no gate, and the game's pass runs.
bool InsertGuidesOnly(const std::shared_ptr<Snapshot>& s, Boundary* out) {
	if (s->fg_set < 0) return false;
	out->gate     = 0;
	out->gate_ref = 0;
	s->gated      = false;
	if (s->early_guides) g_session.NoteUse(); // (they are copied from there)
	OweFrame(s);
	return true;
}

SceneFilter FilterOf(const Snapshot& s) {
	// The game's TAA would have averaged the scene's single-pixel noise away, which the upscaler keeps as detail: black specks in water, and
	// with 2 also the glints of one or two pixels. 0 keeps every pixel, thin wires and foliage among them.
	if (s.stage != kLastPassStage || !g_title.Profile().LastPassHasTable() || g_handover.TaaKept()) return SceneFilter::None;
	const int mode = g_choices.Now().despeckle;
	return mode == 0 ? SceneFilter::None : mode == 2 ? SceneFilter::Glints : SceneFilter::Specks;
}
InputPlan InputsOf(const Snapshot& s) {
	const TitleProfile& P = g_title.Profile();
	if (s.stage == kPssrStage) return {};
	return {.view_depth = P.ViewDepth(), .rebuilt = P.RebuildsMotion() ? &P.taa->rebuilt_motion->encoding : nullptr, .filter = FilterOf(s)};
}
OutputWay OutputOf(const Snapshot& s, const FrameFit& fit) {
	if (s.stage == kPssrStage) return fit.stretched ? OutputWay::Stretch : (s.pssr_pack & Pssr::kPackTonemap) != 0 ? OutputWay::Expand : OutputWay::Copy;
	const TitleProfile& P       = g_title.Profile();
	const bool          exposed = P.taa && (P.taa->IsDraw() || P.taa->numbers.output_scale.Valid() || g_title.AppliesExposure()); // (its TAA applies the exposure)
	return fit.stretched ? (exposed ? OutputWay::StretchTimesExposure : OutputWay::Stretch) : exposed ? OutputWay::TimesExposure : OutputWay::Copy;
}
// The images to the upscaler, and its picture to the game.
void InsertUpscaling(const std::shared_ptr<Snapshot>& s, const WriterChoice& choice, const FrameFit& fit, FrameTables& at, Boundary* out) {
	const bool packet = s->stage == kPssrStage;
	g_choices.OutputIs({s->dims[kOutput][0], s->dims[kOutput][1]});
	const InputPlan plan = InputsOf(*s);
	if (static FirstFew tell {1}; plan.filter != SceneFilter::None && Gpu::CopyFor(g_layout.region[kColor].format) == ProgramId::Copy4 && tell()) {
		LogJson("{\"event\":\"despeckle\",\"size\":[%u,%u],\"mode\":\"%s\"}", s->dims[kColor][0], s->dims[kColor][1],
		        plan.filter == SceneFilter::Glints ? "glint" : "speck");
	}
	EmitInputs(out->before, at, *s, RunsImages(), plan);
	if (s->stage != kLastPassStage) { // (the last pass reads the upscaler's own image)
		const OutputWay way = OutputOf(*s, fit);
		EmitOutput(out->after, at, *s, RunsImages(), way, packet || s->raster_history.present);
		if (packet) {
			if (way == OutputWay::Expand) g_pssr_outputs.Compressed(s->id);
			out->retire_id = s->id;
		}
	}
	out->skip_dispatch = choice.drop_pass;
	s->compute_ring    = at.compute_ring;
	OweFrame(s);
}
void InsertTestMode(const std::shared_ptr<Snapshot>& s, Mode mode, FrameTables& at, Boundary* out) {
	const TestMode test = mode == Mode::Probe ? TestMode::Probe : mode == Mode::Roundtrip ? TestMode::Roundtrip : TestMode::Passthrough;
	const uint32_t left_out = EmitTestCopies(out->before, out->after, at, *s, g_layout.region, RulesNow(*s), g_staging.va, test);
	for (unsigned i = 0; i < kResCount && s->id <= 4; i++) {
		if ((left_out >> i & 1u) != 0) {
			LogJson("{\"event\":\"skip_resource\",\"invocation\":%llu,\"name\":\"%s\"}", static_cast<unsigned long long>(s->id), kNames[i]);
		}
	}
	OweFrame(s);
}
} // namespace

// A frame gets its writer and its work. g_mutex is held from the question to OweFrame: a stop of the upscaler asks under the same lock
// whether a frame is owed. `reader`: the pass that the work goes before is not the one that is replaced, it reads its result. False: nothing is inserted.
bool InsertFrame(const std::shared_ptr<Snapshot>& s, bool compute_ring, bool reader, Boundary* out) {
	const Mode mode   = g_choices.Mode();
	const bool packet = s->stage == kPssrStage;
	WriterFacts f;
	f.way                = packet ? Way::Packet : s->stage == kLastPassStage ? Way::LastPass : Way::InPlace;
	const auto images    = (packet ? g_guides.ForPackets() : g_title.Verified()) ? g_guides.ImagesFor(s->n.output) : Gpu::LateBuffer::Use {}; // (until the copies are written)
	f.guides             = images && g_page.Page().Ready();
	f.takes              = Takes(*s, mode);
	f.fits               = f.takes; // (looked at below: there are images to compare with only then)
	f.pass_has_no_memory = g_pool.Away();
	f.passes_dropped     = s->passes_dropped;
	f.pass_must_run      = reader || !(g_title.Profile().TaaIsDraw() || SkipWanted()); // (the comparison is not offered for a TAA that is a draw)
	WriterChoice choice  = ChooseWriter(f);
	FrameTables  at {g_page.Page(), static_cast<uint32_t>(s->id % kSlots), compute_ring};
	SetExtents(*s); // (before anything is copied from the frame, for whoever writes it)
	if (!packet && choice.writer == Writer::PlainScale) return InsertStandIn(s, choice, at, out);
	if (choice.writer != Writer::Upscaler && !choice.guides) return false;

	FrameFit fit;
	if (f.takes && mode == Mode::Hlx) {
		fit    = FitNow(*s);
		f.fits = fit.ok; // (Decide has asked the same for a frame of passes; for a packet nobody has)
		choice = ChooseWriter(f);
	}
	out->id       = s->id;
	out->gate     = reinterpret_cast<uint64_t>(&g_gates[at.slot]);
	out->gate_ref = static_cast<uint32_t>(s->id);
	if (choice.guides) g_guides.Emit(*s, at.slot, at.used, compute_ring, out->before);
	if (choice.writer != Writer::Upscaler) return InsertGuidesOnly(s, out);
	if (mode == Mode::Hlx) {
		InsertUpscaling(s, choice, fit, at, out);
	} else {
		InsertTestMode(s, mode, at, out);
	}
	return true;
}

namespace {
// ---- A TAA whose result a last pass shows (picture/adapters/composite): the scene is handed on, the upscaler works at the last pass ----
// The game renders at another size than the upscaler was made for: it starts again at that one, and the game's TAA stays meanwhile.
void FollowRenderSize(Picture::Size render, bool whole) {
	const int          seen = Titles::LevelOfSize(render);
	std::optional<int> to;
	const char*        event = "rr_composite_follow";
	int                from  = 0;
	if (auto& written = g_title.Written(); written.TwoModes()) {
		from = written.Now();
		if (written.Follow(seen)) to = seen;
	} else if (g_switches.taa.follow_size && g_title.Plan().applied && g_title.Verified()) {
		const auto now = g_choices.Now();
		event          = "composite_follow_live";
		from           = now.level;
		to             = g_render_size.Live(seen, from, Titles::LevelOfOutput(Control::TargetLines(now)), whole);
	}
	if (!to) return;
	g_choices.RenderAt(*to);
	if (g_session.Running()) RequestHlxStop();
	LogJson("{\"event\":\"%s\",\"from\":%d,\"to\":%d,\"render\":[%u,%u]}", event, from, *to, render.w, render.h);
}
// Whether the last pass will be able to give this frame to the upscaler: a TAA that is dropped for nothing shows a jittering scene.
bool LastPassCanTake(const Snapshot& s) {
	const auto&         output = s.res[kOutput].t;
	const Picture::Size render = s.n.render;
	const bool          whole  = render == Gpu::SizeOf(output); // (the TAA scales nothing itself)
	FollowRenderSize(render, whole);
	const auto level = Titles::LevelSize(g_choices.Now().level);
	const bool ours  = render == level;
	auto       run   = AdmissionNow();
	if (ours && whole && Admit(run) == Admission::Takes) run.in_window = ActiveWindow(); // (the frame keeps the answer: Decide)
	if (ours && whole && AskRun(s, run) == Admission::Takes) {
		g_render_size.EndRefusals();
		return true;
	}
	if (ours || !g_title.Verified()) {
		g_render_size.EndRefusals();
		return false;
	}
	if (static FirstFew tell {3}; tell()) {
		LogJson("{\"event\":\"composite_route_waits\",\"why\":\"render size is not the preset's\",\"render\":[%u,%u],\"preset\":[%u,%u]}", render.w, render.h,
		        level.w, level.h);
	}
	g_render_size.Refused(render);
	return false;
}
// Depth, motion and the mask into the upscaler's images now.
Composite::Copies EarlyCopies(const Snapshot& s, const FrameTables& at, Boundary* out) {
	const auto copies = g_switches.taa.early_guides ? Composite::PossibleCopies(s, g_layout.region, g_title.ExactInputs() != nullptr) : Composite::Copies {};
	if (!copies.guides) return copies;
	EmitEarlyGuides(out->before, at, s, RunsImages(), InputsOf(s));
	if (copies.mask) EmitEarlyMask(out->before, at, s, RunsImages());
	// No gate shows that these copies are under way: with KYTY_HLX_DEFER_FREE the translator marks their end.
	out->early_copies = s.id;
	g_session.NoteUse();
	if (static FirstFew tell {2}; tell()) {
		LogJson("{\"event\":\"early_guides\",\"invocation\":%llu,\"render\":[%u,%u]}", static_cast<unsigned long long>(s.id), s.n.render.w, s.n.render.h);
	}
	return copies;
}
// At the TAA. The game's later passes work at the render size, so nothing is upscaled here: the TAA's place is taken by a copy of the scene
// with its exposure, or the TAA stays when a later pass needs what it writes. g_mutex is held.
bool HandOver(const std::shared_ptr<const Snapshot>& taa, bool compute_ring, Boundary* out) {
	const Snapshot& s = *taa;
	// (the strict rules want exact copies, made in the order of the graphics ring, where the last pass is)
	const bool  strict = g_title.ExactInputs() != nullptr;
	WriterFacts f;
	f.way                     = Way::HandOver;
	f.takes                   = LastPassCanTake(s);
	f.fits                    = f.takes && (!strict || (!compute_ring && g_switches.taa.early_guides && Composite::ExactCopies(s, g_layout.region)));
	f.game_resolves           = f.fits && (CompositeKeepsTaa() || s.keep_taa);
	const WriterChoice choice = ChooseWriter(f);
	if (choice.writer != Writer::LaterPass) return false;
	const FrameTables at {g_page.Page(), static_cast<uint32_t>(s.id % kSlots), compute_ring};
	g_handover.Arm(taa, EarlyCopies(s, at, out), !choice.drop_pass);
	const uint32_t rank = g_switches.taa.glint_rank; // (before the game's bloom spreads single bright pixels)
	Gpu::Words     copy;
	EmitSceneCopy(copy, at, s, rank); // (its table is written in any case: without the dispatch nothing reads it)
	if (!choice.drop_pass) return !out->before.empty();
	if (static FirstFew tell {1}; rank != 0 && tell()) {
		LogJson("{\"event\":\"glint_filter\",\"rank\":%u,\"render\":[%u,%u]}", rank, s.n.render.w, s.n.render.h);
	}
	out->before.insert(out->before.end(), copy.begin(), copy.end());
	out->skip_dispatch = true;
	return true;
}

// The frame that waits for this packet and shader.
std::shared_ptr<Snapshot> Claim(uint64_t packet, uint64_t shader) {
	const auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](const auto& s) { return s->packet == packet && s->shader == shader; });
	if (it == g_pending.end()) return nullptr;
	auto s = *it;
	g_pending.erase(it);
	if (s->job_packets[0] != 0) g_upscale_calls.fetch_add(1, std::memory_order_release);
	return s;
}
bool TakeFrame(uint64_t packet, uint64_t shader, bool compute_ring, bool reader, Boundary* out) {
	if (!g_choices.Offered()) return false;
	std::lock_guard lock(g_mutex);
	const auto      s = Claim(packet, shader);
	if (s == nullptr) return false;
	kEmulator.picture_made(*s);
	if (s->for_last_pass) return HandOver(s, compute_ring, out);
	return InsertFrame(s, compute_ring, reader, out);
}
} // namespace

uint64_t RefDoneAddr(uint64_t id, bool compute) {
	return g_images.Mark(compute ? Upscale::Reader::Compute : Upscale::Reader::Graphics, id);
}
uint64_t EarlyCopiesDoneAddr(uint64_t id, bool compute) {
	return g_images.Mark(compute ? Upscale::Reader::EarlyCompute : Upscale::Reader::EarlyGraphics, id);
}
uint64_t StallStampAddr(uint64_t id, unsigned which) {
	if (!g_switches.diagnostics.stall || !g_page.Page().Ready()) return 0;
	return g_page.Page().Va() + kStamps + (id % kSlots) * 16u + which * 8u;
}

bool SkipFsr3Dispatch(uint64_t packet) {
	if (!SkipWanted() && !g_pool.Away()) return false;
	std::lock_guard guard(g_mutex);
	const auto drops = [](Snapshot& s) { return s.passes_dropped = true; };
	// A TAA whose result a later pass converts: the upscaler takes that pass's place, and then nobody reads what the TAA itself writes.
	if (g_title.Profile().taa && g_title.Profile().taa->converter && g_consumer_taa != nullptr && g_consumer_taa->packet == packet) {
		return SkipWanted() && !g_title.Calibrating() && Decide(*g_consumer_taa) && drops(*g_consumer_taa);
	}
	for (auto& s: g_pending) {
		if (std::find(s->job_packets.begin(), s->job_packets.begin() + 3, packet) == s->job_packets.begin() + 3) continue; // (the last one: TakeBoundary)
		if (SkipWanted() && Decide(*s)) return drops(*s);
		if (!g_pool.Away()) return false;
		if (s->use_hlx < 0) Decide(*s); // (asks for the memory when the game's upscaler is wanted again)
		return drops(*s);               // no pass of it may run without
	}
	return false;
}

bool TakeBoundary(uint64_t packet, uint64_t shader, bool compute_ring, Boundary* out) {
	return TakeFrame(packet, shader, compute_ring, g_title.Profile().TaaIsDraw(), out);
}

// A TAA that is a draw: replaced at the draw itself, once the pass that reads its result has shown how it reads it.
bool TakeRasterBoundary(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t have,
                        uint64_t output, uint64_t history, uint32_t w, uint32_t h, Boundary* boundary) {
	const auto run = g_session.Now(); // (a stop is no reason to refuse: frame generation still gets this frame's guides)
	if (!TaaRasterShaderMatch(ps) || !g_choices.Upscales() || !g_title.Verified() || !Upscale::IsUp(run) || run.failed != Upscale::FailedAt::None ||
	    (have & 0xffffu) != 0xffffu) {
		return false;
	}
	const auto kept  = Taa::WrittenHistory(ud, have, g_title.Profile().taa->draw_history, history, {w, h});
	const auto shown = kept ? TheTaa().Raster().CanReplace(output, {w, h}, *kept) : std::nullopt;
	if (!shown) return false;
	const uint64_t consumer = shown->reader;
	uint32_t       consumer_ud[16] {};
	std::memcpy(consumer_ud, shown->result.fields, 32);
	TaaCapture(packet, consumer, consumer_ud, 0xffu, false);
	if (!TakeFrame(packet, consumer, false, false, boundary)) return false;
	boundary->skip_dispatch = boundary->gate != 0; // (only the upscaler replaces a draw: without a gate the draw runs, over what was put before it)
	static std::atomic<unsigned> replacements {0};
	if (boundary->skip_dispatch && replacements.fetch_add(1) % 600 == 0) {
		LogJson("{\"event\":\"raster_taa_replaced\",\"invocation\":%llu}", static_cast<unsigned long long>(boundary->id));
	}
	return true;
}

namespace {
bool InputUnusable() { // (a check that gave up can still pass later)
	return (g_title.Check().GaveUp() && !g_title.Verified()) || (JitterRefused() && !g_title.Calibrating());
}
bool UpscalerAhead() {
	const auto run  = g_session.Now();
	const bool busy = Upscale::Busy(run, g_choices.Upscales()); // (a start that failed is over)
	if (!busy || !Upscale::MayStart(run)) return busy;
	// Still to be asked for. Not one that cannot come here, or not in this scene: frame generation would wait for it for ever.
	if (g_title.PssrSession()) return g_guides.Chosen().maker == Picture::FrameGen::Maker::None || g_guides.ForPackets(); // (Pssr::Reason::Settings)
	return !InputUnusable() && !(g_title.OnlySdrIsKnown() && g_title.WasToldHdr()) && !(g_choices.UpscalesAtLastPass() && g_render_size.RefusedSize() != Picture::Size {});
}
} // namespace

Picture::FrameGen::Stage::Facts FgFacts() {
	return {.upscaler_ahead = UpscalerAhead(), .measuring = g_title.Calibrating(), .unusable = !g_title.PssrSession() && InputUnusable()};
}

} // namespace NativeUpscaler
