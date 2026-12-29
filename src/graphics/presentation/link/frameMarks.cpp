// The strip of presentation/frameMarks.h, by KytyLink's protocol/frameMark.h.
#include "graphics/presentation/frameMarks.h"

#include "graphics/picture/control/cadenceSwitches.h"
#include "protocol/frameMark.h"
#include "transport/sleeper.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>

namespace Libs::Graphics::FrameMarks {

namespace {

constexpr float WHITE_NITS = 200.0f; // in HDR: as white as SDR is there, so that no screen or tone curve makes something else of it

float Pq(float nits) {
	const float powered = std::pow(nits / 10000.0f, 2610.0f / 16384.0f);
	return std::pow((3424.0f / 4096.0f + 2413.0f / 128.0f * powered) / (1.0f + 2392.0f / 128.0f * powered), 2523.0f / 32.0f);
}

float White(uint32_t source_flags) {
	const bool pq = (source_flags & 4u) != 0, linear = (source_flags & 8u) != 0;
	return !pq ? 1.0f : linear ? WHITE_NITS : Pq(WHITE_NITS); // (linear HDR is in nits: gpu_video_out_overlay.frag)
}

} // namespace

bool On() {
	static const bool on = [] {
		const bool asked = Picture::Control::FrameMarksAsked();
		if (asked) {
			const auto file = Picture::Control::PaceLogFile();
			std::fprintf(stderr, "[frame marks] KYTY_FRAME_MARK=1: each picture has a strip of blocks at its upper edge; %s%s\n", file.empty() ? "there is no file beside this log for its lines: KYTY_FRAMEGEN_PACE_LOG=<file> names one" : "lines in ",
			             file.c_str());
		}
		return asked;
	}();
	return on;
}

PictureMark OfTitle(vk::Extent2D size) {
	static std::atomic<uint32_t> frames {0};
	const KytyLink::MarkPlace    place {.width = size.width, .height = size.height};
	const auto                   area = place.Whole();
	PictureMark                  mark {.frame = ++frames, .at_us = KytyLink::NowUs()};
	if (place.Fits()) {
		mark.area = {{static_cast<int32_t>(area.x), static_cast<int32_t>(area.y)}, {area.width, area.height}};
	}
	return mark;
}

void Draw(vk::CommandBuffer command, vk::ImageView image, vk::Rect2D where, uint32_t source_flags, const PictureMark& mark, Part part) {
	using KytyLink::MarkPlace;
	const MarkPlace place {.width = where.extent.width, .height = where.extent.height};
	if (!place.Fits()) {
		return;
	}
	const auto rect = [&](const MarkPlace::Area& a) {
		return vk::ClearRect {vk::Rect2D {{where.offset.x + static_cast<int32_t>(a.x), where.offset.y + static_cast<int32_t>(a.y)}, {a.width, a.height}}, 0, 1};
	};
	std::array<vk::ClearRect, KytyLink::MARK_AREAS> white;
	size_t                                          count = 0;
	const auto                                      black = rect(part == Part::Ground ? place.Whole() : place.Blocks());
	if (part == Part::Ground) {
		white[count++] = rect(KytyLink::MarkBar(place, static_cast<uint32_t>(mark.at_us)));
	} else {
		const KytyLink::PictureMark says {.generated = mark.IsGenerated(),
		                                .frame     = mark.frame & ((1u << KytyLink::MARK_FRAME_BITS) - 1u),
		                                .before    = static_cast<uint8_t>(std::min(mark.before, 15u)),
		                                .phase     = static_cast<uint8_t>(std::lround(std::min(mark.phase * 256.0f, 255.0f))),
		                                .shown     = static_cast<uint8_t>(mark.shown),
		                                .at_us     = static_cast<uint32_t>(mark.at_us)};
		std::array<MarkPlace::Area, KytyLink::MARK_AREAS> areas;
		for (const size_t all = KytyLink::MarkBlocks(place, says, areas); count < all; count++) {
			white[count] = rect(areas[count]);
		}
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
	vk::ClearAttachment clear {};
	clear.aspectMask                  = vk::ImageAspectFlagBits::eColor;
	clear.clearValue.color.float32[3] = 1.0f;
	command.beginRendering(&rendering);
	command.clearAttachments(1, &clear, 1, &black);
	for (size_t i = 0; i < 3; i++) {
		clear.clearValue.color.float32[i] = White(source_flags);
	}
	command.clearAttachments(1, &clear, static_cast<uint32_t>(count), white.data());
	command.endRendering();
}

} // namespace Libs::Graphics::FrameMarks
