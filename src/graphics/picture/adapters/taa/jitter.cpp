#include "graphics/picture/adapters/taa/jitter.h"

#include <cstdio>

#include "graphics/picture/adapters/temporalChecks.h"

namespace Picture::Adapters::Taa {

namespace {
bool Same(const Jitter& a, const Jitter& b) { return a.x == b.x && a.y == b.y; }
} // namespace

const JitterSequence::Sample* JitterSequence::At(uint64_t call) const {
	const Sample& s = seen_[call % seen_.size()];
	return s.call == call ? &s : nullptr;
}

bool JitterSequence::Repeats(uint64_t call, uint64_t period) const {
	for (uint64_t k = 1; k <= period; k++) {
		const Sample *a = At(call - k), *b = At(call - k - period);
		if (a == nullptr || b == nullptr || !Same(a->value, b->value)) return false;
	}
	return true;
}
uint64_t JitterSequence::RoundBefore(uint64_t call) const {
	for (uint64_t period = shortest_; period <= kLongest && call >= first_ + 2 * period && call > 2 * period; period++) {
		if (Repeats(call, period)) return period;
	}
	return 0;
}

void JitterSequence::Add(uint64_t call, Jitter value) {
	std::lock_guard lock(mutex_);
	if (round_ != 0) {
		const Sample* before = At(call - round_);
		if (before != nullptr && !Same(before->value, value)) first_ = call, round_ = 0;
	}
	seen_[call % seen_.size()] = {call, value};
	if (round_ == 0) round_ = RoundBefore(call + 1);
}

std::optional<Jitter> JitterSequence::Predict(uint64_t call) {
	std::lock_guard lock(mutex_);
	const uint64_t round = RoundBefore(call);
	if (round == 0) return std::nullopt;
	const Jitter value         = At(call - round)->value;
	seen_[call % seen_.size()] = {call, value};
	return value;
}

void JitterSequence::Forget() {
	std::lock_guard lock(mutex_);
	seen_.fill({});
	round_    = 0;
	shortest_ = kShortestAfter;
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
