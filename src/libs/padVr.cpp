#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "graphics/presentation/vrInput.h"
#include "kernel/pthread.h"
#include "libs/controller.h"
#include "libs/errno.h"
#include "libs/headsetPad.h"
#include "libs/hmd2.h"
#include "libs/libs.h"
#include "libs/padData.h"
#include "libs/systemService.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <mutex>

// With --vr only: the PS VR2 Sense controller ports. The headset's controllers drive them. Without a headset, and while the link's
// headset does not have them, they are not connected, as on a PS5 (controller.cpp, SenseAbsent); with a headset that is not the link's each hand reads
// its half of the first player's keyboard or gamepad as long as they are not there.
namespace Libs::Controller {

LIB_NAME("Pad", "Pad");

constexpr int PAD_PORT_TYPE_VR_CONTROLLER_LEFT = 3;

// The buttons of each Sense controller. The left Create button is reserved for the system.
constexpr uint32_t HAND_BUTTONS[2] = {
    PAD_BUTTON_L1 | PAD_BUTTON_L2 | PAD_BUTTON_L3 | PAD_BUTTON_TRIANGLE | PAD_BUTTON_SQUARE,
    PAD_BUTTON_R1 | PAD_BUTTON_R2 | PAD_BUTTON_R3 | PAD_BUTTON_CIRCLE | PAD_BUTTON_CROSS |
        PAD_BUTTON_OPTIONS};

struct PadVrControllerData {
	uint32_t buttons;
	uint8_t  stick_x;
	uint8_t  stick_y;
	uint8_t  stick_padding[2];
	uint8_t  analog_l2;
	uint8_t  analog_r2;
	uint8_t  analog_padding[2];
	uint32_t finger_touch;
	uint8_t  analog_finger_touch[4];
	float    acceleration[3];
	float    angular_velocity[3];
	float    orientation[4];
	uint8_t  reserve1[4];
	bool     connected;
	uint8_t  connected_count;
	uint64_t timestamp;
	uint8_t  reserve2[24];
};

static_assert(sizeof(PadVrControllerData) == 104);
static_assert(offsetof(PadVrControllerData, finger_touch) == 12);
static_assert(offsetof(PadVrControllerData, acceleration) == 20);
static_assert(offsetof(PadVrControllerData, orientation) == 44);
static_assert(offsetof(PadVrControllerData, connected) == 64);
static_assert(offsetof(PadVrControllerData, timestamp) == 72);

// Both controllers in one: PPSA01556 decodes it so (the fields, their order and the size it copies; `reserve1`, `reserve2` it does not read,
// `timestamp` is where the one of a single controller is, and accelerations before angular velocities as there).
struct PadVrControllerCombinedState {
	uint32_t buttons;
	uint8_t  left_stick[2]; // x, y
	uint8_t  left_stick_padding[2];
	uint8_t  right_stick[2];
	uint8_t  right_stick_padding[2];
	uint8_t  analog_l2;
	uint8_t  analog_r2;
	uint8_t  analog_padding[2];
	uint32_t finger_touch;
	uint8_t  analog_finger_touch[4];
	float    acceleration[2][3]; // left, right; as all that follows
	float    angular_velocity[2][3];
	float    orientation[2][4];
	uint8_t  reserve1[8];
	bool     connected[2];
	uint8_t  connected_count[2];
	uint8_t  reserve2[4];
	uint64_t timestamp;
};

static_assert(sizeof(PadVrControllerCombinedState) == 128);
static_assert(offsetof(PadVrControllerCombinedState, right_stick) == 8);
static_assert(offsetof(PadVrControllerCombinedState, analog_l2) == 12);
static_assert(offsetof(PadVrControllerCombinedState, analog_finger_touch) == 20);
static_assert(offsetof(PadVrControllerCombinedState, angular_velocity) == 48);
static_assert(offsetof(PadVrControllerCombinedState, orientation) == 72);
static_assert(offsetof(PadVrControllerCombinedState, connected) == 112);
static_assert(offsetof(PadVrControllerCombinedState, timestamp) == 120);

static_assert(sizeof(PadVrControllerDeviceInformation) == 32);

static std::atomic<bool> g_open[2];
// What a title was told last, and how often a controller came: by the count a title sees that it did.
static std::atomic<bool>    g_told_connected[2];
static std::atomic<uint8_t> g_arrivals[2];

// The effect a title set on each Sense controller's trigger, and what the trigger says of it. No headset's controllers here have the resistance itself;
// the state follows from the pull the title read last, so a title that fires by it can.
struct SenseTrigger {
	PadTriggerEffectCommand command {};
	bool                    connected = false;
	int                     pull      = 0;
	int32_t                 state     = 0;

	void Update() { state = connected ? TriggerEffectState(command, pull, state) : 0; }
};
static std::mutex   g_trigger_mutex;
static SenseTrigger g_triggers[2];

// KYTY_VR_TRIGGER_STATE=0: both triggers always say that they have no effect.
static bool TellsTriggerStates() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_TRIGGER_STATE");
		return e == nullptr || std::strcmp(e, "0") != 0;
	}();
	return on;
}

int PadVrPortHand(int type) {
	const bool vr =
	    type == PAD_PORT_TYPE_VR_CONTROLLER_LEFT || type == PAD_PORT_TYPE_VR_CONTROLLER_LEFT + 1;
	return vr && Config::VrEnabled() ? type - PAD_PORT_TYPE_VR_CONTROLLER_LEFT : -1;
}

int PadVrPort(int user_id, int hand, int index, bool open) {
	if (!PadInitialized()) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	const int handle = PAD_HANDLE_VR_LEFT + hand;
	if (user_id != Config::GetUserId() || index != 0) {
		return open ? PAD_ERROR_INVALID_ARG : PAD_ERROR_NO_HANDLE;
	}
	if (!open) {
		return g_open[hand].load() ? handle : PAD_ERROR_NO_HANDLE;
	}
	if (g_open[hand].exchange(true)) {
		return PAD_ERROR_ALREADY_OPENED;
	}
	PadPartsChanged(); // (the headset's controllers are no ordinary pad any more)
	return handle;
}

bool PadVrPortsOpen() {
	return g_open[0].load() || g_open[1].load();
}

int PadVrCheckHandle(int handle) {
	const int hand = PadVrHand(handle);
	return hand >= 0 && g_open[hand].load() ? OK : PAD_ERROR_INVALID_HANDLE;
}

int PadVrClose(int handle) {
	const int hand = PadVrHand(handle);
	if (hand < 0 || !g_open[hand].exchange(false)) {
		return PAD_ERROR_INVALID_HANDLE;
	}
	std::lock_guard lock(g_trigger_mutex);
	g_triggers[hand] = {};
	return OK;
}

// KYTY_VR_RESET_HOLD=0: the title is never asked.
static bool AsksForReset() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_RESET_HOLD");
		return e == nullptr || std::strcmp(e, "0") != 0;
	}();
	return on;
}

void PadVrWatchOptions(OptionsOf which, bool down) {
	// Taken from PPSA01556, which opens its pause menu when Options is let go within 60 frames of a sixtieth: a console's own time is not known.
	constexpr uint64_t HOLD_US = 1000000;
	// So long after a reading nobody knows whether the button was let go meanwhile (a title that loads does not read).
	constexpr uint64_t GAP_US = 250000;
	struct Source {
		bool     down  = false;
		uint64_t since = 0, read = 0;
	};
	static std::mutex mutex;
	static Source     sources[2];
	// A headset that was asked and could not do it, because it was just taken off for one, says nothing: then the title is asked without it.
	constexpr uint64_t ANSWERS_US = 500000;
	static uint64_t    waits_since = 0; // 0: for no answer
	static uint32_t    before      = 0; // Vr::Recentred then
	static bool       asked = false; // for this hold: a pad that stands for the pair, or a second button, is no other one

	down = down && AsksForReset() && Hmd2::InVrMode();
	std::lock_guard lock(mutex);
	const uint64_t  now = LibKernel::KernelGetProcessTime(); // (not before the lock: another thread's reading would be later than this one)
	if (waits_since != 0 && (now - waits_since >= ANSWERS_US || Vr::Recentred() != before)) {
		waits_since = 0;
		if (Vr::Recentred() == before && Hmd2::InVrMode()) {
			Log::WriteToConsoleAndLog("VR: the headset has not recentred: the title is asked to reset the view\n");
			SystemService::NotifyEvent(SystemService::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
		}
	}
	for (auto& source: sources) {
		if (source.down && now - source.read > GAP_US) {
			source = {};
		}
	}
	auto& source = sources[static_cast<size_t>(which)];
	if (!down) {
		source = {};
	}
	if (!sources[0].down && !sources[1].down) {
		asked = false;
	}
	if (!down) {
		return;
	}
	if (!source.down) {
		source = {.down = true, .since = now};
	}
	source.read = now;
	if (!asked && now - source.since >= HOLD_US) {
		asked = true;
		// The headset's center goes along when it can, and the title is asked once it is there (libVrTracker2.cpp). Else the title alone resets the view.
		before          = Vr::Recentred();
		const bool both = Vr::RecentresTogether() && Vr::AskToRecentre();
		waits_since     = both ? now : 0;
		Log::WriteToConsoleAndLog(both ? "VR: Options was held: the headset is asked to recentre, and then the title\n" : "VR: Options was held: the title is asked to reset the view\n");
		if (!both) {
			SystemService::NotifyEvent(SystemService::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION);
		}
	}
}

static uint8_t ToByte(float value) {
	return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

// What the sensors in the controller feel, in its own axes: PPSA01556 takes the turning so. That gravity is in the acceleration, and that it is in g, is
// taken from the DualSense; so is that the sensors' axes are those of the pose. Of one whose speed nobody knows: that it is at rest.
static void MotionSensors(const Vr::VrControllerInput& hand, PadVrControllerData& data) {
	constexpr float G        = 9.80665f;
	const auto&     felt     = hand.motion;
	const float     up[3]    = {felt.acceleration[0] / G, felt.acceleration[1] / G + 1.0f, felt.acceleration[2] / G};
	const auto [x, y, z, w]  = hand.pose.orientation;
	const Vr::VrPose back    = {true, {-x, -y, -z, w}, {0.0f, 0.0f, 0.0f}};
	const auto       pull    = Vr::Turned(back, up);
	const auto       turning = Vr::Turned(back, felt.turning);
	std::copy(pull.begin(), pull.end(), data.acceleration);
	std::copy(turning.begin(), turning.end(), data.angular_velocity);
}

int KYTY_SYSV_ABI PadVrControllerReadState(int handle, PadVrControllerData* data) {
	PRINT_NAME();

	const int hand = PadVrHand(handle);
	if (hand < 0) {
		return PAD_ERROR_INVALID_HANDLE;
	}
	if (data == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}
	PadData pad {};
	if (const auto error = PadReadState(handle, &pad); error != OK) {
		return error;
	}

	*data         = {};
	auto& trigger = hand == 0 ? data->analog_l2 : data->analog_r2;
	data->buttons = pad.buttons & HAND_BUTTONS[hand];
	data->stick_x = hand == 0 ? pad.left_stick_x : pad.right_stick_x;
	data->stick_y = hand == 0 ? pad.left_stick_y : pad.right_stick_y;
	trigger       = hand == 0 ? pad.analog_buttons_l2 : pad.analog_buttons_r2;
	std::memcpy(data->acceleration, &pad.acceleration_x, sizeof(data->acceleration));
	std::memcpy(data->angular_velocity, &pad.angular_velocity_x, sizeof(data->angular_velocity));
	std::memcpy(data->orientation, &pad.orientation_x, sizeof(data->orientation));
	data->connected       = pad.connected;
	data->timestamp       = pad.timestamp;

	const auto hands = Vr::HeadsetNow() != Vr::HeadsetState::Absent ? HeadsetControllers() : HeadsetHands {};
	if (const auto& xr = hands.hand[hand]; xr.connected) {
		// The right one has Options, whichever side of a headset has Menu. View is Options, too: on a pad it is Create, which is the system's here, and
		// it would be no button at all. (HeadsetControllers has both on the left, and gives neither when they open Kyty's menu together.)
		const auto& left    = hands.hand[0];
		const bool  options = hand == 1 && (left.menu || (left.buttons & Vr::VR_BUTTON_VIEW) != 0);
		// Each mapping names both hands; HAND_BUTTONS keeps this hand's half.
		const uint32_t buttons = (xr.trigger > 0.5f ? PAD_BUTTON_L2 | PAD_BUTTON_R2 : 0u) |
		                         (xr.shoulder ? PAD_BUTTON_L1 | PAD_BUTTON_R1 : 0u) |
		                         (xr.stick_click ? PAD_BUTTON_L3 | PAD_BUTTON_R3 : 0u) |
		                         (xr.primary ? PAD_BUTTON_SQUARE | PAD_BUTTON_CROSS : 0u) |
		                         (xr.secondary ? PAD_BUTTON_TRIANGLE | PAD_BUTTON_CIRCLE : 0u) |
		                         (options ? PAD_BUTTON_OPTIONS : 0u);
		data->buttons          = buttons & HAND_BUTTONS[hand];
		const auto stick       = SenseStick(xr.stick_x, xr.stick_y);
		data->stick_x          = ToByte(stick[0] * 0.5f + 0.5f);
		data->stick_y          = ToByte(0.5f - stick[1] * 0.5f);
		trigger                = ToByte(xr.trigger);
		if (xr.pose.valid || xr.unseen) { // (else it would be the one of player 1's pad)
			std::memcpy(data->orientation, xr.pose.orientation, sizeof(data->orientation));
			if (Vr::TellsMotion()) {
				MotionSensors(xr, *data);
			}
		}
		// The same four bytes in both: L1, R1, L2, R2. PPSA01556 takes them so of the pair; that one controller alone has its two at their places there is
		// assumed.
		const auto& fingers                 = hands.fingers[hand];
		data->finger_touch                  = fingers.touch;
		data->analog_finger_touch[hand]     = fingers.grip;
		data->analog_finger_touch[2 + hand] = fingers.trigger;
		Vr::TitleGotPresses("Sense controllers", data->buttons);
		data->connected = true;
		data->timestamp = LibKernel::KernelGetProcessTime();
	}
	if (hand == 1) {
		PadVrWatchOptions(OptionsOf::Sense, (data->buttons & PAD_BUTTON_OPTIONS) != 0);
	}
	if (!g_told_connected[hand].exchange(data->connected) && data->connected) {
		g_arrivals[hand]++;
	}
	data->connected_count = g_arrivals[hand];
	std::lock_guard lock(g_trigger_mutex);
	auto&           told = g_triggers[hand];
	told.connected       = data->connected;
	told.pull            = trigger;
	told.Update();
	return OK;
}

int KYTY_SYSV_ABI PadVrControllerGetDeviceInformation(int                               handle,
                                                      PadVrControllerDeviceInformation* info) {
	PRINT_NAME();

	if (!PadInitialized()) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (info == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}
	PadVrControllerData data {};
	if (const auto error = PadVrControllerReadState(handle, &data); error != OK) {
		return error;
	}
	*info                 = {};
	info->connected_count = data.connected_count;
	if (data.connected) {
		info->hand_type       = PadVrHand(handle) + 1;
		info->stick_dead_zone = StickDeadZone();
		info->connected       = true;
	}
	return OK;
}

int KYTY_SYSV_ABI PadVrControllerSetVibrationMode(int handle, int mode) {
	PRINT_NAME();

	if (!PadInitialized()) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	// Modes 1 (advanced) to 5 (advanced and compatible2).
	if (mode < 1 || mode > 5) {
		return PAD_ERROR_INVALID_ARG;
	}
	return PadVrCheckHandle(handle);
}

// True when both handles are open and name the left and the right Sense controller, in order.
static bool PadVrHandlePair(int left_handle, int right_handle) {
	return left_handle == PAD_HANDLE_VR_LEFT && right_handle == PAD_HANDLE_VR_LEFT + 1 &&
	       g_open[0].load() && g_open[1].load();
}

int KYTY_SYSV_ABI PadVrControllerReadCombinedState(int left_handle, int right_handle, PadVrControllerCombinedState* state) {
	PRINT_NAME();

	if (!PadInitialized()) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (state == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}
	if (!PadVrHandlePair(left_handle, right_handle)) {
		return PAD_ERROR_INVALID_HANDLE;
	}
	PadVrControllerData hands[2] {};
	for (int hand = 0; hand < 2; hand++) {
		if (const auto error = PadVrControllerReadState(PAD_HANDLE_VR_LEFT + hand, &hands[hand]); error != OK) {
			return error;
		}
	}
	const auto& [left, right] = hands;
	*state                    = {};
	state->buttons            = left.buttons | right.buttons;
	state->left_stick[0]      = left.stick_x;
	state->left_stick[1]      = left.stick_y;
	state->right_stick[0]     = right.stick_x;
	state->right_stick[1]     = right.stick_y;
	state->analog_l2          = left.analog_l2;
	state->analog_r2          = right.analog_r2;
	state->finger_touch       = left.finger_touch | right.finger_touch;
	state->timestamp          = std::max(left.timestamp, right.timestamp);
	for (int hand = 0; hand < 2; hand++) {
		const auto& from = hands[hand];
		std::memcpy(state->acceleration[hand], from.acceleration, sizeof(from.acceleration));
		std::memcpy(state->angular_velocity[hand], from.angular_velocity, sizeof(from.angular_velocity));
		std::memcpy(state->orientation[hand], from.orientation, sizeof(from.orientation));
		state->analog_finger_touch[hand]     = from.analog_finger_touch[hand];
		state->analog_finger_touch[2 + hand] = from.analog_finger_touch[2 + hand];
		state->connected[hand]       = from.connected;
		state->connected_count[hand] = from.connected_count;
	}
	return OK;
}

// One strength for the controller of the handle: PPSA01556 calls it for the left one and then for the right one. Where player 1's pad
// stands in for the pair, its left motor is the left hand and its right motor the right hand.
int KYTY_SYSV_ABI PadVrControllerSetVibration(int handle, uint8_t strength) {
	PRINT_NAME();

	if (!PadInitialized()) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (const auto error = PadVrCheckHandle(handle); error != OK) {
		return error;
	}
	static std::atomic<uint8_t> strengths[2];
	const int                   hand = PadVrHand(handle);
	strengths[hand]                  = strength;
	const PadVibrationParam param {strengths[0], strengths[1]};
	const PadVibrationParam own {strength, strength};
	return PadSetVibration(handle, Vr::HeadsetVibrates() && Vr::ReadController(hand).connected ? &own : &param);
}

int KYTY_SYSV_ABI PadVrControllerSetTriggerEffects(int left_handle, int right_handle,
                                                   const PadTriggerEffectParam* param) {
	PRINT_NAME();
	LOGF("\t left_handle  = %d\n"
	     "\t right_handle = %d\n",
	     left_handle, right_handle);

	if (!PadVrHandlePair(left_handle, right_handle)) {
		return PAD_ERROR_INVALID_HANDLE;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}
	if (!TellsTriggerStates()) {
		return OK;
	}
	// Both or nothing, as with a pad's.
	const auto named = [param](int hand) { return (param->trigger_mask & (1u << hand)) != 0; };
	if ((param->trigger_mask & ~0x03u) != 0 || (named(0) && !TriggerEffectValid(param->command[0])) ||
	    (named(1) && !TriggerEffectValid(param->command[1]))) {
		static std::atomic_bool refused {false};
		if (!refused.exchange(true)) {
			const auto& [l, r] = param->command;
			Log::WriteToConsoleAndLog(fmt::format("VR: a trigger effect of the title was refused: for {:#x}, left {}: {} {} {}, right {}: {} {} {}\n", param->trigger_mask, l.mode,
			                                      l.data[0], l.data[1], l.data[2], r.mode, r.data[0], r.data[1], r.data[2]));
		}
		return PAD_ERROR_INVALID_ARG;
	}
	std::lock_guard lock(g_trigger_mutex);
	for (int hand = 0; hand < 2; hand++) {
		if (named(hand)) {
			g_triggers[hand].command = param->command[hand];
			g_triggers[hand].Update();
		}
	}
	// The first of each kind that does something.
	static uint32_t logged = 0;
	for (int hand = 0; hand < 2; hand++) {
		const auto& c = param->command[hand];
		if (named(hand) && (logged & (1u << c.mode)) == 0 && TriggerEffectState(c, 255, 0) != 0) {
			logged |= 1u << c.mode;
			Log::WriteToConsoleAndLog(
			    fmt::format("VR: the title set a trigger effect on the {} Sense controller: kind {}, {} {} {}\n", hand == 0 ? "left" : "right", c.mode, c.data[0], c.data[1], c.data[2]));
		}
	}
	return OK;
}

int KYTY_SYSV_ABI PadVrControllerGetTriggerEffectStates(int left_handle, int right_handle,
                                                        PadTriggerEffectStateInformation* info) {
	PRINT_NAME();

	if (!PadInitialized()) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (info == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}
	if (!PadVrHandlePair(left_handle, right_handle)) {
		return PAD_ERROR_INVALID_HANDLE;
	}
	*info = {};
	std::lock_guard lock(g_trigger_mutex);
	for (int hand = 0; hand < 2; hand++) {
		info->state[hand] = g_triggers[hand].state; // (off without an effect)
	}
	return OK;
}

} // namespace Libs::Controller
