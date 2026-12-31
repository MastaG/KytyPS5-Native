#ifndef EMULATOR_SRC_LINK_STEAM_SCREENSOUND_H_
#define EMULATOR_SRC_LINK_STEAM_SCREENSOUND_H_

#include <cstdint>
#include <functional>
#include <memory>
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

private:
	struct Inside;
	std::unique_ptr<Inside> m_inside;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_SCREENSOUND_H_
