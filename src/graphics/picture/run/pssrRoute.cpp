// The game's PSSR packets as the way to the upscaler, and their plain scaling where it does not take them.
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/pssr/packetFrame.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/pssr/scenePass.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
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
		LogJson("{\"event\":\"pssr_live_fov\",\"on\":0,\"why\":\"KYTY_PSSR_FG_LIVE_FOV set: off, FSR 3.1.4 FG takes the "
		        "profile's field of view\"}");
		return false;
	});
	return on && guides_.WantsLiveFov();
}

// What stands in the way of any packet now, whatever it holds.
Pssr::Reason Frames::PacketsClosed(uint32_t render_h, uint32_t output_h) const {
	const auto run = upscaler_.Session().Now();
	if (run.phase == Upscale::Phase::Waiting) return Pssr::Reason::Memory;
	if (run.failed != Upscale::FailedAt::None || Upscale::StopAhead(run)) return Pssr::Reason::Unavailable;
	if (run.phase == Upscale::Phase::Building) return Pssr::Reason::Layout;
	if (!Upscale::MayStart(run) || !title_.Switches().helper.room_guard) return Pssr::Reason::None; // (it starts only with room for it)
	const auto now = choices_.Now();
	return upscaler_.RoomSeen(now.upscaler, static_cast<int>(render_h), Control::TargetLines(now, static_cast<int>(output_h))) ? Pssr::Reason::None : Pssr::Reason::Memory;
}
// A packet with a sound contract to the upscaler. None: its work is in `out`.
Pssr::Reason Frames::UpscalePacket(const Pssr::Arrival& p, uint64_t packet, uint64_t id, Boundary* out) {
	using Pssr::Reason;
	if (!choices_.Upscales()) return Reason::Own;
	if (choices_.Now().framegen != FrameGenMode::Off && !guides_.ForPackets()) return Reason::Settings;
	if (const Reason closed = PacketsClosed(p.r.height, p.e.context_height); closed != Reason::None) return closed;

	const auto& camera   = title_.Profile().camera;
	const bool  wants    = Upscale::Of(choices_.Now().upscaler).tonemapped;
	const bool  compress = title_.Switches().pssr.tonemap && wants && Pssr::HasExposureImage(p.r);
	const auto  s        = std::make_shared<Frame>(
	    Pssr::FrameOf(p.r, p.e, {.id = id, .number = p.number, .packet = packet, .compress = compress, .shadow_repair = title_.Switches().pssr.repair_shadows,
	                             .near_plane = camera.near_plane, .far_plane = camera.far_plane, .fov_y = camera.fov_y}));
	guides_.PacketFlags(s->pssr_flags);
	packets_.NoteColourWay(p, *s, title_.Switches().pssr.tonemap && !compress ? (wants ? "exposure" : "upscaler") : nullptr);
	const auto step = packets_.Follow(p, MonoSec());
	s->n.reset      = step.reset ? 1 : 0;
	s->n.frame_ms   = step.frame_ms;
	s->pssr_fov     = packets_.FieldOfView(p, LiveFovWanted());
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
	if ((choices_.Offered() || emulator_.pssr_session().on) && Insert(s, p.compute_ring, false, out)) {
		packets_.HandedOver(step);
		return Reason::None;
	}
	return upscaler_.Session().Running() ? Reason::Pack : Reason::Unavailable;
}

void Frames::PacketDispatch(uint64_t shader, uint64_t table) {
	float projection[16] {};
	auto& scene = scene_projection_.Get([this] { return Pssr::SceneProjection(title_.Profile().pssr.scene_pass); });
	if (LiveFovWanted() && scene.Read(shader, table, projection)) packets_.ProjectionSeen(projection);
}

void Frames::Prepare() {
	// (here and not on the translator: an allocation there can wait behind the GPU work it still owes)
	if (const auto mode = title_.PssrMode(); mode == Pssr::Mode::Linear || mode == Pssr::Mode::HlxHdr) packets_ready_ = page_.Open();
	if (packets_ready_) upscaler_.WatchRoom();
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
	if (mode == Pssr::Mode::Off) {
		if (p.number == 1) {
			LogJson("{\"event\":\"pssr_packet\",\"mode\":\"off\",\"seq\":1,\"action\":\"none\",\"note\":\"output not written natively\"}");
		}
		return false;
	}
	Reason                       reason = p.verdict.LinearReady() ? Reason::Probe : Reason::Unsafe;
	std::optional<Gpu::TableRef> plain; // plain scaling writes the output, with this table
	if (p.verdict.LinearReady() && mode != Pssr::Mode::Probe) {
		if (!packets_ready_) {
			reason = Reason::NoControl;
		} else if (mode == Pssr::Mode::Linear) {
			reason = Reason::Requested;
			plain  = {SetId::Pssr, static_cast<uint32_t>(packets_.Plain() % Gpu::Get(SetId::Pssr).count)}; // (no frame of its own: a ring of tables)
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
				reason    = Pssr::UpscalerContract(p.r, p.e, p.verdict) ? UpscalePacket(p, packet, id, out) : Reason::Contract;
				if (reason != Reason::None) {
					*out           = Boundary {};
					out->retire_id = id; // (the table is read until then)
					packet_outputs_.Scaled(id);
					plain = {SetId::Slot, static_cast<uint32_t>(id % kSlots) * Gpu::kTablesPerSlot};
				}
			}
		}
	}
	if (plain) {
		const auto        colour = Pssr::Tex(p.r.input), output = Pssr::Tex(p.r.output);
		const FrameTables at {page_.Page(), 0, place.compute_ring};
		const Size        size = Gpu::SizeOf(output);
		EmitPlainScale(out->before, at, *plain, colour, {.jitter = {p.r.jitter[0], p.r.jitter[1]}, .render = {p.r.width, p.r.height}, .output = size}, output, size);
	}
	const Outcome outcome = reason == Reason::None ? Outcome::Upscaled : plain ? Outcome::Plain : Outcome::None;
	packets_.Done(p, outcome, reason, mode, MonoSec());
	if (outcome == Outcome::Upscaled && packets_.Upscaled().load() == 1) first_packet_();
	return outcome != Outcome::None;
}

void Frames::OutputPassed(uint64_t id, bool reached) {
	const QuietLock lock(mutex_);
	if (packet_outputs_.Passed(id, reached, page_.Page())) upscaler_.BeginHistory();
	flight_.Worker().ReaderPassed(id, reached);
}

} // namespace Picture::Run
