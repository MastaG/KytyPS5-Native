#include "graphics/picture/adapters/taa/outputPick.h"

#include "graphics/picture/base/base.h"

namespace Picture::Adapters::Taa {

void OutputPick::Observe(const std::array<uint64_t, 2>& outputs, uint64_t history) {
	LogLater        say;
	std::lock_guard lock(mutex_);
	if (Decided()) return;
	for (size_t i = 0; i < 2; i++) {
		if (last_[i] != 0 && history == last_[i]) was_history_[i]++;
	}
	last_ = outputs;
	for (size_t i = 0; i < 2; i++) {
		if (was_history_[i] < kVotes || was_history_[1 - i] != 0) continue;
		shown_.store(static_cast<int>(1 - i), std::memory_order_release);
		say("{\"event\":\"taa_outputs\",\"history\":%zu,\"displayed\":%zu,\"votes\":%d,\"displayed_va\":\"0x%llx\",\"history_va\":\"0x%llx\"}", i, 1 - i,
		    was_history_[i], static_cast<unsigned long long>(outputs[1 - i]), static_cast<unsigned long long>(outputs[i]));
	}
	if (!told_ambiguous_ && was_history_[0] >= kVotes && was_history_[1] >= kVotes) {
		told_ambiguous_ = true;
		say("{\"event\":\"taa_outputs\",\"ambiguous\":[%d,%d]}", was_history_[0], was_history_[1]);
	}
}

} // namespace Picture::Adapters::Taa
