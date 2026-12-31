#ifndef EMULATOR_SRC_LIBS_AUDIOSURROUND_H_
#define EMULATOR_SRC_LIBS_AUDIOSURROUND_H_

#include <atomic>
#include <cstdint>

// A title's sound in 5.1 or 7.1 for an app of KytyLink whose device has the loudspeakers for it (KYTY_KYTYLINK_SURROUND=1). This machine's own output need not have them: a port with
// more than two channels is folded for a stereo TV before SDL has it, so for the app each such port has a second stream (audioBeside.h) with the same sound before that. Nothing of this
// runs while no such app is there. Header only, as audioTap.h.
namespace Libs::Audio::Surround {

// Of the mix that the app's sound is made of, in SDL's order: FL FR FC LFE BL BR SL SR.
inline constexpr int CHANNELS = 8;

inline std::atomic<int>      g_app {0};
inline std::atomic<int>      g_told {0};
inline std::atomic<uint32_t> g_changes {0};

// The loudspeakers of the app that plays the title's sound, 6 or 8; 0: there is none, or it has two.
[[nodiscard]] inline int App() noexcept { return g_app.load(std::memory_order_relaxed); }
// The same as a title is told it, in place of this machine's; 0: this machine's.
[[nodiscard]] inline int Told() noexcept { return g_told.load(std::memory_order_relaxed); }
// How often that has changed (the reroute counter, as for headphones).
[[nodiscard]] inline uint32_t Changes() noexcept { return g_changes.load(std::memory_order_relaxed); }

inline void Set(int app, int told) noexcept {
	g_app.store(app, std::memory_order_relaxed);
	if (g_told.exchange(told, std::memory_order_relaxed) != told) {
		g_changes.fetch_add(1, std::memory_order_relaxed);
	}
}

} // namespace Libs::Audio::Surround

#endif // EMULATOR_SRC_LIBS_AUDIOSURROUND_H_
