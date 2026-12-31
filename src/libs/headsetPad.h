#ifndef EMULATOR_SRC_LIBS_HEADSETPAD_H_
#define EMULATOR_SRC_LIBS_HEADSETPAD_H_

#include "graphics/presentation/vrInput.h"
#include "libs/controller.h"
#include "libs/padShaping.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

// A headset's controllers for a title that opens the Sense controllers' ports (padVr.cpp). For all others they are a pad: graphics/presentation/headsetGamepad.h.
namespace Libs::Controller {

// One of the controllers behind the stick dead zone and the trigger's start and end of its profile, in percent (-1: no line). On a pad's
// scale, so that both kinds of title, and every kind of controller, get the same. Untouched without a setting.
inline void ShapeHand(Vr::VrControllerInput& hand, int zone, int start, int end) {
	if (zone > 0) {
		const auto to   = [](float v) { return 128 + static_cast<int>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f)); };
		const auto from = [](int v) { return static_cast<float>(v - 128) / 127.0f; };
		const auto way  = PadShaping::Stick({to(hand.stick_x), to(hand.stick_y)}, zone);
		hand.stick_x    = from(way[0]);
		hand.stick_y    = from(way[1]);
	}
	start = std::max(start, 0);
	end   = end < 0 ? 100 : end;
	if (start > 0 || end < 100) {
		const int pull = static_cast<int>(std::lround(std::clamp(hand.trigger, 0.0f, 1.0f) * 255.0f));
		hand.trigger   = static_cast<float>(PadShaping::Trigger(pull, start, end)) / 255.0f;
	}
}

// How the grip gives L1 or R1: the setting "Grip" of the profile. A bumper gives them in all three.
enum class GripUse : int {
	Light = 0, // pulled half of the way
	Firm  = 1, // pressed on beyond the pull, for a grip that the player holds the controller by
	Off   = 2  // not at all
};
// Without a second stage there is no Firm, and without a bumper no Off: those are Light.
[[nodiscard]] inline bool GripCan(const Vr::VrControllerInput& in, GripUse how) {
	return how == GripUse::Light || (how == GripUse::Firm ? in.stages : (in.has & Vr::VR_BUTTON_BUMPER) != 0);
}

// KYTY_VR_FINGERS=0: a title hears nothing of fingers that rest on the controllers, as before.
inline std::atomic_bool g_vr_fingers {[] {
	const char* v = std::getenv("KYTY_VR_FINGERS");
	return v == nullptr || std::strcmp(v, "0") != 0;
}()};

// KYTY_VR_STICK_EDGE=0: a title gets a headset's stick as the exact circle that the headset tells.
inline std::atomic_bool g_vr_stick_edge {[] {
	const char* v = std::getenv("KYTY_VR_STICK_EDGE");
	return v == nullptr || std::strcmp(v, "0") != 0;
}()};

// One axis of a headset's stick as a Sense controller has it, -1..1. A headset's rim is a circle, so that an axis is at its end stop only within
// 5 degrees of straight; PPSA01556 turns the view at the end stop alone. A console's stick is at it before the rim: the circularity error of an
// ordinary DualSense is 6 to 12 percent. 10 percent more, cut at the end stop, are 6 percent on average around the rim, and the end stop within
// 24 degrees. That a Sense controller's stick is like a DualSense's is assumed.
[[nodiscard]] inline float SenseStick(float way) {
	return std::clamp(g_vr_stick_edge.load(std::memory_order_relaxed) ? way * 1.1f : way, -1.0f, 1.0f);
}

// One Sense controller made of what a headset's controller tells: its shoulder button, and where fingers are on it. A Sense controller knows a finger on
// Square, Triangle, Cross, Circle, the stick, L2 / R2 and L1 / R1, where the middle finger is, and nothing of the others.
class SenseHand {
public:
	struct Fingers {
		uint32_t touch   = 0; // as a title gets them: the bits of the buttons
		uint8_t  grip    = 0; // how near the finger is, 255: on it
		uint8_t  trigger = 0;
	};

	// L1 or R1. For each reading of the title, as Feel.
	bool Shoulder(const Vr::VrControllerInput& in, GripUse how) {
		how      = GripCan(in, how) ? how : GripUse::Light;
		m_gripped = how == GripUse::Light ? in.squeeze > (m_gripped ? GRIP_OFF : GRIP_ON) : how == GripUse::Firm && in.second > GRIP_ON;
		return m_gripped || (in.buttons & in.has & Vr::VR_BUTTON_BUMPER) != 0;
	}

	// `in` has its shoulder, and nothing of it is shaped yet. What is pressed or pulled is touched, whatever the sensor says. Where there is no sensor only that
	// counts: no finger is made up.
	Fingers Feel(const Vr::VrControllerInput& in, int hand) {
		using namespace Vr;
		m_trigger         = in.trigger >= (m_trigger ? PULL_OFF : PULL_ON);
		m_grip            = in.squeeze >= (m_grip ? PULL_OFF : PULL_ON);
		const auto felt   = [&in](uint32_t parts) { return (in.felt & parts) != 0; };
		const bool pushed = (in.feels & VR_PART_STICK) == 0 && std::max(std::abs(in.stick_x), std::abs(in.stick_y)) > PUSHED;
		// By the hand that has it: X and Y may be pressed for the other controller's Square and Triangle, but it is this thumb that rests there. A thumb on a rest or a
		// trackpad is down, which a title can only be told by a button. A finger on the bumper is none on the grip.
		const bool lower   = felt(VR_PART_A | VR_PART_X | VR_PART_LEFT | VR_PART_DOWN | VR_PART_THUMB_REST | VR_PART_TRACKPAD);
		const bool upper   = felt(VR_PART_B | VR_PART_Y | VR_PART_UP | VR_PART_RIGHT);
		const bool trigger = m_trigger || felt(VR_PART_TRIGGER);
		const bool grip    = m_grip || in.shoulder || felt(VR_PART_GRIP);
		Fingers    out;
		const auto put = [&](bool is, uint32_t left, uint32_t right) { out.touch |= is ? (hand == 0 ? left : right) : 0u; };
		put(lower || in.primary, PAD_BUTTON_SQUARE, PAD_BUTTON_CROSS);
		put(upper || in.secondary, PAD_BUTTON_TRIANGLE, PAD_BUTTON_CIRCLE);
		put(in.stick_click || pushed || felt(VR_PART_STICK), PAD_BUTTON_L3, PAD_BUTTON_R3);
		put(trigger, PAD_BUTTON_L2, PAD_BUTTON_R2);
		put(grip, PAD_BUTTON_L1, PAD_BUTTON_R1);
		out.trigger = trigger ? 255 : in.near_trigger;
		out.grip    = grip ? 255 : in.near_grip;
		return out;
	}

private:
	static constexpr float GRIP_ON = 0.5f, GRIP_OFF = 0.4f;
	static constexpr float PULL_ON = 0.05f, PULL_OFF = 0.02f; // SteamVR's marks for the same thing
	static constexpr float PUSHED  = 0.25f;

	bool m_gripped = false, m_trigger = false, m_grip = false;
};

// The left and the right one (controller.cpp).
struct HeadsetHands {
	Vr::VrControllerInput hand[2];
	SenseHand::Fingers    fingers[2];
};
[[nodiscard]] HeadsetHands HeadsetControllers();

} // namespace Libs::Controller

#endif // EMULATOR_SRC_LIBS_HEADSETPAD_H_
