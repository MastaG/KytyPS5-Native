#ifndef KYTY_COMMON_STANDSTILL_H_
#define KYTY_COMMON_STANDSTILL_H_

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

namespace Common {

// "full total" in the text of /proc/pressure/memory: the microseconds since the machine's start in which every task that had something to do waited for memory. The
// kernel counts up to the moment of the read; its averages are up to 2 s old. Nothing: the text does not say it.
[[nodiscard]] std::optional<uint64_t> FullStallUs(std::string_view pressure);

// What the machine did during a wait. Whoever gives something up because it is late asks this first: when the whole machine stood still, the clock ran on
// while nobody could have answered.
struct Standstill {
	double full_stall_ms = 0; // of the wait, in which the machine waited for memory (rise of FullStallUs)
	double late_ms       = 0; // how much later than planned the asking thread itself ran, summed

	// The wait is mostly not the fault of what was waited for: one of the two is more than half of it. (Not their sum: a thread can be late for the same stall.)
	[[nodiscard]] bool Explains(double waited_ms) const;
};

// Follows one wait after the other, on one thread. Look costs nothing and can be asked every few milliseconds. The file (12 us) is read where a wait begins, but
// not again within KEEP_US, and where somebody asks what the wait was, which is where something is late. Times are of any steady clock.
class StandstillWatch {
public:
	// `read_full_us`: FullStallUs now; nothing: not known, then only the thread's own lateness counts. Without one: the file's.
	explicit StandstillWatch(std::function<std::optional<uint64_t>()> read_full_us = {});

	void Begin(uint64_t now_us);
	// The thread is back from a sleep or a timed wait, which was to end at `planned_us`. One that was woken before that is not late.
	void Look(uint64_t now_us, uint64_t planned_us);
	[[nodiscard]] Standstill Since(uint64_t now_us); // from Begin to now

private:
	static constexpr uint64_t KEEP_US = 20000; // so much of a stall just before a wait can count as within it

	std::function<std::optional<uint64_t>()> m_read;
	std::optional<uint64_t>                  m_read_at; // nothing: never yet
	std::optional<uint64_t>                  m_full_us, m_full_at_begin_us;
	uint64_t                                 m_began_us = 0, m_late_us = 0;
};

} // namespace Common

#endif /* KYTY_COMMON_STANDSTILL_H_ */
