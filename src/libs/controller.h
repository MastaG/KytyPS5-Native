#ifndef EMULATOR_INCLUDE_EMULATOR_CONTROLLER_H_
#define EMULATOR_INCLUDE_EMULATOR_CONTROLLER_H_

#include "common/abi.h"
#include "common/common.h"

#include <string>

namespace Libs::Controller {

void Initialize();
void Shutdown();
void EmergencyShutdown();

struct Lifecycle {
	static constexpr const char* name               = "Controller";
	static constexpr auto        initialize         = Libs::Controller::Initialize;
	static constexpr auto        shutdown           = Libs::Controller::Shutdown;
	static constexpr auto        emergency_shutdown = Libs::Controller::EmergencyShutdown;
};

constexpr int HOST_INPUT_CONTROLLER_ID = -1000;

constexpr int PAD_ERROR_INVALID_ARG          = -2137915391; /* 0x80920001 */
constexpr int PAD_ERROR_INVALID_HANDLE       = -2137915389; /* 0x80920003 */
constexpr int PAD_ERROR_ALREADY_OPENED       = -2137915388; /* 0x80920004 */
constexpr int PAD_ERROR_NOT_INITIALIZED      = -2137915387; /* 0x80920005 */
constexpr int PAD_ERROR_DEVICE_NOT_CONNECTED = -2137915385; /* 0x80920007 */
constexpr int PAD_ERROR_NO_HANDLE            = -2137915384; /* 0x80920008 */

constexpr uint32_t PAD_BUTTON_L3        = 0x00000002;
constexpr uint32_t PAD_BUTTON_R3        = 0x00000004;
constexpr uint32_t PAD_BUTTON_OPTIONS   = 0x00000008;
constexpr uint32_t PAD_BUTTON_UP        = 0x00000010;
constexpr uint32_t PAD_BUTTON_RIGHT     = 0x00000020;
constexpr uint32_t PAD_BUTTON_DOWN      = 0x00000040;
constexpr uint32_t PAD_BUTTON_LEFT      = 0x00000080;
constexpr uint32_t PAD_BUTTON_L2        = 0x00000100;
constexpr uint32_t PAD_BUTTON_R2        = 0x00000200;
constexpr uint32_t PAD_BUTTON_L1        = 0x00000400;
constexpr uint32_t PAD_BUTTON_R1        = 0x00000800;
constexpr uint32_t PAD_BUTTON_TRIANGLE  = 0x00001000;
constexpr uint32_t PAD_BUTTON_CIRCLE    = 0x00002000;
constexpr uint32_t PAD_BUTTON_CROSS     = 0x00004000;
constexpr uint32_t PAD_BUTTON_SQUARE    = 0x00008000;
constexpr uint32_t PAD_BUTTON_TOUCH_PAD = 0x00100000;
// Not a button: the system has taken the controller for its own UI. A title that tests it (PPSA21564 does: the sign of
// the newest sample's buttons word) drops sticks and triggers and treats the pad as taken away. See SetPadIntercepted.
constexpr uint32_t PAD_BUTTON_INTERCEPTED = 0x80000000;

enum class Axis {
	LeftX        = 0,
	LeftY        = 1,
	RightX       = 2,
	RightY       = 3,
	TriggerLeft  = 4,
	TriggerRight = 5,

	AxisMax
};

enum class Sensor { Accel, Gyro };

struct PadControllerInformation;
struct PadData;
struct PadVibrationParam;
struct PadLightBarParam;
struct PadTriggerEffectCommand;
struct PadTriggerEffectParam;
struct PadTriggerEffectStateInformation {
	int32_t state[2];
};

// A host trigger's travel (0..32767) as the pad's own byte: the top 8 of its 15 bits, so a value a pad reported as a
// byte comes back as that byte, and a pad whose full pull stops one short of 32767 still reaches 255.
inline int controller_get_trigger(int value) {
	return value <= 0 ? 0 : value >= 32767 ? 255 : value >> 7;
}

inline int controller_get_axis(int min, int max, int value) {
	int v = (255 * (value - min)) / (max - min);
	if (v < 0) {
		return 0;
	}
	if (v > 255) {
		return 255;
	}
	return v;
}

// The stick dead zone around the 0x80 center that controller information reports (KYTY_PAD_DEAD_ZONE).
uint8_t StickDeadZone();

void Connect(int id);
void Disconnect(int id);
// Moves the keyboard to the next player (shared with player 1, then 1-4) while the game runs.
void CycleKeyboardPlayer();
void SetButton(int id, uint32_t button, bool down);
void SetAxis(int id, Axis axis, int value);
// How long ago somebody pressed a button that went to the title: on a pad that a player has, the keyboard in place of one, or a headset's controllers. Not what Kyty's menu took. -1: nobody did.
int64_t SincePressMs();
void SetRightStick(int id, int x, int y);
// A host input controller touch also presses the touch pad button unless click is false.
void SetTouchPad(int id, int finger, bool down, float x, float y, bool click = true);
// A touch on touchpad `touchpad` (SDL numbering) of a pad with `touchpads` touchpads, as the game's touch pad sees
// it (KYTY_PAD_TRACKPADS).
void SetGamepadTouchPad(int id, int touchpads, int touchpad, int finger, bool down, float x, float y);
// Whether a pad with `touchpads` touchpads has its two trackpads split over the touch pad (both click it).
bool SplitTrackpads(int touchpads);
void SetSensor(int id, Sensor sensor, const float* data, uint64_t time_us);
void ToggleGyroEmulation(int id);
void ResetInputState();
// While on, every pad sample a title reads carries PAD_BUTTON_INTERCEPTED. Set by the Home menu when it opens and
// closes, unless KYTY_MENU_PAUSE=0 (BC250 gaps.md G93); off otherwise. One pad alone carries it by FarPad::Intercepted.
void SetPadIntercepted(bool on);
int  GetActiveControllerId();
// The active pad of the player a PS5 user id belongs to; player 1's for an id no player has (-1 when none).
int  GetActiveControllerIdForUser(int user_id);
// True when the player has a keyboard or gamepad assigned.
bool IsPlayerConnected(int player);
// Whether the player takes part: the game's users are these (libUserService). Player 1 always does. KYTY_PAD_PLAYERS=join
// (default): another one from the moment a pad joins (PadJoin, PadAssign) until it leaves, also while its pad is off, as
// on a PS5. KYTY_PAD_PLAYERS=all: while it has a pad, and every connected pad gets a player.
bool HasPlayerJoined(int player);
bool PadsJoin();

// The Home menu's Controllers page. A connected host gamepad and the player it feeds (-1: waiting for a free player).
struct PadEntry {
	enum class Way { Usb, Wireless, App, Headset }; // App: an app's of KytyLink. Headset: the controllers of one (libs/farPad.h)
	int  id;      // SDL joystick instance id
	int  player;  // 0-based, -1 when none
	bool pinned;  // put there from the menu; it keeps that player until it disconnects
	Way  way;
	int  battery; // percent, -1 when unknown
	char name[48];
};
// Pad `id` is in use, by a press that does not get to SetButton (the menu's). The first pad used is player 1.
void PadUsed(int id);
// The player pad `id` feeds, -1 for none or an unknown pad.
int PadPlayer(int id);
// The player a pad that joins now would become: one whose pad is off, else a new one; -1 when all have a pad.
int NextPlayer();
// What opens Kyty's menu on pad `id`, by what is written on it. Empty: it has not got that.
struct MenuButtons {
	std::string pair  = "Share + Options"; // together
	std::string alone = "PS button";
};
MenuButtons PadMenuButtons(int id);
// Whether pad `id` is one that Steam makes of a real pad, which may be there as well.
bool PadIsSteams(int id);
// Pad `id` becomes `player` (0-based), as was chosen on it itself (Share and Options together, or its PS button): as PadAssign, but not pinned.
bool PadJoin(int id, int player);
// The player (2 to 4) takes no part any more; its pad, if any, is left without a player.
void PlayerLeave(int player);
// Fills at most `max` entries in connection order; returns how many. With `out` null: the number of pads.
int PadList(PadEntry* out, int max);
// Puts pad `id` on `player` (0-based), swapping with the pad that has it; the pad stays there (pinned) until it
// disconnects. False when the pad is unknown or the player is the keyboard's own. The player joins; the one the pad
// leaves without a pad does not take part any more.
bool PadAssign(int id, int player);
// 0: keyboard shared with player 1; 1-4: the keyboard's own player.
int KeyboardPlayerSetting();
// Changes whenever a pad connects, disconnects or changes player.
uint64_t PadRouterRevision();
// Something about a far pad (libs/farPad.h) is another now: what it can do, or whether the title takes a headset's controllers as Sense controllers.
void PadPartsChanged();
// Whoever plays with far pads has chosen another player (FarPad::Chosen): the one that had the place goes there.
void PadChosen();
// Whether whoever has pad `id` only watches at his app: then it has nothing to do with a menu or a dialog here either, but to ask for a player.
[[nodiscard]] bool PadWatches(int id);
// The app's player is 1 or 2 now, or watches (FarPad::WATCHES), also while none of its pads is there; 0: the app has gone, or its connection was given up, and its pads end with it. Any thread. Until then
// player 1's place is the app's if it was that, and whoever gave way has to wait or to ask for it. `choice`: its number (FarPad::Choice), the same again after a lost connection.
void AppPlayer(int player, uint32_t choice);
// Which player the app is now that has chosen this (as above): the first one that one of its pads has or gets back when it is there again, 1 and up; 0: none. Before a pad of its has come: what
// was chosen. Any thread.
[[nodiscard]] int AppPlays(int player, uint32_t choice);
// Whether it is the app's now, with a pad there or without one.
[[nodiscard]] bool PlayerOneIsApps();
// The pad that a headset's two controllers are together, -1 without one. It is player 1's by turns with the pad that had the place before: whichever was used last.
[[nodiscard]] int HeadsetPadId();
// Its controllers are others now, on the same pad (FarPad::HandsKind): they get the profile of their own kind. Not under the headset's input_mutex.
void HeadsetHandsChanged();

enum class Setting { SpeakerVolume, VibrationIntensity, TriggerEffectIntensity };

void  CycleSetting(Setting setting);
float GetSettingScale(Setting setting);
// The scale for pad `pad_id`: its controller profile's strength when it has one (libs/padProfiles.h), else the global
// setting above.
float GetPadSettingScale(Setting setting, int pad_id);

// A controller profile's light brightness changed (the menu): the pads of players show it at once. Dead zones need no
// call, they are asked for with every event.
void PadLightChanged();

// A trackpad of pad `pad_id` was clicked (down) or let go: on a Steam Controller (2026) a haptic tick on that side,
// as strong as the pad's profile says (trackpad_click, default 100 %, 0 off); a release ticks 6 dB softer.
void TrackpadClickFeedback(int pad_id, bool right, bool down);

int  PadCheckHandle(int handle);
bool PadInitialized();

// In VR mode Options that is held asks the title to reset the view (SYSTEM_SERVICE_EVENT_RESET_VR_POSITION). Taken to be the console's system that watches
// the button, for a second, on the right Sense controller and on player 1's pad: PPSA01556 leaves a longer press to somebody else and waits for the event.
// The title gets the button, too. Called at each reading, `down` as the title is told.
enum class OptionsOf { Pad, Sense };
void PadVrWatchOptions(OptionsOf which, bool down);

// Virtual headset only (padVr.cpp): the Sense controller ports of the initial user. Their handles
// stay outside the per-player range and otherwise act on the first player.
constexpr int PAD_HANDLE_VR_LEFT = 0x10; // The right controller follows it.

// 0 for the left and 1 for the right Sense controller handle, -1 for any other handle.
constexpr int PadVrHand(int handle) {
	return handle == PAD_HANDLE_VR_LEFT || handle == PAD_HANDLE_VR_LEFT + 1
	           ? handle - PAD_HANDLE_VR_LEFT
			   : -1;
}

// Hand of a Sense controller port type, -1 for other types or without the virtual headset.
int PadVrPortHand(int type);
// scePadOpen (open) or scePadGetHandle for a Sense controller port.
int PadVrPort(int user_id, int hand, int index, bool open);
int PadVrCheckHandle(int handle);
int PadVrClose(int handle);

struct PadVrControllerData;
struct PadVrControllerCombinedState;
struct PadVrControllerDeviceInformation {
	uint32_t hand_type; // 0 while disconnected, 1 for the left and 2 for the right hand.
	uint8_t  stick_dead_zone;
	uint8_t  connection_type;
	uint8_t  connected_count;
	bool     connected;
	uint8_t  reserve[24];
};

// What a trigger with this effect says of itself at a pull of 0..255, after it said `previous`: for a pad's triggers and a Sense controller's.
bool    TriggerEffectValid(const PadTriggerEffectCommand& command);
int32_t TriggerEffectState(const PadTriggerEffectCommand& command, int value, int32_t previous);

int KYTY_SYSV_ABI PadVrControllerReadState(int handle, PadVrControllerData* data);
int KYTY_SYSV_ABI PadVrControllerGetDeviceInformation(int                               handle,
                                                      PadVrControllerDeviceInformation* info);
int KYTY_SYSV_ABI PadVrControllerSetVibrationMode(int handle, int mode);
int KYTY_SYSV_ABI PadVrControllerSetVibration(int handle, uint8_t strength);
int KYTY_SYSV_ABI PadVrControllerReadCombinedState(int left_handle, int right_handle, PadVrControllerCombinedState* state);
int KYTY_SYSV_ABI PadVrControllerSetTriggerEffects(int left_handle, int right_handle,
                                                   const PadTriggerEffectParam* param);
int KYTY_SYSV_ABI PadVrControllerGetTriggerEffectStates(int left_handle, int right_handle,
                                                        PadTriggerEffectStateInformation* info);

int KYTY_SYSV_ABI PadInit();
int KYTY_SYSV_ABI PadOpen(int user_id, int type, int index, const void* param);
int KYTY_SYSV_ABI PadOpenExt(int user_id, int type, int index, const void* param);
int KYTY_SYSV_ABI PadGetHandle(int user_id, int type, int index);
int KYTY_SYSV_ABI PadClose(int handle);
int KYTY_SYSV_ABI PadSetMotionSensorState(int handle, bool enable);
int KYTY_SYSV_ABI PadSetAngularVelocityDeadbandState(int handle, bool enable);
int KYTY_SYSV_ABI PadResetOrientation(int handle);
int KYTY_SYSV_ABI PadGetControllerInformation(int handle, PadControllerInformation* info);
int KYTY_SYSV_ABI PadIsRemoteController(int handle, bool* is_remote);
int KYTY_SYSV_ABI PadReadState(int handle, PadData* data);
// Whether the title opened a Sense controller's port (padVr.cpp): then it gets the headset's controllers there and not as a pad.
[[nodiscard]] bool PadVrPortsOpen();
// Kyty's menu or a dialog of the system has the pads (`who`: a bit for each). Sense controllers do not come as events that
// can be kept from the title: they are read at rest then, and what is still pressed when the last one lets go counts once it has
// been let go. Not with KYTY_VR_OVERLAY=0: they could not answer. Any thread.
void HoldHeadsetPads(uint32_t who, bool on);
[[nodiscard]] bool HeadsetPadsHeld();
// Whether what a title that has the Sense controllers plays on player 1's pad is felt on them, and not on a pad of this machine. Never for
// controllers that cannot be made to shake from here (Vr::HeadsetVibrates).
[[nodiscard]] bool SenseInUse();
// Whether the pad used last, by any player, was the headset's controllers: Kyty's menu and dialogs then name A, B, X and Y. The keyboard
// and the mouse change nothing. PadRouterRevision goes up when it changes.
[[nodiscard]] bool HeadsetPadsUsedLast();
int KYTY_SYSV_ABI PadRead(int handle, PadData* data, int num);
int KYTY_SYSV_ABI PadSetVibration(int handle, const PadVibrationParam* param);
int KYTY_SYSV_ABI PadSetTriggerEffect(int handle, const PadTriggerEffectParam* param);
int KYTY_SYSV_ABI PadGetTriggerEffectState(int handle, PadTriggerEffectStateInformation* info);
int KYTY_SYSV_ABI PadResetLightBar(int handle);
int KYTY_SYSV_ABI PadSetLightBar(int handle, const PadLightBarParam* param);

} // namespace Libs::Controller

#endif /* EMULATOR_INCLUDE_EMULATOR_CONTROLLER_H_ */
