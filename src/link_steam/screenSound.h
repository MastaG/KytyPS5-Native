#ifndef EMULATOR_SRC_LINK_STEAM_SCREENSOUND_H_
#define EMULATOR_SRC_LINK_STEAM_SCREENSOUND_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>

namespace Libs::LinkSteam {

// What the machine's sound output plays, by PipeWire: two channels, 48000 samples a second, 16 bits. The machine goes on playing it. It comes in the pieces that the output takes, some 20 ms mostly:
// smaller ones would have to be asked of the whole machine's sound, which is the player's own setting.
class ScreenSound {
public:
	ScreenSound();
	~ScreenSound(); // as End
	ScreenSound(const ScreenSound&)            = delete;
	ScreenSound& operator=(const ScreenSound&) = delete;

	// `send`: by a thread of PipeWire's; it must not wait. False: there is no sound.
	bool Begin(std::function<void(std::span<const uint8_t>)> send);
	void End();
	void EndForGood(); // any thread, also while another one is at Begin or End: nothing is sent any more. If that one hangs, what is open stays so, unheard

private:
	struct Inside;
	void Drop();

	std::timed_mutex        m_mutex; // for it
	std::unique_ptr<Inside> m_inside;
	std::atomic_bool        m_over {false}; // for good
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_SCREENSOUND_H_
