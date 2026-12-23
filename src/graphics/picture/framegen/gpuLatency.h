// How long the GPU has a generated picture after the present thread asked for it.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>

namespace Picture::FrameGen {

class GpuLatency {
public:
	void Done(double seconds) {
		if (seconds > 0 && seconds < 0.1) last_[count_++ % last_.size()] = seconds; // (a hang says nothing about the next one)
	}
	// What the last ones needed, but for the slowest: one alone does not count. 0: not known.
	[[nodiscard]] double Usual() const {
		auto sorted = last_;
		std::sort(sorted.begin(), sorted.end());
		return sorted[sorted.size() - 2];
	}

private:
	std::array<double, 32> last_ {};
	size_t                 count_ = 0;
};

} // namespace Picture::FrameGen
