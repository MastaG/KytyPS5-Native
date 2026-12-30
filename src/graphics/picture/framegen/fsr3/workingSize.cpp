#include "graphics/picture/framegen/fsr3/workingSize.h"

#include "graphics/picture/framegen/fsr3/generatorRules.h"

namespace Picture::FrameGen::Fsr3 {
namespace {
using L = vk::ImageLayout;
} // namespace

bool WorkingSize::Takes(const Target& frame) const {
	return IsShrunk(SizeOf(frame.extent), height);
}

void WorkingSize::Free() {
	for (auto* i: {&current, &previous, &output}) FreeImage(g, *i);
}

bool WorkingSize::Fit(OwnedImage& image, vk::Format format, vk::Extent2D size, bool storage) {
	if (FitImage(g, image, format, size, queues, storage)) return true;
	health.Fail("no memory for the frames at %ux%u", size.width, size.height);
	return false;
}

bool WorkingSize::Shrink(vk::CommandBuffer command, const Target& frame, vk::ImageLayout layout, OwnedImage& into, Target* small) {
	const vk::Extent2D size = ExtentOf(ShrunkSize(SizeOf(frame.extent), height));
	if (!Fit(into, frame.format, size, queues == Queues::Any)) return false;
	if (layout != L::eTransferSrcOptimal) Barrier(command, frame.image, layout, L::eTransferSrcOptimal, kAny, kCopyRead);
	Barrier(command, into.Get(), into.layout, L::eTransferDstOptimal, kAny, kCopyWrite);
	scaler.Scale(command, frame.image, frame.extent, into.Get(), size, frame.format);
	Barrier(command, into.Get(), L::eTransferDstOptimal, layout, kCopyWrite, kAnyRead);
	into.layout = layout;
	if (layout != L::eTransferSrcOptimal) Barrier(command, frame.image, L::eTransferSrcOptimal, layout, kCopyRead, kAnyRead);
	*small = {into.Get(), frame.format, size, into.image.usage, frame.guides, frame.linear};
	return true;
}

bool WorkingSize::ShrinkCurrent(vk::CommandBuffer command, const Target& real, Target* small) {
	return Shrink(command, real, L::eTransferSrcOptimal, current, small);
}

bool WorkingSize::ShrinkPrevious(vk::CommandBuffer command, const Target& frame, Target* small) {
	return Shrink(command, frame, L::eShaderReadOnlyOptimal, previous, small);
}

bool WorkingSize::Open(vk::CommandBuffer command, const Target& real, const Target& to, Target* small, Target* generated) {
	const vk::Extent2D size = current.Extent();
	if (!Fit(output, to.format, size, true)) return false;
	Barrier(command, current.Get(), current.layout, L::eShaderReadOnlyOptimal, kAny, kShaderRead);
	Barrier(command, output.Get(), output.layout, L::eGeneral, kAny, kShaderWrite);
	current.layout = L::eShaderReadOnlyOptimal;
	output.layout  = L::eGeneral;
	*small         = {current.Get(), real.format, size, current.image.usage, real.guides, real.linear};
	*generated     = {output.Get(), to.format, size, output.image.usage};
	return true;
}

void WorkingSize::Close(vk::CommandBuffer command, const Target& to) {
	Barrier(command, output.Get(), L::eGeneral, L::eTransferSrcOptimal, kShaderWrite, kCopyRead);
	output.layout = L::eTransferSrcOptimal;
	Barrier(command, to.image, L::eGeneral, L::eTransferDstOptimal, kAny, kCopyWrite);
	scaler.Scale(command, output.Get(), output.Extent(), to.image, to.extent, to.format);
	Barrier(command, to.image, L::eTransferDstOptimal, L::eGeneral, kCopyWrite, kAny);
}

} // namespace Picture::FrameGen::Fsr3
