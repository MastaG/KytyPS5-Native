// A value that cannot be made with the object it belongs to, because what it is made from is not there yet: it is made at the first question, once,
// whoever asks first; who asks meanwhile waits. From then on a question costs one load. Any thread. Like the run it is part of, never freed.
#pragma once

#include <atomic>
#include <mutex>

#include "graphics/picture/base/base.h"

namespace Picture::Run {

template <class T>
class Late {
public:
	template <class Make>
	T& Get(Make make) {
		if (T* there = value_.load(std::memory_order_acquire); there != nullptr) return *there;
		const QuietLock lock(mutex_);
		if (value_.load(std::memory_order_relaxed) == nullptr) value_.store(new T(make()), std::memory_order_release);
		return *value_.load(std::memory_order_relaxed);
	}

	// What has been made; null before the first question, and it stays unmade.
	[[nodiscard]] const T* There() const { return value_.load(std::memory_order_acquire); }

private:
	std::atomic<T*> value_ {nullptr};
	std::mutex      mutex_; // held while it is made
};

} // namespace Picture::Run
