#include "graphics/picture/run/dump.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/image.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

namespace {
struct Picked { // one image of one frame, copied out
	uint64_t             frame = 0;
	const char*          name  = "";
	Gpu::LinearPlane     plane;
	std::vector<uint8_t> bytes;

	[[nodiscard]] unsigned Channels() const { return plane.format == Gpu::kRgba16f ? 4 : plane.format == Gpu::kRg16f ? 2 : 1; }
	[[nodiscard]] float    At(uint32_t x, uint32_t y, unsigned channel) const {
		const uint8_t* px = bytes.data() + (static_cast<uint64_t>(y) * plane.pitch + x) * plane.bpp;
		switch (plane.format) {
			case 1: return static_cast<float>(px[0]) / 255.0f;
			case Gpu::kR32f: {
				float f = 0;
				std::memcpy(&f, px, sizeof(f));
				return f;
			}
			default: {
				uint16_t h = 0;
				std::memcpy(&h, px + 2 * channel, sizeof(h));
				return HalfToFloat(h);
			}
		}
	}
};

void LogStatistics(const Picked& p) { // over every pixel
	double   sum[4] {}, mn[4] {1e30, 1e30, 1e30, 1e30}, mx[4] {-1e30, -1e30, -1e30, -1e30};
	uint64_t nonzero = 0, finite = 0;
	for (uint32_t y = 0; y < p.plane.h; y++) {
		for (uint32_t x = 0; x < p.plane.w; x++) {
			bool any = false, fin = true;
			for (unsigned c = 0; c < p.Channels(); c++) {
				const double v = static_cast<double>(p.At(x, y, c));
				if (!std::isfinite(v)) {
					fin = false;
					continue;
				}
				sum[c] += v;
				mn[c] = std::min(mn[c], v);
				mx[c] = std::max(mx[c], v);
				any   = any || v != 0.0;
			}
			nonzero += any ? 1 : 0;
			finite += fin ? 1 : 0;
		}
	}
	const double n = static_cast<double>(p.plane.w) * p.plane.h;
	LogJson("{\"event\":\"pack_stats\",\"invocation\":%llu,\"name\":\"%s\",\"size\":[%u,%u],\"format\":%u,\"finite\":%llu,\"nonzero\":%llu,"
	        "\"pixels\":%.0f,\"mean\":[%.6g,%.6g,%.6g,%.6g],\"min\":[%.6g,%.6g,%.6g,%.6g],\"max\":[%.6g,%.6g,%.6g,%.6g]}",
	        static_cast<unsigned long long>(p.frame), p.name, p.plane.w, p.plane.h, p.plane.format, static_cast<unsigned long long>(finite),
	        static_cast<unsigned long long>(nonzero), n, sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n, mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3]);
}
void WriteFile(const Picked& p, const std::string& folder) { // linear values: a PFM, converted offline for viewing
	char path[512];
	std::snprintf(path, sizeof(path), "%s/inv%04llu_%s.pfm", folder.c_str(), static_cast<unsigned long long>(p.frame), p.name);
	FILE* f = std::fopen(path, "wb");
	if (f == nullptr) return;
	const uint32_t every = p.plane.h > 1440 ? 2 : 1; // (a large one is point sampled at half its size. The game's are whole: a pattern of single pixels is to be seen)
	const uint32_t w = p.plane.w / every, h = p.plane.h / every;
	const unsigned channels = p.Channels();
	std::fprintf(f, "PF\n%u %u\n-1.0\n", w, h);
	std::vector<float> row(static_cast<size_t>(w) * 3);
	for (uint32_t y = 0; y < h; y++) {
		const uint32_t from = (h - 1 - y) * every; // PFM is bottom-up
		for (uint32_t x = 0; x < w; x++) {
			for (unsigned c = 0; c < 3; c++) row[x * 3 + c] = c < channels ? p.At(x * every, from, c) : channels == 1 ? p.At(x * every, from, 0) : 0.0f;
		}
		std::fwrite(row.data(), sizeof(float), row.size(), f);
	}
	std::fclose(f);
}
} // namespace

void Dumps::Of(const Adapters::CapturedFrame& s) {
	for (unsigned i = 0; i < Adapters::kResCount; i++) {
		if (i != Adapters::kExposure) Image(s, i);
	}
}
void Dumps::Image(const Adapters::CapturedFrame& s, unsigned which) {
	Picked p {.frame = s.id, .name = Adapters::kNames[which], .plane = upscaler_.Images().region[which], .bytes = {}};
	p.plane.w = std::min(p.plane.w, s.dims[which][0]); // (the game's output can be larger than the upscaler's)
	p.plane.h = std::min(p.plane.h, s.dims[which][1]);
	if (p.plane.bytes == 0 || p.plane.w == 0 || p.plane.h == 0 || !s.res[which].present) return;
	const auto& staging = upscaler_.Staging();
	if (staging.Cpu() == nullptr) {
		if (told_no_buffer_()) LogJson("{\"event\":\"dump_refused\",\"why\":\"no memory for the staging buffer\"}");
		return;
	}
	// Copied out first (tens of ms), then analysed on a thread of its own: the GPU waits on this boundary's gate
	// until the frame worker opens it, and statistics plus a PFM over 4K images take seconds (PPSA01341 stopped on
	// the watchdog while a dump held its gate).
	const uint8_t* from = staging.Cpu() + p.plane.offset;
	staging.Sync(true, true);
	p.bytes.assign(from, from + static_cast<uint64_t>(p.plane.pitch) * p.plane.h * p.plane.bpp);
	staging.Sync(false, true);
	std::thread([p = std::move(p), folder = wanted_.dump_folder] {
		LogStatistics(p);
		if (!folder.empty()) WriteFile(p, folder);
	}).detach();
}

} // namespace Picture::Run
