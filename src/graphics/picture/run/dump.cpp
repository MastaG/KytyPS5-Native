#include "graphics/picture/run/dump.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "graphics/picture/adapters/capturedFrame.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/run/state.h"

namespace NativeUpscaler {

namespace {
using Picture::HalfToFloat;
} // namespace

// ---- Diagnostics: bounded CPU dumps of what pack produced -----------------------------------------
void Dump(const Snapshot& s, unsigned which) {
	const uint64_t id  = s.id;
	Gpu::LinearPlane r   = g_upscaler.Images().region[which];
	r.w                = s.dims[which][0];
	r.h                = s.dims[which][1];
	if (r.bytes == 0 || r.w == 0 || r.h == 0) {
		return;
	}
	if (g_upscaler.Staging().Cpu() == nullptr) { // (a Kyty upscaler: the inputs go into images shared with the helper, no staging buffer)
		static std::atomic<bool> told {false};
		if (!told.exchange(true)) LogJson("{\"event\":\"dump_refused\",\"why\":\"no staging buffer with this upscaler\"}");
		return;
	}
	// Copied out first (tens of ms), then analysed on a thread of its own: the GPU waits on this boundary's gate
	// until the frame worker opens it, and statistics plus a PFM over 4K images take seconds (PPSA01341 stopped on
	// the watchdog while a dump held its gate).
	g_upscaler.Staging().Sync(true, true);
	auto copy = std::make_shared<std::vector<uint8_t>>(g_upscaler.Staging().Cpu() + r.offset,
	                                                   g_upscaler.Staging().Cpu() + r.offset + static_cast<uint64_t>(r.pitch) * r.h * r.bpp);
	g_upscaler.Staging().Sync(false, true);
	std::thread([copy, r, id, which, dir_s = g_switches.diagnostics.dump_folder] {
	const char*    dir  = dir_s.empty() ? nullptr : dir_s.c_str();
	const uint8_t* base = copy->data();
	// Statistics over every pixel (CPU, diagnostic only).
	double         sum[4] {}, mn[4], mx[4];
	uint64_t       nonzero = 0, finite = 0;
	const unsigned comps   = r.format == 71 ? 4 : r.format == 29 ? 2 : 1;
	for (unsigned c = 0; c < 4; c++) {
		mn[c] = 1e30;
		mx[c] = -1e30;
	}
	auto value = [&](uint32_t x, uint32_t y, unsigned c) -> float {
		const uint8_t* px = base + (static_cast<uint64_t>(y) * r.pitch + x) * r.bpp;
		switch (r.format) {
			case 1: return px[0] / 255.0f;
			case 22: { float f; std::memcpy(&f, px, 4); return f; }
			default: { uint16_t h; std::memcpy(&h, px + 2 * c, 2); return HalfToFloat(h); }
		}
	};
	for (uint32_t y = 0; y < r.h; y++) {
		for (uint32_t x = 0; x < r.w; x++) {
			bool any = false, fin = true;
			for (unsigned c = 0; c < comps; c++) {
				const float v = value(x, y, c);
				if (!std::isfinite(v)) { fin = false; continue; }
				sum[c] += v; mn[c] = std::min<double>(mn[c], v); mx[c] = std::max<double>(mx[c], v);
				any = any || v != 0.0f;
			}
			nonzero += any; finite += fin;
		}
	}
	const double n = static_cast<double>(r.w) * r.h;
	LogJson("{\"event\":\"pack_stats\",\"invocation\":%llu,\"name\":\"%s\",\"size\":[%u,%u],\"format\":%u,\"finite\":%llu,\"nonzero\":%llu,"
	        "\"pixels\":%.0f,\"mean\":[%.6g,%.6g,%.6g,%.6g],\"min\":[%.6g,%.6g,%.6g,%.6g],\"max\":[%.6g,%.6g,%.6g,%.6g]}",
	        static_cast<unsigned long long>(id), kNames[which], r.w, r.h, r.format, static_cast<unsigned long long>(finite),
	        static_cast<unsigned long long>(nonzero), n, sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n, mn[0], mn[1], mn[2], mn[3], mx[0],
	        mx[1], mx[2], mx[3]);
	if (dir != nullptr) {
		// Half-resolution PFM (point sampled), linear values; converted offline for viewing.
		char path[512];
		std::snprintf(path, sizeof(path), "%s/inv%04llu_%s.pfm", dir, static_cast<unsigned long long>(id), kNames[which]);
		if (FILE* f = std::fopen(path, "wb")) {
			const uint32_t w = r.w / 2, h = r.h / 2;
			std::fprintf(f, "PF\n%u %u\n-1.0\n", w, h);
			std::vector<float> row(static_cast<size_t>(w) * 3);
			for (uint32_t y = 0; y < h; y++) {
				const uint32_t sy = (h - 1 - y) * 2; // PFM is bottom-up
				for (uint32_t x = 0; x < w; x++) {
					for (unsigned c = 0; c < 3; c++) {
						row[x * 3 + c] = c < comps ? value(x * 2, sy, c) : (comps == 1 ? value(x * 2, sy, 0) : 0.0f);
					}
				}
				std::fwrite(row.data(), sizeof(float), row.size(), f);
			}
			std::fclose(f);
		}
	}
	}).detach();
}

} // namespace NativeUpscaler
