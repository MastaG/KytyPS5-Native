// The marks of presentation/fkat.h, by KytyLink's protocol/fkat.h.
#include "graphics/presentation/fkat.h"

#include "graphics/picture/control/cadenceSwitches.h"
#include "protocol/fkat.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>

namespace Libs::Graphics::Fkat {

namespace {

constexpr float WHITE_NITS = 200.0f; // in HDR: as white as SDR is there, so that no screen or tone curve makes something else of it

float Pq(float nits) {
	const float powered = std::pow(nits / 10000.0f, 2610.0f / 16384.0f);
	return std::pow((3424.0f / 4096.0f + 2413.0f / 128.0f * powered) / (1.0f + 2392.0f / 128.0f * powered), 2523.0f / 32.0f);
}

// Of SDR's 0 to 1, as the display has it. Of the stripe's colours the ends are 0 and 1, and what lies between is only to look different.
float Level(uint32_t source_flags, float light) {
	const bool pq = (source_flags & 4u) != 0, linear = (source_flags & 8u) != 0;
	if (!pq) return light;
	if (linear) return WHITE_NITS * light; // (in nits: gpu_video_out_overlay.frag)
	return light == 0 ? 0 : std::round(Pq(WHITE_NITS * light) * 1023.0f) / 1023.0f; // (a number that 10 bits have: what lies between two of them a draw and a compute pass round each in its own way)
}

} // namespace

bool On() {
	static const bool on = [] {
		const bool asked = Picture::Control::FkatAsked();
		if (asked) {
			const auto file = Picture::Control::PaceLogFile();
			std::fprintf(stderr, "[fkat] KYTY_FKAT=1: each picture has a strip of blocks at its upper edge and a bar at the left one; %s%s\n", file.empty() ? "there is no file beside this log for its lines: KYTY_FRAMEGEN_PACE_LOG=<file> names one" : "lines in ",
			             file.c_str());
		}
		return asked;
	}();
	return on;
}

FkatMark OfTitle(vk::Extent2D size) {
	static std::atomic<uint32_t> frames {0};
	const KytyLink::FkatPlace    place {.width = size.width, .height = size.height};
	const auto                   area = place.Whole();
	FkatMark                  mark {.frame = ++frames, .at_us = KytyLink::NowUs()};
	if (place.Fits()) {
		mark.area = {{static_cast<int32_t>(area.x), static_cast<int32_t>(area.y)}, {area.width, area.height}};
	}
	return mark;
}

Fills FillsOf(vk::Rect2D where, uint32_t source_flags, const FkatMark& mark, Part part) {
	using KytyLink::FkatPlace;
	static_assert(KytyLink::FKAT_AREAS + KytyLink::FKAT_EDGE_AREAS + 4 <= Fills::MOST);
	Fills           fills;
	uint32_t        count = 0;
	const FkatPlace place {.width = where.extent.width, .height = where.extent.height};
	if (!place.Fits()) {
		return fills;
	}
	const auto put = [&](const FkatPlace::Area& a) {
		fills.rects[count++] = vk::Rect2D {{where.offset.x + static_cast<int32_t>(a.x), where.offset.y + static_cast<int32_t>(a.y)}, {a.width, a.height}};
	};
	const auto step = [&](const std::array<float, 3>& light) { // all that were put since the last one
		auto& s = fills.steps[fills.step_count];
		s.from  = fills.step_count == 0 ? 0 : fills.steps[fills.step_count - 1].from + fills.steps[fills.step_count - 1].count;
		s.count = count - s.from;
		s.colour = {Level(source_flags, light[0]), Level(source_flags, light[1]), Level(source_flags, light[2]), 1.0f};
		fills.step_count++;
	};
	if (part == Part::Ground) {
		put(place.Whole());
		step({0, 0, 0});
		put(KytyLink::FkatBar(place, static_cast<uint32_t>(mark.at_us)));
		step({1, 1, 1});
		return fills;
	}
	put(place.Blocks());
	put(place.Edge());
	step({0, 0, 0});
	const KytyLink::FkatMark says {.generated = mark.IsGenerated(),
	                                .frame     = mark.frame & ((1u << KytyLink::FKAT_FRAME_BITS) - 1u),
	                                .before    = static_cast<uint8_t>(std::min(mark.before, 15u)),
	                                .phase     = static_cast<uint8_t>(std::lround(std::min(mark.phase * 256.0f, 255.0f))),
	                                .shown     = static_cast<uint8_t>(mark.shown),
	                                .at_us     = static_cast<uint32_t>(mark.at_us)};
	std::array<FkatPlace::Area, KytyLink::FKAT_AREAS>      areas;
	std::array<FkatPlace::Area, KytyLink::FKAT_EDGE_AREAS> edge;
	for (size_t i = 0, all = KytyLink::FkatBlocks(place, says, areas); i < all; i++) {
		put(areas[i]);
	}
	for (size_t i = 0, all = KytyLink::FkatEdgeBlocks(place, says, edge); i < all; i++) {
		put(edge[i]);
	}
	step({1, 1, 1});
	put(place.EdgeColour());
	step(KytyLink::FkatColour(static_cast<uint32_t>(mark.shown)));
	return fills;
}

void Draw(vk::CommandBuffer command, vk::ImageView image, vk::Rect2D where, uint32_t source_flags, const FkatMark& mark, Part part) {
	const Fills fills = FillsOf(where, source_flags, mark, part);
	if (fills.step_count == 0) {
		return;
	}
	vk::RenderingAttachmentInfo attachment {};
	attachment.imageView   = image;
	attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
	attachment.loadOp      = vk::AttachmentLoadOp::eLoad;
	attachment.storeOp     = vk::AttachmentStoreOp::eStore;
	vk::RenderingInfo rendering {};
	rendering.renderArea           = where;
	rendering.layerCount           = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments    = &attachment;
	command.beginRendering(&rendering);
	for (const auto& step: std::span(fills.steps).first(fills.step_count)) {
		vk::ClearAttachment clear {};
		clear.aspectMask = vk::ImageAspectFlagBits::eColor;
		std::copy(step.colour.begin(), step.colour.end(), clear.clearValue.color.float32.begin());
		std::array<vk::ClearRect, Fills::MOST> rects;
		std::ranges::transform(fills.Of(step), rects.begin(), [](const vk::Rect2D& r) { return vk::ClearRect {r, 0, 1}; });
		command.clearAttachments(1, &clear, step.count, rects.data());
	}
	command.endRendering();
}

} // namespace Libs::Graphics::Fkat
