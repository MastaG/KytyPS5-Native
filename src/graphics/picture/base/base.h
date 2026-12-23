// What every part of the picture path stands on: the log line, the clock, sizes. No part of it knows a game, a file or a setting.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace Picture {

struct Size {
	uint32_t    w = 0, h = 0;
	friend bool operator==(const Size&, const Size&) = default;
};
inline constexpr uint64_t kMiB = 1ull << 20;

// One line: "[native upscaler] <text>" on stderr, the text alone in the log file when one is set. At most 8191 characters. Any thread.
void LogJson(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// Before the first line; null or empty: stderr only. (Appended to, and flushed at each line: a run that ends badly keeps its last one.)
void LogSetFile(const char* path);
using LogSink = void (*)(const char* line);
void LogSetSink(LogSink sink); // tests: every line goes there alone; null: stderr and file again

// Lines that are made under a lock and written after it, so that nobody who wants the lock waits for a file. Declared before the lock: it goes last.
class LogLater {
public:
	LogLater() = default;
	~LogLater() {
		if (!lines_.empty()) Write();
	}
	LogLater(const LogLater&)            = delete;
	LogLater& operator=(const LogLater&) = delete;
	void      operator()(const char* fmt, ...) __attribute__((format(printf, 2, 3))); // as LogJson

private:
	void Write() const;

	std::vector<std::string> lines_;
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
void   MonoSetSource(double (*now)()); // tests: the time is what it says; null: the real one again
float  HalfToFloat(uint16_t); // IEEE half; every NaN becomes a quiet one

} // namespace Picture
