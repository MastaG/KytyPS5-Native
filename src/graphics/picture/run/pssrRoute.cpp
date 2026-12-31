// The game's PSSR packets as the way to the upscaler, one with images of its own or one that works in the game's frame, and their plain scaling where it does not
// take them.
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/pssr/packetFrame.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/pssr/qssrInputs.h"
#include "graphics/picture/adapters/pssr/scenePass.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/control/upscalerStatus.h"
#include "graphics/picture/gpu/call.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/inFrame.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "graphics/picture/upscale/upscalers.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)
using Control::FrameGenMode;
using Gpu::kSlots;
using Gpu::SetId;
} // namespace

// KYTY_PSSR_FG_LIVE_FOV (on unless it is set to something else than 1): FSR 3's frame generation gets the field of view of the scene, where
// a pass of the game shows it (Pssr::SceneProjection), instead of the profile's stand-in.
bool Frames::LiveFovWanted() {
	const bool on = live_fov_.Get([this] {
		if (title_.Switches().pssr.live_fov) return true;
		LogJson("{\"event\":\"pssr_live_fov\",\"on\":0,\"why\":\"KYTY_PSSR_FG_LIVE_FOV set: off, FSR 3.1.6 FG takes the "
		        "profile's field of view\"}");
		return false;
	});
	return on && guides_.WantsLiveFov();
}

// What stands in the way of any packet now, whatever it holds. Not that there may be too little memory: the start asks for that, on its own thread, and waits if so.
Pssr::Reason Frames::PacketsClosed() const {
	const auto run = upscaler_.Session().Now();
	if (run.no_room && upscaler_.WaitsForRoom(run)) return Pssr::Reason::Memory;
	if (run.failed != Upscale::FailedAt::None || Upscale::StopAhead(run)) return Pssr::Reason::Unavailable;
	return run.phase == Upscale::Phase::Building ? Pssr::Reason::Layout : Pssr::Reason::None;
}
// A packet with a sound contract as a frame: for the upscaler, and for frame generation whoever writes its picture.
Frames::FramePtr Frames::FrameOfPacket(const Pssr::Arrival& p, uint64_t packet, uint64_t id) {
	const auto& camera   = title_.Profile().camera;
	const bool  meters   = emulator_.pssr_session().auto_exposure;
	const bool  compress = title_.Switches().pssr.tonemap && !meters && Upscale::Of(choices_.Now().upscaler).tonemapped && Pssr::HasExposureImage(p.r);
	const auto  s        = std::make_shared<Frame>(
	    Pssr::FrameOf(p.r, p.e, {.id = id, .number = p.number, .packet = packet, .compress = compress, .shadow_repair = title_.Switches().pssr.repair_shadows,
	                             .auto_exposure = meters, .exposed = p.exposed,
	                             .near_plane = camera.near_plane, .far_plane = camera.far_plane, .fov_y = camera.fov_y}));
	s->display_mirrored = title_.DisplayMirrored();
	guides_.PacketFlags(s->pssr_flags);
	s->pssr_fov = packets_.FieldOfView(p, LiveFovWanted());
	return s;
}
// Whether the history of upscaled packets outlives another render size (PacketRoute::Follow). A network that is built for one size begins anew with it.
bool Frames::KeepsHistoryOverSizes() const {
	return emulator_.pssr_session().own_render_size && !Upscale::Of(choices_.Now().upscaler).per_size;
}
// To the upscaler. None: its work is in `out`.
Pssr::Reason Frames::UpscalePacket(const Pssr::Arrival& p, const FramePtr& s, Boundary* out) {
	using Pssr::Reason;
	if (!choices_.Upscales()) return Reason::Own;
	if (choices_.Now().framegen != FrameGenMode::Off && !guides_.ForPackets()) return Reason::Settings;
	if (upscaler_.OutputFreed(*s)) return Reason::Layout;
	if (const Reason closed = PacketsClosed(); closed != Reason::None) return closed;

	const bool compressed = (s->pssr_pack & Pssr::kPackTonemap) != 0, wants = Upscale::Of(choices_.Now().upscaler).tonemapped;
	packets_.NoteColourWay(p, *s, title_.Switches().pssr.tonemap && !compressed ? (wants ? "exposure" : "upscaler") : nullptr);
	const auto step = packets_.Follow(p, MonoSec(), Pssr::PacketRoute::To::Upscaler, KeepsHistoryOverSizes());
	s->n.reset      = step.reset ? 1 : 0;
	s->n.frame_ms   = step.frame_ms;
	if (upscaler_.Ask(*s, Unchecked()) != Admission::Takes) return Reason::Starting;

	const auto&         input = upscaler_.Images().region[kColor];
	const Pssr::MadeFor made {.render = {input.w, input.h}, .output = upscaler_.PacketOutput(),
	                          .flags = upscaler_.Flags(), .smaller_too = emulator_.pssr_session().own_render_size};
	if (!Pssr::Serves(made, *s)) {
		upscaler_.AskStop();
		upscaler_.BeginHistory();
		return Reason::Layout;
	}
	if (!upscaler_.ReadyFor(*s)) return Reason::Layout;
	if ((choices_.Offered() || emulator_.pssr_open()) && Insert(s, p.compute_ring, false, out)) {
		packets_.HandedOver(step);
		if (s->fg_set >= 0) packets_.HandedOver(step, Pssr::PacketRoute::To::FrameGen);
		return Reason::None;
	}
	return upscaler_.Session().Running() ? Reason::Pack : Reason::Unavailable;
}
// To an upscaler that works in the game's own frame, the frames' lock held. None: `asked` is what it is to be asked for (CallInFrame).
Pssr::Reason Frames::AskInFrame(const Pssr::Arrival& p, const Frame& s, AskedInFrame* asked) {
	using Pssr::Reason;
	calls_in_frame_.LastAnswered();
	if (!choices_.Upscales()) return Reason::Own;
	if (choices_.Now().framegen != FrameGenMode::Off && !guides_.ForPackets()) return Reason::Settings;
	if (upscaler_.OutputFreed(s)) return Reason::Layout;
	if (const Reason closed = PacketsClosed(); closed != Reason::None) return closed;
	if (const std::string wrong = Pssr::QssrInputs(p.r, p.e, &asked->picture, p.form); !wrong.empty()) {
		calls_in_frame_.Refused(wrong);
		return Reason::Contract;
	}
	if (const char* wrong = Pssr::ExposureTrouble(p.r, p.form); wrong != nullptr) {
		calls_in_frame_.Refused(wrong);
		return Reason::Contract;
	}
	if (upscaler_.Ask(s, Unchecked()) != Admission::Takes) return Reason::Starting;
	if (!upscaler_.ReadsSceneInPlace() || !upscaler_.MadeInFrame(s)) { // (another one runs, for a choice that has just changed; or it was made for other pictures)
		upscaler_.AskStop();
		return Reason::Layout;
	}
	if (title_.Switches().qssr.meters && asked->picture.encoding == 0) { // (encoded colours have no automatic exposure)
		std::call_once(meters_told_, [&] {
			LogJson("{\"event\":\"qssr_meters\",\"why\":\"KYTY_QSSR_AUTO_EXPOSURE=1\",\"exposure_image\":%d,\"pre_exposure\":%.6g}",
			        Pssr::HasExposureImage(p.r) ? 1 : 0, p.r.pre_exposure);
		});
		asked->picture.exposure      = {};
		asked->picture.auto_exposure = true;
	}
	if (choices_.Now().sharpness >= 0) asked->picture.sharpen = false; // (the player's row: the filter after the picture has its steps, Choices::PassSharpenOn)
	asked->step  = packets_.Follow(p, MonoSec(), Pssr::PacketRoute::To::Upscaler, KeepsHistoryOverSizes());
	asked->reset = upscaler_.TakeHistoryBegins() || asked->step->reset;
	asked->frame = s.id;
	return Reason::None;
}
// Its commands for that picture. It is asked without the frames' lock: should a stop come between, it says so.
Pssr::Reason Frames::CallInFrame(const AskedInFrame& asked, std::shared_ptr<Gpu::Call>* call) {
	auto* const server = upscaler_.InFrame();
	if (server == nullptr) return Pssr::Reason::Unavailable; // (none of the kind has been started: what runs is another)
	const double    began    = MonoSec();
	const auto      recorded = server->Record(asked.picture, asked.frame, asked.reset);
	const double    ms       = (MonoSec() - began) * 1e3;
	const QuietLock lock(mutex_);
	const auto      reason = calls_in_frame_.Take(recorded, asked.frame, asked.picture.render, ms, call);
	if (reason != Pssr::Reason::None) {
		if (!asked.step) upscaler_.BeginHistory(); // (a packet's own route sees the hole)
		return reason;
	}
	if (asked.step) packets_.HandedOver(*asked.step);
	choices_.OutputIs(upscaler_.PacketOutput());
	const auto& leaves = server->Leaves();
	upscaler_.CalledInFrame(leaves.in_image ? leaves.size : upscaler_.PacketOutput()); // (else it writes the whole output itself, whatever its network makes)
	return reason;
}
// Of a packet that is scaled plainly, or upscaled without a gate: its depth, motion, jitter and camera say the same of the scene whoever makes the picture. (Plain
// scaling takes the jitter out of the picture, as an upscaler does, and writes the same output; the exposure is nothing that frame generation is told.)
void Frames::InsertPacketGuides(const Pssr::Arrival& p, const FramePtr& s, FrameTables& at, Boundary* out) {
	using To          = Pssr::PacketRoute::To;
	const auto images = guides_.ForPackets() ? guides_.ImagesFor(s->n.output) : Gpu::LateBuffer::Use {}; // (until the copies are written)
	if (!ChooseWriter({.way = Way::Packet, .guides = images && page_.Page().Ready()}).guides) return;
	const auto step = packets_.Follow(p, MonoSec(), To::FrameGen, emulator_.pssr_session().own_render_size);
	s->n.reset      = step.reset ? 1 : 0;
	s->n.frame_ms   = step.frame_ms;
	SetExtents(*s);
	guides_.Emit(*s, at.slot, at.used, at.compute_ring, out->before);
	if (!InsertGuidesOnly(s, out)) return;
	out->id = s->id;
	packets_.HandedOver(step, To::FrameGen);
}

void Frames::PacketDispatch(uint64_t shader, uint64_t table) {
	float projection[16] {};
	auto& scene = scene_projection_.Get([this] { return Pssr::SceneProjection(title_.Profile().pssr.scene_pass); });
	if (LiveFovWanted() && scene.Read(shader, table, projection)) packets_.ProjectionSeen(projection);
	const auto& taa = title_.Profile().taa;
	if (packets_come_.load(std::memory_order_relaxed) || !taa || !emulator_.pssr_open()) return; // (with packets the picture is PSSR's: no pass is looked at)
	using Role = Adapters::Taa::Adapter::Role; // (a TAA that is a draw: the dispatch that reads its picture stands for it)
	if (Taa().RoleOf(shader) == (taa->IsDraw() ? Role::Reader : Role::Taa)) own_taa_.Seen(GameSec());
}
double Frames::OwnTaaSeconds() const { return own_taa_.Seconds(GameSec()); }
Pssr::PacketRoute::RenderLines Frames::PacketLines() const {
	const bool come = packets_come_.load(std::memory_order_relaxed);
	if (!come && (OwnTaaSeconds() > 0 || emulator_.pssr_not_in_headset())) return {}; // (seen: no need to wait)
	if (Idle().seconds >= Control::kLastsSeconds) return {};
	return packets_.Now().render;
}

void Frames::Prepare() {
	// (here and not on the translator: an allocation there can wait behind the GPU work it still owes)
	if (const auto mode = title_.PssrMode(); mode == Pssr::Mode::Linear || mode == Pssr::Mode::HlxHdr) packets_ready_ = page_.Open();
	if (emulator_.stamps()) emulator_.stamp_with(page_.Open() ? &page_.Page() : nullptr);
	title_.ReadCalibration();
}

bool Frames::TakePacket(uint64_t packet, const uint32_t* body, uint32_t count, const Pssr::Place& place, Boundary* out, WrittenNow written) {
	using Pssr::Outcome;
	using Pssr::Reason;
	const Pssr::Mode mode = title_.PssrMode();
	Pssr::Arrival    p    = Pssr::Read(body, count, place, emulator_.pssr_session());
	if (written && !written->packets) written->packets = packets_.All();
	packets_.Count(p);
	idle_.Taken();
	packet_since_flip_.store(true, std::memory_order_relaxed), packets_come_.store(true, std::memory_order_relaxed);
	if (mode == Pssr::Mode::Off) {
		if (p.number == 1) {
			LogJson("{\"event\":\"pssr_packet\",\"mode\":\"off\",\"seq\":1,\"action\":\"none\",\"note\":\"output not written natively\"}");
		}
		return false;
	}
	packets_.BeginsAtCut(p, emulator_.pssr_session());
	AskedInFrame                 asked;
	Reason                       reason = p.verdict.LinearReady() ? Reason::Probe : Reason::Unsafe;
	std::optional<Gpu::TableRef> plain; // plain scaling writes the output, with this table
	uint32_t                     slot = 0; // of the tables that are one a frame
	std::optional<Gpu::TableRef> behind; // the same of what an upscaler in the game's frame leaves in an image of Kyty's
	if (p.verdict.LinearReady() && mode != Pssr::Mode::Probe) {
		if (!packets_ready_) {
			reason = Reason::NoControl;
		} else if (mode == Pssr::Mode::Linear) {
			reason = Reason::Requested;
			plain  = {SetId::Pssr, static_cast<uint32_t>(packets_.Plain() % Gpu::Get(SetId::Pssr).count)}; // (no frame of its own: a ring of tables)
			slot   = plain->i;
		} else if (!title_.PssrSession()) {
			reason = Reason::Session;
		} else {
			choices_.Load(); // (the upscaler that the settings choose)
			const QuietLock lock(mutex_);
			if (const uint64_t id = sequence_ + 1; flight_.Worker().SlotRead(id) || !packet_outputs_.Free(id)) {
				reason = Reason::Busy;
			} else {
				sequence_ = id;
				if (written) written->frames.push_back({.id = id, .before = nullptr});
				const bool sound    = p.trouble == nullptr;
				const bool in_frame = Upscale::Of(choices_.Now().upscaler).server == Upscale::Server::InFrame; // (it has a contract of its own)
				const auto s        = sound || in_frame ? FrameOfPacket(p, packet, id) : nullptr;
				reason              = s == nullptr ? Reason::Contract : in_frame ? AskInFrame(p, *s, &asked) : UpscalePacket(p, s, out);
				slot                = static_cast<uint32_t>(id % kSlots);
				if (reason != Reason::None || in_frame) { // (plain scaling stands by for a call that is refused)
					*out           = Boundary {};
					out->retire_id = id; // (the table is read until then)
					packet_outputs_.Scaled(id);
					FrameTables at {page_.Page(), slot, place.compute_ring};
					plain = at.Take(2);
					if (asked.frame != 0) behind = at.Take(2);
					if (sound) InsertPacketGuides(p, s, at, out);
				}
			}
		}
	}
	if (asked.frame != 0) reason = CallInFrame(asked, &out->call);
	if (plain) {
		const auto        colour = Pssr::Tex(p.r.input), output = Pssr::Tex(p.r.output);
		const FrameTables at {page_.Page(), slot, place.compute_ring};
		const Size        size = Gpu::SizeOf(output);
		auto&             list = out->call != nullptr ? out->call->instead : out->before;
		EmitPlainScale(list, at, *plain, colour,
		               {.jitter = {p.r.jitter[0], p.r.jitter[1]}, .render = {p.r.width, p.r.height}, .output = size}, output, size);
		if (p.exposed) EmitTimesExposure(list, at, output, Pssr::Tex(p.r.exposure), size);
		if (out->call != nullptr && behind) {
			const auto& leaves = upscaler_.InFrame()->Leaves(); // (its picture is owed: they stay)
			const Size  to     = upscaler_.PacketOutput();      // (what the upscaler would write itself)
			if (leaves.in_image) EmitPlainScale(out->call->behind, at, *behind, leaves.image, {.render = leaves.size, .output = to}, output, to);
			if (p.exposed) EmitTimesExposure(out->call->behind, at, output, Pssr::Tex(p.r.exposure), to);
		}
	}
	const Outcome outcome = reason == Reason::None ? Outcome::Upscaled : plain ? Outcome::Plain : Outcome::None;
	packets_.Done(p, outcome, reason, mode, GameSec());
	if (outcome == Outcome::Upscaled && packets_.Upscaled().load() == 1) first_packet_();
	return outcome != Outcome::None;
}

void Frames::OutputPassed(uint64_t id, bool reached) {
	const QuietLock lock(mutex_);
	if (packet_outputs_.Passed(id, reached, page_.Page())) upscaler_.BeginHistory();
	calls_in_frame_.Passed(id, reached);
	flight_.Worker().ReaderPassed(id, reached);
}

} // namespace Picture::Run
