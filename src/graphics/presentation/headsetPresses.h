#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETPRESSES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETPRESSES_H_

#include "graphics/presentation/vrInput.h"

#include <algorithm>
#include <cstdint>

namespace Libs::Vr {

// Everything that can be pressed on a controller of the headset, a bit each: its buttons and, above them, what a title gets by its place.
constexpr float    HAND_PRESSED = 0.1f;
constexpr float    HAND_GRIPPED = 0.4f; // a hand that holds the controller rests on its grip, and never lets it go all the way
constexpr uint32_t HAND_PRIMARY = 1u << 16u, HAND_SECONDARY = 1u << 17u, HAND_CLICK = 1u << 18u, HAND_OPTIONS = 1u << 19u, HAND_TRIGGER = 1u << 20u,
                   HAND_SQUEEZE = 1u << 21u;

[[nodiscard]] inline uint32_t HandPressed(const VrControllerInput& in) {
	return in.buttons | (in.primary ? HAND_PRIMARY : 0u) | (in.secondary ? HAND_SECONDARY : 0u) | (in.stick_click ? HAND_CLICK : 0u) | (in.menu ? HAND_OPTIONS : 0u) |
	       (in.trigger > HAND_PRESSED ? HAND_TRIGGER : 0u) | (in.squeeze > HAND_GRIPPED || in.second > HAND_GRIPPED ? HAND_SQUEEZE : 0u);
}

// Takes the presses `off` away.
inline void HandWithout(VrControllerInput& in, uint32_t off) {
	in.buttons &= ~off;
	in.primary     = in.primary && (off & HAND_PRIMARY) == 0;
	in.secondary   = in.secondary && (off & HAND_SECONDARY) == 0;
	in.stick_click = in.stick_click && (off & HAND_CLICK) == 0;
	in.menu        = in.menu && (off & HAND_OPTIONS) == 0;
	in.trigger     = (off & HAND_TRIGGER) != 0 ? 0.0f : in.trigger;
	in.squeeze     = (off & HAND_SQUEEZE) != 0 ? 0.0f : in.squeeze;
	in.second      = (off & HAND_SQUEEZE) != 0 ? 0.0f : in.second;
}

// Menu and View pressed together open Kyty's menu. Controllers without View have a press of the left stick for it while Menu is down (with
// View, a player who runs with the stick pressed only wants Options).
[[nodiscard]] inline bool OpensMenu(const VrControllerInput& left, const VrControllerInput& right) {
	const uint32_t both    = left.buttons | right.buttons;
	const bool     no_view = ((left.has | right.has) & VR_BUTTON_VIEW) == 0;
	return (both & VR_BUTTON_MENU) != 0 && ((both & VR_BUTTON_VIEW) != 0 || (no_view && left.stick_click));
}

// The time in the headset, as far as its states have come: it stands still while the link stalls. They do not carry a time, and those of a
// stall come all at once after it, or one and then the rest; so none counts for more than MOST_MS, however long it took.
class HeadsetClock {
public:
	static constexpr uint64_t MOST_MS = 20; // (a picture at 50 Hz; a slower headset's clock is slow)
	// At every state; `now_ms` is this machine's time.
	uint64_t Step(uint64_t now_ms) {
		m_ms += std::min(now_ms - m_last, MOST_MS);
		m_last = now_ms;
		return m_ms;
	}

private:
	uint64_t m_ms = 0, m_last = 0;
};

// Menu and View as a title gets them. Pressed together they are not meant for it, but one of them is always first: each waits for the other
// before the title gets it, by the headset's clock: while no state comes, nobody knows whether the other one is down. One that was let go
// meanwhile was meant alone: the title gets it then, in this reading at least and for as long as it was held. (After more than a second without
// a state the controllers count as put down: what is held then is pressed anew, like every other button.)
class MenuPresses {
public:
	// Two thumbs that mean "together" are taken to be up to 50 ms apart (assumed, not measured); a state of the headset and a reading of the
	// title add up to 14 and 17 ms. More would only make Options and the touch pad late.
	static constexpr uint64_t WAIT_MS = 80;
	// Let go longer ago than this for all the title knows (it loads and does not read): it does not come out any more.
	static constexpr uint64_t FORGET_MS = 500;

	// At every reading of the title, `now_ms` by its clock. The left hand has what it gets of either.
	void Step(uint64_t now_ms, VrControllerInput (&hands)[2]) {
		if (!hands[0].connected && !hands[1].connected) {
			*this = {};
		}
		const uint64_t at_ms  = std::max(hands[0].at_ms, hands[1].at_ms);
		const uint32_t both   = hands[0].buttons | hands[1].buttons;
		const bool     opens  = OpensMenu(hands[0], hands[1]);
		const bool     menu   = m_menu.Step(now_ms, at_ms, (both & VR_BUTTON_MENU) != 0 || hands[0].menu, opens);
		const bool     view   = m_view.Step(now_ms, at_ms, (both & VR_BUTTON_VIEW) != 0, opens);
		for (auto& hand: hands) {
			hand.buttons &= ~(VR_BUTTON_MENU | VR_BUTTON_VIEW);
		}
		hands[0].menu = menu;
		hands[0].buttons |= (menu ? VR_BUTTON_MENU : 0u) | (view ? VR_BUTTON_VIEW : 0u);
	}

private:
	class Press {
	public:
		bool Step(uint64_t now, uint64_t at, bool down, bool opens) {
			if (!down) {
				const bool alone = m_state == State::Waits && at - m_since <= FORGET_MS;
				if (alone) {
					m_until = now + (at - m_since);
				}
				m_state = State::Up;
				return alone || now < m_until;
			}
			if (m_state == State::Up) {
				m_state = State::Waits;
				m_since = at;
			}
			if (m_state == State::Waits && (opens || at - m_since >= WAIT_MS)) {
				m_state = opens ? State::Kept : State::Given;
			}
			return m_state == State::Given || (m_state == State::Waits && now < m_until);
		}

	private:
		enum class State { Up, Waits, Given, Kept }; // Kept: from the title, until it is let go
		State    m_state = State::Up;
		uint64_t m_since = 0, m_until = 0; // by the headset's clock; by the title's
	};
	Press m_menu, m_view;
};

// What is down on a controller when the headset's app comes (back) was pressed while nobody saw it: it counts once it has been let go. New for
// each app. An app that starts sends states before it can read the controllers, and they may come one after the other.
class HandsComeBack {
public:
	// At every state, before SenseButtons: a press of one controller must not come through as the other's.
	void Step(VrControllerInput (&hands)[2]) {
		for (int i = 0; i < 2; i++) {
			const uint32_t down = HandPressed(hands[i]);
			m_waiting[i]        = m_away[i] && hands[i].connected ? down : m_waiting[i] & down;
			m_away[i]           = m_away[i] && !hands[i].connected;
			HandWithout(hands[i], m_waiting[i]);
		}
	}

private:
	bool     m_away[2] {true, true}; // it was not connected since the app came
	uint32_t m_waiting[2] {};
};

// What a title gets by its place, whichever controller has the button: a Sense controller has Square and Triangle on the left, Cross and
// Circle on the right. On a cross in the left hand Left and Down are the lower one of its two, Up and Right the upper one. Options is on the left here
// (MenuPresses).
inline void SenseButtons(VrControllerInput (&hands)[2]) {
	const auto down = [both = hands[0].buttons | hands[1].buttons](uint32_t mask) { return (both & mask) != 0; };
	hands[0].primary   = down(VR_BUTTON_X | VR_BUTTON_LEFT | VR_BUTTON_DOWN);
	hands[0].secondary = down(VR_BUTTON_Y | VR_BUTTON_UP | VR_BUTTON_RIGHT);
	hands[1].primary   = down(VR_BUTTON_A);
	hands[1].secondary = down(VR_BUTTON_B);
	hands[0].menu      = down(VR_BUTTON_MENU);
}

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETPRESSES_H_
