#include "graphics/picture/adapters/frameFit.h"

#if defined(__linux__)
#include <algorithm>

#include "graphics/picture/adapters/pssr/packetCheck.h"

namespace Picture::Adapters {
namespace {
// Image formats by the T#'s number (gpu/image.h).
constexpr uint32_t kR32f = 22, kRg16f = 29, kRgba16f = 71;

Size ImageSize(const Gpu::Texture& t) {
	return {t.Width5() + 1u, t.Height5() + 1u};
}
uint32_t Format(const Gpu::Texture& t) {
	return static_cast<uint32_t>(t.Format());
}

// All but the size.
bool FormFits(const CapturedFrame& s, unsigned role, const Gpu::LinearPlane& have, const FitRules& rules) {
	const auto& image = s.res[role];
	if (!image.present || have.bytes == 0) return false;
	if (s.stage == kPssrStage) { // any view: the packet's check has looked at them
		return have.format == (role == kDepth ? kR32f : role == kMotion ? kRg16f : kRgba16f);
	}
	const uint32_t format  = Format(image.t);
	const bool     rebuilt = rules.motion_rebuilt && role == kMotion;
	if (!(rebuilt ? Gpu::Plain2DShape(image.t) : Gpu::Plain2D(image.t))) return false;
	if (format == have.format) return true;
	if (role == kMotion && have.format == kRg16f) return rebuilt || (rules.motion_in_rgba && format == kRgba16f);
	return role == kColor && s.stage == kLastPassStage && rules.scene_format != 0 && format == rules.scene_format && have.format == kRgba16f;
}
bool SizeFits(const CapturedFrame& s, unsigned role, const Gpu::LinearPlane& have) {
	return s.dims[role][0] <= have.w && s.dims[role][1] <= have.h;
}

std::optional<FrameFit::TooSmall> OnlyTooSmall(const CapturedFrame& s, unsigned role, const Gpu::LinearPlane& have, const FitRules& rules) {
	if (s.stage == kPssrStage || !FormFits(s, role, have, rules)) return std::nullopt; // (a packet's sizes are the session's to know)
	// The whole image, not only this frame's part: a dynamic resolution that climbs inside it then needs one restart, not several.
	const Size whole = ImageSize(s.res[role].t);
	return FrameFit::TooSmall {role == kOutput, {std::max(s.dims[role][0], whole.w), std::max(s.dims[role][1], whole.h)}, {have.w, have.h}};
}

// The game's output is larger than the upscaler's: the program that stretches writes one format (a packet's check has seen to its own).
bool StretchFits(const CapturedFrame& s, const Gpu::LinearPlane& have) {
	const auto& out = s.res[kOutput];
	if (!out.present || have.bytes == 0 || have.format != kRgba16f) return false;
	if (have.w >= s.dims[kOutput][0] || have.h >= s.dims[kOutput][1]) return false; // smaller one way, larger the other
	// Compressed colours are expanded only by the copy that keeps the size.
	if (s.stage == kPssrStage) return (s.pssr_pack & Pssr::kPackTonemap) == 0;
	return Gpu::Plain2D(out.t) && Format(out.t) == kRgba16f;
}
} // namespace

void SetExtents(CapturedFrame& s) {
	for (unsigned i = 0; i < kResCount; i++) {
		Size size = ImageSize(s.res[i].t);
		if (i != kOutput && s.n.render.w != 0 && s.n.render.h != 0) {
			size = {std::min(size.w, s.n.render.w), std::min(size.h, s.n.render.h)};
		}
		s.dims[i] = {size.w, size.h};
	}
}

bool Fits(const CapturedFrame& s, unsigned role, const Planes& have, const FitRules& rules) {
	return FormFits(s, role, have[role], rules) && SizeFits(s, role, have[role]);
}

FrameFit CheckFit(const CapturedFrame& s, const Planes& have, const FitRules& rules) {
	FrameFit fit;
	for (unsigned i: {kColor, kDepth, kMotion, kReactive, kComposition}) {
		const bool cleared = (i == kReactive || i == kComposition) && !s.res[i].present && rules.masks_optional && have[i].bytes != 0;
		if (!cleared && !Fits(s, i, have, rules)) {
			fit.too_small = OnlyTooSmall(s, i, have[i], rules);
			return fit;
		}
	}
	// An output image larger than the upscaler's picture is room, not a wish for a larger one: the picture is stretched into it.
	fit.stretched = have[kOutput].w < s.dims[kOutput][0] || have[kOutput].h < s.dims[kOutput][1];
	if (rules.output_as_target && !Fits(s, kOutput, have, rules)) {
		fit.too_small = OnlyTooSmall(s, kOutput, have[kOutput], rules);
		return fit;
	}
	fit.inputs_ok = true;
	fit.ok        = fit.stretched ? StretchFits(s, have[kOutput]) : Fits(s, kOutput, have, rules);
	return fit;
}

FrameFit::TooSmall WholeColour(const CapturedFrame& s, const Planes& have) {
	Size need = s.n.render;
	if (s.res[kColor].present && Gpu::Plain2D(s.res[kColor].t)) {
		const Size whole = ImageSize(s.res[kColor].t);
		need             = {std::max(need.w, whole.w), std::max(need.h, whole.h)};
	}
	return {false, need, {have[kColor].w, have[kColor].h}};
}

bool CanStretchScene(const CapturedFrame& s) {
	const auto& scene  = s.res[kColor];
	const auto& output = s.res[kOutput];
	const auto  taken  = [](const Resource& r) { return r.present && Gpu::Plain2D(r.t) && Format(r.t) == kRgba16f; };
	if (!taken(scene) || !taken(output)) return false;
	const Size whole = ImageSize(scene.t);
	return s.n.render.w != 0 && s.n.render.h != 0 && s.n.render.w <= whole.w && s.n.render.h <= whole.h;
}

} // namespace Picture::Adapters
#endif
