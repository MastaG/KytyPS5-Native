#ifndef KYTY_TESTS_OVERLAYSERIES_H_
#define KYTY_TESTS_OVERLAYSERIES_H_

#include "graphics/presentation/overlayRules.h"

#include <cmath>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

// The pictures of a run, one after the other, as the performance overlay's rules get them: made up, or from tests/data/overlay-recordings.txt.
using namespace Libs::Graphics::OverlayRules;

struct Shown {
	double ms;
	PictureKind kind;
};

struct Series {
	std::string         name;
	std::vector<double> frames;
	std::vector<Shown>  shown; // empty: no frame generation, the frames themselves
	Machine             machine;
	Running             running;
};

inline double Length(const Series& s) {
	double ms = 0;
	for (const double f: s.frames) {
		ms += f;
	}
	return ms;
}

// Until `end`; `each` after every judgement.
inline Judge Replay(const Series& s, double end, const std::function<void(const Judge&, double)>& each = {}) {
	Judge judge;
	judge.Generates(!s.shown.empty());
	size_t      frame = 0, picture = 0;
	double      frame_at = s.frames.empty() ? 0 : s.frames[0], picture_at = s.shown.empty() ? 0 : s.shown[0].ms;
	const double first = std::fmod(end, Judge::TICK_MS);
	for (double now = first > 0 ? first : Judge::TICK_MS; now <= end + 0.01; now += Judge::TICK_MS) {
		while (frame < s.frames.size() && frame_at <= now + 0.01) {
			judge.Frame(frame_at, s.frames[frame]);
			if (s.shown.empty()) {
				judge.Shown(frame_at, s.frames[frame], PictureKind::Real);
			}
			frame_at += ++frame < s.frames.size() ? s.frames[frame] : 0;
		}
		while (picture < s.shown.size() && picture_at <= now + 0.01) {
			judge.Shown(picture_at, s.shown[picture].ms, s.shown[picture].kind);
			picture_at += ++picture < s.shown.size() ? s.shown[picture].ms : 0;
		}
		judge.Tick(now, s.machine);
		if (each) {
			each(judge, now);
		}
	}
	return judge;
}

// ---- Recordings: "series <name>", then "frames", "shown" (r and g), "machine" and "gpu" with their numbers
inline std::vector<Series> Read(const std::string& file) {
	std::ifstream       in(file);
	std::vector<Series> all;
	std::string         line;
	while (std::getline(in, line)) {
		std::istringstream words(line);
		std::string        key;
		if (!(words >> key) || key[0] == '#') continue;
		if (key == "series") {
			all.emplace_back();
			std::getline(words >> std::ws, all.back().name);
			continue;
		}
		if (all.empty()) continue;
		auto& s = all.back();
		if (key == "frames") {
			for (double ms = 0; words >> ms;) s.frames.push_back(ms);
		} else if (key == "shown") {
			char kind = 0;
			for (double ms = 0; words >> kind >> ms;) s.shown.push_back({ms, kind == 'g' ? PictureKind::Generated : PictureKind::Real});
		} else if (key == "machine") { // refresh, limit, VRR, busiest thread, stall
			words >> s.machine.refresh_hz >> s.machine.frame_limit >> s.machine.vrr >> s.machine.busiest_thread >> s.machine.stall_percent;
		} else if (key == "gpu") { // frame, graphics, compute, either (-1: not known), waits (-1: not known)
			Machine::Gpu gpu;
			double       compute = -1, either = -1, waits = -1;
			words >> gpu.frame >> gpu.graphics >> compute >> either >> waits;
			if (compute >= 0) gpu.compute = compute;
			if (either >= 0) gpu.either = either;
			if (waits >= 0) gpu.waits = waits;
			s.machine.gpu = gpu;
		} else if (key == "timer") {
			int timer = 0;
			words >> timer;
			s.machine.timer = timer != 0;
		}
	}
	return all;
}

#endif // KYTY_TESTS_OVERLAYSERIES_H_
