// What the frames cost: every 600 frames a line in the log, and on request a line for each frame in a file.
#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "graphics/picture/upscale/wire.h"

namespace Picture::Upscale::Fsr31 {

class FrameTimes {
public:
	void WriteTo(const std::string& csv); // appended to. One that cannot be opened is left out without a word.
	void Add(const Wire::WireFrame& f, float gpu_ms, float cpu_ms);

private:
	static constexpr size_t   kWindow = 600;
	static constexpr uint64_t kFirst  = 4; // the first line comes after so many: a short run has one too

	void LogWindow(const Wire::WireFrame& last);

	struct Close {
		void operator()(FILE* f) const { std::fclose(f); }
	};
	std::unique_ptr<FILE, Close> csv_;
	std::vector<float>           window_; // the GPU's times since the last line
	uint64_t                     frames_ = 0;
};

} // namespace Picture::Upscale::Fsr31
