// How often something of the presenter's had to go over the graphics queue, and why: which way the pictures of a run went can be read in its log. One word for each reason in the
// enum `Why`, whose first is "it did not" and whose last is Count; Name(why) has its text.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace Libs::Graphics {

template <class Why>
class Detours { // any thread
public:
	// One more. True: the first for this reason, which is told in the log once.
	bool Count(Why why) { return m_counts[static_cast<size_t>(why)].fetch_add(1, std::memory_order_relaxed) == 0 && why != Why {}; }
	[[nodiscard]] uint64_t Of(Why why) const { return m_counts[static_cast<size_t>(why)].load(std::memory_order_relaxed); }
	[[nodiscard]] uint64_t None() const { return Of(Why {}); }
	[[nodiscard]] uint64_t All() const {
		uint64_t all = 0;
		for (size_t i = 1; i < m_counts.size(); i++) all += Of(static_cast<Why>(i));
		return all;
	}
	// " (a menu 12, effects 3)", or nothing.
	[[nodiscard]] std::string Text() const {
		std::string text;
		for (size_t i = 1; i < m_counts.size(); i++) {
			const auto why = static_cast<Why>(i);
			if (const auto n = Of(why); n != 0) text += (text.empty() ? " (" : ", ") + std::string(Name(why)) + " " + std::to_string(n);
		}
		return text.empty() ? text : text + ")";
	}

private:
	std::array<std::atomic<uint64_t>, static_cast<size_t>(Why::Count)> m_counts {};
};

// Which of a few numbers have been seen: what is told once for each of them.
template <size_t MOST>
class SeenOnce { // any thread
public:
	// True: for the first time. More than MOST of them are not told.
	bool First(uint32_t number) {
		for (auto& one: m_seen) {
			uint64_t had = 0;
			if (one.compare_exchange_strong(had, uint64_t {number} + 1, std::memory_order_relaxed)) return true;
			if (had == uint64_t {number} + 1) return false;
		}
		return false;
	}

private:
	std::array<std::atomic<uint64_t>, MOST> m_seen {};
};

} // namespace Libs::Graphics
