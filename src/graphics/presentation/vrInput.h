#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_VRINPUT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_VRINPUT_H_

#include "libs/hmd2.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace Libs::Hmd2 {
struct SpreadTables; // libs/hmd2Picture.h
} // namespace Libs::Hmd2

namespace Libs::Vr {

// A pose in the tracking space: metres, right-handed, +y up, -z forward (the OpenXR convention).
struct VrPose {
	bool  valid          = false;
	float orientation[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // x, y, z, w
	float position[3]    = {0.0f, 0.0f, 0.0f};
};

// The pose b, given relative to the pose a, in the space that a is given in.
[[nodiscard]] inline VrPose Compose(const VrPose& a, const VrPose& b) {
	const auto [x, y, z, w]     = a.orientation;
	const auto [bx, by, bz, bw] = b.orientation;
	const auto [px, py, pz]     = b.position;
	// b's position rotated by a is p + w * t + a x t, with t = 2 * a x p.
	const float tx = 2.0f * (y * pz - z * py);
	const float ty = 2.0f * (z * px - x * pz);
	const float tz = 2.0f * (x * py - y * px);
	return {a.valid && b.valid,
	        {w * bx + x * bw + y * bz - z * by, w * by - x * bz + y * bw + z * bx,
	         w * bz + x * by - y * bx + z * bw, w * bw - x * bx - y * by - z * bz},
	        {a.position[0] + px + w * tx + y * tz - z * ty,
	         a.position[1] + py + w * ty + z * tx - x * tz,
	         a.position[2] + pz + w * tz + x * ty - y * tx}};
}

// Where the space that `a` is given in lies, seen from a.
[[nodiscard]] inline VrPose Inverse(const VrPose& a) {
	const auto [x, y, z, w] = a.orientation;
	return Compose({a.valid, {-x, -y, -z, w}}, {true, {0.0f, 0.0f, 0.0f, 1.0f}, {-a.position[0], -a.position[1], -a.position[2]}});
}

// How a tracked thing moves, in the axes of the space its pose is given in: metres a second, metres a second squared without gravity, and radians a second
// about each axis (vrMotion.h). Not valid: nobody knows, and all are 0.
struct VrMotion {
	bool  valid           = false;
	float velocity[3]     = {0.0f, 0.0f, 0.0f};
	float acceleration[3] = {0.0f, 0.0f, 0.0f};
	float turning[3]      = {0.0f, 0.0f, 0.0f};
};

// A direction that is given in the pose's own axes, in those of the space around it.
[[nodiscard]] inline std::array<float, 3> Turned(const VrPose& pose, const float (&direction)[3]) {
	const auto [x, y, z] = Compose({true, {pose.orientation[0], pose.orientation[1], pose.orientation[2], pose.orientation[3]}, {0.0f, 0.0f, 0.0f}},
	                               {true, {0.0f, 0.0f, 0.0f, 1.0f}, {direction[0], direction[1], direction[2]}}).position;
	return {x, y, z};
}

// KYTY_VR_MOTION=0: titles get no speeds of the headset and its controllers, but zeros that are called valid.
[[nodiscard]] inline bool TellsMotion() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_MOTION");
		return e == nullptr || std::strcmp(e, "0") != 0;
	}();
	return on;
}

// The same place, upright: turned the way the pose looks, level with the floor.
[[nodiscard]] inline VrPose Upright(const VrPose& pose) {
	const auto [x, y, z, w] = pose.orientation;
	const float half        = std::atan2(2.0f * (x * z + w * y), 1.0f - 2.0f * (x * x + y * y)) / 2.0f;
	return {pose.valid, {0.0f, std::sin(half), 0.0f, std::cos(half)}, {pose.position[0], pose.position[1], pose.position[2]}};
}

// Where the eyes look, as a direction in head space: x right, y up, -z straight ahead.
struct VrGaze {
	bool  valid        = false;
	float direction[3] = {0.0f, 0.0f, -1.0f};
};

// The direction an orientation (x, y, z, w) looks in.
[[nodiscard]] inline VrGaze GazeOf(const VrPose& pose) {
	const auto [x, y, z, w] = pose.orientation;
	return {pose.valid, {-2.0f * (x * z + w * y), -2.0f * (y * z - w * x), 2.0f * (x * x + y * y) - 1.0f}};
}

// The headset's optics as a title learns them: the tangents of one eye's field of view ("out" is the temporal side, the
// other eye mirrors it) and half the distance between the eyes. Without a headset, those of hmd2.h.
struct VrOptics {
	float out          = Hmd2::FOV_TAN_OUT;
	float in           = Hmd2::FOV_TAN_IN;
	float top          = Hmd2::FOV_TAN_TOP;
	float bottom       = Hmd2::FOV_TAN_BOTTOM;
	float eye_offset_m = Hmd2::EYE_OFFSET_M;
};

// A title gets one field of view for both eyes, a headset has one for each: the larger of the two on every side, so
// that neither eye sees past its picture. `left` and `right` hold the tangents to the left, right, top and bottom, all
// positive. False, and `out` as it was, for values no headset has.
[[nodiscard]] inline bool CombineEyes(const float (&left)[4], const float (&right)[4], float eye_distance_m, VrOptics& out) {
	const VrOptics o {std::max(left[0], right[1]), std::max(left[1], right[0]), std::max(left[2], right[2]),
	                  std::max(left[3], right[3]), eye_distance_m / 2.0f};
	const auto     tangent = [](float t) { return t > 0.3f && t < 3.0f; };
	if (!tangent(o.out) || !tangent(o.in) || !tangent(o.top) || !tangent(o.bottom) || !(eye_distance_m > 0.05f && eye_distance_m < 0.08f)) {
		return false;
	}
	out = o;
	return true;
}

// The headset is one, wherever it comes from (headsetSource.h). These are for all that asks a headset something: titles' libraries, controllers, the menu.

// What a title is told of the headset. Absent: there is none, or the player switched it off.
enum class HeadsetState { Absent, NotWorn, Worn };
[[nodiscard]] HeadsetState HeadsetNow();
// A headset is there, whatever the switch below says, and what it is called; empty: none is.
[[nodiscard]] bool        HeadsetThere();
[[nodiscard]] std::string HeadsetName();
// Goes up when one comes or goes, for the menu.
inline std::atomic<uint64_t> g_headset_revision {0};
// One may come while this title runs: some source of them is open. Without one a title is not told of VR at all (emulator.cpp). Does not change.
[[nodiscard]] bool HeadsetMayCome();
// The player's switch (the menu's "VR headset" row): off, the title sees no headset, as when it is unplugged.
void               SwitchHeadset(bool on);
// The title has left the headset, which shows nothing until the next picture.
void               HeadsetShowsNothing();
// It has shown a picture in it since then.
[[nodiscard]] bool TitleShowsInHeadset();
[[nodiscard]] bool HeadsetSwitchedOn();
// Set by LoadExec for the title's next program while the switch is off: it starts with the headset unplugged.
inline constexpr const char* UnpluggedVariable = "KYTY_VR_UNPLUGGED";
// Whether Kyty's menu and a title's dialogs can be seen and answered in the headset (KYTY_VR_OVERLAY=0: on the TV only).
[[nodiscard]] bool HeadsetHasMenu();

// What a title draws a picture for: where the head was said to be, and through which optics.
struct HeadReading {
	VrPose   pose;
	VrOptics optics;
	uint64_t state = 0; // the number that a headset on another machine gave it; 0 without
	VrMotion motion;
};

// The tangents a picture was drawn with, as the title says (VrOptics without the eyes' distance).
struct FieldOfView {
	float out = 0.0f, in = 0.0f, top = 0.0f, bottom = 0.0f;
};

// What a picture is shown for: the reading it was drawn for, or, when that is not known, the last of all; and in either case the
// field of view that was drawn, when the title says one.
[[nodiscard]] inline HeadReading ShownFor(const std::optional<HeadReading>& reading, const HeadReading& last, const std::optional<FieldOfView>& drawn) {
	HeadReading out = reading.value_or(last);
	if (drawn) {
		out.optics = {drawn->out, drawn->in, drawn->top, drawn->bottom, out.optics.eye_offset_m};
	}
	return out;
}

// The head readings of the pictures under way, by the flip argument the title asks and flips with. Bounded: the oldest
// is overwritten; a title has at most 16 flips pending. A title that asks again for the same picture draws it for the
// last answer.
class HeadReadings {
public:
	// `now`: microseconds. A reading that is not for a time `to_come` does not take the place of one that was, while that is this picture's: one
	// kept for longer than any picture takes was for an earlier picture with the same argument.
	void Keep(int64_t flip_arg, const HeadReading& reading, uint64_t now = 0, bool to_come = true) {
		constexpr uint64_t PICTURE_US = 100000;
		std::scoped_lock   lock {m_mutex};
		Entry*             to = &m_entries[0];
		for (auto& e: m_entries) {
			if (e.order != 0 && e.flip_arg == flip_arg) {
				to = &e;
				break;
			}
			if (e.order < to->order) {
				to = &e;
			}
		}
		if (!to_come && to->order != 0 && to->flip_arg == flip_arg && now - to->kept < PICTURE_US) {
			return;
		}
		*to = {++m_order, flip_arg, now, reading};
	}
	[[nodiscard]] std::optional<HeadReading> Find(int64_t flip_arg) const {
		std::scoped_lock lock {m_mutex};
		for (const auto& e: m_entries) {
			if (e.order != 0 && e.flip_arg == flip_arg) {
				return e.reading;
			}
		}
		return std::nullopt;
	}

private:
	struct Entry {
		uint64_t    order    = 0; // 0: free
		int64_t     flip_arg = 0;
		uint64_t    kept     = 0;
		HeadReading reading;
	};
	mutable std::mutex    m_mutex;
	std::array<Entry, 32> m_entries;
	uint64_t              m_order = 0;
};

// What is pressed on a headset controller, by meaning (Link::HandButton has the same values).
enum VrButton : uint32_t {
	VR_BUTTON_A = 1u << 0u, VR_BUTTON_B = 1u << 1u, VR_BUTTON_X = 1u << 2u, VR_BUTTON_Y = 1u << 3u,
	VR_BUTTON_UP = 1u << 4u, VR_BUTTON_DOWN = 1u << 5u, VR_BUTTON_LEFT = 1u << 6u, VR_BUTTON_RIGHT = 1u << 7u,
	VR_BUTTON_BUMPER = 1u << 8u, VR_BUTTON_MENU = 1u << 9u, VR_BUTTON_VIEW = 1u << 10u, VR_BUTTON_STICK = 1u << 11u
};

// The parts of a headset controller that can feel a finger which only rests on them (KytyLink's HandPart has the same values).
enum VrPart : uint32_t {
	VR_PART_TRIGGER = 1u << 0u, VR_PART_GRIP = 1u << 1u, VR_PART_BUMPER = 1u << 2u, VR_PART_STICK = 1u << 3u,
	VR_PART_A = 1u << 4u, VR_PART_B = 1u << 5u, VR_PART_X = 1u << 6u, VR_PART_Y = 1u << 7u,
	VR_PART_UP = 1u << 8u, VR_PART_DOWN = 1u << 9u, VR_PART_LEFT = 1u << 10u, VR_PART_RIGHT = 1u << 11u,
	VR_PART_MENU = 1u << 12u, VR_PART_VIEW = 1u << 13u, VR_PART_THUMB_REST = 1u << 14u, VR_PART_TRACKPAD = 1u << 15u
};

// One headset controller. Sticks are -1..1 with +y up, the trigger and squeeze 0..1.
struct VrControllerInput {
	bool   connected = false;
	VrPose pose;
	bool   unseen      = false; // no camera sees it: the pose is the headset's guess, or where it was last, and that is not valid any more after a while
	VrMotion motion;
	float  trigger     = 0.0f;
	float  squeeze     = 0.0f;
	float  stick_x     = 0.0f;
	float  stick_y     = 0.0f;
	bool   primary     = false; // X on the left controller, A on the right one.
	bool   secondary   = false; // Y on the left controller, B on the right one.
	bool   stick_click = false;
	bool   menu        = false;
	uint32_t buttons   = 0; // VrButton: all of them, for a title that gets a pad (headsetGamepad.h)
	uint32_t has       = 0; // VrButton: those it has at all, as far as that is known. A grip that stands in for the bumper presses that one without having it
	bool     stages    = false; // the grip can be pressed on beyond its pull,
	float    second    = 0.0f;  // and is, 0..1
	uint32_t feels     = 0;     // VrPart: those that feel a finger; without it only presses and pulls are known
	uint32_t felt      = 0;     // VrPart: those that have one on them now. It is never a press
	uint8_t  near_trigger = 0;  // how near one is, 255: on it; 0 also: not known
	uint8_t  near_grip    = 0;
	bool     points    = false; // the headset tells where it points, and not only how it is held
	bool     shoulder  = false; // L1 or R1 of a title with Sense controllers (HeadsetControllers)
	uint64_t at_ms     = 0; // the headset's time of this state (HeadsetClock), the same for both
};

// Latest head pose; not valid, at the origin, while no headset session tracks the head.
[[nodiscard]] HeadReading ReadHead();

// GPU thread, before the headset picture is queued: the reading and the field of view it was drawn for (ShownFor), and for
// eyes that are queued as the title squeezed them the tables to spread them out with.
void PictureHead(const std::optional<HeadReading>& head, const std::optional<FieldOfView>& drawn, std::shared_ptr<const Hmd2::SpreadTables> tables);
// Whether the headset's end spreads a title's foveated eyes out itself and wants them as they were drawn.
[[nodiscard]] bool HeadsetSpreadsOut();

// The tracking origin in the stage space, whose floor is at y = 0; not valid without a stage.
[[nodiscard]] VrPose OriginInStage();

// Counts how often the player asked to look straight ahead from where the head is now. The app has moved the origin by then.
[[nodiscard]] uint32_t Recentred();
// Asks the headset for that, for a player who has asked the title. True: it is worn and does it, and Recentred goes up. False: it cannot.
bool AskToRecentre();
// KYTY_VR_RECENTRE=0: the headset's software and the title each recentre for themselves.
[[nodiscard]] inline bool RecentresTogether() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_RECENTRE");
		return e == nullptr || std::strcmp(e, "0") != 0;
	}();
	return on;
}

// Where the eyes look now; not valid without an eye tracker or while it does not see the eyes. KYTY_VR_TEST_GAZE=<x>,<y>
// (tangents to the right and up) or =sweep (a circle in 12 s) stands in for one (test).
[[nodiscard]] VrGaze ReadGaze();

// The optics of the headset, or the defaults until one is measured.
[[nodiscard]] VrOptics ReadOptics();

// Latest state of the left (0) or right (1) controller. While it is not connected the caller keeps
// using the keyboard or gamepad.
[[nodiscard]] VrControllerInput ReadController(int hand);

// A title has read these presses of the headset's controllers, as which kind of controller. The first of each time that a headset is there is logged: with it
// a player's log tells controllers that do not reach the title from a title that does nothing with them.
void TitleGotPresses(const char* as, uint32_t buttons);

// Whether the headset's controllers can be made to shake. Else the machine's pad keeps it.
[[nodiscard]] bool HeadsetVibrates();
// Shakes the headset's controllers (0 to 1, left and right). Motors: as a title set them, until it sets them again. Sound: what
// a title plays on a pad's actuators, for the next moment only.
void VibrateHand(int hand, float strength); // 0 left, 1 right
struct HandTouch {
	float strength = 0.0f, hz = 0.0f;
};
void VibrateSound(const HandTouch& left, const HandTouch& right); // a title's haptic sound, piece by piece (libs/hapticShape.h)

} // namespace Libs::Vr

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_VRINPUT_H_
