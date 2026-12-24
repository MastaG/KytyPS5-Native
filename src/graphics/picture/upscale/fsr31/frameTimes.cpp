#include "graphics/picture/upscale/fsr31/frameTimes.h"

#include <algorithm>
#include <numeric>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/fsr31/frameRules.h"

namespace Picture::Upscale::Fsr31 {

void FrameTimes::WriteTo(const std::string& csv) {
	csv_.reset(std::fopen(csv.c_str(), "a"));
	if (csv_) std::fprintf(csv_.get(), "id,render_w,render_h,output_w,output_h,reset,sharpen,gpu_ms,cpu_ms\n");
}

void FrameTimes::Add(const Wire::WireFrame& f, float gpu_ms, float cpu_ms) {
	if (csv_) {
		std::fprintf(csv_.get(), "%llu,%u,%u,%u,%u,%u,%d,%.4f,%.4f\n", static_cast<unsigned long long>(f.id), f.rw, f.rh, f.ow, f.oh, f.reset,
		             SharpeningOf(f).on ? 1 : 0, static_cast<double>(gpu_ms), static_cast<double>(cpu_ms));
		if (frames_ % 60 == 0) std::fflush(csv_.get());
	}
	window_.push_back(gpu_ms);
	frames_++;
	if (window_.size() < kWindow && frames_ != kFirst) return;
	LogWindow(f);
	window_.clear();
}

void FrameTimes::LogWindow(const Wire::WireFrame& last) {
	std::sort(window_.begin(), window_.end());
	const size_t n   = window_.size();
	const double sum = std::accumulate(window_.begin(), window_.end(), 0.0);
	LogJson("{\"event\":\"fsr3_timing\",\"invocation\":%llu,\"frames\":%zu,\"render\":[%u,%u],\"output\":[%u,%u],\"gpu_ms_mean\":%.3f,"
	        "\"gpu_ms_p50\":%.3f,\"gpu_ms_p95\":%.3f,\"gpu_ms_max\":%.3f,\"sharpen\":%d}",
	        static_cast<unsigned long long>(last.id), n, last.rw, last.rh, last.ow, last.oh, sum / static_cast<double>(n),
	        static_cast<double>(window_[n / 2]), static_cast<double>(window_[n * 95 / 100]), static_cast<double>(window_.back()),
	        SharpeningOf(last).on ? 1 : 0);
}

} // namespace Picture::Upscale::Fsr31
