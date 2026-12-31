#include "graphics/picture/adapters/taa/jitter.h"

#include <cmath>
#include <cstdio>
#include <utility>

#include "graphics/picture/adapters/temporalChecks.h"

namespace Picture::Adapters::Taa {

namespace {
bool  Same(const Jitter& a, const Jitter& b) { return a.x == b.x && a.y == b.y; }
bool  Near(Jitter a, Jitter b, float most) { return std::fabs(a.x - b.x) <= most && std::fabs(a.y - b.y) <= most; }
float Halton(uint32_t i, uint32_t base) {
	float part = 1, sum = 0;
	for (; i != 0; i /= base) part /= static_cast<float>(base), sum += part * static_cast<float>(i % base);
	return sum;
}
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

void CalculatedJitter::Begins(std::optional<Facts::JitterSteps> steps, uint32_t first) {
	std::lock_guard lock(mutex_);
	last_.reset();
	from_   = 0;
	frames_ = steps && steps->spread && steps->frames <= kLongest ? steps->frames : 0;
	for (uint32_t n = 0; n < frames_; n++) places_[n] = {Halton(steps->Of(n) + first, 2) - 0.5f, Halton(steps->Of(n) + first, 3) - 0.5f};
}
bool CalculatedJitter::TooEarly(uint64_t call) {
	if (from_ == 0) from_ = call + kOnTheirWay;
	return call < from_;
}
Jitter CalculatedJitter::Place(uint64_t at, Jitter sign) const {
	const Jitter& place = places_[at % frames_];
	return {place.x * sign.x, place.y * sign.y};
}
std::optional<uint32_t> CalculatedJitter::Find(Jitter pixels, Jitter sign) const {
	for (uint32_t at = 0; at < frames_; at++) {
		if (Near(pixels, Place(at, sign), kNear)) return at;
	}
	return std::nullopt;
}

void CalculatedJitter::Add(uint64_t call, Jitter pixels) {
	std::lock_guard lock(mutex_);
	if (frames_ == 0 || TooEarly(call)) return;
	if (sign_) {
		if (const auto at = Find(pixels, *sign_)) {
			last_ = {.call = call, .at = *at, .pixels = pixels};
			return;
		}
		sign_.reset(), last_.reset(); // it is not that sequence after all
	}
	const auto before = std::exchange(last_, Seen {.call = call, .at = 0, .pixels = pixels});
	if (!before || call <= before->call || call - before->call >= frames_) return;
	const uint64_t back = frames_ - (call - before->call);
	unsigned       fits = 0;
	for (const Jitter sign: {Jitter {1, 1}, Jitter {1, -1}, Jitter {-1, 1}, Jitter {-1, -1}}) {
		const auto at = Find(pixels, sign);
		if (!at || !Near(before->pixels, Place(*at + back, sign), kNear)) continue;
		fits++;
		sign_ = sign, last_->at = *at;
	}
	if (fits != 1) sign_.reset(); // (at a place in the middle an axis has no sign: the next one tells)
}

std::optional<Jitter> CalculatedJitter::At(uint64_t call) {
	std::lock_guard lock(mutex_);
	if (frames_ == 0 || TooEarly(call) || !sign_ || !last_ || call <= last_->call || call - last_->call > kLongest) return std::nullopt;
	return Place(last_->at + (call - last_->call), *sign_);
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
