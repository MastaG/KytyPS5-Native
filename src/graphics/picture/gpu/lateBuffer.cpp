#include "graphics/picture/gpu/lateBuffer.h"

#if defined(__linux__)
#include <thread>
#include <utility>

namespace Picture::Gpu {

// (The thread is not waited for: this object lives as long as the process.)
void LateBuffer::MakeSoon(uint64_t bytes, bool (*before)(), std::function<void(bool made)> done) {
	Phase none = Phase::None;
	if (!phase_.compare_exchange_strong(none, Phase::Making)) return;
	std::thread([this, bytes, before, done = std::move(done)] {
		if (before != nullptr && !before()) {
			phase_.store(Phase::Failed, std::memory_order_release);
			return;
		}
		buffer_.Keep();
		const bool made = buffer_.Create(bytes, false);
		done(made);
		phase_.store(made ? Phase::Ready : Phase::Failed, std::memory_order_release);
	}).detach();
}

} // namespace Picture::Gpu
#endif
