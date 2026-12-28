#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHAKE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHAKE_H_

#include "graphics/presentation/vrInput.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Libs::Vr {

// How a headset's controllers shake: what the title set their motors to and what it plays on them. Times are milliseconds of
// any clock. No lock of its own.
class HeadsetShake {
public:
	// How strongly from now on, 0 to 1, and how fast (0: as the controller likes).
	struct Hands {
		float left = 0.0f, right = 0.0f;
		float left_hz = 0.0f, right_hz = 0.0f;
	};
	// Until the next one; a pad's rumble ends by itself too when a title never ends it (RUMBLE_DURATION_MS of controller.cpp).
	void Motor(int hand, float strength, uint64_t now) {
		m_motors[hand]       = strength;
		m_motors_until[hand] = now + 65500;
	}
	// For the next moment only.
	void Sound(const HandTouch& left, const HandTouch& right, uint64_t now) {
		m_sound[0]    = left;
		m_sound[1]    = right;
		m_sound_until = now + 60;
	}
	// Now, in steps, so that nearby values are not sent. `felt`: the headset is worn and these are the controllers the player holds;
	// else a rumble the title set before goes on with nobody there. `strength`: the player's setting (the sound has it in it already).
	[[nodiscard]] Hands Now(bool felt, float strength, uint64_t now) const {
		Hands v;
		for (int i = 0; i < 2 && felt; i++) {
			const float motor = now < m_motors_until[i] ? std::clamp(m_motors[i] * strength, 0.0f, 1.0f) : 0.0f;
			const float sound = now < m_sound_until ? m_sound[i].strength : 0.0f;
			(i == 0 ? v.left : v.right)       = std::round(std::max(motor, sound) * 32.0f) / 32.0f;
			(i == 0 ? v.left_hz : v.right_hz) = std::round((sound >= motor ? m_sound[i].hz : i == 0 ? 65.0f : 180.0f) / 4.0f) * 4.0f; // (a pad's large motor is slow, its small one fast)
		}
		return v;
	}

private:
	float     m_motors[2] {};
	uint64_t  m_motors_until[2] {};
	HandTouch m_sound[2];
	uint64_t  m_sound_until = 0;
};

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HEADSETSHAKE_H_
