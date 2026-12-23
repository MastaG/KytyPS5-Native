// A buffer for a thread that needs one and must not allocate: made once, on a thread of its own. Until then the one who asked does without.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>

#include "graphics/picture/gpu/kfd.h"

namespace Picture::Gpu {

// It is never given back: nobody here can tell when the GPU or the presenter has read it for the last time.
class LateBuffer {
public:
	enum class Phase : uint8_t { None, Making, Ready, Failed };

	// Any thread. To whom it says Ready, everything `done` wrote is visible too.
	[[nodiscard]] Phase State() const { return phase_.load(std::memory_order_acquire); }
	[[nodiscard]] bool  Ready() const { return State() == Phase::Ready; }
	// Valid once Ready.
	[[nodiscard]] const OwnedBuffer& Buffer() const { return buffer_; }

	// The first call starts it, later ones do nothing: a failure is not tried again. On the new thread: `before`, if there is one, whose
	// false is a failure; the buffer, cached by the GPU; and `done` with whether there is one, before anybody is told.
	void MakeSoon(uint64_t bytes, bool (*before)(), std::function<void(bool made)> done);

private:
	OwnedBuffer        buffer_; // written by the making thread, before `phase_` says Ready
	std::atomic<Phase> phase_ {Phase::None};
};

} // namespace Picture::Gpu
