#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_HANDPOSE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_HANDPOSE_H_

#include "graphics/presentation/vrInput.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Libs::Vr {

// Which pose of a hand a title gets. OpenXR has two of a controller: the grip, how the hand holds it, and the aim, where it points along -z. A title takes -z
// of a Sense controller's pose for where it points (measured in PPSA01556, 30 beams, within 0.1 degrees), and controllers differ in how far their aim lies
// below their grip. So with the rule on a title gets the aim's direction at the grip's place, and the player's turn on top of it.
//
// The rule is on. With KYTY_VR_HAND_POSE=0 a title gets the grip as it is. PITCH,YAW,ROLL,X,Y,Z (degrees up, to the left, over to the
// left; metres to the right, up, back; test) turns and moves the grip by that, in the hand's own axes.
struct HandPoseRule {
	enum class What : uint8_t { Grip, Aim, Turned };
	What   what = What::Grip;
	VrPose turn; // for Turned
};

// First over (z), then up (x), then to the left (y).
[[nodiscard]] inline VrPose TurnBy(float up, float left, float over) {
	const auto about = [](int axis, float degrees) {
		VrPose turn {.valid = true};
		turn.orientation[axis] = std::sin(degrees * 0.00872664626f);
		turn.orientation[3]    = std::cos(degrees * 0.00872664626f);
		return turn;
	};
	return Compose(about(1, left), Compose(about(0, up), about(2, over)));
}

[[nodiscard]] inline HandPoseRule HandPoseRuleOf(const char* value) {
	using What = HandPoseRule::What;
	if (value != nullptr && std::strcmp(value, "0") == 0) {
		return {};
	}
	if (value == nullptr || value[0] == '\0' || std::strcmp(value, "1") == 0) {
		return {.what = What::Aim, .turn = {}};
	}
	float      v[6] {};
	int        read = 0;
	const bool all  = std::sscanf(value, "%f,%f,%f,%f,%f,%f%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &read) == 6 && value[read] == '\0';
	bool       can  = all;
	for (int i = 0; i < 6; i++) {
		can = can && std::abs(v[i]) <= (i < 3 ? 180.0f : 1.0f); // (not a number is none of it)
	}
	if (!can) {
		std::fprintf(stderr, "headset: KYTY_VR_HAND_POSE=%s is neither 0, 1 nor PITCH,YAW,ROLL,X,Y,Z: the hands point where the controllers do\n", value);
		return {.what = What::Aim, .turn = {}};
	}
	HandPoseRule rule {.what = What::Turned, .turn = TurnBy(v[0], v[1], v[2])};
	for (int i = 0; i < 3; i++) {
		rule.turn.position[i] = v[3 + i];
	}
	return rule;
}
[[nodiscard]] inline const HandPoseRule& TheHandPoseRule() {
	static const HandPoseRule rule = HandPoseRuleOf(std::getenv("KYTY_VR_HAND_POSE"));
	return rule;
}

// `aim`: where it points, as the grip sees it; not valid: not known, and then the grip stays as it is. `up`: the player's turn.
[[nodiscard]] inline VrPose HandPoseFor(const HandPoseRule& rule, const VrPose& grip, const VrPose& aim, float up) {
	if (!grip.valid || rule.what == HandPoseRule::What::Grip || (rule.what == HandPoseRule::What::Aim && !aim.valid)) {
		return grip;
	}
	if (rule.what == HandPoseRule::What::Turned) {
		return Compose(grip, rule.turn);
	}
	VrPose turn       = Compose(aim, TurnBy(up, 0.0f, 0.0f));
	turn.position[0] = turn.position[1] = turn.position[2] = 0.0f;
	return Compose(grip, turn);
}

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_HANDPOSE_H_
