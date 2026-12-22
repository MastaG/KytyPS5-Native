#ifndef COMMON_SOUNDSTATS_H_
#define COMMON_SOUNDSTATS_H_

// What the title's sound costs, per flip (flips.csv, snd_*), and a test switch without it.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>

#if defined(__linux__)
#include <sched.h>
#endif

namespace Common::Sound {

// KYTY_SOUND_BYPASS=1 (test): the decoders and the convolution reverb give silence of the right length, with the
// results the title expects, and do none of the work: what the sound costs the title's frames.
inline bool Bypass() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_SOUND_BYPASS");
		return v != nullptr && v[0] == '1';
	}();
	return on;
}

inline std::atomic<uint64_t> g_main_conv_ns {0};  // reverb run on the title's main thread
inline std::atomic<uint64_t> g_other_conv_ns {0}; // reverb run on any other thread
inline std::atomic<uint64_t> g_main_wait_ns {0};  // the main thread waiting for decoders or for the reverb
inline std::atomic<uint64_t> g_decode_ns {0};     // decoder jobs, wall time on their workers
inline std::atomic<uint64_t> g_conv_jobs {0};

inline uint64_t NowNs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// The title's main thread is the one pinned to a single CPU (looked at again now and then: the mask is set late).
inline bool OnMainThread() {
#if defined(__linux__)
	thread_local uint32_t calls = 0;
	thread_local bool     main  = false;
	if ((calls++ & 1023u) == 0) {
		cpu_set_t set;
		CPU_ZERO(&set);
		main = sched_getaffinity(0, sizeof(set), &set) == 0 && CPU_COUNT(&set) == 1;
	}
	return main;
#else
	return false;
#endif
}

} // namespace Common::Sound

#endif // COMMON_SOUNDSTATS_H_
