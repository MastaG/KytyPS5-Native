
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <tuple>
#include <utility>

#include "graphics/picture/adapters/calibration/calibrator.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/adapters/taa/diagnostics.h"
#include "graphics/picture/adapters/taa/keepTaa.h"
#include "graphics/picture/adapters/taa/run.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/facts/titleProfile.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)

Taa::Diagnostics::Options DiagnosticsWanted(const Control::Diagnostics& d) {
	Taa::Diagnostics::Options o {.log_images = d.log_shaders, .images_of = d.table_of, .find_image = d.find_image, .find_size = d.find_size,
	                             .log_render = d.log_render};
	if (d.find_size_in) std::tie(o.scan_from, o.scan_to) = *d.find_size_in;
	return o;
}
} // namespace

// ---- A game's own TAA (picture/adapters/taa) ---------------------------------------------------------------------
// The adapter finds the pass and reads it; what it found is handed on from here: to the boundary at that very dispatch, to the later pass
// that converts the TAA's result, or to the last pass of the frame. All under mutex_.

// KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1: the game's TAA always runs, and the upscaler takes its result at the last pass, with no jitter.
// KYTY_UPSCALER_KEEP_TAA_HASHES=1: only while a pass runs that the profile lists (keep_taa_shader_hashes). KYTY_UPSCALER_KEEP_TAA_LOG=1 logs
// the passes there are. All for a last pass that reads a table.
Taa::KeepTaa& Frames::KeepTaa() {
	return keep_taa_.Get([this] {
		const auto& switches = title_.Switches();
		const bool  table    = title_.Profile().LastPassHasTable();
		const auto  pass     = title_.Profile().last_pass.value_or(Facts::LastPass {});
		return Taa::KeepTaa({.always     = table && switches.taa.keep_always,
		                     .by_pass    = table && switches.taa.keep_by_pass,
		                     .passes     = pass.keep_taa,
		                     .hdr_passes = pass.keep_taa_hdr,
		                     .log        = table && switches.diagnostics.log_keep_taa});
	});
}

void Frames::TaaIndirect(uint64_t shader, bool compute_ring) {
	if (title_.Profile().taa && Taa().Indirect(shader, compute_ring)) idle_.Asked();
}
UpscaleCalls Frames::CallsBy() {
	if (title_.Profile().taa) return title_.Profile().TaaIsDraw() || title_.PssrSession() ? UpscaleCalls::None : UpscaleCalls::ByShader;
	return choices_.Offered() ? UpscaleCalls::ByPacket : UpscaleCalls::None;
}
bool Frames::BeginsCall(uint64_t shader) { return CallsBy() == UpscaleCalls::ByShader && Taa().RoleOf(shader) == Taa::Adapter::Role::Taa; }
uint32_t Frames::CallPackets(uint64_t* packets, uint32_t room) {
	const QuietLock lock(mutex_);
	uint32_t        n = 0;
	for (const auto& s: pending_) {
		if (n < room && s->job_packets[0] != 0) packets[n++] = s->job_packets[0];
	}
	return n;
}

void Frames::MayKeepTaa(uint64_t shader, bool dispatch) {
	auto& keep = KeepTaa();
	if (!keep.Watching()) return;
	keep.Saw(shader, dispatch, {.hdr = title_.LastPassIsHdr(), .hdr_from_pass = title_.LastPassSeen(), .taa_runs = Taa().Runs()});
}

// ---- The TAA adapter ----
Taa::Adapter& Frames::Taa() {
	return taa_.Get([this] {
		const auto&           switches = title_.Switches();
		Taa::Adapter::Options o {.jitter_measured_at = switches.taa.jitter_measured_at,
		                         .log_shaders        = switches.diagnostics.log_shaders,
		                         .diagnostics        = DiagnosticsWanted(switches.diagnostics),
		                         .began              = emulator_.call_began};
		return Taa::Adapter(title_.Profile(), o, title_.Calibration());
	});
}

void Frames::Queue(FramePtr s) {
	if (pending_.size() >= 32) pending_.pop_front();
	pending_.push_back(std::move(s));
	ForgetOldStrays(); // (nobody asks for them any more once the passes are not dropped)
	FramesWait();
}
// The TAA pass has been seen: this is the game its profile was made for.
void Frames::FirstTaaRun() {
	std::call_once(taa_seen_, [this] {
		LogJson("{\"event\":\"fingerprint\",\"ok\":1,\"profile\":\"%s\",\"taa_shader\":\"0x%016llx\"}", title_.Profile().title.c_str(),
		        static_cast<unsigned long long>(title_.Profile().taa->shader));
		choices_.Load();
		title_.RunsCode(Title::Code::Profiled);
	});
}
Taa::Adapter::Route Frames::TaaRoute() const {
	const auto* exact = title_.ExactInputs(); // (for an upscaler, not for one that has failed or waits for memory: then the frames are as with the game's own)
	const bool  asks  = choices_.Upscales() && !title_.Calibrating() && upscaler_.Session().Now().failed == Upscale::FailedAt::None;
	return {.exact          = asks ? exact : nullptr,
	        .creation_flags = upscaler_.Flags()};
}
void Frames::TakeRun(const Taa::Run& run, Frame s, WrittenNow written) {
	const QuietLock lock(mutex_);
	// (with the upscaler only the frames it takes count: the shader can also run for another image)
	if (!choices_.Upscales()) choices_.OutputIs(s.n.output);
	// For the last pass a frame is counted there; its TAA run is no frame of its own to frame generation. While the TAA is measured it is one:
	// frame generation's guides and every gate go by the ids of one count, which must never fall back.
	s.for_last_pass = choices_.UpscalesAtLastPass() && !title_.Calibrating();
	s.run_packet    = run.packet;
	s.id            = s.for_last_pass ? ++deferred_sequence_ : ++sequence_;
	if (title_.Calibrating()) title_.Calibration().AtDispatch(s.id, run.ud.registers.data(), run.ud.have, s.n.render); // (the id its guide set gets)
	title_.Complete(s);
	Taa().Taken(run, s);
	auto frame = std::make_shared<Frame>(std::move(s));
	if (written) written->runs.push_back(frame);
	if (title_.Profile().taa && title_.Profile().taa->converter) {
		consumer_taa_ = std::move(frame);
		FramesWait();
		return;
	}
	Queue(std::move(frame));
}
// The pass that converts the TAA's result writes `image`: when that is where the last run's result goes, the upscaler takes this pass's place.
void Frames::TakeConverted(const Taa::Pass& pass, const Resource& image) {
	const QuietLock lock(mutex_);
	if (consumer_taa_ == nullptr || consumer_taa_->res[kOutput].t.Base40() != image.t.Base40()) return;
	auto s    = std::exchange(consumer_taa_, nullptr);
	s->packet = pass.packet;
	s->shader = pass.shader;
	Queue(std::move(s));
}
// A run of the TAA, whatever becomes of it: only HandOver gives the last pass something new. A run whose size cannot be read counts as the
// scene's: at worst one frame shows the scene as the game has it, where another frame's motion would smear it.
void Frames::NoteRun(Size render, bool captured, WrittenNow written) {
	const bool      of_scene = render == Size {} || render == Titles::LevelSize(choices_.Now().level);
	const QuietLock lock(mutex_);
	{
		const LastPassChange change(*this, written);
		handover_.NextRun(of_scene);
		if (of_scene) other_pass_.NextFrame();
		no_last_pass_.store(other_pass_.Missing(), std::memory_order_relaxed);
	}
	if (!captured && !choices_.UpscalesAtLastPass()) NoteMissed(render, {}); // (else Insert sees what becomes of it)
}

// ---- What is only looked at ----
void Frames::DepthTarget(uint64_t base, Size size, uint32_t z_info) {
	Taa().Depth().Wrote(base, size, z_info);
}
bool Frames::IsDrawnTaa(uint64_t shader) {
	return title_.Profile().TaaIsDraw() && Taa().RoleOf(shader) == Taa::Adapter::Role::Taa;
}
bool Frames::ReadsDrawnTaa(uint64_t shader) {
	return title_.Profile().TaaIsDraw() && Taa().RoleOf(shader) == Taa::Adapter::Role::Reader;
}
void Frames::TaaDraw(uint64_t shader, const uint32_t* ud, uint32_t have, uint64_t output) {
	if (output != 0 && IsDrawnTaa(shader)) Taa().Raster().Drawn(ud, have, output);
}

// What the menu's line says of the game's own TAA. The shader can run for another image too, which is not the picture: where a size is set, by that. And an image is
// only what the TAA may write: where nothing says how much of a larger one it does and the title's last pass can stretch, the output is not known (0).
void Frames::NoteOwn(const Adapters::CapturedFrame& s) {
	const auto level = Titles::LevelSize(choices_.Now().level);
	if (level.w != 0 && s.n.render != level && (title_.SizedAtStart() || s.n.output == Titles::kFullOutput)) return;
	const auto& title = title_.Profile();
	const bool  told  = s.n.output == s.n.render || !title.last_pass || (title.taa && title.taa->numbers.output_size.Valid());
	scene_lines_.Seen(s.n.render.h, GameSec());
	own_made_.store({s.n.render.h, told ? s.n.output.h : 0}, std::memory_order_relaxed);
}
void Frames::TaaDispatch(const Taa::Pass& pass, WrittenNow written) {
	if (title_.PssrSession()) return;
	const auto found = Taa().Recognise(pass);
	if (found.converted) TakeConverted(pass, *found.converted);
	const auto& run = found.run;
	if (!run) return;
	FirstTaaRun();
	idle_.Asked();
	if (CapturedBefore(run->packet, written)) return;
	auto captured = Taa().Capture(*run, TaaRoute());
	NoteRun(captured.render, captured.frame.has_value(), written);
	if (captured.frame) NoteOwn(*captured.frame);
	if (!captured.refused.empty()) title_.Refused(std::move(captured.refused));
	if (captured.frame) TakeRun(*run, std::move(*captured.frame), written);
}

} // namespace Picture::Run
