#include "graphics/picture/base/base.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <limits>
#include <mutex>

namespace Picture {
namespace {
constexpr size_t          kMostText = 8192;
std::atomic<const MonoSource*> g_clock {nullptr}; // null: the real one
struct Log {
	std::mutex mutex;
	FILE*      file = nullptr;
	LogSink    sink = nullptr;
};
Log& TheLog() { // (constructed at the first use: other files log while they are initialised)
	static Log log;
	return log;
}
} // namespace

void LogSetFile(const char* path) {
	if (path == nullptr || path[0] == 0) return;
	Log&            log = TheLog();
	std::lock_guard lock(log.mutex);
	if (log.file == nullptr) log.file = std::fopen(path, "a");
}

void LogSetSink(LogSink sink) {
	std::lock_guard lock(TheLog().mutex);
	TheLog().sink = sink;
}

namespace {
void Write(const char* text) {
	Log&            log = TheLog();
	std::lock_guard lock(log.mutex);
	if (log.sink != nullptr) {
		log.sink(text);
		return;
	}
	std::fprintf(stderr, "[native upscaler] %s\n", text);
	if (log.file != nullptr) {
		std::fprintf(log.file, "%s\n", text);
		std::fflush(log.file);
	}
}
} // namespace

void LogJson(const char* fmt, ...) {
	char    text[kMostText];
	va_list args;
	va_start(args, fmt);
	std::vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	if (LogLater* const later = LogLater::OfThread()) {
		later->lines_.emplace_back(text);
	} else {
		Write(text);
	}
}

LogLater*& LogLater::OfThread() {
	static thread_local LogLater* one = nullptr;
	return one;
}
LogLater::LogLater() {
	if (OfThread() == nullptr) OfThread() = this;
}
LogLater::~LogLater() {
	if (OfThread() != this) return;
	OfThread() = nullptr;
	for (const std::string& line: lines_) Write(line.c_str());
}
void LogLater::operator()(const char* fmt, ...) {
	char    text[kMostText];
	va_list args;
	va_start(args, fmt);
	std::vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	OfThread()->lines_.emplace_back(text);
}

double MonoSec() {
	if (const auto* source = g_clock.load(std::memory_order_acquire)) return source->now();
	timespec ts {};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}
void MonoSetSource(const MonoSource* source) {
	g_clock.store(source);
}
std::chrono::duration<double> MonoSpan(double sec) {
	const auto* source = g_clock.load(std::memory_order_acquire);
	return std::chrono::duration<double>(source != nullptr ? sec / source->pace : sec);
}

float HalfToFloat(uint16_t h) {
	const int   exponent = (h >> 10) & 0x1f, mantissa = h & 0x3ff;
	const float value    = exponent == 0    ? std::ldexp(static_cast<float>(mantissa), -24)
	                       : exponent != 31 ? std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25)
	                       : mantissa == 0  ? std::numeric_limits<float>::infinity()
	                                        : std::numeric_limits<float>::quiet_NaN();
	return (h & 0x8000) != 0 ? -value : value;
}

} // namespace Picture
