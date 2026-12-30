// How long PRESENT stood waiting for the answers of MAKO FG's program: whether that takes too much from the game's frames, and the numbers for the log.
//
// A wait within one refresh of 60 Hz costs the screen nothing. What goes beyond counts, whether the answer came in the end or not: a program that is always
// just in time, or late at every second frame, holds the game up as one does that never answers.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace Picture::FrameGen::Mako {

class AnswerWaits {
public:
	static constexpr double kFreeSec   = 1.0 / 60; // of each wait
	static constexpr int    kWindowSec = 10;
	static constexpr double kMostSec   = 0.4; // beyond that, within the window: 4 % of the time

	// In seconds, `now` never less than the last one. `counts`: it was the program that PRESENT waited for, not a machine that stood still.
	void Add(double now, double waited, bool counts = true) {
		const auto second = static_cast<int64_t>(now);
		Slot&      s      = m_slots[static_cast<size_t>(second % kWindowSec)];
		if (s.second != second) s = {second, 0};
		if (counts) s.held += std::max(waited - kFreeSec, 0.0);
		m_longest = std::max(m_longest, waited);
		m_counts[static_cast<size_t>(std::clamp(waited / kStepSec, 0.0, static_cast<double>(kSteps - 1)))]++;
		m_all++;
	}
	[[nodiscard]] double Held(double now) const { // seconds taken from the game's frames in the window
		const auto second = static_cast<int64_t>(now);
		double     held   = 0;
		for (const Slot& s: m_slots) held += s.second > second - kWindowSec ? s.held : 0;
		return held;
	}
	[[nodiscard]] bool TooMuch(double now) const { return Held(now) > kMostSec; }

	// The wait that `share` of all did not exceed, to a quarter of a millisecond.
	[[nodiscard]] double AtMost(double share) const {
		const auto wanted = static_cast<uint64_t>(std::ceil(share * static_cast<double>(m_all)));
		uint64_t   so_far = 0;
		for (size_t i = 0; i < kSteps; i++) {
			so_far += m_counts[i];
			if (so_far >= wanted) return std::min(static_cast<double>(i + 1) * kStepSec, m_longest);
		}
		return m_longest;
	}
	[[nodiscard]] std::string Describe() const {
		char text[96];
		std::snprintf(text, sizeof(text), "answers after %.2f ms (median), %.2f (99 %%), %.1f at most", AtMost(0.5) * 1e3, AtMost(0.99) * 1e3, m_longest * 1e3);
		return text;
	}

private:
	static constexpr double kStepSec = 0.00025;
	static constexpr size_t kSteps   = 401; // to 100 ms, for which PRESENT waits at most

	struct Slot {
		int64_t second = -kWindowSec;
		double  held   = 0;
	};
	std::array<Slot, kWindowSec> m_slots {};
	std::array<uint32_t, kSteps> m_counts {};
	uint64_t                     m_all     = 0;
	double                       m_longest = 0;
};

} // namespace Picture::FrameGen::Mako
