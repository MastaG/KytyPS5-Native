// The upscaler at the game's last pass, which draws its picture with the game's UI over it.
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/adapters/composite/handover.h"
#include "graphics/picture/adapters/composite/lastPassDraw.h"
#include "graphics/picture/adapters/taa/adapter.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/frames.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/titles/renderSize.h"
#include "graphics/picture/upscale/frame.h"
#include "graphics/picture/upscale/session.h"

namespace Picture::Run {

namespace {
using namespace Adapters; // (the images by role: kColor ... kDilatedDepth)

unsigned long long Ull(uint64_t v) {
	return v;
}
// ---- The game's last pass with the upscaler's picture (picture/adapters/composite) ----
const char* LastPassName(Composite::LastPass pass) {
	return pass == Composite::LastPass::Hdr ? "hdr" : "sdr";
}
} // namespace

void Frames::NoteLastPass(Composite::LastPass pass) {
	if (title_.DrewLastPass(pass)) {
		LogJson("{\"event\":\"composite_variant\",\"pass\":\"%s\",\"scene_format\":%u,\"hlx_flags_for\":%d}", LastPassName(pass), title_.LastPassScene().scene_format,
		        static_cast<int>(upscaler_.LastPass()));
	}
}
void Frames::NoteStrictFrame(const Frame& s) const {
	const auto counts = handover_.Strict();
	if (counts.frames != 1 && counts.frames % 1800 != 0) return;
	LogJson("{\"event\":\"exact_inputs\",\"frames\":%llu,\"resets\":%llu,\"mask\":%d,\"live_camera\":%d,\"near\":%.6g,\"far\":%.6g,"
	        "\"fov\":%.6g,\"flags\":\"0x%x\"}",
	        Ull(counts.frames), Ull(counts.resets), s.res[kReactive].present ? 1 : 0,
	        s.live_camera ? 1 : 0, s.n.near_plane, s.n.far_plane, s.n.fov_y, upscaler_.Flags());
}
bool Frames::LastPassArmed() {
	std::lock_guard lock(mutex_);
	return handover_.Armed();
}
// The frame whose TAA was handed on, now with its scene. Nothing: this draw shows the game's own.
Frames::FramePtr Frames::TakeLastPass(uint64_t packet, uint64_t ps, const Composite::DrawInputs& draw, Boundary* out) {
	const bool strict = title_.ExactInputs() != nullptr;
	std::lock_guard lock(mutex_);
	if (!upscaler_.Session().Running()) return nullptr; // (asked again: a stop looks under this lock too, and then frees the images. Reading them hangs the GPU)
	const auto      frame = handover_.Take({.packet = packet, .shader = ps, .scene = draw.scene, .scene_at = draw.scene_at, .level = choices_.Now().level, .strict = strict,
	                                         .display_scene = title_.LastPassScene().display_colours, .upscaler_flags = upscaler_.Flags()},
	                                        upscaler_.ImagesForCommands(), MonoSec());
	if (!frame) return nullptr;
	const auto s = std::make_shared<Frame>(*frame);
	s->id        = ++sequence_;
	if (strict) NoteStrictFrame(*s);
	emulator_.picture_made(*s);
	if (!Insert(s, false, false, out)) return nullptr;
	if (strict && out->gate != 0) handover_.HandedOver();
	return s;
}

bool Frames::TakeComposite(uint64_t packet, uint64_t ps, const uint32_t* ud, uint32_t ud_have, Boundary* out, uint64_t* replacement_ud) {
	if (!choices_.UpscalesAtLastPass()) return false;
	const auto& P    = title_.Profile();
	const auto          pass = last_pass_shaders_.Of(ps, P);
	if (pass == Composite::LastPass::None) return false;
	NoteLastPass(pass); // (also without an upscaler: its start waits for the first one)
	// What this frame's TAA has handed over ends with this pass, taken or not: the next frame may have no TAA of its own.
	struct EndsHere {
		Frames& frames;
		~EndsHere() {
			std::lock_guard lock(frames.mutex_);
			frames.handover_.PassEnds();
		}
	} const ends_here {*this};
	const uint32_t at = Composite::LastPassUserData(P);
	if (!title_.Verified() || title_.Calibrating() || !upscaler_.Session().Running() || at + 1u >= 16u || ((ud_have >> at) & 3u) != 3u) return false;
	if (const auto made_for = upscaler_.LastPass(); made_for != Composite::LastPass::None && made_for != pass && told_.variant()) {
		LogJson("{\"event\":\"composite_variant_changed\",\"pass\":\"%s\"}", LastPassName(pass)); // (the upscaler was made for the other one's colours)
	}
	const auto level = Titles::LevelSize(choices_.Now().level);
	const auto draw  = last_pass_reader_.Read(ud, ud_have, P, {title_.LastPassScene().scene_format, level}, LastPassArmed(), MonoSec());
	if (!draw) return false;
	if (draw->reused) Taa().CompositeReused();
	const auto s = TakeLastPass(packet, ps, *draw, out);
	if (s == nullptr) return false;
	const auto id = Ull(s->id);
	if (out->gate == 0) {
		// Guides alone: the upscaler does not take this frame, so its image holds an earlier one. The draw keeps the game's own table.
		out->reads_images = s->early_guides;
		if (const unsigned n = told_.guides_alone.fetch_add(1); n < 3 || n % 600 == 0) {
			LogJson("{\"event\":\"composite_without_job\",\"invocation\":%llu,\"count\":%u}", id, n + 1);
		}
		return true;
	}
	out->reads_later    = true;
	const auto& picture = s->res[kOutput].t; // (the upscaler's own, as it was under the lock)
	const Size  size    = s->n.output;
	*replacement_ud     = Composite::WriteDrawInputs(page_.Page(), static_cast<uint32_t>(s->id % Gpu::kSlots), *draw, P, picture, size);
	// Frame generation's picture without UI is the upscaler's. (Not in HDR, where the scene is not encoded yet: HudPicture::HdrWanted.)
	hud_.CopyUpscaled(picture, s->id, title_.LastPassScene().display_colours, out->after);
	if (told_.last_pass() || s->id % 600 == 0) {
		LogJson("{\"event\":\"hlx_composite\",\"invocation\":%llu,\"render\":[%u,%u],\"output\":[%u,%u],\"scene_va\":\"0x%llx\",\"sampled_va\":\"0x%llx\",\"user_data\":%u}",
		        id, s->n.render.w, s->n.render.h, size.w, size.h, Ull(draw->scene.Base40()),
		        Ull(picture.Base40()), at);
	}
	return true;
}

} // namespace Picture::Run
