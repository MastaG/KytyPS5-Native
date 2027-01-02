#ifndef EMULATOR_SRC_LIBS_AUDIOCOUNTS_H_
#define EMULATOR_SRC_LIBS_AUDIOCOUNTS_H_

#include "common/liveFlags.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>

// Whether a game's sound runs dry, counted always and said once a minute in live.log while sound is put out: the output queue of a port ran empty under a
// guest that was late (underruns), the queue of a guest that was on time started over (restarts: it was dry, the device had stopped, or it had a backlog),
// the queue of a title whose pushes do not wait (AudioOut2) was found empty by the next push (that is a gap in the sound; nothing starts over there),
// and, of the title's own looks at an AudioOut2 queue (sceAudioOut2ContextGetQueueLevel), how many found nothing in it. Two runs of the same scene can be
// compared by these. With them each port's lowest queue level of the minute: how it moves over many minutes is the difference that is left between the
// title's clock and the device's (1 ppm is 2.9 frames a minute at 48 kHz). Where the two are close the level also swings by up to a block, slowly, as the
// device's pulls move against the blocks.
// Header only: libAudio2 and audio.cpp use it without a link dependency.
namespace Libs::Audio::Counts {

inline std::atomic<uint64_t> g_underruns {0};
inline std::atomic<uint64_t> g_dry {0};
inline std::atomic<uint64_t> g_stalled {0};
inline std::atomic<uint64_t> g_backlog {0};
inline std::atomic<uint64_t> g_empty {0};
inline std::atomic<uint64_t> g_level_asks {0};
inline std::atomic<uint64_t> g_level_empty {0};
inline std::atomic<uint64_t> g_advance_full {0}; // Advances refused at a full queue (none with KYTY_AUDIO2_PUSH_WAIT_SLOT=0)
inline std::atomic<uint64_t> g_next_report {0};  // process time, us; 0: nothing put out yet

inline void Add(std::atomic<uint64_t>& count) noexcept {
	count.fetch_add(1, std::memory_order_relaxed);
}

constexpr uint64_t kReportEvery = 60'000'000;

// How the title's clock stands against the host's, and what the sound does about it. Set when a port opens.
enum class Clock : uint32_t { Unknown, LeftAlone, Followed, SwitchedOff };
inline std::atomic<Clock>  g_clock {Clock::Unknown};
inline std::atomic<double> g_clock_ppm {0};

constexpr uint32_t                               kPorts = 32;
inline std::array<std::atomic<uint32_t>, kPorts> g_lowest {}; // frames + 1; 0: nothing put out since the last report

// What a port's queue holds before a block goes in, frames. Each port has one thread that puts sound out, so the store cannot lose another's; one that meets
// the report counts for the minute before or after it.
inline void Level(uint32_t port, uint32_t frames) noexcept {
	auto& lowest = g_lowest[port];
	if (lowest.load(std::memory_order_relaxed) - 1u > frames) lowest.store(frames + 1, std::memory_order_relaxed); // (0 - 1 is above every level)
}
inline void NoLevel(uint32_t port) noexcept {
	g_lowest[port].store(0, std::memory_order_relaxed);
}

// Any thread, at every output. True when it wrote the line.
inline bool Report(uint64_t now_us) {
	uint64_t next = g_next_report.load(std::memory_order_relaxed);
	if (next != 0 && now_us < next) return false;
	if (!g_next_report.compare_exchange_strong(next, now_us + kReportEvery, std::memory_order_relaxed) || next == 0) return false;
	const auto get = [](const std::atomic<uint64_t>& v) { return static_cast<unsigned long long>(v.load(std::memory_order_relaxed)); };
	char       line[1024];
	const auto dry = get(g_dry), stalled = get(g_stalled), backlog = get(g_backlog);
	int        used = std::snprintf(line, sizeof(line),
	                                "[audio] so far: %llu underruns, %llu queue restarts (%llu dry, %llu stalled, %llu backlog); AudioOut2 queue level asked %llu times, "
	                                "%llu at 0; %llu advances refused at a full queue; %llu pushes that do not wait found it empty",
	                                get(g_underruns), dry + stalled + backlog, dry, stalled, backlog, get(g_level_asks), get(g_level_empty), get(g_advance_full), get(g_empty));
	if (const auto clock = g_clock.load(std::memory_order_relaxed); clock != Clock::Unknown && used > 0 && static_cast<size_t>(used) < sizeof(line)) {
		used += std::snprintf(line + used, sizeof(line) - static_cast<size_t>(used), "; title's clock %+.1f ppm against the host's, %s", g_clock_ppm.load(std::memory_order_relaxed),
		                      clock == Clock::Followed    ? "the sound follows it"
		                      : clock == Clock::LeftAlone ? "the sound is left as it is"
		                                                  : "KYTY_AUDIO_CLOCK_RATIO=0");
	}
	bool first = true;
	for (uint32_t port = 0; port < kPorts; port++) {
		const uint32_t level = g_lowest[port].exchange(0, std::memory_order_relaxed);
		if (level == 0 || used < 0 || static_cast<size_t>(used) >= sizeof(line)) continue;
		used += std::snprintf(line + used, sizeof(line) - static_cast<size_t>(used), "%s port %u %u", first ? "; lowest queue level this minute, frames:" : ",", port + 1, level - 1);
		first = false;
	}
	Common::Live::Stat(line);
	return true;
}

} // namespace Libs::Audio::Counts

#endif /* EMULATOR_SRC_LIBS_AUDIOCOUNTS_H_ */
