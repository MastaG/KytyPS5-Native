#include "graphics/picture/framegen/mako/protocol.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace Picture::FrameGen::Mako::Protocol {

std::string TextOf(const Reply& reply) {
	return std::string(reply.text, strnlen(reply.text, sizeof(reply.text) - 1));
}

Request Ask(Op op) {
	Request r;
	r.op = op;
	return r;
}

Request Open(int32_t gpu, Encoding encoding, uint32_t width, uint32_t height, int motion_period, int flow_percent) {
	Request r;
	r.op       = Op::Open;
	r.count    = 1; // one output: 2x
	r.device   = gpu;
	r.encoding = static_cast<int32_t>(encoding);
	r.period   = motion_period;
	r.half     = 1; // FP16 storage, as MAKO's own default
	r.width    = width;
	r.height   = height;
	r.flow     = FlowScale(flow_percent, height);
	return r;
}

Request Schedule(bool prime, float interval) {
	Request r;
	r.op       = Op::Schedule;
	r.interval = interval;
	if (!prime) {
		r.count    = 1;
		r.times[0] = 0.5F;
	}
	return r;
}

std::string HelloMismatch(const Reply& hello) {
	if (hello.first == kVersion && hello.second == sizeof(Request)) return {};
	char text[160];
	std::snprintf(text, sizeof(text), "mako-fg-host speaks protocol %u with %u-byte requests, Kyty %u with %zu", hello.first, hello.second, kVersion,
	              sizeof(Request));
	return text;
}

GpuChoice ChooseGpu(const Reply& devices, const uint8_t (&device_uuid)[16], const uint8_t (&driver_uuid)[16]) {
	GpuChoice    out;
	const size_t count = std::min<size_t>(devices.first, sizeof(devices.text) / sizeof(Gpu));
	for (size_t i = 0; i < count; i++) {
		Gpu gpu;
		std::memcpy(&gpu, devices.text + i * sizeof(Gpu), sizeof(Gpu));
		if (std::memcmp(gpu.device_uuid, device_uuid, sizeof(device_uuid)) != 0) continue;
		if (std::memcmp(gpu.driver_uuid, driver_uuid, sizeof(driver_uuid)) != 0) {
			return {-1, "mako-fg-host loaded another Vulkan driver than Kyty's (check VK_DRIVER_FILES)"};
		}
		out.index = gpu.index;
	}
	if (out.index < 0) return {-1, "mako-fg-host does not list Kyty's GPU"};
	return out;
}

float FlowScale(int percent, uint32_t height) {
	if (percent != 0) return static_cast<float>(percent) / 100.0F;
	const float f = height > 1440 ? 0.8F * 1440.0F / static_cast<float>(height) : 0.8F;
	return std::max(0.25F, f);
}

std::vector<std::string> ProgramEnvironment(const std::vector<std::string>& ours) {
	std::vector<std::string> out {"DISABLE_MAKO=1", "DISABLE_VK_LAYER_VALVE_steam_overlay_1=1", "DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1"};
	for (const auto& v: ours) {
		if (!v.starts_with("LD_PRELOAD=") && !v.starts_with("ENABLE_MAKO=") && !v.starts_with("DISABLE_MAKO=")) out.push_back(v);
	}
	return out;
}

std::optional<uint64_t> Turns::Taken() {
	m_inputs++;
	if (m_prime) {
		m_prime = false;
		m_value += 1;
		return std::nullopt;
	}
	const uint64_t generated = m_value + 1;
	m_value += 2;
	return generated;
}

} // namespace Picture::FrameGen::Mako::Protocol
