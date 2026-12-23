#include "graphics/picture/gpu/lateBuffer.h"

#if defined(__linux__)
#include <thread>
#include <utility>

namespace Picture::Gpu {

// (A user counts itself first and looks then; the closing thread closes first and counts then. In that order, both sequentially consistent, one
// of the two sees the other.)
LateBuffer::Use LateBuffer::Enter() const {
	if (!Ready()) return {};
	users_.fetch_add(1);
	Use use(this);
	if (phase_.load() != Phase::Ready) return {};
	return use;
}

bool LateBuffer::Create(uint64_t bytes) {
	buffer_.Keep(); // (at the end of the process nobody can say that it is done with)
	const bool made = buffer_.Create(bytes, false);
	if (made) number_.fetch_add(1);
	return made;
}

// (The thread is not waited for: this object lives as long as the process.)
void LateBuffer::MakeSoon(uint64_t bytes, std::function<void(bool made)> done) {
	Phase none = Phase::None;
	if (!phase_.compare_exchange_strong(none, Phase::Making)) return;
	std::thread([this, bytes, done = std::move(done)] {
		const bool made = Create(bytes);
		done(made);
		phase_.store(made ? Phase::Ready : Phase::Failed);
	}).detach();
}

bool LateBuffer::Make(uint64_t bytes) {
	Phase now = State();
	if (now != Phase::None && now != Phase::Failed) return now == Phase::Ready;
	if (!phase_.compare_exchange_strong(now, Phase::Making)) return false;
	const bool made = Create(bytes);
	phase_.store(made ? Phase::Ready : Phase::Failed);
	return made;
}

void LateBuffer::Close() {
	Phase ready = Phase::Ready, failed = Phase::Failed;
	if (!phase_.compare_exchange_strong(ready, Phase::Leaving)) phase_.compare_exchange_strong(failed, Phase::None);
}

void LateBuffer::Reopen() {
	Phase leaving = Phase::Leaving;
	phase_.compare_exchange_strong(leaving, Phase::Ready);
}

// (Create keeps every buffer it makes: the next one takes the place of this one, which stays mapped.)
void LateBuffer::SetAside() {
	Phase leaving = Phase::Leaving;
	phase_.compare_exchange_strong(leaving, Phase::None);
}

void LateBuffer::Free() {
	if (State() != Phase::Leaving) return;
	buffer_.Free();
	phase_.store(Phase::None);
}

} // namespace Picture::Gpu
#endif
