#include "graphics/picture/upscale/fsr31/frameTimes.h"
#include "graphics/picture/base/base.h"
#include "picture/check.h"

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

using namespace Picture;
using Upscale::Fsr31::FrameTimes;

namespace {
std::vector<std::string> g_lines;

struct Logged {
	Logged() {
		g_lines.clear();
		LogSetSink([](const char* line) { g_lines.emplace_back(line); });
	}
	~Logged() { LogSetSink(nullptr); }
};

Upscale::Wire::WireFrame Frame(uint64_t id, bool sharpen = false) {
	Upscale::Wire::WireFrame f {};
	f.id = id, f.rw = 1280, f.rh = 720, f.ow = 2560, f.oh = 1440;
	f.sharpen = sharpen, f.sharpness = 0.5f;
	return f;
}
std::string Line(int id, int frames, const char* numbers, int sharpen) {
	return "{\"event\":\"fsr3_timing\",\"invocation\":" + std::to_string(id) + ",\"frames\":" + std::to_string(frames) +
	       ",\"render\":[1280,720],\"output\":[2560,1440]," + numbers + ",\"sharpen\":" + std::to_string(sharpen) + "}";
}
} // namespace

PICTURE_TEST(Fsr31TimesLog) {
	Logged     logged;
	FrameTimes times;
	for (int i = 1; i <= 4; i++) {
		CHECK(g_lines.empty());
		times.Add(Frame(static_cast<uint64_t>(i), i == 4), static_cast<float>(5 - i), 99);
	}
	CHECK(g_lines.size() == 1 && g_lines[0] == Line(4, 4, R"("gpu_ms_mean":2.500,"gpu_ms_p50":3.000,"gpu_ms_p95":4.000,"gpu_ms_max":4.000)", 1));

	for (int round = 0; round < 2; round++) { // 1 to 600 in another order, the first four no longer among them
		for (int i = 1; i <= 600; i++) {
			CHECK(g_lines.size() == 1u + static_cast<size_t>(round));
			times.Add(Frame(static_cast<uint64_t>(4 + 600 * round + i)), static_cast<float>(i * 7 % 601), 99);
		}
		CHECK(g_lines.back() == Line(604 + 600 * round, 600, R"("gpu_ms_mean":300.500,"gpu_ms_p50":301.000,"gpu_ms_p95":571.000,"gpu_ms_max":600.000)", 0));
	}
	CHECK(g_lines.size() == 3);
}

PICTURE_TEST(Fsr31TimesFile) {
	Logged            logged;
	const std::string path = "/tmp/kyty-picture-tests-" + std::to_string(getpid()) + ".csv";
	const auto        text = [&path] {
		std::ifstream     in(path);
		std::stringstream s;
		s << in.rdbuf();
		return s.str();
	};
	const std::string head = "id,render_w,render_h,output_w,output_h,reset,sharpen,gpu_ms,cpu_ms\n";
	const std::string one = "9,1280,720,2560,1440,0,1,1.2346,2.5000\n", two = "10,1280,720,2560,1440,1,0,0.0000,0.0000\n";
	unlink(path.c_str());
	{
		FrameTimes times;
		times.WriteTo(path);
		times.Add(Frame(9, true), 1.23456f, 2.5f);
		CHECK(text() == head + one); // the first is on disk at once
		auto f  = Frame(10);
		f.reset = 1;
		times.Add(f, 0, 0);
	}
	CHECK(text() == head + one + two);
	{
		FrameTimes again;
		again.WriteTo(path);
	}
	CHECK(text() == head + one + two + head); // appended
	unlink(path.c_str());

	FrameTimes nowhere;
	nowhere.WriteTo("/nowhere/times.csv");
	nowhere.Add(Frame(1), 1, 1);
	CHECK(g_lines.empty());
}
