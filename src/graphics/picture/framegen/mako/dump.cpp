#include "graphics/picture/framegen/mako/dump.h"

#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/framegen/dumpNumber.h"

#include <cstdio>

namespace Picture::FrameGen::Mako {
namespace {

vk::BufferImageCopy WholeFrame(vk::Extent2D extent, vk::DeviceSize offset) {
	vk::BufferImageCopy c {};
	c.bufferOffset     = offset;
	c.imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	c.imageExtent      = vk::Extent3D {extent.width, extent.height, 1};
	return c;
}

std::string TextFileName(int n) {
	char name[32];
	std::snprintf(name, sizeof(name), "mako-%03d.txt", n);
	return name;
}

} // namespace

Dump::Dump(Libs::Graphics::GraphicContext& graphics, Libs::Graphics::CommandScheduler& scheduler, DumpSettings settings, bool hud, bool both_queues)
    : m_graphics(graphics), m_scheduler(scheduler), m_settings(std::move(settings)), m_hud(hud), m_both_queues(both_queues), m_start(MonoSec()), m_on(!m_settings.dir.empty()) {}

// Whether a dump is due now (starts a run of `frames`): the trigger file, else the next of the seconds.
bool Dump::Due() {
	if (m_left > 0) return true;
	if (!m_settings.trigger.empty()) {
		if (std::remove(m_settings.trigger.c_str()) != 0) return false;
		m_left = m_settings.frames;
		std::fprintf(stderr, "[MAKO FG] dump: triggered (%d %s)\n", m_settings.frames, m_settings.holdout ? "held-out frames" : "frames");
		return true;
	}
	const auto&  at  = m_settings.at;
	const double now = MonoSec() - m_start;
	while (m_next < at.size() && now > at[m_next] + 30.0) m_next++;
	if (m_next >= at.size() || now < at[m_next]) return false;
	m_next++;
	m_left = m_settings.frames;
	return true;
}

Dump::Sample Dump::NextFrame(bool can_start) {
	const Sample last = m_sample;
	m_sample          = Sample::None;
	if (!m_settings.holdout || !m_on || m_recorded) return m_sample;
	if (last == Sample::Kept) {
		m_sample = Sample::After;
	} else if (can_start && Due()) {
		m_sample = Sample::Kept;
	}
	return m_sample;
}

bool Dump::Holds(int part) const {
	return part != (m_settings.holdout ? kFlow : kReference);
}

// The layout at these sizes, and its buffer. The reference lies first: it is there before the others.
bool Dump::Reserve(const Shape& shape) {
	m_shape = shape;
	for (int part: {kA, kB, kGenerated, kReference}) m_bytes[part] = vk::DeviceSize(shape.extent.width) * shape.extent.height * 4;
	m_bytes[kFlow]       = vk::DeviceSize(shape.flow_w) * shape.flow_h * 32; // (the 8 planes MAKO FG reads)
	vk::DeviceSize total = 0;
	for (int part: {kReference, kA, kB, kGenerated, kFlow}) {
		m_offset[part] = total;
		if (Holds(part)) total += m_bytes[part];
	}
	if (m_buffer.buffer && m_buffer.size < total) m_buffer.Destroy(m_graphics);
	if (m_buffer.buffer) return true;
	if (m_buffer.Create(m_graphics, total, vk::BufferUsageFlagBits::eTransferDst, true, m_both_queues) && m_buffer.mapped != nullptr) return true;
	std::fprintf(stderr, "[MAKO FG] dump: no host-visible buffer of %llu MiB; dump off\n", static_cast<unsigned long long>(total >> 20u));
	m_buffer.Destroy(m_graphics);
	m_on = false;
	return false;
}

bool Dump::RecordKept(vk::CommandBuffer command, vk::Image frame, const Shape& shape) {
	if (!Reserve(shape)) {
		Drop();
		return false;
	}
	PassBarrier(command);
	command.copyImageToBuffer(frame, vk::ImageLayout::eGeneral, m_buffer.buffer, WholeFrame(m_shape.extent, m_offset[kReference]));
	return true;
}

void Dump::Record(vk::CommandBuffer command, const Pictures& pictures, const Shape& shape, float t) {
	if (!m_on || m_recorded) return;
	if (m_settings.holdout) {
		if (m_sample != Sample::After || !m_buffer.buffer) return; // (the buffer holds N+1 since the last real frame)
	} else if (!Due() || !Reserve(shape)) {
		return;
	}
	PassBarrier(command);
	const auto picture = [&](vk::Image image, Part part) {
		command.copyImageToBuffer(image, vk::ImageLayout::eGeneral, m_buffer.buffer, WholeFrame(m_shape.extent, m_offset[part]));
	};
	picture(pictures.a, kA);
	picture(pictures.b, kB);
	picture(pictures.generated, kGenerated);
	if (!m_settings.holdout) command.copyBuffer(pictures.flow, m_buffer.buffer, vk::BufferCopy {0, m_offset[kFlow], m_bytes[kFlow]});
	vk::MemoryBarrier read {};
	read.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
	read.dstAccessMask = vk::AccessFlagBits::eHostRead;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eHost, {}, read, {}, {});
	m_recorded = true;
	m_tick     = 0;
	m_t        = t;
}

void Dump::Submitted(uint64_t tick) {
	if (m_recorded && m_tick == 0) m_tick = tick;
}

void Dump::Write(bool wait) {
	if (!m_recorded || m_tick == 0) return;
	if (!m_scheduler.IsFree(m_tick)) {
		if (!wait) return;
		m_scheduler.Wait(m_tick);
	}
	m_recorded = false;
	(void)vmaInvalidateAllocation(m_graphics.allocator, m_buffer.allocation, 0, VK_WHOLE_SIZE);
	WriteFiles();
	if (--m_left == 0 || !m_on) m_buffer.Destroy(m_graphics);
}

void Dump::WriteFiles() {
	static constexpr const char* kName[kParts] {"a", "b", "gen", "flow", "ref"};
	const auto*                  bytes = static_cast<const uint8_t*>(m_buffer.mapped);
	const char*                  dir   = m_settings.dir.c_str();
	char                         path[512];
	const int                    n = ClaimDumpNumber(m_settings.dir, TextFileName);
	if (n < 0) {
		std::fprintf(stderr, "[MAKO FG] dump: cannot write to %s; dump off\n", dir);
		m_on = false;
		return;
	}
	for (int part = 0; part < kParts; part++) {
		if (!Holds(part)) continue;
		std::snprintf(path, sizeof(path), "%s/mako-%03d-%s.raw", dir, n, kName[part]);
		if (FILE* f = std::fopen(path, "wb")) {
			std::fwrite(bytes + m_offset[part], 1, m_bytes[part], f);
			std::fclose(f);
		}
	}
	if (FILE* f = std::fopen((m_settings.dir + "/" + TextFileName(n)).c_str(), "w")) {
		std::fprintf(f, "frame %u %u format %d flow %u %u t %g hud %d holdout %d\n", m_shape.extent.width, m_shape.extent.height,
		             static_cast<int>(m_shape.format), m_shape.flow_w, m_shape.flow_h, static_cast<double>(m_t), m_hud ? 1 : 0,
		             m_settings.holdout ? 1 : 0);
		std::fclose(f);
	}
	std::fprintf(stderr, "[MAKO FG] dump %d written to %s\n", n, dir);
}

void Dump::Destroy() {
	Write(true);
	m_buffer.Destroy(m_graphics);
}

} // namespace Picture::FrameGen::Mako
