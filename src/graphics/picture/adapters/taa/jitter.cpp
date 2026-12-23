#include "graphics/picture/adapters/taa/jitter.h"

#include <cstdio>

#include "graphics/picture/adapters/temporalChecks.h"

namespace Picture::Adapters::Taa {

const JitterSequence::Sample* JitterSequence::At(uint64_t call) const {
	const Sample& s = seen_[call % seen_.size()];
	return s.call == call ? &s : nullptr;
}

bool JitterSequence::Repeats(uint64_t call, uint64_t period) const {
	for (uint64_t k = 1; k <= period; k++) {
		const Sample *a = At(call - k), *b = At(call - k - period);
		if (a == nullptr || b == nullptr || a->value.x != b->value.x || a->value.y != b->value.y) return false;
	}
	return true;
}

void JitterSequence::Add(uint64_t call, Jitter value) {
	std::lock_guard lock(mutex_);
	seen_[call % seen_.size()] = {call, value};
}

std::optional<Jitter> JitterSequence::Predict(uint64_t call) {
	std::lock_guard lock(mutex_);
	for (uint64_t period = 2; period <= kLongest && call >= 2 * period + 1; period++) {
		if (!Repeats(call, period)) continue;
		const Jitter value         = At(call - period)->value;
		seen_[call % seen_.size()] = {call, value};
		return value;
	}
	return std::nullopt;
}

std::optional<std::string> JitterGuard::Refuses(Jitter pixels) {
	if (JitterPlausible(pixels.x, pixels.y)) {
		in_a_row_.store(0, std::memory_order_relaxed);
		return std::nullopt;
	}
	std::lock_guard lock(mutex_);
	if (in_a_row_.fetch_add(1, std::memory_order_relaxed) == 0) {
		char b[128];
		std::snprintf(b, sizeof(b), "the jitter read is %.4g, %.4g pixels, more than %.0f", static_cast<double>(pixels.x), static_cast<double>(pixels.y),
		              static_cast<double>(kJitterMaxPixels));
		why_ = b;
	}
	return why_;
}

} // namespace Picture::Adapters::Taa
