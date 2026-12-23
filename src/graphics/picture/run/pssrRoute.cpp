#include "graphics/picture/run/pssrRoute.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "graphics/native_gpu/frameLedgerHooks.h"
#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/frameCommands.h"
#include "graphics/picture/adapters/pssr/outputSlots.h"
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "graphics/picture/adapters/pssr/packetFrame.h"
#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/adapters/pssr/scenePass.h"
#include "graphics/picture/adapters/writerChoice.h"
#include "graphics/picture/control/automaticStart.h"
#include "graphics/picture/control/makoSwitches.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/memory/systemMemory.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/frameWorker.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/picture/upscale/sessionState.h"
#include "loader/pssrUnlock.h"
#include "loader/systemContent.h"

namespace NativeUpscaler {

namespace {
using Gpu::kTablesPerSlot;

constexpr uint32_t kPssrTableCount = Gpu::Get(SetId::Pssr).count;
} // namespace

// ---- PSSR packets (picture/adapters/pssr) ----
Pssr::Mode PssrMode() { return g_switches.pssr.mode; }
// Whether the packets are this game's way to the upscaler; then its TAA is not, for the whole run. On the base console the loader decides,
// by the executable; Pro mode (--trinity) is never turned on from here.
bool PssrSession() {
	return PssrMode() == Pssr::Mode::HlxHdr && (Loader::PssrUnlock::Enabled() || (Loader::SystemContentIsTrinityMode() && Prof().pssr.pro_packets));
}

namespace {
Pssr::BaseSession PssrBaseSession() {
	const auto* s = Loader::PssrUnlock::Active();
	if (s == nullptr) return {};
	return {.on = true, .own_render_size = Loader::PssrUnlock::DynamicInputs(), .output = {s->title->output_w, s->title->output_h},
	        .render_size_ok = Loader::PssrUnlock::SessionRenderSizeOk};
}
// The generators that work with PSSR: MAKO's in Kyty's own runtime, and FSR 3. Both take the packet's depth and motion.
bool PssrMakoFg() {
	return IsMako(g_choices.Now().framegen) && Picture::Control::Mako::LocalSelected() && PssrSession();
}
bool PssrFsr3Fg() {
	const auto m = g_choices.Now().framegen;
	return (m == FrameGenMode::Fsr3 || m == FrameGenMode::Fsr3Dynamic) && PssrSession();
}
} // namespace

bool PssrFrameGen() {
	return PssrMakoFg() || PssrFsr3Fg();
}

namespace {
// KYTY_PSSR_FG_LIVE_FOV (on unless it is set to something else than 1): FSR 3's frame generation gets the field of view of the scene, where
// a pass of the game shows it (Pssr::SceneProjection), instead of the profile's stand-in.
bool PssrLiveFovWanted() {
	static const bool v = [] {
		const bool on = g_switches.pssr.live_fov;
		if (!on) {
			LogJson("{\"event\":\"pssr_live_fov\",\"on\":0,\"why\":\"KYTY_PSSR_FG_LIVE_FOV set: off, FSR 3.1.4 FG takes the "
			        "profile's field of view\"}");
		}
		return on;
	}();
	return v && PssrFsr3Fg();
}

// KYTY_FRAMEGEN=auto: with the first real frame the count begins that decides whether the game is slow enough for it.
void WatchPssrFrameRate() {
	if (g_pssr.Upscaled().load() != 1 || !g_automatic.FrameGenWhenSlow()) return;
	if (const auto fg = g_automatic.TakeFrameGen(); fg != FrameGenMode::Off) std::thread([fg] { FrameGenWhenSlow(fg, g_pssr.Upscaled()); }).detach();
}

// What stands in the way of any packet now, whatever it holds.
Pssr::Reason PssrClosed(uint32_t render_h) {
	const auto run = g_session.Now();
	if (run.failed != Upscale::FailedAt::None || Upscale::StopAhead(run)) return Pssr::Reason::Unavailable;
	if (!Upscale::MayStart(run) || !g_switches.helper.room_guard) return Pssr::Reason::None; // (it starts only with room for it)
	const auto up   = g_choices.Now().upscaler;
	const long need = NeedMiB(up, static_cast<int>(render_h), Control::TargetLines(g_choices.Now()));
	return Memory::Judge(Memory::ReadSystemMemory(true), need, 0) == Memory::Room::Fits ? Pssr::Reason::None : Pssr::Reason::Memory;
}
// A packet with a sound contract to the upscaler. None: its work is in `out`. g_mutex is held.
Pssr::Reason PssrUpscale(const Pssr::Arrival& p, uint64_t packet, uint64_t id, Boundary* out) {
	using Pssr::Reason;
	if (GetMode() != Mode::Hlx) return Reason::Own;
	if (g_choices.Now().framegen != FrameGenMode::Off && !PssrFrameGen()) return Reason::Settings;
	if (const Reason closed = PssrClosed(p.r.height); closed != Reason::None) return closed;

	const bool dlss     = g_choices.Now().upscaler == UpscalerKind::HlxDlss;
	const bool compress = g_switches.pssr.tonemap && dlss && Pssr::HasExposureImage(p.r);
	const auto s        = std::make_shared<Snapshot>(Pssr::FrameOf(p.r, p.e, {.id = id, .number = p.number, .packet = packet, .compress = compress,
	                                                                          .shadow_repair = g_switches.pssr.repair_shadows, .near_plane = Prof().camera.near_plane,
	                                                                          .far_plane = Prof().camera.far_plane, .fov_y = Prof().camera.fov_y}));
	g_pssr_flags.store(s->pssr_flags, std::memory_order_relaxed);
	g_pssr.NoteColourWay(p, *s, g_switches.pssr.tonemap && !compress ? (dlss ? "exposure" : "upscaler") : nullptr);
	const auto step = g_pssr.Follow(p, MonoSec());
	s->n.reset      = step.reset ? 1 : 0;
	s->n.frame_ms   = step.frame_ms;
	s->pssr_fov     = g_pssr.FieldOfView(p, PssrLiveFovWanted());
	if (AskRun(*s, {.chosen = true, .checked = true, .run = g_session.Now()}) != Admission::Takes) return Reason::Starting;

	const auto&         input = g_layout.region[kColor];
	const Pssr::MadeFor made {.render = {input.w, input.h}, .output = {g_pssr_layout_out_w.load(), g_pssr_layout_out_h.load()},
	                          .flags = g_layout_flags.load(), .smaller_too = Loader::PssrUnlock::DynamicInputs()};
	if (!Pssr::Serves(made, *s)) {
		RequestHlxStop();
		g_hlx_reset.store(true);
		return Reason::Layout;
	}
	if ((Enabled() || Loader::PssrUnlock::Enabled()) && InsertFrame(s, p.compute_ring, false, out)) {
		g_pssr.HandedOver(step);
		return Reason::None;
	}
	return g_session.Running() ? Reason::Pack : Reason::Unavailable;
}
} // namespace

void PssrObserveDispatch(uint64_t shader, uint64_t table) {
	float projection[16] {};
	static Pssr::SceneProjection scene(Prof().pssr.scene_pass);
	if (PssrLiveFovWanted() && scene.Read(shader, table, projection)) g_pssr.ProjectionSeen(projection);
}

void PreparePssr() {
	// (here and not on the translator: an allocation there can wait behind the GPU work it still owes)
	if (const auto mode = PssrMode(); mode == Pssr::Mode::Linear || mode == Pssr::Mode::HlxHdr) g_pssr_ready = EnsureControl();
	if (Picture::LedgerStampOn()) Picture::StampInstall(EnsureControl() ? &g_control : nullptr);
	ReadCalibration();
}

bool PssrPacket(uint64_t packet, const uint32_t* body, uint32_t count, bool compute_ring, bool cond_exec, bool barrier,
                Boundary* out) {
	using Pssr::Outcome;
	using Pssr::Reason;
	const Pssr::Mode mode = PssrMode();
	Pssr::Arrival    p    = Pssr::Read(body, count, {compute_ring, cond_exec, barrier}, PssrBaseSession());
	g_pssr.Count(p);
	if (mode == Pssr::Mode::Off) {
		if (p.number == 1) {
			LogJson("{\"event\":\"pssr_packet\",\"mode\":\"off\",\"seq\":1,\"action\":\"none\",\"note\":\"output not written natively\"}");
		}
		return false;
	}
	Reason                       reason = p.verdict.LinearReady() ? Reason::Probe : Reason::Unsafe;
	std::optional<Gpu::TableRef> plain; // plain scaling writes the output, with this table
	if (p.verdict.LinearReady() && mode != Pssr::Mode::Probe) {
		if (!g_pssr_ready) {
			reason = Reason::NoControl;
		} else if (mode == Pssr::Mode::Linear) {
			reason = Reason::Requested;
			plain  = {SetId::Pssr, static_cast<uint32_t>(g_pssr.Plain() % kPssrTableCount)}; // (no frame of its own: a ring of tables)
		} else if (!PssrSession()) {
			reason = Reason::Session;
		} else {
			EnsureSettings(); // (the upscaler that the settings choose)
			std::lock_guard lock(g_mutex);
			if (const uint64_t id = g_sequence + 1; g_worker.SlotRead(id) || !g_pssr_outputs.Free(id)) {
				reason = Reason::Busy;
			} else {
				g_sequence = id;
				reason     = Pssr::UpscalerContract(p.r, p.e, p.verdict) ? PssrUpscale(p, packet, id, out) : Reason::Contract;
				if (reason != Reason::None) {
					*out           = Boundary {};
					out->retire_id = id; // (the table is read until then)
					g_pssr_outputs.Scaled(id);
					plain = {SetId::Slot, static_cast<uint32_t>(id % kSlots) * kTablesPerSlot};
				}
			}
		}
	}
	if (plain) {
		const auto        colour = Pssr::Tex(p.r.input), output = Pssr::Tex(p.r.output);
		const FrameTables at {g_control, 0, compute_ring};
		EmitPlainScale(out->before, at, *plain, colour, {p.r.width, p.r.height}, output, Gpu::SizeOf(output));
	}
	const Outcome outcome = reason == Reason::None ? Outcome::Upscaled : plain ? Outcome::Plain : Outcome::None;
	g_pssr.Done(p, outcome, reason, mode, MonoSec());
	if (outcome == Outcome::Upscaled) WatchPssrFrameRate();
	return outcome != Outcome::None;
}

void OutputComplete(uint64_t id, bool reached) {
	std::lock_guard lock(g_mutex);
	if (g_pssr_outputs.Passed(id, reached, g_control)) g_hlx_reset.store(true);
	g_worker.ReaderPassed(id, reached);
}

} // namespace NativeUpscaler
