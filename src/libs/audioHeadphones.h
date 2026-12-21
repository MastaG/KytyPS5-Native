#ifndef EMULATOR_SRC_LIBS_AUDIOHEADPHONES_H_
#define EMULATOR_SRC_LIBS_AUDIOHEADPHONES_H_

#include <atomic>
#include <cstdint>
#include <cstdlib>

// The "Headphones" row (BC250 gaps.md G90): AudioOut2PortGetState answers 0x40 instead of 1 for every
// port that plays on the main output, as a console with a headset on the controller does (inferred from PPSA26344, which
// tests the main port for 0x40 without 0x01 and then takes a headphone output mode). The sound itself goes where it
// went before. Off unless KYTY_AUDIO_HEADPHONES=1 at start; the Home menu's row (Console tab) changes it while the game
// runs and keeps the choice in the menu file for the next start. Each change while running also raises the port
// state's reroute counter (inferred from the field's name: a title may read the output again only when it moves).
// Header only: libAudio2 and the menu read it without a link dependency.
namespace Libs::Audio::Headphones {

inline std::atomic<int>      g_on {-1}; // -1: the environment not read yet
inline std::atomic<uint32_t> g_changes {0};

[[nodiscard]] inline bool On() noexcept {
	int v = g_on.load(std::memory_order_relaxed);
	if (v < 0) {
		const char* e   = std::getenv("KYTY_AUDIO_HEADPHONES");
		int         exp = -1;
		g_on.compare_exchange_strong(exp, e != nullptr && e[0] == '1' && e[1] == '\0' ? 1 : 0);
		v = g_on.load(std::memory_order_relaxed);
	}
	return v == 1;
}

inline void Set(bool on) noexcept {
	if (On() == on) return;
	g_on.store(on ? 1 : 0, std::memory_order_relaxed);
	g_changes.fetch_add(1, std::memory_order_relaxed);
}

// How often the answer changed while running (the reroute counter of a main-output port).
[[nodiscard]] inline uint16_t Changes() noexcept {
	return static_cast<uint16_t>(g_changes.load(std::memory_order_relaxed));
}

} // namespace Libs::Audio::Headphones

#endif /* EMULATOR_SRC_LIBS_AUDIOHEADPHONES_H_ */
