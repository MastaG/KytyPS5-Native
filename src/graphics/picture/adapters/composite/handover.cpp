#include "graphics/picture/adapters/composite/handover.h"

#if defined(__linux__)

namespace Picture::Adapters::Composite {
namespace {
constexpr uint32_t kR8    = 1;   // the T#'s number of 8_UNORM
constexpr double   kPause = 0.1; // seconds: after a longer one there is no history and no frame time

// The camera in the convention of an upscaler that was made for a display scene.
void ApplyCamera(CapturedFrame& s, uint32_t flags) {
	constexpr uint32_t kReversedInfinite = Upscale::kInverted | Upscale::kInfinite;
	s.n.pre_exposure                     = 1.0f;
	if (s.live_camera) {
		Upscale::ApplyCameraPlanes(s.camera, flags, &s.n.near_plane, &s.n.far_plane, &s.n.fov_y);
	} else if ((flags & kReversedInfinite) == kReversedInfinite) { // (the profile's planes are stand-ins for the other convention)
		s.n.near_plane = 1e30f;
		s.n.far_plane  = 0.1f;
	}
}
} // namespace

Copies PossibleCopies(const CapturedFrame& s, const Planes& have, bool mask) {
	Copies copies;
	copies.guides   = s.res[kDepth].present && s.res[kMotion].present && have[kDepth].bytes != 0 && have[kMotion].bytes != 0;
	const auto& own = have[kReactive];
	copies.mask     = copies.guides && mask && s.res[kReactive].present && own.bytes != 0 && own.format == kR8 && s.n.render.w <= own.w && s.n.render.h <= own.h;
	return copies;
}
bool ExactCopies(const CapturedFrame& s, const Planes& have) {
	if (!s.res[kDepth].present || !s.res[kMotion].present) return false;
	for (const unsigned i: {kColor, kDepth, kMotion}) {
		const auto& own = have[i];
		if (own.bytes == 0 || own.w < s.n.render.w || own.h < s.n.render.h || own.format != static_cast<uint32_t>(s.res[i].t.Format())) return false;
	}
	return true;
}

void Handover::Arm(uint64_t id, Copies copies, bool kept) {
	armed_ = copies_of_ = id;
	copies_             = copies;
	taa_kept_.store(kept, std::memory_order_relaxed);
}

bool Handover::UseCopies(CapturedFrame& s, const UpscalerImages& upscaler, bool strict) const {
	const auto use = [&](unsigned role) {
		s.res[role].t      = upscaler.image[role];
		s.res[role].handle = 0;
	};
	if (copies_.guides) {
		use(kDepth);
		use(kMotion);
		s.early_guides = true;
	}
	if (!strict) return true;
	if (copies_.mask) {
		use(kReactive);
	} else {
		s.res[kReactive] = {};
	}
	return s.early_guides;
}

void Handover::ApplyStrict(CapturedFrame& s, const Pass& pass, double now, double elapsed) {
	next_            = {s.source_id, static_cast<uint64_t>(pass.level + 1), s.n.render.w, s.n.render.h, now};
	const bool reset = last_.Reset(next_, elapsed == 0 || elapsed > kPause);
	s.n.reset        = reset ? 1 : 0;
	if (pass.display_scene) ApplyCamera(s, pass.upscaler_flags);
	strict_.frames++;
	strict_.resets += reset ? 1 : 0;
}

std::optional<CapturedFrame> Handover::Take(const Pass& pass, const UpscalerImages& upscaler, double now) {
	if (taa_ == nullptr || armed_ == 0 || taa_->id != armed_) return std::nullopt;
	armed_          = 0;
	CapturedFrame s = *taa_;
	if (!UseCopies(s, upscaler, pass.strict)) return std::nullopt;
	if (s.n.render != Size {pass.scene.Width5() + 1u, pass.scene.Height5() + 1u}) return std::nullopt;
	s.stage               = kLastPassStage;
	s.packet              = pass.packet;
	s.shader              = pass.shader;
	s.res[kColor].t       = pass.scene;
	s.res[kColor].handle  = pass.scene_at;
	s.res[kOutput].t      = upscaler.image[kOutput]; // (the draw reads it there)
	s.res[kOutput].handle = 0;
	s.n.output            = {upscaler.plane[kOutput].w, upscaler.plane[kOutput].h};
	s.n.output_scale      = 1.0f; // (the scene has been exposed)
	if (TaaKept()) s.n.jitter[0] = s.n.jitter[1] = 0.0f;
	const double elapsed = time_ == 0 ? 0 : now - time_;
	s.n.frame_ms         = elapsed > 0.001 && elapsed < kPause ? static_cast<float>(elapsed * 1000) : 16.6667f;
	s.n.reset            = elapsed == 0 || elapsed > kPause ? 1 : 0;
	if (pass.strict) ApplyStrict(s, pass, now, elapsed);
	time_ = now;
	return s;
}

} // namespace Picture::Adapters::Composite
#endif
