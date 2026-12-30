// The compute pass that scales FSR 3's pictures on a queue without blits (graphics/picture/framegen/fsr3/scaler.h), held against the blit it stands for.
#include "graphics/picture/framegen/fsr3/scaler.h"
#include "softwareDevice.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace SoftwareDevice;
using namespace Picture::FrameGen::Fsr3;

// (images.cpp makes images with these; here they come from SoftwareDevice)
namespace Libs::Graphics {
bool GraphicContext::CreateImage(const vk::ImageCreateInfo&, VulkanImage&) {
	return false;
}
void GraphicContext::DeleteImage(VulkanImage&) {}
} // namespace Libs::Graphics

namespace {

using L = vk::ImageLayout;

Pixels Scaled(const Pixels& from, Size to, Queues queues) {
	auto&      d      = TheDevice();
	const auto format = from.ten ? vk::Format::eA2B10G10R10UnormPack32 : vk::Format::eR8G8B8A8Unorm;
	Health     health([](Picture::FrameGen::Trouble) { CHECK(!"the pass failed"); });
	uint64_t   passed = 0;
	Scaler     scaler(d.g, queues, health, [&](uint64_t tick) { return tick <= passed; });
	Image      source(from.size, from.ten), target(to, from.ten);
	HostBuffer up(from.px.size() * 4), down(size_t {to.w} * to.h * 4);
	std::memcpy(up.mapped, from.px.data(), from.px.size() * 4);
	Pixels out(to, from.ten);
	for (int turn = 0; turn < 2; turn++) { // (the second time everything is there, and the pictures are in their layouts)
		std::memset(down.mapped, 0, out.px.size() * 4);
		d.Run([&](vk::CommandBuffer c) {
			Barrier(c, source.image, L::eUndefined, L::eTransferDstOptimal, kAny, kCopyWrite);
			c.copyBufferToImage(up.buffer, source.image, L::eTransferDstOptimal, source.Whole());
			Barrier(c, source.image, L::eTransferDstOptimal, L::eTransferSrcOptimal, kCopyWrite, kCopyRead);
			Barrier(c, target.image, L::eUndefined, L::eTransferDstOptimal, kAny, kCopyWrite);
			scaler.Scale(c, source.image, ExtentOf(from.size), target.image, ExtentOf(to), format);
			Barrier(c, target.image, L::eTransferDstOptimal, L::eTransferSrcOptimal, kCopyWrite, kCopyRead);
			c.copyImageToBuffer(target.image, L::eTransferSrcOptimal, down.buffer, target.Whole());
			Everything(c);
		});
		scaler.Submitted(static_cast<uint64_t>(turn) + 1);
		passed++;
	}
	std::memcpy(out.px.data(), down.mapped, out.px.size() * 4);
	CHECK(scaler.Made() == (queues == Queues::Any));
	scaler.Free();
	CHECK(!scaler.Made());
	return out;
}

} // namespace

PICTURE_TEST(PassScalesAsTheBlit) {
	// To the guides' size, to half, to a working size and back up, by nothing, and to a size that is no multiple of the pass's groups.
	const struct {
		Size from, to;
	} cases[] {{{1920, 1080}, {641, 360}}, {{1920, 1080}, {960, 540}}, {{1280, 720}, {960, 540}}, {{960, 540}, {1280, 720}}, {{640, 360}, {640, 360}}, {{333, 217}, {101, 75}}};
	for (const bool ten: {false, true}) {
		for (const auto& c: cases) {
			const Pixels scene = Scene(c.from, ten, 7, 0, 255), blit = Scaled(scene, c.to, Queues::Graphics), pass = Scaled(scene, c.to, Queues::Any);
			int          most = 0;
			size_t       off  = 0;
			for (int y = 0; y < static_cast<int>(c.to.h); y++) {
				for (int x = 0; x < static_cast<int>(c.to.w); x++) {
					const auto a = blit.At(x, y), b = pass.At(x, y);
					const int  far = std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
					most = std::max(most, far);
					off += far != 0;
				}
			}
			const double part = 100.0 * static_cast<double>(off) / static_cast<double>(blit.px.size());
			std::printf("%d bits, %ux%u to %ux%u: %.2f %% of the pixels differ, by %d at most\n", ten ? 10 : 8, c.from.w, c.from.h, c.to.w, c.to.h, part, most);
			CHECK(most <= 1);
			CHECK(std::any_of(blit.px.begin(), blit.px.end(), [&](uint32_t p) { return p != blit.px[0]; })); // (there is a picture)
		}
	}
}
