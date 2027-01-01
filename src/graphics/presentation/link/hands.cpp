#include "graphics/presentation/link/headset.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace Libs::Link {

using namespace KytyLink;

namespace {

// A controller that nobody sees any more is behind the player's back, or was switched off: only time tells.
constexpr uint64_t UNSEEN_MS = 5000;
// One that the app knows to be there, and that no camera sees, rests where it was for so long. Then the title is told that it is not tracked: PPSA01556 puts such a hand at its origin.
constexpr uint64_t RESTS_MS = 2000;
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

static_assert(std::array<uint32_t, 16> {Vr::VR_PART_TRIGGER, Vr::VR_PART_GRIP, Vr::VR_PART_BUMPER, Vr::VR_PART_STICK, Vr::VR_PART_A, Vr::VR_PART_B, Vr::VR_PART_X, Vr::VR_PART_Y, Vr::VR_PART_UP,
                                        Vr::VR_PART_DOWN, Vr::VR_PART_LEFT, Vr::VR_PART_RIGHT, Vr::VR_PART_MENU, Vr::VR_PART_VIEW, Vr::VR_PART_THUMB_REST, Vr::VR_PART_TRACKPAD} ==
              std::array<uint32_t, 16> {PART_TRIGGER, PART_GRIP, PART_BUMPER, PART_STICK, PART_A, PART_B, PART_X, PART_Y, PART_UP, PART_DOWN, PART_LEFT, PART_RIGHT, PART_MENU, PART_VIEW,
                                        PART_THUMB_REST, PART_TRACKPAD});

// An app that says which hand has which button (PadDescription::hand_buttons) is taken at its word. A shoulder that is held and that neither has is the grip,
// which stands in for it where there is no bumper: a pad has it as L1 or R1, a title with Sense controllers goes by how far the grip is pulled.
int HandOf(const Place& place, const std::array<uint32_t, 2>& has) {
	const auto of    = [&](size_t hand) { return (has[hand] >> static_cast<uint32_t>(place.button) & 1u) != 0; };
	const bool right = of(1);
	return of(0) == right ? place.hand : right ? 1 : 0;
}

// For an older app, which does not say it: the Steam Frame's right controller has A, B, X, Y and Menu, its left one the arrows and View. All others are taken for
// Touch controllers: X, Y and Menu on the left, A and B on the right, no View and no bumpers: the grips press those without the controllers having them.
bool HasAllButtons(std::string_view profile) {
	return profile.find("/valve/frame_controller") != std::string_view::npos;
}

bool Has(const Place& place, bool all) {
	return all || (place.button != PadButton::Back && place.as != Vr::VR_BUTTON_BUMPER && (place.as < Vr::VR_BUTTON_UP || place.as > Vr::VR_BUTTON_RIGHT));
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

bool Hands::Step(uint64_t now_ms, const HostPad& pad, const HeadsetState& headset, Vr::VrControllerInput (&out)[2], const Vr::HandPoseRule& rule, float up) {
	out[0] = out[1] = {};
	if (pad.about.profile[0] == '\0') {
		return false;
	}
	if (pad.plugged != m_plugged) {
		*this        = {};
		m_plugged    = pad.plugged;
		m_plugged_ms = now_ms;
	}
	if (pad.described != m_described) {
		m_described    = pad.described;
		m_described_ms = now_ms;
		for (size_t i = 0; i < 2; i++) { // (the other one may have woken up: one that nobody sees now could not say again where it points)
			m_aim[i] = m_there[i] && !headset.hands[i] ? m_aim[i] : Vr::VrPose {};
		}
	}
	const auto& s     = pad.state;
	const auto& about = pad.about;
	const bool  says  = about.hand_buttons != std::array<uint32_t, 2> {};
	const bool  all   = HasAllButtons(about.profile.data());
	for (const auto& place: PLACES) {
		const int hand = says ? HandOf(place, about.hand_buttons) : HandOf(place, all);
		for (size_t i = 0; says && i < 2; i++) {
			out[i].has |= (about.hand_buttons[i] >> static_cast<uint32_t>(place.button) & 1u) != 0 ? place.as : 0u;
		}
		out[hand].has |= !says && Has(place, all) ? place.as : 0u;
		// A short press, or one whose state was lost, is not held any more: it counts for this look.
		if (s.IsHeld(place.button) || PressesBetween(m_before, s, place.button) != 0) {
			out[hand].buttons |= place.as;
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
		if (!says && !all && hand.squeeze > 0.5f) {
			hand.buttons |= Vr::VR_BUTTON_BUMPER;
		}
		// The bumper is no pull of the grip: only of an older app, which does not tell them apart, and of a grip that does not say how far it is pulled.
		const bool pulls = about.hand_grips[i] == GripKind::Value || about.hand_grips[i] == GripKind::TwoStages;
		if ((hand.buttons & Vr::VR_BUTTON_BUMPER) != 0 && (!says || (!pulls && (hand.has & Vr::VR_BUTTON_BUMPER) == 0))) {
			hand.squeeze = 1.0f;
		}
		hand.stages = about.hand_grips[i] == GripKind::TwoStages;
		hand.second = std::min(static_cast<float>(s.second_stages[i]) / 32767.0f, 1.0f);
		hand.feels  = about.hand_feels[i];
		hand.felt   = s.felt[i];
		if (s.nearness) {
			hand.near_trigger = (*s.nearness)[i];
			hand.near_grip    = (*s.nearness)[2 + i];
		}
		const bool used = hand.buttons != 0 || hand.trigger > 0.0f || hand.squeeze > 0.0f;
		const bool counts = now_ms - m_plugged_ms >= STATE_MS;
		// It stays there while the app cannot say, with the headset's own menu open or with nobody wearing it.
		const auto is = headset.hands_are && counts ? std::optional((*headset.hands_are)[i]) : std::nullopt;
		m_says        = m_says || is;
		m_there[i]    = is ? *is != HandIs::Missing : m_there[i];
		const bool placed = hand.pose.valid;
		if (placed) {
			m_last[i]    = hand.pose;
			m_last_ms[i] = now_ms;
			hand.unseen  = is == HandIs::Guessed;
		} else if (m_says) { // (also one that is off, for as long as it still counts as there)
			hand.pose   = m_last[i];
			hand.unseen = true;
		}
		if ((placed && counts) || used || m_there[i]) {
			m_seen_ms[i] = std::max<uint64_t>(now_ms, 1);
		}
		hand.connected = m_seen_ms[i] != 0 && now_ms - std::min(m_seen_ms[i], now_ms) < UNSEEN_MS;
		if (!hand.connected) {
			hand = {};
			continue;
		}
		// Kept: for a moment in which the runtime tells only how it is held the direction must not jump.
		if (const auto aim = PoseOf(headset.aims[i]); aim.valid && hand.pose.valid && headset.hands[i]) {
			m_aim[i] = Vr::Compose(Vr::Inverse(hand.pose), aim);
		} else if (now_ms - m_described_ms < STATE_MS && !hand.unseen) { // (a last state of those before may have come after the new description)
			m_aim[i] = {};
		}
		hand.points = m_aim[i].valid;
		hand.pose   = Vr::HandPoseFor(rule, hand.pose, m_aim[i], up);
		if (hand.unseen && now_ms - m_last_ms[i] >= RESTS_MS) { // (its place stays in it, for a title that goes on with that)
			hand.pose.valid = false;
		}
	}
	return true;
}

} // namespace Libs::Link
