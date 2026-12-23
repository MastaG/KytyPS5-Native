// The upscaler at the game's last pass, which draws its picture with the game's UI over it.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "graphics/native_gpu/frameLedgerStamp.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/run/taaRoute.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/session.h"
#include "graphics/shader/shaderBindings.h"

namespace NativeUpscaler {

namespace {
// ---- The game's last pass with the upscaler's picture (picture/adapters/composite) ----
const char* LastPassName(Composite::LastPass pass) {
	return pass == Composite::LastPass::Hdr ? "hdr" : "sdr";
}
void NoteLastPass(Composite::LastPass pass) {
	const int variant = static_cast<int>(pass);
	if (g_composite_seen.exchange(variant) != variant) {
		LogJson("{\"event\":\"composite_variant\",\"pass\":\"%s\",\"scene_format\":%u,\"hlx_flags_for\":%d}", LastPassName(pass), LastPassScene().scene_format,
		        g_layout_hdr.load());
	}
}
void NoteStrictFrame(const Snapshot& s) {
	const auto counts = g_handover.Strict();
	if (counts.frames != 1 && counts.frames % 1800 != 0) return;
	LogJson("{\"event\":\"exact_inputs\",\"frames\":%llu,\"resets\":%llu,\"mask\":%d,\"live_camera\":%d,\"near\":%.6g,\"far\":%.6g,"
	        "\"fov\":%.6g,\"flags\":\"0x%x\"}",
	        static_cast<unsigned long long>(counts.frames), static_cast<unsigned long long>(counts.resets), s.res[kReactive].present ? 1 : 0,
	        s.live_camera ? 1 : 0, s.n.near_plane, s.n.far_plane, s.n.fov_y, g_layout_flags.load());
}
bool LastPassArmed() {
	std::lock_guard lock(g_mutex);
	return g_handover.Armed();
}
// The frame whose TAA was handed on, now with its scene. Nothing: this draw shows the game's own.
std::shared_ptr<Snapshot> TakeLastPass(uint64_t packet, uint64_t ps, const Composite::DrawInputs& draw, Boundary* out) {
	const bool strict = ExactInputsHere() != nullptr;
	std::lock_guard lock(g_mutex);
	if (!g_session.Running()) return nullptr; // (asked again: a stop looks under this lock too, and then frees the images. Reading them hangs the GPU)
	const auto      frame = g_handover.Take({.packet = packet, .shader = ps, .scene = draw.scene, .scene_at = draw.scene_at, .level = g_choices.Now().level, .strict = strict,
	                                         .display_scene = LastPassScene().display_colours, .upscaler_flags = g_layout_flags.load(std::memory_order_acquire)},
	                                        RunsImages(), MonoSec());
	if (!frame) return nullptr;
	const auto s = std::make_shared<Snapshot>(*frame);
	s->id        = ++g_sequence;
	if (strict) NoteStrictFrame(*s);
	Picture::StampMade(*s);
	if (!InsertFrame(s, false, false, out)) return nullptr;
	if (strict && out->gate != 0) g_handover.HandedOver();
	return s;
}
} // namespace

bool TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have,
                   Boundary* out, uint64_t* replacement_ud) {
	if (!CompositeRouteWanted()) return false;
	const TitleProfile& P    = Prof();
	const auto          pass = g_last_pass_shaders.Of(ps, P);
	if (pass == Composite::LastPass::None) return false;
	NoteLastPass(pass); // (also without an upscaler: its start waits for the first one)
	// What this frame's TAA has handed over ends with this pass, taken or not: the next frame may have no TAA of its own.
	struct EndsHere {
		~EndsHere() {
			std::lock_guard lock(g_mutex);
			g_handover.PassEnds();
		}
	} const ends_here;
	const uint32_t at = Composite::LastPassUserData(P);
	if (!RuntimeVerified() || Calibrating() || !g_session.Running() || at + 1u >= 16u || ((ud_have >> at) & 3u) != 3u) return false;
	if (static FirstFew tell {2}; g_layout_hdr.load() >= 0 && g_layout_hdr.load() != static_cast<int>(pass) && tell()) {
		LogJson("{\"event\":\"composite_variant_changed\",\"pass\":\"%s\"}", LastPassName(pass)); // (the upscaler was made for the other one's colours)
	}
	const auto level = Titles::LevelSize(g_choices.Now().level);
	const auto draw  = g_last_pass_reader.Read(ud, ud_have, P, {LastPassScene().scene_format, level}, LastPassArmed(), MonoSec());
	if (!draw) return false;
	if (draw->reused) TheTaa().CompositeReused();
	const auto s = TakeLastPass(packet, ps, *draw, out);
	if (s == nullptr) return false;
	const auto id = static_cast<unsigned long long>(s->id);
	if (out->gate == 0) {
		// Guides alone: the upscaler does not take this frame, so its image holds an earlier one. The draw keeps the game's own table.
		out->reads_images = s->early_guides;
		static std::atomic<unsigned> noted {0};
		if (const unsigned n = noted.fetch_add(1); n < 3 || n % 600 == 0) {
			LogJson("{\"event\":\"composite_without_job\",\"invocation\":%llu,\"count\":%u}", id, n + 1);
		}
		return true;
	}
	out->reads_later            = true;
	const auto&         picture = s->res[kOutput].t; // (the upscaler's own, as it was under the lock)
	const Picture::Size size    = s->n.output;
	*replacement_ud             = Composite::WriteDrawInputs(g_control, static_cast<uint32_t>(s->id % kSlots), *draw, P, picture, size);
	// Frame generation's picture without UI is the upscaler's. (Not in HDR, where the scene is not encoded yet: FgHdrReplayWanted.)
	EmitHudless(picture, s->id, out->after, LastPassScene().display_colours);
	static FirstFew tell {3};
	if (tell() || s->id % 600 == 0) {
		LogJson("{\"event\":\"hlx_composite\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"scene_va\":\"0x%llx\",\"sampled_va\":\"0x%llx\",\"user_data\":%u}",
		        id, s->n.render.w, s->n.render.h, size.w, size.h, static_cast<unsigned long long>(draw->scene.Base40()),
		        static_cast<unsigned long long>(picture.Base40()), at);
	}
	return true;
}
uint32_t CompositeUserData() {
	return Composite::LastPassUserData(Prof());
}
bool CompositeDrawCount(uint32_t count) {
	const auto& pass = Prof().last_pass;
	return pass && std::find(pass->vertex_counts.begin(), pass->vertex_counts.end(), count) != pass->vertex_counts.end();
}

} // namespace NativeUpscaler
