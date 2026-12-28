#ifndef EMULATOR_SRC_LIBS_HEADSETPAD_H_
#define EMULATOR_SRC_LIBS_HEADSETPAD_H_

#include "graphics/presentation/vrInput.h"
#include "libs/padShaping.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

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

// The left and the right one (controller.cpp).
struct HeadsetHands {
	Vr::VrControllerInput hand[2];
};
[[nodiscard]] HeadsetHands HeadsetControllers();

} // namespace Libs::Controller

#endif // EMULATOR_SRC_LIBS_HEADSETPAD_H_
