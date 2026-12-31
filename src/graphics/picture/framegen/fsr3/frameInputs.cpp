#include "graphics/picture/framegen/fsr3/frameInputs.h"

#include "graphics/picture/framegen/fsr3/generatorRules.h"
#include "graphics/picture/framegen/fsr3/report.h"

#include <array>
#include <span>
#include <utility>

namespace Picture::FrameGen::Fsr3 {
namespace {

using L = vk::ImageLayout;
using U = vk::ImageUsageFlagBits;

} // namespace

bool FrameInputs::Make(vk::Format format, vk::Extent2D frame, vk::Extent2D largest) {
	flow_extent = ExtentOf(FlowSize(SizeOf(frame), settings.flow_divisor));
	return MakeImage(g, depth, vk::Format::eR32Sfloat, largest, U::eSampled | U::eTransferDst, Where()) &&
	       MakeImage(g, motion, vk::Format::eR16G16Sfloat, largest, U::eSampled | U::eTransferDst | U::eStorage, Where()) &&
	       (settings.flow_from_frame || MakeFlowCopy(format));
}

bool FrameInputs::MakeFlowCopy(vk::Format format) {
	if (flow_copy) return true;
	const auto usage = U::eSampled | U::eTransferDst | Scaled();
	return MakeImage(g, flow_copy, format, flow_extent, settings.check_from_flow_copy ? usage | U::eTransferSrc : usage, Where());
}

// Two pictures of the frame's size: about 63 MiB at 4K, 16 MiB at 1080p.
void FrameInputs::MakeWithoutHud(vk::Format format, vk::Extent2D frame) {
	if (format != vk::Format::eA2B10G10R10UnormPack32 && format != vk::Format::eR8G8B8A8Unorm) return; // (what the native path saves)
	const auto usage = U::eTransferDst | U::eTransferSrc | U::eSampled | Scaled();
	if (MakeImage(g, without_hud[turn], format, frame, usage, Where()) && MakeImage(g, without_hud[turn ^ 1u], format, frame, usage, Where())) return;
	// (Both or none: with one of them every second frame would go without.)
	Report("no memory for the frames without their HUD: it is interpolated with the scene\n");
	for (auto& i: without_hud) FreeImage(g, i);
}

void FrameInputs::Free() {
	for (auto* i: {&without_hud[turn], &without_hud[turn ^ 1u], &full, &depth, &motion, &flow_copy}) FreeImage(g, *i);
	has_current = has_previous = false;
	flow_extent                = {};
}

void FrameInputs::NextFrame() {
	has_previous = has_current;
	has_current  = false;
	turn ^= 1u;
}

Target FrameInputs::Source(const Target& real) const {
	Target source = real;
	if (has_current) source.image = without_hud[turn].Get();
	return source;
}

vk::Image FrameInputs::WithoutHudOfSize(vk::Extent2D size) const {
	if (has_current && without_hud[turn].Extent() == size) return without_hud[turn].Get();
	return has_current && full_current && full.Extent() == size ? full.Get() : vk::Image {};
}

void FrameInputs::Copy(vk::CommandBuffer command, vk::Buffer buffer, const Target& real, const Guides& guides, bool with_flow_copy, Scaler& scaler) {
	const std::array<OwnedImage*, 3> all {&depth, &motion, &flow_copy};
	const auto                       images = std::span(all).first(with_flow_copy ? 3 : 2);
	Barrier(command, buffer, kAnyWrite, kCopyRead); // the native GPU wrote it through its own mappings, and had finished before this flip
	for (auto* i: images) {
		Barrier(command, i->Get(), L::eUndefined, L::eTransferDstOptimal, {vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eShaderRead},
		        kCopyWrite);
	}
	CopyPlane(command, buffer, guides.depth, depth);
	CopyPlane(command, buffer, guides.motion, motion);
	// (A frame that comes without this picture never takes the one before it: other pixels, another layout.)
	full_current = false;
	has_current  = guides.hudless_ok && CopyWithoutHud(command, buffer, real.extent, guides.hudless, scaler);
	if (has_current && real.marked.extent.width != 0) CopyMarked(command, real);
	if (with_flow_copy) scaler.Scale(command, Source(real).image, real.extent, flow_copy.Get(), flow_copy.Extent(), real.format); // at exactly half a 2x2 box
	for (auto* i: images) {
		Barrier(command, i->Get(), L::eTransferDstOptimal, L::eShaderReadOnlyOptimal, kCopyWrite, kShaderRead);
		i->layout = L::eShaderReadOnlyOptimal;
	}
}

// Else FSR would take it for HUD, and show in a generated picture what the later frame has there.
void FrameInputs::CopyMarked(vk::CommandBuffer command, const Target& real) {
	const vk::Image to = without_hud[turn].Get();
	vk::ImageCopy   region {};
	region.srcSubresource = region.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	region.srcOffset = region.dstOffset = vk::Offset3D {real.marked.offset.x, real.marked.offset.y, 0};
	region.extent                       = vk::Extent3D {real.marked.extent.width, real.marked.extent.height, 1};
	Barrier(command, to, L::eTransferSrcOptimal, L::eTransferDstOptimal, kCopyWrite, kCopyWrite);
	command.copyImage(real.image, L::eTransferSrcOptimal, to, L::eTransferDstOptimal, 1, &region); // (both have the display's format)
	Barrier(command, to, L::eTransferDstOptimal, L::eTransferSrcOptimal, kCopyWrite, kCopyRead);
}

bool FrameInputs::CopyWithoutHud(vk::CommandBuffer command, vk::Buffer buffer, vk::Extent2D size, const GuidePlane& plane, Scaler& scaler) {
	OwnedImage& to = without_hud[turn];
	if (plane.width == 0 || plane.height == 0 || plane.pitch < plane.width || !to) return false;
	const vk::Extent2D own {plane.width, plane.height};
	if (own == size) {
		Barrier(command, to.Get(), to.layout, L::eTransferDstOptimal, kAny, kCopyWrite);
		CopyPlane(command, buffer, plane, to);
	} else { // the frames are generated at a smaller size (Settings::working_height)
		if (!FitImage(g, full, to.Format(), own, Where())) {
			if (!std::exchange(told_no_full, true)) Report("no memory to scale the frames without their HUD: it is interpolated with the scene\n");
			return false;
		}
		Barrier(command, full.Get(), full.layout, L::eTransferDstOptimal, kAny, kCopyWrite);
		CopyPlane(command, buffer, plane, full);
		Barrier(command, full.Get(), L::eTransferDstOptimal, L::eTransferSrcOptimal, kCopyWrite, kCopyRead);
		Barrier(command, to.Get(), to.layout, L::eTransferDstOptimal, kAny, kCopyWrite);
		scaler.Scale(command, full.Get(), own, to.Get(), size, to.Format());
		Barrier(command, full.Get(), L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, kCopyRead, kAnyRead);
		full.layout  = L::eShaderReadOnlyOptimal;
		full_current = true;
	}
	Barrier(command, to.Get(), L::eTransferDstOptimal, L::eTransferSrcOptimal, kCopyWrite, kCopyRead);
	to.layout = L::eTransferSrcOptimal;
	return true;
}

void FrameInputs::ReleaseWithoutHud(vk::CommandBuffer command, Use after) {
	if (!has_current) return;
	Barrier(command, without_hud[turn].Get(), L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, kCopyRead, after);
	without_hud[turn].layout = L::eShaderReadOnlyOptimal;
}

} // namespace Picture::FrameGen::Fsr3
