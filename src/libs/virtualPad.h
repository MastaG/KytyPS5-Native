#ifndef EMULATOR_SRC_LIBS_VIRTUALPAD_H_
#define EMULATOR_SRC_LIBS_VIRTUALPAD_H_

#include "libs/farPad.h"

#include <SDL3/SDL_gamepad.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>

namespace Libs::Controller {

// A button as a title can see it: one that reads its pad once in a picture misses a press that is shorter than that, and a second one that follows too
// closely. So each lasts a while, and those that were over before anybody looked are made up for, one after the other.
class ShownPress {
public:
	static constexpr uint64_t DOWN_US   = 34000; // a picture at 30 a second
	static constexpr uint64_t UP_US     = 17000;
	static constexpr uint32_t MOST_OWED = 3; // more than that is no press the player still waits for

	// Whether it is down. `presses`: so many since the last step.
	bool Step(uint64_t now_us, bool held, uint8_t presses) {
		m_owed           = std::min(m_owed + presses, MOST_OWED);
		const bool other = m_down ? !held || m_owed != 0 : held || m_owed != 0;
		if (other && now_us - m_at >= (m_down ? DOWN_US : UP_US)) {
			m_down = !m_down;
			m_at   = now_us;
			m_owed -= m_down && m_owed != 0 ? 1 : 0;
		}
		return m_down;
	}

private:
	bool     m_down = false;
	uint32_t m_owed = 0;
	uint64_t m_at   = 0;
};

// What a far pad is for SDL. Kyty chooses its settings, mapping and button pictures by the numbers and the type.
struct VirtualPadKind {
	uint16_t        vendor  = 0;
	uint16_t        product = 0;
	SDL_GamepadType type    = SDL_GAMEPAD_TYPE_STANDARD;
	std::string     name;
	uint32_t        buttons  = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1; // it has these
	bool            touchpad = false;
	bool            motion   = false;
	bool            light    = false;
	bool            effects  = false; // takes a DualSense's effects

	bool operator==(const VirtualPadKind&) const = default;
};

// Makes a FarPad one of SDL's pads. Any thread, one at a time.
class VirtualPad {
public:
	VirtualPad();
	~VirtualPad(); // as Unplug
	VirtualPad(const VirtualPad&)            = delete;
	VirtualPad& operator=(const VirtualPad&) = delete;

	// False: SDL has no pads (yet). What was pressed on it before this is old, but not on a `fresh` one, which nobody has read yet: a pad may come with its first press, as an app's
	// keyboard does, and that is a press like any other.
	bool Plug(const VirtualPadKind& kind, std::shared_ptr<FarPad> pad, bool fresh = false);
	// Afterwards SDL asks it nothing any more. Somebody who found it before may still have it.
	void Unplug();

	[[nodiscard]] int Id() const { return m_id; } // SDL's; 0: it is not plugged in

private:
	struct Plugged;
	std::unique_ptr<Plugged> m_plugged;
	int                      m_id = 0;
};

} // namespace Libs::Controller

#endif // EMULATOR_SRC_LIBS_VIRTUALPAD_H_
