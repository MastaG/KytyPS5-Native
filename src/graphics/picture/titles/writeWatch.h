// Diagnostic: which code writes a word of the game's memory. A hardware breakpoint on every thread of this process, by perf_event_open.
#pragma once
#include <cstdint>

namespace Picture::Titles {

// For 90 seconds, on the calling thread: a log line for the first writes from each place in the code, with its callers, and a last line with
// how often each place wrote. `address`: the 4 bytes it is in; the word behind them is logged too.
void WatchWrites(uint64_t address);

} // namespace Picture::Titles
