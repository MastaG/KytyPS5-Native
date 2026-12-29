#include "graphics/presentation/link/headset.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace Libs::Link {

using namespace KytyLink;

namespace {

// A controller that nobody sees any more is behind the player's back, or was switched off: only time tells.
constexpr uint64_t UNSEEN_MS = 5000;
// Where they are and what is pressed on them come in datagrams of their own. So long after they were plugged in only a press shows that they are there: else one
// that was held all the time would come after them and look new (Vr::HandsComeBack).
constexpr uint64_t STATE_MS = 50;

struct Place {
	PadButton button;
	uint32_t  as;
	int       hand; // that has it, for those that only one of them has
};
constexpr Place PLACES[] = {
    {PadButton::South, Vr::VR_BUTTON_A, 1},          {PadButton::East, Vr::VR_BUTTON_B, 1},           {PadButton::West, Vr::VR_BUTTON_X, 0},
    {PadButton::North, Vr::VR_BUTTON_Y, 0},          {PadButton::Up, Vr::VR_BUTTON_UP, 0},            {PadButton::Down, Vr::VR_BUTTON_DOWN, 0},
    {PadButton::Left, Vr::VR_BUTTON_LEFT, 0},        {PadButton::Right, Vr::VR_BUTTON_RIGHT, 0},      {PadButton::Back, Vr::VR_BUTTON_VIEW, 0},
    {PadButton::Start, Vr::VR_BUTTON_MENU, 0},       {PadButton::LeftStick, Vr::VR_BUTTON_STICK, 0},  {PadButton::RightStick, Vr::VR_BUTTON_STICK, 1},
    {PadButton::LeftShoulder, Vr::VR_BUTTON_BUMPER, 0}, {PadButton::RightShoulder, Vr::VR_BUTTON_BUMPER, 1},
};

// The Steam Frame's right controller has A, B, X, Y and Menu, its left one the arrows and View. All others are taken for Touch controllers: X, Y and Menu on the
// left, A and B on the right, no View, and the grips stand for the shoulder buttons.
bool HasAllButtons(std::string_view profile) {
	return profile.find("/valve/frame_controller") != std::string_view::npos;
}

bool Has(const Place& place, bool all) {
	return all || (place.button != PadButton::Back && (place.as < Vr::VR_BUTTON_UP || place.as > Vr::VR_BUTTON_RIGHT));
}

int HandOf(const Place& place, bool all) {
	const bool moves = place.button == PadButton::West || place.button == PadButton::North || place.button == PadButton::Start;
	return all && moves ? 1 : place.hand;
}

} // namespace

Vr::VrPose PoseOf(const std::optional<Pose>& pose) {
	Vr::VrPose out;
	if (pose) {
		out.valid = true;
		std::copy(pose->orientation.begin(), pose->orientation.end(), out.orientation);
		std::copy(pose->position.begin(), pose->position.end(), out.position);
		// Of the length 1, as nearly as it can be: the title turns its world by it.
		float square = 0.0f;
		for (const float v: out.orientation) {
			square += v * v;
		}
		if (std::abs(square - 1.0f) > 1e-6f) {
			for (float& v: out.orientation) {
				v /= std::sqrt(square);
			}
		}
	}
	return out;
}

std::string ProfileName(const HostPad& pad) {
	const std::string profile = pad.about.profile.data();
	return profile.substr(profile.rfind('/') + 1);
}

bool Hands::Step(uint64_t now_ms, const HostPad& pad, const HeadsetState& headset, Vr::VrControllerInput (&out)[2]) {
	out[0] = out[1] = {};
	if (pad.about.profile[0] == '\0') {
		return false;
	}
	if (pad.plugged != m_plugged) {
		*this        = {};
		m_plugged    = pad.plugged;
		m_plugged_ms = now_ms;
	}
	const auto& s   = pad.state;
	const bool  all = HasAllButtons(pad.about.profile.data());
	for (const auto& place: PLACES) {
		out[HandOf(place, all)].has |= Has(place, all) ? place.as : 0u;
		// A short press, or one whose state was lost, is not held any more: it counts for this look.
		if (s.IsHeld(place.button) || PressesBetween(m_before, s, place.button) != 0) {
			out[HandOf(place, all)].buttons |= place.as;
		}
	}
	m_before = s;
	for (size_t i = 0; i < 2; i++) {
		auto& hand       = out[i];
		hand.pose        = PoseOf(headset.hands[i]);
		hand.trigger     = std::min(static_cast<float>(s.triggers[i]) / 32767.0f, 1.0f);
		hand.squeeze     = std::min(static_cast<float>(s.grips[i]) / 32767.0f, 1.0f);
		hand.stick_x     = std::max(static_cast<float>(s.sticks[i * 2]) / 32767.0f, -1.0f);
		hand.stick_y     = std::max(static_cast<float>(-static_cast<int>(s.sticks[i * 2 + 1])) / 32767.0f, -1.0f);
		hand.stick_y     = std::min(hand.stick_y, 1.0f);
		hand.stick_click = (hand.buttons & Vr::VR_BUTTON_STICK) != 0;
		if (!all && hand.squeeze > 0.5f) {
			hand.buttons |= Vr::VR_BUTTON_BUMPER;
		}
		if ((hand.buttons & Vr::VR_BUTTON_BUMPER) != 0) {
			hand.squeeze = 1.0f;
		}
		const bool used = hand.buttons != 0 || hand.trigger > 0.0f || hand.squeeze > 0.0f;
		if ((hand.pose.valid && now_ms - m_plugged_ms >= STATE_MS) || used) {
			m_seen_ms[i] = std::max<uint64_t>(now_ms, 1);
		}
		hand.connected = m_seen_ms[i] != 0 && now_ms - std::min(m_seen_ms[i], now_ms) < UNSEEN_MS;
		if (!hand.connected) {
			hand = {};
		}
	}
	return true;
}

} // namespace Libs::Link
