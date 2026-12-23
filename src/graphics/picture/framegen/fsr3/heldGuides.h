// The guide sets the presenter's submissions still read: each one goes back when its submission has completed.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>

namespace Picture::FrameGen::Fsr3 {

class HeldGuides {
public:
	explicit HeldGuides(void (*release)(int set)): release(release) {}

	void Recorded(int set) { recorded = set; } // read by the command buffer being recorded
	void Submitted(uint64_t tick) {            // that command buffer: its place on the queue
		if (recorded < 0) return;
		submitted.emplace_back(tick, recorded);
		recorded = -1;
	}
	void Retire(const std::function<bool(uint64_t)>& completed) {
		while (!submitted.empty() && completed(submitted.front().first)) {
			release(submitted.front().second);
			submitted.pop_front();
		}
	}
	void ReleaseAll() { // once the GPU is idle
		for (const auto& s: submitted) release(s.second);
		submitted.clear();
		if (recorded >= 0) release(recorded);
		recorded = -1;
	}

private:
	void (*release)(int set);
	int                                  recorded = -1;
	std::deque<std::pair<uint64_t, int>> submitted; // (tick, set), oldest first
};

} // namespace Picture::FrameGen::Fsr3
