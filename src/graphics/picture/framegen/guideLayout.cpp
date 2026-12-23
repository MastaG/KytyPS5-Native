#include "graphics/picture/framegen/guideLayout.h"

#include <algorithm>

namespace Picture::FrameGen {
namespace {
constexpr uint32_t kElement     = 4;       // bytes: R32_FLOAT, R16G16_FLOAT, 8 bits a channel
constexpr uint64_t kRowBytes    = 256;     // a linear image's rows start at multiples of it
constexpr uint64_t kPartBytes   = 0x10000; // every plane and picture starts at one
constexpr uint32_t kUsualLines  = 720;
constexpr uint32_t kLargestSide = 8192, kLeastSide = 64;

constexpr uint64_t RoundUp(uint64_t v, uint64_t step) {
	return (v + step - 1) / step * step;
}
constexpr uint32_t DivideUp(uint32_t v, uint32_t by) {
	return (v + by - 1) / by;
}
} // namespace

GuideLayout LayOutGuides(const GuideAsk& ask) {
	const uint32_t w = std::clamp(ask.render.w, kLeastSide, kLargestSide), h = std::clamp(ask.render.h, kLeastSide, kLargestSide);
	GuideLayout    out;
	// As wide as `lines` lines are at the render size's aspect. The 2 more are for smaller sizes of nearly that aspect, whose division rounds up.
	out.plane.h     = std::min(h, ask.lines);
	out.plane.w     = std::min(w, static_cast<uint32_t>((static_cast<uint64_t>(ask.lines) * w + h - 1) / h) + 2);
	out.pitch       = static_cast<uint32_t>(RoundUp(static_cast<uint64_t>(out.plane.w) * kElement, kRowBytes) / kElement);
	out.plane_bytes = RoundUp(static_cast<uint64_t>(out.pitch) * out.plane.h * kElement, kPartBytes);
	out.planes      = ask.planes;
	out.without_hud = ask.without_hud;
	out.hud_base    = out.plane_bytes * ask.planes * ask.sets;
	out.hud_bytes   = RoundUp(static_cast<uint64_t>(ask.without_hud.w) * ask.without_hud.h * kElement, kPartBytes);
	out.total       = out.hud_base + out.hud_bytes * ask.sets;
	return out;
}

uint32_t GuideLines(bool calibrating, uint32_t title_lines, uint32_t chosen) {
	return calibrating ? title_lines : chosen != 0 ? chosen : std::min(kUsualLines, title_lines);
}

uint32_t GuideFactor(Size render, uint32_t lines, Size plane) {
	uint32_t f = std::max(1u, DivideUp(render.h, lines));
	while (f < 16 && plane.h != 0 && (DivideUp(render.w, f) > plane.w || DivideUp(render.h, f) > plane.h)) f++;
	return f;
}

Size Reduced(Size full, uint32_t factor) {
	return {DivideUp(full.w, factor), DivideUp(full.h, factor)};
}

Cost CostOf(const GuideLayout& guides) {
	constexpr long kFidelityFx = 145, kImages = 30, kFrame = 33;
	const auto     mib         = [](uint64_t bytes) { return static_cast<long>(RoundUp(bytes, kMiB) / kMiB); };
	// The presenter has the present and the previous picture without HUD as images of its own.
	return {.given_back = kFidelityFx + kImages + mib(2 * guides.hud_bytes), .kept = kFrame + mib(guides.total)};
}

} // namespace Picture::FrameGen
