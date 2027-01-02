#pragma once

#include <atomic>

namespace Libs::VideoOut::AntiLag {

inline std::atomic<void (*)()> g_before_input {nullptr};

inline void BeforeInput() {
	if (auto* hook = g_before_input.load(std::memory_order_acquire); hook != nullptr) hook();
}

} // namespace Libs::VideoOut::AntiLag
