// What every part of the picture path stands on: the log line, the clock, sizes. No part of it knows a game, a file or a setting.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

namespace Picture {

struct Size {
	uint32_t    w = 0, h = 0;
	friend bool operator==(const Size&, const Size&) = default;
};
inline constexpr uint64_t kMiB = 1ull << 20;

// One line: "[native upscaler] <text>" on stderr, the text alone in the log file when one is set. At most 8191 characters. Any thread.
// While the thread has a LogLater the line waits for that one's end.
void LogJson(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Before the first line; null or empty: stderr only. (Appended to, and flushed at each line: a run that ends badly keeps its last one.)
void LogSetFile(const char* path);
using LogSink = void (*)(const char* line);
void LogSetSink(LogSink sink); // tests: every line goes there alone; null: stderr and file again

// Lines that are made under a lock and written after it, so that nobody who wants the lock waits for a file. Declared before the lock: it goes last.
// Until then it keeps every line of its thread, those of whatever is called meanwhile among them; where a caller has one already, the caller's keeps them.
// (A run that ends badly meanwhile loses them.)
class LogLater {
public:
	LogLater();
	~LogLater();
	LogLater(const LogLater&)            = delete;
	LogLater& operator=(const LogLater&) = delete;
	void      operator()(const char* fmt, ...) __attribute__((format(printf, 2, 3))); // as LogJson

private:
	friend void       LogJson(const char* fmt, ...);
	static LogLater*& OfThread(); // the one that keeps this thread's lines; null: they are written at once

	std::vector<std::string> lines_;
};
// A lock with that: for one that RECORD, MARK or PRESENT wants.
class QuietLock {
public:
	explicit QuietLock(std::mutex& mutex): lock_(mutex) {}

private:
	LogLater                    later_;
	std::lock_guard<std::mutex> lock_;
};

// For a line that could come with every frame: true for the first `most` who ask. Any thread.
class FirstFew {
public:
	constexpr explicit FirstFew(unsigned most): most_(most) {}
	bool operator()() { return asked_.fetch_add(1, std::memory_order_relaxed) < most_; }

private:
	const unsigned        most_;
	std::atomic<unsigned> asked_ {0};
};

double MonoSec();             // CLOCK_MONOTONIC, in seconds
struct MonoSource { // a time of a test's own
	double (*now)();
	double pace = 1; // so many seconds of it pass in a real one
};
void MonoSetSource(const MonoSource* source); // from now on the time is what it says, which has to stay; null: the real one again
template <class Now> requires std::is_empty_v<Now>
void MonoSetSource(Now) { // the same with a lambda that captures nothing
	static constexpr MonoSource kSource {Now {}};
	MonoSetSource(&kSource);
}
// How long a thread has to sleep, or to wait at most, for so many seconds of MonoSec(). For one that counts how often it has looked: else its waits are real ones in a
// test whose time goes faster.
std::chrono::duration<double> MonoSpan(double sec);
constexpr uint64_t ToUs(double sec) { return static_cast<uint64_t>(sec * 1e6); } // (common/standstill.h)
inline uint64_t MonoUs() { return ToUs(MonoSec()); }
float  HalfToFloat(uint16_t); // IEEE half; every NaN becomes a quiet one

} // namespace Picture
