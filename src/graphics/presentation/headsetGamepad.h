#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETGAMEPAD_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETGAMEPAD_H_

#include "graphics/presentation/headsetPresses.h"
#include "graphics/presentation/vrInput.h"
#include "libs/farPad.h"

#include <SDL3/SDL_gamepad.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

// A headset's two controllers as one pad: for titles that do not open the Sense controllers' ports, for Kyty's menu and for a title's dialogs. It is one of SDL's
// pads with an id of its own (libs/virtualPad.h), so that players, settings and mapping are as for any other.
namespace Libs::Vr {

// Which button is which: by their meaning, so the lower one is Cross. Plain data, tested alone.
class HandsAsPad {
public:
	static constexpr uint32_t Bit(SDL_GamepadButton button) { return 1u << static_cast<uint32_t>(button); }

	// At every look. `menu`: Kyty's menu or a dialog has the pads; there the left stick steps like the arrows, which not every controller has. `opens`: Menu and View
	// together open the menu: then they are this pad's PS button and neither of the two, and each of them waits for the other.
	Controller::FarPadState Step(uint64_t now_ms, VrControllerInput (&hands)[2], bool menu, bool opens) {
		const auto& [left, right] = hands;
		const uint32_t arrow      = menu ? Arrow(left.connected ? left : right) : Rest();
		const bool     both       = opens && OpensMenu(left, right);
		if (opens) {
			m_presses.Step(now_ms, hands);
		}
		const uint32_t buttons = left.buttons | right.buttons;
		uint32_t       held    = arrow | (both ? Bit(SDL_GAMEPAD_BUTTON_GUIDE) : 0u);
		const auto     put     = [&held](bool down, SDL_GamepadButton button) { held |= down ? Bit(button) : 0u; };
		put((buttons & VR_BUTTON_A) != 0, SDL_GAMEPAD_BUTTON_SOUTH);
		put((buttons & VR_BUTTON_B) != 0, SDL_GAMEPAD_BUTTON_EAST);
		put((buttons & VR_BUTTON_X) != 0, SDL_GAMEPAD_BUTTON_WEST);
		put((buttons & VR_BUTTON_Y) != 0, SDL_GAMEPAD_BUTTON_NORTH);
		put((buttons & VR_BUTTON_UP) != 0, SDL_GAMEPAD_BUTTON_DPAD_UP);
		put((buttons & VR_BUTTON_DOWN) != 0, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
		put((buttons & VR_BUTTON_LEFT) != 0, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
		put((buttons & VR_BUTTON_RIGHT) != 0, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
		put((buttons & VR_BUTTON_MENU) != 0, SDL_GAMEPAD_BUTTON_START);
		put((buttons & VR_BUTTON_VIEW) != 0, SDL_GAMEPAD_BUTTON_BACK);
		put((left.buttons & VR_BUTTON_BUMPER) != 0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
		put((right.buttons & VR_BUTTON_BUMPER) != 0, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
		put(left.stick_click, SDL_GAMEPAD_BUTTON_LEFT_STICK);
		put(right.stick_click, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
		for (uint32_t b = 0, now = held & ~std::exchange(m_state.held, held); now != 0; b++, now >>= 1u) {
			m_state.presses[b] += now & 1u;
		}
		const auto axis    = [](float v) { return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); };
		const auto pull    = [](float v) { return static_cast<uint16_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 32767.0f)); };
		m_state.sticks     = {axis(menu ? 0.0f : left.stick_x), axis(menu ? 0.0f : -left.stick_y), axis(right.stick_x), axis(-right.stick_y)}; // (a pad's count downwards)
		m_state.triggers   = {pull(left.trigger), pull(right.trigger)};
		return m_state;
	}

private:
	// Where the stick is pushed. What was pushed before the menu opened does not step in it.
	uint32_t Arrow(const VrControllerInput& hand) {
		const float x = std::abs(hand.stick_x), y = std::abs(hand.stick_y);
		const float far  = m_pushed != 0 ? 0.4f : 0.6f; // (it does not flutter around one value)
		uint32_t    push = 0;
		if (std::max(x, y) > far) {
			push = x > y ? Bit(hand.stick_x > 0.0f ? SDL_GAMEPAD_BUTTON_DPAD_RIGHT : SDL_GAMEPAD_BUTTON_DPAD_LEFT)
			             : Bit(hand.stick_y > 0.0f ? SDL_GAMEPAD_BUTTON_DPAD_UP : SDL_GAMEPAD_BUTTON_DPAD_DOWN);
		}
		m_pushed = push;
		m_before = !std::exchange(m_menu, true) ? push : m_before & push;
		return push & ~m_before;
	}
	uint32_t Rest() {
		m_menu   = false;
		m_pushed = 0;
		return 0;
	}

	MenuPresses             m_presses;
	Controller::FarPadState m_state;
	bool                    m_menu   = false;
	uint32_t                m_pushed = 0, m_before = 0;
};

// Plugs that pad in when the headset has controllers and pulls it out when it has none or is gone. While the headset only says nothing, it stays, at rest. At
// each word of the headset; not under SDL's joystick lock.
void StepHeadsetGamepad();

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETGAMEPAD_H_
