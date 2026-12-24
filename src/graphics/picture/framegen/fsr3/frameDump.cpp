#include "graphics/picture/framegen/fsr3/frameDump.h"

#include "graphics/picture/framegen/dumpNumber.h"
#include "graphics/picture/framegen/fsr3/report.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

namespace Picture::FrameGen::Fsr3 {
namespace {

using L = vk::ImageLayout;

// Memory the CPU reads: cached if there is such. -1: none.
int HostMemoryType(const vk::PhysicalDeviceMemoryProperties& props, uint32_t allowed) {
	using P             = vk::MemoryPropertyFlagBits;
	const auto coherent = P::eHostVisible | P::eHostCoherent;
	for (const auto want: {coherent | P::eHostCached, coherent}) {
		for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
			if ((allowed & (1u << i)) != 0 && (props.memoryTypes[i].propertyFlags & want) == want) return static_cast<int>(i);
		}
	}
	return -1;
}

DumpNumbers NumbersOf(const Target& real, const Guides& f, uint64_t frame_id, double seconds) {
	DumpNumbers d;
	d.seconds         = seconds;
	d.frame           = SizeOf(real.extent);
	d.guides          = SizeOf(f.depth);
	d.render          = {f.render_w, f.render_h};
	d.vk_format       = static_cast<int>(real.format);
	d.boundary        = f.seq;
	d.wanted_boundary = real.guides;
	d.frame_id        = frame_id;
	d.factor          = f.factor;
	d.frame_ms        = f.frame_ms;
	d.near_plane      = f.near_plane;
	d.far_plane       = f.far_plane;
	d.fov_y           = f.fov_y;
	d.reset           = f.reset;
	for (int i = 0; i < 2; i++) {
		d.jitter[i]   = f.jitter[i];
		d.mv_scale[i] = f.mv_scale[i];
	}
	return d;
}

void WriteFiles(const std::string& dir, int n, const std::vector<uint8_t>& pictures, const std::string& line) {
	if (FILE* f = std::fopen((dir + "/" + DumpFileName(n)).c_str(), "wb"); f != nullptr) {
		std::fwrite(pictures.data(), 1, pictures.size(), f);
		std::fclose(f);
	}
	if (FILE* f = std::fopen((dir + "/" + kDumpLinesFile).c_str(), "a"); f != nullptr) {
		std::fputs(line.c_str(), f);
		std::fclose(f);
	}
}

} // namespace

FrameDump::FrameDump(GraphicContext& graphics, const DumpSettings& settings, std::chrono::steady_clock::time_point started)
    : g(graphics), dir(settings.dir), started(started), schedule(settings.at_seconds, settings.frames), on(!settings.dir.empty()) {}

double FrameDump::SinceStart() const {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
}

void FrameDump::Free() {
	if (buffer) g.device.destroyBuffer(buffer);
	if (memory) g.device.freeMemory(memory);
	buffer  = nullptr;
	memory  = nullptr;
	size    = 0;
	pending = false;
}

bool FrameDump::MakeMemory(uint64_t bytes) {
	vk::BufferCreateInfo info {};
	info.size             = bytes;
	info.usage            = vk::BufferUsageFlagBits::eTransferDst;
	info.sharingMode      = vk::SharingMode::eExclusive;
	const auto new_buffer = g.device.createBuffer(info);
	if (new_buffer.result != vk::Result::eSuccess) return false;
	const auto needs = g.device.getBufferMemoryRequirements(new_buffer.value);
	const int  type  = HostMemoryType(g.physical_device_memory_properties, needs.memoryTypeBits);
	if (type < 0) {
		g.device.destroyBuffer(new_buffer.value);
		return false;
	}
	vk::MemoryAllocateInfo allocate {};
	allocate.allocationSize  = needs.size;
	allocate.memoryTypeIndex = static_cast<uint32_t>(type);
	const auto new_memory    = g.device.allocateMemory(allocate);
	if (new_memory.result != vk::Result::eSuccess) {
		g.device.destroyBuffer(new_buffer.value);
		return false;
	}
	if (g.device.bindBufferMemory(new_buffer.value, new_memory.value, 0) != vk::Result::eSuccess) {
		g.device.freeMemory(new_memory.value);
		g.device.destroyBuffer(new_buffer.value);
		return false;
	}
	buffer = new_buffer.value;
	memory = new_memory.value;
	size   = bytes;
	return true;
}

bool FrameDump::Record(vk::CommandBuffer command, const Pictures& pictures, const Guides& guides, uint64_t frame_id) {
	if (!on) return false;
	const double now = SinceStart();
	if (!schedule.Due(now)) return false;
	numbers = NumbersOf(pictures.real, guides, frame_id, now);
	layout  = LayoutOfDump(numbers.frame, numbers.guides, pictures.without_hud != nullptr);
	if (buffer && size < layout.total) Free();
	if (!buffer && !MakeMemory(layout.total)) {
		Report("dump: no host-visible buffer of %llu MiB; dump off\n", static_cast<unsigned long long>(layout.total >> 20u));
		on = false;
		return false;
	}
	Copy(command, pictures);
	pending = true;
	return true;
}

void FrameDump::Copy(vk::CommandBuffer command, const Pictures& p) const {
	const auto to_source = [&](vk::Image i) { Barrier(command, i, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal, kShaderRead, kCopyRead); };
	const auto back      = [&](vk::Image i, Use after) { Barrier(command, i, L::eTransferSrcOptimal, L::eShaderReadOnlyOptimal, kCopyRead, after); };
	const auto copy      = [&](vk::Image i, L image_layout, Size s, DumpLayout::Part part) {
		vk::BufferImageCopy region {};
		region.bufferOffset     = layout.offset[part];
		region.imageSubresource = vk::ImageSubresourceLayers {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		region.imageExtent      = vk::Extent3D {s.w, s.h, 1};
		command.copyImageToBuffer(i, image_layout, buffer, 1, &region);
	};
	to_source(p.real.image);
	Barrier(command, p.generated.image, L::eGeneral, L::eGeneral, kAnyWrite, kCopyRead);
	to_source(p.depth.Get());
	to_source(p.motion.Get());
	copy(p.real.image, L::eTransferSrcOptimal, numbers.frame, DumpLayout::Real);
	copy(p.generated.image, L::eGeneral, numbers.frame, DumpLayout::Generated);
	copy(p.depth.Get(), L::eTransferSrcOptimal, numbers.guides, DumpLayout::Depth);
	copy(p.motion.Get(), L::eTransferSrcOptimal, numbers.guides, DumpLayout::Motion);
	if (p.without_hud) {
		to_source(p.without_hud);
		copy(p.without_hud, L::eTransferSrcOptimal, numbers.frame, DumpLayout::WithoutHud);
		back(p.without_hud, kShaderRead);
	}
	back(p.real.image, {vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead});
	back(p.depth.Get(), kShaderRead);
	back(p.motion.Get(), kShaderRead);
	Barrier(command, buffer, kCopyWrite, {vk::PipelineStageFlagBits2::eHost, vk::AccessFlagBits2::eHostRead});
}

void FrameDump::Write() {
	if (!pending) return;
	pending           = false;
	void*      mapped = nullptr;
	const auto result = g.device.mapMemory(memory, 0, VK_WHOLE_SIZE, {}, &mapped);
	if (result != vk::Result::eSuccess || mapped == nullptr) {
		on = false;
		return;
	}
	auto pictures = std::make_shared<std::vector<uint8_t>>(layout.FileBytes());
	std::memcpy(pictures->data(), mapped, pictures->size());
	g.device.unmapMemory(memory);
	numbers.n = ClaimDumpNumber(dir, DumpFileName);
	if (schedule.Written()) Free(); // (memory is scarce: only while dumping)
	if (numbers.n < 0) {
		Report("dump: cannot write to %s; dump off\n", dir.c_str());
		on = false;
		return;
	}
	std::thread([pictures, dir = dir, line = DumpLine(numbers, layout), n = numbers.n] { WriteFiles(dir, n, *pictures, line); }).detach();
	Report("dump %d: frame seq %llu (flip wanted %llu) at %.1f s\n", numbers.n, static_cast<unsigned long long>(numbers.boundary),
	       static_cast<unsigned long long>(numbers.wanted_boundary), numbers.seconds);
}

} // namespace Picture::FrameGen::Fsr3
