#include "libs/controller.h"
#include "graphics/presentation/headsetPresses.h"
#include "libs/headsetPad.h"

#include <SDL3/SDL.h>
#include <chrono>
#include <cstdlib>
#include <map>
#include <set>
#include <vector>
#include "common/assert.h"
#include "common/common.h"
#include "common/debugCounters.h"
#include "common/dipRecorder.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "kernel/pthread.h"
#include "libs/dualSenseHaptics.h"
#include "libs/farPad.h"
#include "libs/steamGripHaptics.h"
#include "libs/errno.h"
#include "libs/libs.h"
#include "libs/padData.h"
#include "libs/padProfiles.h"
#include "libs/padPorts.h"
#include "libs/padShaping.h"
#include "libs/steamPadOrder.h"
#include "loader/padGlyphs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Libs::Controller {

LIB_NAME("Pad", "Pad");

constexpr int PAD_PORT_TYPE_STANDARD = 0;
constexpr int PAD_PORT_TYPE_SPECIAL  = 2;

constexpr int PAD_HANDLE         = 1;
constexpr int PAD_HANDLE_SPECIAL = PAD_HANDLE + Config::MAX_PLAYERS;
static_assert(PAD_HANDLE_SPECIAL + Config::MAX_PLAYERS <= PAD_HANDLE_VR_LEFT);

// The DualSense's touch pad (Linux hid-playstation: 1920 x 1080; the DualShock 4's is 942 high).
constexpr uint16_t TOUCH_PAD_WIDTH  = 1920;
constexpr uint16_t TOUCH_PAD_HEIGHT = 1080;

constexpr uint32_t RUMBLE_DURATION_MS = 0xffff;
constexpr uint32_t RELEASE_FLUSH_MS   = 50;

struct PadControllerInformation {
	float    touch_pixel_density;
	uint16_t touch_resolution_x;
	uint16_t touch_resolution_y;
	uint8_t  stick_dead_zone_left;
	uint8_t  stick_dead_zone_right;
	uint8_t  connection_type;
	uint8_t  connected_count;
	bool     connected;
	int      device_class;
	uint8_t  reserve[8];
};

struct PadLightBarParam {
	uint8_t r;
	uint8_t g;
	uint8_t b;
	uint8_t reserve;
};

struct PadTriggerEffectCommand {
	uint32_t mode;
	uint8_t  reserve[4];
	uint8_t  data[48];
};

struct PadTriggerEffectParam {
	uint8_t                 trigger_mask;
	uint8_t                 reserve[7];
	PadTriggerEffectCommand command[2];
};

static_assert(sizeof(PadTriggerEffectCommand) == 56);
static_assert(sizeof(PadTriggerEffectParam) == 120);
static_assert(sizeof(PadTriggerEffectStateInformation) == 8);

struct DualSenseEffects {
	uint8_t enable_bits;
	uint8_t reserve[9];
	uint8_t right_trigger[11];
	uint8_t left_trigger[11];
	uint8_t reserve2[6];
	uint8_t enable_bits3; // 0x01: light_level counts
	uint8_t reserve3[3];
	uint8_t light_level; // of the player lights: 0 bright, 1 medium, 2 dim
};

static_assert(sizeof(DualSenseEffects) == 43);
// The triggers alone.
constexpr int DUALSENSE_TRIGGERS_SIZE = offsetof(DualSenseEffects, reserve2);
static_assert(DUALSENSE_TRIGGERS_SIZE == 32);

struct ControllerState {
	struct Touch {
		uint8_t  id   = 0;
		bool     down = false;
		uint16_t x    = 0;
		uint16_t y    = 0;
	};

	uint64_t time                                  = 0;
	uint32_t buttons                               = 0;
	int      axes[static_cast<int>(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
	Touch    touch[2];
	std::array<float, 3> accel {0.0f, 1.0f, 0.0f};
	std::array<float, 3> gyro {};
	std::array<float, 4> orientation {0.0f, 0.0f, 0.0f, 1.0f};
};

// The light bar's color for players 1 to 4, as the PS4 gives them and as SDL shows them on a pad no title has set one on
// (SDL_hidapi_ps5.c, SetLedsForPlayerIndex). That a PS5's reset goes back to them is taken over, not measured.
constexpr std::array<std::array<uint8_t, 3>, 4> PLAYER_LIGHT_BARS = {{{0x00, 0x00, 0x40}, {0x40, 0x00, 0x00}, {0x00, 0x40, 0x00}, {0x20, 0x00, 0x20}}};
static_assert(PLAYER_LIGHT_BARS.size() == Config::MAX_PLAYERS);

class GameController {
public:
	GameController(int player, int type): m_player(player), m_type(type) {}

	KYTY_CLASS_NO_COPY(GameController);

	[[nodiscard]] int Handle() const {
		return (m_type == PAD_PORT_TYPE_SPECIAL ? PAD_HANDLE_SPECIAL : PAD_HANDLE) + m_player;
	}

	int InitPort();
	int OpenPort(int user_id, int type, int index);
	int GetPortHandle(int user_id, int type, int index);
	int ClosePort(int handle);
	int CheckPortHandle(int handle);

	// carry_output: the game's light bar and trigger effect stay the player's, also while it has no pad, and go to its new
	// one; a vibration goes from pad to pad. False: it is the one that the player has already.
	bool SetDevices(int active_id, bool carry_output = false);
	// The player leaves: what the game had set for its pad is not the next one's.
	void ForgetOutput();
	void Button(int id, uint32_t button, bool down);
	void Axis(int id, Axis axis, int value);
	void RightStick(int id, int x, int y);
	void TouchPad(int id, int finger, bool down, float x, float y, bool click);
	void Motion(int id, Sensor sensor, const float* data, uint64_t time_us);
	void SetMotionSensorState(bool enable);
	void ResetOrientation();
	void ToggleGyroEmulation(int id);
	void ResetInputState();
	void GetConnectionInfo(bool* flag, int* count);
	void SetVibration(uint8_t large_motor, uint8_t small_motor);
	int  GetActiveControllerId();
	void SetLightBar(uint8_t r, uint8_t g, uint8_t b);
	// Back to the player's own colour.
	void ResetLightBar();
	// Shows the light again when the brightness in the pad's profile is not the one it was sent with.
	void RefreshLight();
	bool SetTriggerEffect(const PadTriggerEffectParam& param);
	void  GetTriggerEffectState(PadTriggerEffectStateInformation* info);
	void  CycleSetting(Setting setting);
	float GetSettingScale(Setting setting) const;
	void ReadState(ControllerState* state, bool* flag, int* count);
	int  ReadStates(ControllerState* states, int states_num, bool* flag, int* count);

private:
	static constexpr uint32_t STATES_MAX = 64;
	enum class PortState { Uninitialized, Closed, Open };

	int CheckPortHandleLocked(int handle) const;
	[[nodiscard]] bool PadOpenArgsAreValid(int user_id, int type, int index) const;

	const int m_player;
	const int m_type;

	void AddState();
	// Emulated tilt: the right stick drives pitch and roll instead of the stick axes.
	void UpdateEmulatedTilt();
	// Apply cached output without changing its game-requested lifetime; caller holds m_mutex.
	void ApplyVibration();
	void ApplyLightBar(std::array<uint8_t, 3> rgb, const char* record);
	void UpdateLight();
	// The left (0) or right (1) stick as pad `id` holds it, behind the dead zone of its profile.
	std::array<int, 2> StickOfPad(int id, int stick) const;
	bool SendTriggerEffect(const PadTriggerEffectParam& param);
	void UpdateTriggerEffectState();

	Common::Mutex    m_mutex;
	PortState        m_port_state      = PortState::Uninitialized;
	int              m_active_id       = -1;
	bool             m_connected       = false;
	int              m_connected_count = 0;
	bool             m_motion_enabled  = true;
	uint64_t         m_gyro_time       = 0;
	bool             m_gyro_emulation  = false;
	uint64_t         m_emulated_time   = 0;
	std::array<int, 2> m_emulated_stick {128, 128};
	bool               m_emulated_by_pad = false; // the tilt's stick is the pad's, not the mouse's
	// The pad's own sticks, apart from what the keyboard and the mouse give: as it holds them, and as they went to the title last.
	std::array<int, 4> m_stick_in {128, 128, 128, 128};
	std::array<int, 4> m_stick_out {128, 128, 128, 128};
	// Accelerometer gravity direction in the reset frame.
	std::array<float, 3> m_up_reference {0.0f, 1.0f, 0.0f};
	bool                 m_up_reference_valid = false;
	ControllerState  m_state;
	ControllerState  m_states[STATES_MAX];
	bool             m_obtained[STATES_MAX] {};
	uint32_t         m_states_num    = 0;
	uint32_t         m_first_state   = 0;
	uint8_t          m_next_touch_id = 1;
	// The game's last requests, re-sent when their intensity setting changes.
	std::array<uint8_t, 2> m_vibration {};
	uint64_t               m_vibration_until   = 0;
	bool                   m_vibration_nonzero = false;
	bool                   m_motors_on         = false; // the last SDL rumble sent to the pad was not zero
	std::array<uint8_t, 3> m_last_lightbar {};
	bool                   m_lightbar_valid    = false;
	int                    m_light_percent     = PadShaping::kLightBright; // the brightness the pad's light was sent with
	bool                   m_light_level_sent  = false; // a DualSense has been given a level of its own
	PadTriggerEffectParam  m_trigger_effect {};
	PadTriggerEffectStateInformation m_trigger_state {};
	// Setting changes share the output lock; audio only needs an atomic scale snapshot.
	std::array<std::atomic<uint32_t>, 3> m_setting_steps {};
};

static std::array<std::unique_ptr<GameController>, Config::MAX_PLAYERS> g_players;
// When player 1 last pressed something on the headset's controllers and on the machine's own pad (SDL_GetTicks; 0: never).
static std::atomic<uint64_t> g_headset_used {0};
static std::atomic<uint64_t> g_own_pad_used {0};
// The same for what any player pressed and the title got: SincePressMs.
static std::atomic<uint64_t> g_title_pressed {0};
// Each player's special port (wheels, guitars, ...); no host device feeds it.
static std::array<std::unique_ptr<GameController>, Config::MAX_PLAYERS> g_special_ports;

// KYTY_PAD_RECORD=<file>: every input event a player takes (buttons, axes, the right stick, the touch pad; not motion)
// goes to the file as the title reads it (behind the profile's dead zones), a line "<process time, us> <player>
// B <button> <down> | A <axis> <value> | R <x> <y> | T <finger> <down> <x> <y>", and what the title sends back: "V <large> <small>" for a vibration request, "E <trigger,
// 0 left> <mode> <data 0..9>" for a trigger effect request as the game sent it (positions and strengths in its 0-9
// zones), "L <r> <g> <b>" and "L reset <r> <g> <b>" when it changes the light bar (the color,
// before the profile's brightness) and
// "S <left> <right>" when a trigger effect state changes (replay skips these). KYTY_PAD_REPLAY=<file> feeds
// such a file back from PadInit on, each event at its
// process time plus KYTY_PAD_REPLAY_SHIFT_MS, as host input next to the real pads: a run driven as it was recorded.
// While KYTY_PAD_REPLAY plays, only its events reach the players: a connected pad's own events (an idle stick
// reports its jitter hundreds of times a second) would overwrite the replayed axes and buttons.
static std::atomic<bool> g_pad_replay_live {false};
static std::atomic<bool> g_pad_intercepted {false};

static void PadRecord(int player, const char* format, ...) {
	static std::mutex  mutex;
	static std::FILE*  file = [] {
		const char* path = std::getenv("KYTY_PAD_RECORD");
		std::FILE*  f    = path != nullptr && path[0] != '\0' ? std::fopen(path, "w") : nullptr;
		if (f != nullptr) {
			std::fprintf(stderr, "pad: recording input to %s\n", path);
		}
		return f;
	}();
	if (file == nullptr) {
		return;
	}
	std::lock_guard<std::mutex> lock(mutex);
	std::fprintf(file, "%llu %d ", static_cast<unsigned long long>(LibKernel::KernelGetProcessTime()), player);
	va_list args;
	va_start(args, format);
	std::vfprintf(file, format, args);
	va_end(args);
	std::fputc('\n', file);
	std::fflush(file);
}

// Maps host gamepads to players; the keyboard follows the configured keyboard player.
static Common::Mutex g_router_mutex;
static std::vector<std::pair<int, int>> g_pad_players;

static uint32_t g_keyboard_player = 0;

// The pad that a headset's two controllers are (graphics/presentation/headsetGamepad.h); NO_PAD: none. Changed under g_router_mutex.
constexpr int           NO_PAD = -1;
static std::atomic<int> g_headset_pad {NO_PAD};
// The pad that lies on the table while player 1 plays with that one (ClaimPlayerOneIfSilent). Caller holds g_router_mutex.
static int g_beside_headset = NO_PAD;

// The far pads whose player has chosen a place (FarPad::Chosen), as they came, and the number of that choice, which stays when they go. All are one app's. Caller holds g_router_mutex.
static std::vector<int> g_pads_chosen;
static uint32_t         g_choice = 0;
// Who gave way to them as player 1 and gets the place back: a pad, or HOST_INPUT_CONTROLLER_ID for a keyboard that had it to itself. Caller holds g_router_mutex.
static int g_gave_way = NO_PAD;
// Player 1's place is the app's, with a pad there now or without one: hands go down for a while, and batteries are empty at any time. Nobody at this machine gets it by a press then, only
// by asking for it (PadPut), or when the app has gone (AppPlayer). Caller holds g_router_mutex, as for the next one.
static bool g_first_is_apps = false;
static std::atomic<bool> g_watches {false}; // whoever is at the app only looks on (Watches), until he chooses something else there. Read without the lock too
static bool g_app_is_here   = false; // it has said what it chose since its connection began (AppPlayer)
static bool g_taken_back    = false; // somebody at this machine has asked for player 1's place since the last choice at the app

static bool PadIsChosen(int id) {
	return std::find(g_pads_chosen.begin(), g_pads_chosen.end(), id) != g_pads_chosen.end();
}

// A pad whose player only looks on: each of his that has not joined. Caller holds g_router_mutex.
static bool Watches(int id) {
	return g_watches && PadIsChosen(id) && std::any_of(g_pad_players.begin(), g_pad_players.end(), [id](const auto& p) { return p.first == id && p.second < 0; });
}

// Pads that have been used (see ClaimPlayerOneIfSilent). Caller holds g_router_mutex.
static std::set<int> g_pads_heard;

// Until a pad is used, player 1 is the connected pad that comes first in Steam (PadsJoin; no switch of its own). A pad's
// slot there, by id. Caller holds g_router_mutex.
static SteamPadOrder      g_steam_order;
static std::map<int, int> g_steam_slots;

// The sticks a pad has had near their rest position, a bit an axis (see AxisUsed). Caller holds g_router_mutex.
static std::map<int, uint32_t> g_pads_rested;

// What is held now on each connected pad, a player's or nobody's, and on the keyboard (HOST_INPUT_CONTROLLER_ID), as the player's mapping makes it. SDL says only what changes: a pad
// that gets a player's place has to bring what is held on it (BringHeld), or a stick that is pushed would be in the middle until it moves. All are at rest from the moment a menu or a
// dialog has the pads (ResetInputState); what is pressed there does not get here, so a button that is still down when it closes counts once it is pressed again, and the sticks and
// triggers come back with its end (SyncPadsForMenu, window.cpp). Caller holds g_router_mutex.
struct PadHeld {
	struct Finger {
		bool  down = false;
		float x = 0.0f, y = 0.0f;
	};
	uint32_t                                          buttons = 0; // (without L2 and R2, which come from the triggers)
	std::array<int, static_cast<size_t>(Axis::AxisMax)> axes {128, 128, 128, 128, 0, 0};
	std::array<Finger, 2>                             fingers {};
};
static std::map<int, PadHeld> g_pads_held;

// Null: no such pad (any more).
static PadHeld* HeldOn(int id) {
	const bool known = id == HOST_INPUT_CONTROLLER_ID || std::any_of(g_pad_players.begin(), g_pad_players.end(), [id](const auto& pad) { return pad.first == id; });
	return known ? &g_pads_held[id] : nullptr; // removed in PadForget
}

// The player has this pad, or the keyboard, from now on: what is held on it as if it was pressed now.
static void BringHeld(GameController& player, int id) {
	const auto it = g_pads_held.find(id);
	if (it == g_pads_held.end()) {
		return;
	}
	const auto&   held = it->second;
	const PadHeld rest;
	if (held.buttons != 0) {
		player.Button(id, held.buttons, true);
	}
	for (size_t axis = 0; axis < held.axes.size(); axis++) {
		if (held.axes[axis] != rest.axes[axis]) {
			player.Axis(id, static_cast<Axis>(axis), held.axes[axis]);
		}
	}
	for (int finger = 0; finger < 2; finger++) {
		if (const auto& at = held.fingers[static_cast<size_t>(finger)]; at.down) {
			player.TouchPad(id, finger, true, at.x, at.y, false);
		}
	}
}

// KYTY_PAD_PLAYERS. join (default), as on a PS5: a connected pad is a player only once it joins with Share and Options or its PS button (the
// menu asks for whom) or is put on a player on the menu's Controllers page. The first pad is player 1. A player whose pad
// goes off keeps its place, and a pad switched on takes the lowest place without one. While player 1 has no pad, any
// button, stick or trigger of a pad without a player takes that place. A pad of KytyLink's app has the place that was
// chosen there, without a press (GiveChosen), and player 1's is the app's until that goes. all: every connected pad is the next player; the app's choice counts as well.
bool PadsJoin() {
	static const bool join = [] {
		const char*       v = std::getenv("KYTY_PAD_PLAYERS");
		const std::string s = v != nullptr ? v : "";
		if (s == "all") {
			std::fprintf(stderr, "pad: KYTY_PAD_PLAYERS=all: every connected controller is a player\n");
			return false;
		}
		if (!s.empty() && s != "join") {
			std::fprintf(stderr, "pad: KYTY_PAD_PLAYERS=%s not known (join, all): join\n", s.c_str());
		}
		return true;
	}();
	return join;
}

// Players 2 to 4 that take part (PadsJoin). Written under g_router_mutex, read by the game's threads.
static std::array<std::atomic<bool>, Config::MAX_PLAYERS> g_joined {};

static std::vector<int> g_pads_pinned; // pads put on a player from the menu

static bool PadIsPinned(int id) {
	return std::find(g_pads_pinned.begin(), g_pads_pinned.end(), id) != g_pads_pinned.end();
}

// Which far pad an id is (FarPad::Seat), and whose the ones were that are gone, -1: nobody's. All of an app's go at once with its connection, and come back in the order of their
// numbers. As many as an app has. Caller holds g_router_mutex.
static std::map<int, int> g_seats;
static std::map<int, int> g_seat_players;

// Whether that player's pad would get the place back.
static bool PlaceWaits(int player) {
	const bool keyboard = g_keyboard_player != 0 && player == static_cast<int>(g_keyboard_player) - 1;
	const bool taken    = std::any_of(g_pad_players.begin(), g_pad_players.end(), [player](const auto& p) { return p.second == player; });
	const bool left     = PadsJoin() && player != 0 && !g_joined[static_cast<size_t>(player)].load(std::memory_order_relaxed);
	return !(keyboard || taken || left);
}

// The player whose pad this one was, when the place is still free; -1: none.
static int SeatPlayer(int seat) {
	const auto it = g_seat_players.find(seat);
	if (it == g_seat_players.end()) {
		return -1;
	}
	const int player = it->second;
	g_seat_players.erase(it);
	return player >= 0 && PlaceWaits(player) ? player : -1;
}

// Whoever is at the app has given up what his pads had: none gets its place back later, and those of the pads that are away are free. Caller holds g_router_mutex.
static void ForgetSeats() {
	for (const auto& [seat, player]: g_seat_players) {
		if (player > 0 && std::none_of(g_pad_players.begin(), g_pad_players.end(), [player = player](const auto& p) { return p.second == player; })) {
			g_joined[static_cast<size_t>(player)].store(false, std::memory_order_relaxed);
		}
	}
	g_seat_players.clear();
}

// Every structure keyed by a pad drops it when it disconnects: SDL gives a reconnected pad a new id.
static void PadForget(int id) {
	g_seats.erase(id);
	g_pads_held.erase(id);
	g_pads_heard.erase(id);
	g_pads_rested.erase(id);
	g_steam_slots.erase(id);
	std::erase(g_pads_pinned, id);
	std::erase(g_pads_chosen, id);
	if (g_gave_way == id) {
		g_gave_way = NO_PAD;
	}
	if (g_headset_pad == id) {
		g_headset_pad = NO_PAD;
	}
	if (g_beside_headset == id) {
		g_beside_headset = NO_PAD;
	}
}

// Whether that pad's controllers are a title's Sense controllers now, which it reads by ports of their own (padVr.cpp). Then they are no player's ordinary pad;
// Kyty's menu takes them for player 1's.
static bool IsSense(int id) {
	return id != NO_PAD && id == g_headset_pad && PadVrPortsOpen() && Vr::HeadsetNow() != Vr::HeadsetState::Absent;
}

static std::atomic<uint64_t> g_router_revision {0};
static std::atomic<bool>     g_headset_last {false}; // HeadsetPadsUsedLast
static void NoteLastPad(bool headset) {
	if (g_headset_last.load(std::memory_order_relaxed) != headset && g_headset_last.exchange(headset) != headset) {
		g_router_revision.fetch_add(1, std::memory_order_acq_rel);
	}
}

// With PadsJoin only pad `switched_on` may get the place of a player that takes part and has no pad: one that was there all
// along does not slip into the place of one that was switched off.
static void RefreshPlayers(bool carry_output = false, int switched_on = NO_PAD);
// The pad the keyboard took the player from, and that player (PadsJoin): it gets the place back. NO_PAD: none.
static std::pair<int, int> g_pushed_out {NO_PAD, 0};
// Caller holds g_router_mutex.
static void PublishPadPorts();
static void StopHostPad(SDL_Gamepad* pad, int id, const std::array<uint8_t, 3>& light = {});

// The light brightness in the pad's profile, in percent.
static int PadLightPercent(int id) {
	const int percent = PadProfiles::StrengthPercent(id, PadProfiles::Strength::LightBrightness);
	return percent < 0 ? PadShaping::kLightBright : percent;
}

// The one place where a colour goes to a pad, `percent` bright. A mono LED cannot show the colour, and on Switch pads
// each write waits for the pad's reply.
static void SetHostPadLED(SDL_Gamepad* pad, const std::array<uint8_t, 3>& rgb, int percent) {
	if (!SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad),
	                            SDL_PROP_GAMEPAD_CAP_MONO_LED_BOOLEAN, false)) {
		(void)SDL_SetGamepadLED(pad, PadShaping::Light(rgb[0], percent), PadShaping::Light(rgb[1], percent),
		                        PadShaping::Light(rgb[2], percent));
	}
}

static int KeyboardPlayer() {
	return g_keyboard_player == 0 ? 0 : static_cast<int>(g_keyboard_player) - 1;
}

// Caller holds g_router_mutex.
static GameController* PlayerForDevice(int id) {
	if (id == HOST_INPUT_CONTROLLER_ID) {
		return g_players[KeyboardPlayer()].get();
	}
	for (const auto& [pad, player]: g_pad_players) {
		if (pad == id) {
			return player >= 0 ? g_players[player].get() : nullptr;
		}
	}
	return nullptr;
}

static GameController* PlayerForHandle(int handle) {
	if (handle >= PAD_HANDLE && handle < PAD_HANDLE_SPECIAL) {
		return g_players[handle - PAD_HANDLE].get();
	}
	if (handle >= PAD_HANDLE_SPECIAL && handle < PAD_HANDLE_SPECIAL + Config::MAX_PLAYERS) {
		return g_special_ports[handle - PAD_HANDLE_SPECIAL].get();
	}
	// The Sense controller ports belong to the initial user.
	return PadVrHand(handle) >= 0 ? g_players[0].get() : nullptr;
}

// KYTY_PAD_SHAKE_AT=<s>[:<len>][,...]: shake the controller (accelerometer and gyro swinging back and
// forth) for <len> seconds (default 4) starting <s> seconds after the first pad read, for automated
// runs that must get past a "shake the controller" prompt without a real gamepad.
static void PadDebugShake(PadData* data) {
	struct Window {
		double start;
		double len;
	};
	static const std::vector<Window> windows = [] {
		std::vector<Window> w;
		const char*         v = std::getenv("KYTY_PAD_SHAKE_AT");
		for (const char* p = v; p != nullptr && *p != '\0';) {
			char*        end   = nullptr;
			const double start = std::strtod(p, &end);
			if (end == p) {
				break;
			}
			double len = 4.0;
			if (*end == ':') {
				len = std::strtod(end + 1, &end);
			}
			w.push_back({start, len});
			p = (*end == ',') ? end + 1 : end;
		}
		return w;
	}();
	if (windows.empty()) {
		return;
	}
	static const auto t0 = std::chrono::steady_clock::now();
	const double      t  = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	for (const auto& w: windows) {
		if (t >= w.start && t < w.start + w.len) {
			const float sign         = (static_cast<int>(t * 16.0) & 1) != 0 ? 1.0f : -1.0f;
			data->acceleration_x     = 3.0f * sign;
			data->acceleration_y     = 1.0f + 2.0f * sign;
			data->acceleration_z     = 3.0f * sign;
			data->angular_velocity_x = 12.0f * sign;
			data->angular_velocity_y = 12.0f * sign;
			data->angular_velocity_z = 12.0f * sign;
			return;
		}
	}
}

static void pad_fill_data(PadData* data, const ControllerState& state, bool connected,
                          int connected_count, bool intercepted) {
	EXIT_IF(data == nullptr);

	std::memset(data, 0, sizeof(*data));

	data->buttons           = state.buttons | (intercepted ? PAD_BUTTON_INTERCEPTED : 0u);
	data->left_stick_x      = state.axes[static_cast<int>(Axis::LeftX)];
	data->left_stick_y      = state.axes[static_cast<int>(Axis::LeftY)];
	data->right_stick_x     = state.axes[static_cast<int>(Axis::RightX)];
	data->right_stick_y     = state.axes[static_cast<int>(Axis::RightY)];
	data->analog_buttons_l2 = state.axes[static_cast<int>(Axis::TriggerLeft)];
	data->analog_buttons_r2 = state.axes[static_cast<int>(Axis::TriggerRight)];
	data->acceleration_x     = state.accel[0];
	data->acceleration_y     = state.accel[1];
	data->acceleration_z     = state.accel[2];
	data->angular_velocity_x = state.gyro[0];
	data->angular_velocity_y = state.gyro[1];
	data->angular_velocity_z = state.gyro[2];
	data->orientation_x      = state.orientation[0];
	data->orientation_y      = state.orientation[1];
	data->orientation_z      = state.orientation[2];
	data->orientation_w      = state.orientation[3];
	PadDebugShake(data);
	for (const auto& touch: state.touch) {
		if (touch.down) {
			auto& output = data->touch_data.touch[data->touch_data.touch_num++];
			output.x     = touch.x;
			output.y     = touch.y;
			output.id    = touch.id;
		}
	}
	data->connected              = connected;
	data->timestamp              = state.time;
	data->connected_count        = static_cast<uint8_t>(std::min(connected_count, 255));
	data->device_unique_data_len = 0;
}

// In cycle order, starting at the PS5 default.
constexpr std::array SPEAKER_VOLUME = {1.0f, 0.0f, 0.02f, 0.12f, 0.42f};
constexpr std::array INTENSITY      = {1.0f, 0.0f, 0.33f, 0.66f};

void CycleSetting(Setting setting) {
	for (const auto& player: g_players) {
		if (player != nullptr) {
			player->CycleSetting(setting);
		}
	}
}

float GetSettingScale(Setting setting) {
	return g_players[0] != nullptr ? g_players[0]->GetSettingScale(setting) : 1.0f;
}

float GetPadSettingScale(Setting setting, int pad_id) {
	if (pad_id >= 0) {
		const auto strength = setting == Setting::SpeakerVolume        ? PadProfiles::Strength::SpeakerVolume
		                      : setting == Setting::VibrationIntensity ? PadProfiles::Strength::Vibration
		                                                               : PadProfiles::Strength::TriggerEffects;
		if (const int percent = PadProfiles::StrengthPercent(pad_id, strength); percent >= 0) {
			return static_cast<float>(percent) / 100.0f;
		}
		// A Steam Controller without a vibration line: half the global setting, the menu's 100% (padProfiles.h).
		if (setting == Setting::VibrationIntensity && PadProfiles::PadKind(pad_id) == "steam") {
			return GetSettingScale(setting) / static_cast<float>(PadProfiles::kSteamVibrationShown);
		}
	}
	return GetSettingScale(setting);
}

void PadLightChanged() {
	Common::LockGuard lock(g_router_mutex);
	for (const auto& player: g_players) {
		if (player != nullptr) {
			player->RefreshLight();
		}
	}
}

void TrackpadClickFeedback(int pad_id, bool right, bool down) {
	if (pad_id < 0 || PadProfiles::PadKind(pad_id) != "steam") {
		return;
	}
	const int percent = PadProfiles::StrengthPercent(pad_id, PadProfiles::Strength::TrackpadClick);
	if (percent == 0) {
		return;
	}
	const double gain_db = 20.0 * std::log10((percent < 0 ? 100 : percent) / 100.0) - (down ? 0.0 : 6.0);
	(void)SteamGrip::Tick(pad_id, right ? 2 : 1, static_cast<int>(std::lround(gain_db)));
}

void GameController::CycleSetting(Setting setting) {
	Common::LockGuard lock(m_mutex);
	auto&             step = m_setting_steps[static_cast<size_t>(setting)];
	const auto count = setting == Setting::SpeakerVolume ? SPEAKER_VOLUME.size() : INTENSITY.size();
	step.store((step.load(std::memory_order_relaxed) + 1) % count, std::memory_order_relaxed);
	if (setting == Setting::VibrationIntensity) {
		ApplyVibration();
	} else if (setting == Setting::TriggerEffectIntensity) {
		(void)SendTriggerEffect(m_trigger_effect);
	}
}

float GameController::GetSettingScale(Setting setting) const {
	const auto step = m_setting_steps[static_cast<size_t>(setting)].load(std::memory_order_relaxed);
	if (setting == Setting::SpeakerVolume) {
		// The old speaker level matches the PS5 slider's midpoint. Give the upper
		// half of the global slider up to 6 dB of extra software gain.
		return SPEAKER_VOLUME[step] * (Config::GetControllerSpeakerVolume() / 50.0f);
	}
	if (setting == Setting::VibrationIntensity) {
		return INTENSITY[step] * (Config::GetControllerVibrationIntensity() / 100.0f);
	}
	return INTENSITY[step];
}

static uint8_t Scale(uint8_t value, float scale) {
	if (value == 0 || scale == 0.0f) {
		return 0;
	}
	return static_cast<uint8_t>(std::max(1L, std::lround(value * scale)));
}

constexpr uint8_t DUALSENSE_TRIGGER_OFF = 0x05;

static bool trigger_effect_zones(uint8_t* effect, const uint8_t* strengths, float scale,
                                 uint8_t type, uint8_t frequency = 0) {
	uint16_t active = 0;
	uint32_t packed = 0;
	for (int i = 0; i < 10; i++) {
		if (strengths[i] > 8) {
			return false;
		}
		const auto strength = Scale(strengths[i], scale);
		if (strength != 0) {
			active |= static_cast<uint16_t>(1u << i);
			packed |= static_cast<uint32_t>(strength - 1u) << (3 * i);
		}
	}

	effect[0] = active != 0 && (type != 0x26 || frequency != 0) ? type : DUALSENSE_TRIGGER_OFF;
	effect[1] = static_cast<uint8_t>(active);
	effect[2] = static_cast<uint8_t>(active >> 8u);
	effect[3] = static_cast<uint8_t>(packed);
	effect[4] = static_cast<uint8_t>(packed >> 8u);
	effect[5] = static_cast<uint8_t>(packed >> 16u);
	effect[6] = static_cast<uint8_t>(packed >> 24u);
	effect[9] = frequency;
	return true;
}

static bool trigger_effect_to_dualsense(const PadTriggerEffectCommand& command, uint8_t* effect,
                                        float scale) {
	std::memset(effect, 0, 11);
	effect[0] = DUALSENSE_TRIGGER_OFF;

	uint8_t strengths[10] = {};
	switch (command.mode) {
		case 0: return true;
		case 1:
			if (command.data[0] > 9 || command.data[1] > 8) {
				return false;
			}
			std::fill(strengths + command.data[0], strengths + 10, command.data[1]);
			return trigger_effect_zones(effect, strengths, scale, 0x21);
		case 2: {
			const auto start    = command.data[0];
			const auto end      = command.data[1];
			const auto strength = command.data[2];
			if (start < 2 || start > 7 || end <= start || end > 8 || strength > 8) {
				return false;
			}
			const auto scaled = Scale(strength, scale);
			if (scaled == 0) {
				return true;
			}
			const uint16_t zones = static_cast<uint16_t>((1u << start) | (1u << end));
			effect[0]            = 0x25;
			effect[1]            = static_cast<uint8_t>(zones);
			effect[2]            = static_cast<uint8_t>(zones >> 8u);
			effect[3]            = scaled - 1u;
			return true;
		}
		case 3:
			if (command.data[0] > 9 || command.data[1] > 8) {
				return false;
			}
			std::fill(strengths + command.data[0], strengths + 10, command.data[1]);
			return trigger_effect_zones(effect, strengths, scale, 0x26, command.data[2]);
		case 4: return trigger_effect_zones(effect, command.data, scale, 0x21);
		case 5: {
			const int start          = command.data[0];
			const int end            = command.data[1];
			const int start_strength = command.data[2];
			const int end_strength   = command.data[3];
			if (start > 8 || end <= start || end > 9 || start_strength < 1 || start_strength > 8 ||
			    end_strength < 1 || end_strength > 8) {
				return false;
			}
			for (int i = start; i < 10; i++) {
				const int delta  = (end_strength - start_strength) * (i - start);
				const int length = end - start;
				strengths[i]     = static_cast<uint8_t>(
				    i >= end ? end_strength
				             : start_strength +
				                   (delta + (delta < 0 ? -length / 2 : length / 2)) / length);
			}
			return trigger_effect_zones(effect, strengths, scale, 0x21);
		}
		case 6: return trigger_effect_zones(effect, command.data + 1, scale, 0x26, command.data[0]);
		default: return false;
	}
}

enum TriggerState : int32_t {
	TRIGGER_STATE_OFF               = 0,
	TRIGGER_STATE_FEEDBACK_STANDBY  = 1,
	TRIGGER_STATE_FEEDBACK_ACTIVE   = 2,
	TRIGGER_STATE_WEAPON_STANDBY    = 3,
	TRIGGER_STATE_WEAPON_PULLING    = 4,
	TRIGGER_STATE_WEAPON_FIRED      = 5,
	TRIGGER_STATE_VIBRATION_STANDBY = 6,
	TRIGGER_STATE_VIBRATION_ACTIVE  = 7,
};

constexpr int TRIGGER_PRESSED_MIN = 8;

static int32_t TriggerEffectState(const PadTriggerEffectCommand& command, int value,
                                  int32_t previous) {
	uint8_t effect[11];
	(void)trigger_effect_to_dualsense(command, effect, 1.0f);
	if (effect[0] == DUALSENSE_TRIGGER_OFF) {
		return TRIGGER_STATE_OFF;
	}
	// Trigger positions use nonuniform travel ranges, with endpoints at 0 and 255.
	const int pos = value == 0 ? 0 : value == 255 ? 9 : 1 + value / 32;
	switch (command.mode) {
		case 1: // feedback: resistance from position data[0], strength data[1]
			// A trigger at rest pushes against nothing, even when the zone starts at position 0.
			return value >= TRIGGER_PRESSED_MIN && pos >= command.data[0]
			           ? TRIGGER_STATE_FEEDBACK_ACTIVE
			           : TRIGGER_STATE_FEEDBACK_STANDBY;
		case 2: // weapon: resistance from data[0], released at data[1]
			if (value < command.data[0] * 32) {
				return TRIGGER_STATE_WEAPON_STANDBY;
			}
			return previous == TRIGGER_STATE_WEAPON_FIRED ||
			               value >= std::min(command.data[1] * 32, 254)
			           ? TRIGGER_STATE_WEAPON_FIRED
			           : TRIGGER_STATE_WEAPON_PULLING;
		case 3: // vibration from position data[0], amplitude data[1], frequency data[2]
			return pos >= command.data[0] ? TRIGGER_STATE_VIBRATION_ACTIVE
			                              : TRIGGER_STATE_VIBRATION_STANDBY;
		case 4: // multiple-position feedback: strength per position
			return command.data[pos] != 0 ? TRIGGER_STATE_FEEDBACK_ACTIVE
			                              : TRIGGER_STATE_FEEDBACK_STANDBY;
		case 5: // slope feedback between data[0] and data[1]
			return pos >= command.data[0] && pos < command.data[1] ? TRIGGER_STATE_FEEDBACK_ACTIVE
			                                                       : TRIGGER_STATE_FEEDBACK_STANDBY;
		case 6: // multiple-position vibration: frequency data[0], amplitude per position
			return command.data[1 + pos] != 0 ? TRIGGER_STATE_VIBRATION_ACTIVE
			                                  : TRIGGER_STATE_VIBRATION_STANDBY;
		default: return TRIGGER_STATE_OFF;
	}
}

void Initialize() {
	EXIT_IF(g_players[0] != nullptr);

	for (int i = 0; i < Config::MAX_PLAYERS; i++) {
		g_players[i]       = std::make_unique<GameController>(i, PAD_PORT_TYPE_STANDARD);
		g_special_ports[i] = std::make_unique<GameController>(i, PAD_PORT_TYPE_SPECIAL);
	}
	g_keyboard_player = Config::GetKeyboardPlayer();
	g_steam_order     = PadsJoin() ? SteamPadOrder::Read() : SteamPadOrder();
	RefreshPlayers();
}

void Shutdown() {
	EmergencyShutdown();
	g_players       = {};
	g_special_ports = {};
}

void EmergencyShutdown() {
	Common::LockGuard lock(g_router_mutex);
	DualSenseHaptics::Shutdown();
	std::vector<SDL_Gamepad*> pads;
	for (const auto& [id, player]: g_pad_players) {
		if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id))) {
			// The host does not light the pad again by itself: it keeps its player's colour, not a dark bar (#93).
			StopHostPad(pad, id, player >= 0 ? PLAYER_LIGHT_BARS[static_cast<size_t>(player)] : std::array<uint8_t, 3> {});
			pads.push_back(pad);
		}
	}
	if (!pads.empty()) {
		SDL_Delay(RELEASE_FLUSH_MS);
		for (auto* pad: pads) {
			SDL_CloseGamepad(pad);
		}
	}
	g_pad_players.clear();
	g_pads_heard.clear();
	g_pads_held.clear();
	g_pads_rested.clear();
	g_steam_slots.clear();
	g_pads_pinned.clear();
	g_pads_chosen.clear();
	g_gave_way      = NO_PAD;
	g_first_is_apps = g_taken_back = false;
	g_watches                      = false;
	g_app_is_here                  = false;
	g_seats.clear();
	g_seat_players.clear();
	g_pushed_out     = {NO_PAD, 0};
	g_headset_pad    = NO_PAD;
	g_beside_headset = NO_PAD;
	for (auto& joined: g_joined) {
		joined.store(false, std::memory_order_relaxed);
	}
	for (const auto& player: g_players) {
		if (player != nullptr) {
			player->SetDevices(-1);
		}
	}
}

bool GameController::SetDevices(int active_id, bool carry_output) {
	Common::LockGuard lock(m_mutex);
	if (m_active_id == active_id) {
		return false;
	}
	const auto vibration       = m_vibration;
	const auto vibration_until = m_vibration_until;
	const bool vibration_on    = m_vibration_nonzero;
	const auto lightbar        = m_last_lightbar;
	const bool lightbar_valid  = m_lightbar_valid;
	const auto trigger_effect  = m_trigger_effect;
	if (active_id != HOST_INPUT_CONTROLLER_ID && active_id != -1) {
		if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(active_id));
		    pad != nullptr) {
			for (auto sensor: {SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO}) {
				if (SDL_GamepadHasSensor(pad, sensor) &&
				    !SDL_SetGamepadSensorEnabled(pad, sensor, true)) {
					LOGF("\t enabling controller sensor failed: %s\n", SDL_GetError());
				}
			}
		}
	}

	const bool new_connected = active_id != -1;
	if (!m_connected && new_connected) {
		m_connected_count++;
	}
	m_active_id     = active_id;
	m_connected     = new_connected;
	m_state         = {};
	m_gyro_time     = 0;
	m_gyro_emulation = false;
	m_emulated_time  = 0;
	m_emulated_stick = {128, 128};
	m_emulated_by_pad = false;
	m_stick_in        = {128, 128, 128, 128};
	m_stick_out       = {128, 128, 128, 128};
	m_up_reference_valid = false;
	m_states_num    = 0;
	m_first_state   = 0;
	m_next_touch_id = 1;
	m_vibration          = {};
	m_vibration_until    = 0;
	m_vibration_nonzero  = false;
	m_motors_on          = false;
	m_lightbar_valid     = false;
	m_light_percent      = PadShaping::kLightBright; // as SDL opens a pad
	m_light_level_sent   = false;
	m_trigger_effect     = {};
	m_trigger_state      = {};

	// The game set these for its player, not for a pad, and may never set them again.
	if (carry_output) {
		m_last_lightbar  = lightbar;
		m_lightbar_valid = lightbar_valid;
		m_trigger_effect = trigger_effect;
	}
	auto* pad = active_id != -1 && active_id != HOST_INPUT_CONTROLLER_ID
	                ? SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(active_id))
	                : nullptr;
	if (pad == nullptr) {
		return true;
	}
	if (PadLightPercent(active_id) != m_light_percent) {
		UpdateLight(); // the color and the trigger effects in one go
	} else {
		if (const auto& color = Config::GetControllerColor(); m_lightbar_valid || color) {
			SetHostPadLED(pad, m_lightbar_valid ? m_last_lightbar : *color, m_light_percent);
		}
		if (m_trigger_effect.trigger_mask != 0) {
			(void)SendTriggerEffect(m_trigger_effect);
		}
	}
	if (carry_output) { // (last: a DualSense report without motor bits can end a rumble)
		m_vibration         = vibration;
		m_vibration_until   = vibration_until;
		m_vibration_nonzero = vibration_on;
		if (m_vibration_nonzero) {
			ApplyVibration();
		}
	}
	return true;
}

void GameController::ForgetOutput() {
	Common::LockGuard lock(m_mutex);
	m_vibration         = {};
	m_vibration_until   = 0;
	m_vibration_nonzero = false;
	m_lightbar_valid    = false;
	m_trigger_effect    = {};
}

// Input that changes no button or touch contact updates the newest unread sample, so a burst of
// stick or sensor events between two reads cannot push unread button or touch changes out.
void GameController::AddState() {
	if (m_states_num != 0) {
		const auto newest = (m_first_state + m_states_num - 1) % STATES_MAX;
		auto&      last   = m_states[newest];
		if (!m_obtained[newest] && last.buttons == m_state.buttons &&
		    last.touch[0].down == m_state.touch[0].down &&
		    last.touch[1].down == m_state.touch[1].down) {
			last = m_state;
			return;
		}
	}

	if (m_states_num >= STATES_MAX) {
		m_states_num  = STATES_MAX - 1;
		m_first_state = (m_first_state + 1) % STATES_MAX;
	}

	const auto index  = (m_first_state + m_states_num) % STATES_MAX;
	m_states[index]   = m_state;
	m_obtained[index] = false;
	m_states_num++;
}

void GameController::Button(int id, uint32_t button, bool down) {
	if (id != HOST_INPUT_CONTROLLER_ID && g_pad_replay_live) {
		return;
	}
	Common::LockGuard lock(m_mutex);

	// Keyboard events are routed to the configured player's port.
	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		m_state.time = LibKernel::KernelGetProcessTime();
		PadRecord(m_player, "B 0x%x %d", button, down ? 1 : 0);

		m_state.buttons = down ? m_state.buttons | button : m_state.buttons & ~button;

		AddState();
	}
}

void GameController::Axis(int id, Controller::Axis axis, int value) {
	if (id != HOST_INPUT_CONTROLLER_ID && g_pad_replay_live) {
		return;
	}
	Common::LockGuard lock(m_mutex);

	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		m_state.time = LibKernel::KernelGetProcessTime();

		int axis_id = static_cast<int>(axis);

		EXIT_IF(axis_id < 0 || axis_id >= static_cast<int>(Controller::Axis::AxisMax));
		if (id != HOST_INPUT_CONTROLLER_ID && axis_id < static_cast<int>(m_stick_in.size())) {
			m_stick_in[axis_id] = value;
			if (!(m_gyro_emulation && axis_id >= 2)) {
				// The dead zone is round: one axis moves what the other gives. A pad that gives what it gave before, one at rest
				// above all, leaves the stick to the mouse.
				const int  first = axis_id & ~1;
				const auto stick = StickOfPad(id, first / 2);
				for (int i = 0; i < 2; i++) {
					if (stick[i] != m_stick_out[first + i]) {
						PadRecord(m_player, "A %d %d", first + i, stick[i]);
						m_stick_out[first + i]  = stick[i];
						m_state.axes[first + i] = stick[i];
					}
				}
				AddState();
				return;
			}
		}
		PadRecord(m_player, "A %d %d", axis_id, value);

		if (m_gyro_emulation && (axis == Controller::Axis::RightX || axis == Controller::Axis::RightY)) {
			m_emulated_stick[axis == Controller::Axis::RightY ? 1 : 0] = value;
			m_emulated_by_pad = id != HOST_INPUT_CONTROLLER_ID;
			UpdateEmulatedTilt();
			return;
		}

		m_state.axes[axis_id] = value;

		uint32_t trigger = 0;
		if (axis == Controller::Axis::TriggerLeft) {
			trigger = PAD_BUTTON_L2;
		} else if (axis == Controller::Axis::TriggerRight) {
			trigger = PAD_BUTTON_R2;
		}
		if (trigger != 0) {
			m_state.buttons = value > 0 ? m_state.buttons | trigger : m_state.buttons & ~trigger;
			UpdateTriggerEffectState();
		}

		AddState();
	}
}

std::array<int, 2> GameController::StickOfPad(int id, int stick) const {
	const auto x = static_cast<size_t>(stick) * 2;
	return PadShaping::Stick({m_stick_in[x], m_stick_in[x + 1]}, PadProfiles::StrengthPercent(id, PadProfiles::Strength::StickDeadZone));
}

void GameController::RightStick(int id, int x, int y) {
	if (id != HOST_INPUT_CONTROLLER_ID && g_pad_replay_live) {
		return;
	}
	Common::LockGuard lock(m_mutex);

	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		m_state.time = LibKernel::KernelGetProcessTime();
		PadRecord(m_player, "R %d %d", x, y);
		if (m_gyro_emulation) {
			m_emulated_stick  = {x, y};
			m_emulated_by_pad = id != HOST_INPUT_CONTROLLER_ID;
			UpdateEmulatedTilt();
			return;
		}
		m_state.axes[static_cast<int>(Axis::RightX)] = x;
		m_state.axes[static_cast<int>(Axis::RightY)] = y;
		AddState();
	}
}

void GameController::TouchPad(int id, int finger, bool down, float x, float y, bool click) {
	if (id != HOST_INPUT_CONTROLLER_ID && g_pad_replay_live) {
		return;
	}
	if (finger < 0 || finger >= 2) {
		return;
	}

	Common::LockGuard lock(m_mutex);
	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		auto& touch  = m_state.touch[finger];
		m_state.time = LibKernel::KernelGetProcessTime();
		PadRecord(m_player, "T %d %d %.4f %.4f", finger, down ? 1 : 0, x, y);
		if (down && !touch.down) {
			touch.id        = m_next_touch_id;
			m_next_touch_id = m_next_touch_id == 127 ? 1 : m_next_touch_id + 1;
		}
		touch.down = down;
		touch.x    = static_cast<uint16_t>(std::clamp(x, 0.0f, 1.0f) * TOUCH_PAD_WIDTH);
		touch.y    = static_cast<uint16_t>(std::clamp(y, 0.0f, 1.0f) * TOUCH_PAD_HEIGHT);
		if (id == HOST_INPUT_CONTROLLER_ID && click) {
			m_state.buttons = down ? m_state.buttons | PAD_BUTTON_TOUCH_PAD
			                       : m_state.buttons & ~PAD_BUTTON_TOUCH_PAD;
		}
		AddState();
	}
}

namespace {

using Vec3 = std::array<float, 3>;
using Quat = std::array<float, 4>; // x, y, z, w

Vec3 QuatRotate(const Quat& q, const Vec3& v) {
	const Vec3 t {2.0f * (q[1] * v[2] - q[2] * v[1]), 2.0f * (q[2] * v[0] - q[0] * v[2]),
	              2.0f * (q[0] * v[1] - q[1] * v[0])};
	return {v[0] + q[3] * t[0] + (q[1] * t[2] - q[2] * t[1]),
	        v[1] + q[3] * t[1] + (q[2] * t[0] - q[0] * t[2]),
	        v[2] + q[3] * t[2] + (q[0] * t[1] - q[1] * t[0])};
}

Quat QuatConjugate(const Quat& q) {
	return {-q[0], -q[1], -q[2], q[3]};
}

float Length(const Vec3& v) {
	return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

} // namespace

void GameController::Motion(int id, Sensor sensor, const float* data, uint64_t time_us) {
	Common::LockGuard lock(m_mutex);
	if (id != m_active_id || !m_motion_enabled) {
		return;
	}

	// Convert acceleration to G; angular velocity is already in rad/s.
	if (sensor == Sensor::Accel) {
		for (int i = 0; i < 3; i++) {
			m_state.accel[i] = data[i] / SDL_STANDARD_GRAVITY;
		}
		// Capture gravity near 1 G to limit interference from linear acceleration.
		const float magnitude = Length(m_state.accel);
		if (!m_up_reference_valid && magnitude > 0.9f && magnitude < 1.1f) {
			const Vec3 up {m_state.accel[0] / magnitude, m_state.accel[1] / magnitude,
			               m_state.accel[2] / magnitude};
			m_up_reference       = QuatRotate(m_state.orientation, up);
			m_up_reference_valid = true;
		}
	} else {
		std::copy_n(data, 3, m_state.gyro.begin());
		// Mahony tilt correction; heading is unobservable and reported gyro values stay raw.
		auto        rate      = m_state.gyro;
		const float magnitude = Length(m_state.accel);
		if (m_up_reference_valid && magnitude > 0.8f && magnitude < 1.2f) {
			const Vec3 measured {m_state.accel[0] / magnitude, m_state.accel[1] / magnitude,
			                     m_state.accel[2] / magnitude};
			const Vec3 predicted = QuatRotate(QuatConjugate(m_state.orientation), m_up_reference);
			rate[0] += measured[1] * predicted[2] - measured[2] * predicted[1];
			rate[1] += measured[2] * predicted[0] - measured[0] * predicted[2];
			rate[2] += measured[0] * predicted[1] - measured[1] * predicted[0];
		}
		// Do not extrapolate a single sample across lost reports (e.g. loss of window focus).
		constexpr uint64_t max_gyro_interval_us = 100000;
		if (m_gyro_time != 0 && time_us > m_gyro_time &&
		    time_us - m_gyro_time <= max_gyro_interval_us) {
			const float dt         = static_cast<float>(time_us - m_gyro_time) * 0.000001f;
			const float speed      = Length(rate);
			const float half_angle = speed * dt * 0.5f;
			const float scale      = speed > 0.0f ? std::sin(half_angle) / speed : 0.0f;
			const float x          = rate[0] * scale;
			const float y          = rate[1] * scale;
			const float z          = rate[2] * scale;
			const float w          = std::cos(half_angle);
			const auto  q          = m_state.orientation;
			// Accumulate body-local rotation relative to connection / orientation reset.
			m_state.orientation = {q[3] * x + q[0] * w + q[1] * z - q[2] * y,
			                       q[3] * y - q[0] * z + q[1] * w + q[2] * x,
			                       q[3] * z + q[0] * y - q[1] * x + q[2] * w,
			                       q[3] * w - q[0] * x - q[1] * y - q[2] * z};
			float length        = 0.0f;
			for (float value: m_state.orientation) {
				length += value * value;
			}
			length = std::sqrt(length);
			for (float& value: m_state.orientation) {
				value /= length;
			}
		}
		m_gyro_time = time_us;
	}
	m_state.time = LibKernel::KernelGetProcessTime();
	AddState();
}

void GameController::SetMotionSensorState(bool enable) {
	Common::LockGuard lock(m_mutex);
	if (m_motion_enabled != enable) {
		m_motion_enabled     = enable;
		m_gyro_time          = 0;
		m_state.accel        = {0.0f, 1.0f, 0.0f};
		m_state.gyro         = {};
		m_up_reference_valid = false;
		m_state.time         = LibKernel::KernelGetProcessTime();
		AddState();
	}
}

static Quat QuatMultiply(const Quat& a, const Quat& b) {
	return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
	        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
	        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
	        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

void GameController::UpdateEmulatedTilt() {
	constexpr float max_angle = 0.7853982f; // 45 degrees at full stick deflection
	const auto      angle     = [](int value) {
        return std::clamp((value - 128) / 127.0f, -1.0f, 1.0f) * max_angle;
	};
	const float roll  = angle(m_emulated_stick[0]);
	const float pitch = angle(m_emulated_stick[1]);

	const Quat q_pitch {std::sin(pitch * 0.5f), 0.0f, 0.0f, std::cos(pitch * 0.5f)};
	const Quat q_roll {0.0f, 0.0f, std::sin(-roll * 0.5f), std::cos(-roll * 0.5f)};
	Quat       q = QuatMultiply(q_roll, q_pitch);

	const uint64_t now = LibKernel::KernelGetProcessTime();
	Vec3           rate {};
	if (m_emulated_time != 0 && now > m_emulated_time) {
		const float dt = std::clamp(static_cast<float>(now - m_emulated_time) * 0.000001f,
		                            0.001f, 0.1f);
		auto delta = QuatMultiply(QuatConjugate(m_state.orientation), q);
		if (delta[3] < 0.0f) {
			for (auto& v: delta) {
				v = -v;
			}
		}
		rate = {2.0f * delta[0] / dt, 2.0f * delta[1] / dt, 2.0f * delta[2] / dt};
	}
	m_emulated_time = now;

	m_state.time        = now;
	m_state.orientation = q;
	m_state.accel       = QuatRotate(QuatConjugate(q), {0.0f, 1.0f, 0.0f});
	m_state.gyro        = rate;
	AddState();
	// Angular velocity is only nonzero while the tilt changes.
	m_state.gyro = {};
}

void GameController::ToggleGyroEmulation(int id) {
	Common::LockGuard lock(m_mutex);
	if (id != HOST_INPUT_CONTROLLER_ID && id != m_active_id) {
		return;
	}
	// Pads with a real gyroscope report it directly.
	if (m_active_id != HOST_INPUT_CONTROLLER_ID) {
		auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
		if (pad != nullptr && SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO)) {
			return;
		}
	}

	m_gyro_emulation = !m_gyro_emulation;
	m_emulated_time  = 0;
	m_state.time     = LibKernel::KernelGetProcessTime();
	if (m_gyro_emulation) {
		const std::array<int, 2> now {m_state.axes[static_cast<int>(Axis::RightX)], m_state.axes[static_cast<int>(Axis::RightY)]};
		m_emulated_by_pad = now[0] == m_stick_out[static_cast<int>(Axis::RightX)] && now[1] == m_stick_out[static_cast<int>(Axis::RightY)];
		m_emulated_stick  = now;
		if (m_emulated_by_pad) { // (the tilt has no dead zone)
			m_emulated_stick = {m_stick_in[static_cast<int>(Axis::RightX)], m_stick_in[static_cast<int>(Axis::RightY)]};
		}
		m_state.axes[static_cast<int>(Axis::RightX)] = 128;
		m_state.axes[static_cast<int>(Axis::RightY)] = 128;
		UpdateEmulatedTilt();
	} else {
		m_state.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
		m_state.accel       = {0.0f, 1.0f, 0.0f};
		m_state.gyro        = {};
		if (m_emulated_by_pad) {
			m_stick_in[static_cast<int>(Axis::RightX)] = m_emulated_stick[0];
			m_stick_in[static_cast<int>(Axis::RightY)] = m_emulated_stick[1];
		}
		const auto pads  = StickOfPad(m_active_id, 1);
		const auto stick = m_emulated_by_pad ? pads : m_emulated_stick; // (the mouse has no dead zone)
		m_stick_out[static_cast<int>(Axis::RightX)]  = pads[0];
		m_stick_out[static_cast<int>(Axis::RightY)]  = pads[1];
		m_state.axes[static_cast<int>(Axis::RightX)] = stick[0];
		m_state.axes[static_cast<int>(Axis::RightY)] = stick[1];
		AddState();
	}
	LOGF("Emulated gyro tilt: %s\n", m_gyro_emulation ? "enabled" : "disabled");
}

void GameController::ResetOrientation() {
	Common::LockGuard lock(m_mutex);
	m_state.orientation  = {0.0f, 0.0f, 0.0f, 1.0f};
	m_gyro_time          = 0;
	m_up_reference_valid = false;
	m_state.time        = LibKernel::KernelGetProcessTime();
	AddState();
}

void GameController::ResetInputState() {
	Common::LockGuard lock(m_mutex);
	m_state.buttons = 0;
	std::fill_n(m_state.axes, 4, 128);
	m_stick_in.fill(128);
	m_stick_out.fill(128);
	std::fill_n(m_state.axes + 4, 2, 0);
	UpdateTriggerEffectState();
	for (auto& touch: m_state.touch) {
		touch = {};
	}
	m_state.time    = LibKernel::KernelGetProcessTime();
	m_states_num    = 0;
	m_first_state   = 0;
	m_next_touch_id = 1;
	AddState();
}

// `light`: the colour the pad is left with; dark when another player's port takes it over right away.
static void StopHostPad(SDL_Gamepad* pad, int id, const std::array<uint8_t, 3>& light) {
	if (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
		DualSenseEffects effect {};
		effect.enable_bits     = 0x0c;
		effect.right_trigger[0] = DUALSENSE_TRIGGER_OFF;
		effect.left_trigger[0]  = DUALSENSE_TRIGGER_OFF;
		const bool dimmed       = PadShaping::DualSenseLightLevel(PadLightPercent(id)) != 0;
		effect.enable_bits3     = dimmed ? 0x01 : 0x00; // whoever has the pad next gets it bright, as it was
		(void)SDL_SendGamepadEffect(pad, &effect, dimmed ? static_cast<int>(sizeof(effect)) : DUALSENSE_TRIGGERS_SIZE);
	}
	(void)SDL_RumbleGamepad(pad, 0, 0, 0);
	SetHostPadLED(pad, light, PadShaping::kLightBright);
}

void GameController::SetVibration(uint8_t large_motor, uint8_t small_motor) {
	Common::LockGuard lock(m_mutex);
	if (large_motor == 0 && small_motor == 0 && !m_vibration_nonzero) {
		m_vibration       = {0, 0};
		m_vibration_until = 0;
		return;
	}
	if (m_vibration[0] != large_motor || m_vibration[1] != small_motor) {
		PadRecord(m_player, "V %d %d", static_cast<int>(large_motor), static_cast<int>(small_motor));
	}
	m_vibration         = {large_motor, small_motor};
	m_vibration_until   = (large_motor != 0 || small_motor != 0) ? (SDL_GetTicks() + RUMBLE_DURATION_MS) : 0;
	m_vibration_nonzero = (large_motor != 0 || small_motor != 0);
	ApplyVibration();
}

void GameController::ApplyVibration() {
	const auto now = SDL_GetTicks();
	const auto duration =
	    m_vibration_until > now ? static_cast<uint32_t>(m_vibration_until - now) : 0;
	const auto scale       = duration != 0 ? GetPadSettingScale(Setting::VibrationIntensity, m_active_id) : 0.0f;
	const auto large_motor = Scale(m_vibration[0], scale);
	const auto small_motor = Scale(m_vibration[1], scale);
	// A Steam Controller (2026) whose grips play this player's haptics: its rumble would fight them meanwhile. A rumble
	// already running is stopped, though: SDL repeats a Steam Controller's last rumble every 40 ms until its duration
	// (65 s here) ends, so a stop dropped here kept the motors going after the game had stopped them (in its menus).
	if (m_active_id != HOST_INPUT_CONTROLLER_ID && SteamGrip::Busy(m_active_id)) {
		if (m_motors_on) {
			if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id)); pad != nullptr) {
				(void)SDL_RumbleGamepad(pad, 0, 0, 0);
			}
			m_motors_on = false;
		}
		return;
	}
	// The DualSense haptics backend drives a single pad, so only player 1 uses it.
	if (m_player == 0 &&
	    DualSenseHaptics::SetVibration(m_active_id, large_motor, small_motor, duration)) {
		return;
	}

	if (m_active_id == HOST_INPUT_CONTROLLER_ID) {
		return;
	}

	auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	if (pad == nullptr) {
		return;
	}

	const auto large = static_cast<uint16_t>(large_motor * 0x101U);
	const auto small = static_cast<uint16_t>(small_motor * 0x101U);
	if (!SDL_RumbleGamepad(pad, large, small, duration)) {
		LOGF("\t rumble failed: %s\n", SDL_GetError());
	} else {
		m_motors_on = large != 0 || small != 0;
	}
}

int GameController::GetActiveControllerId() {
	Common::LockGuard lock(m_mutex);
	return m_active_id;
}

void GameController::SetLightBar(uint8_t r, uint8_t g, uint8_t b) {
	Common::LockGuard lock(m_mutex);
	ApplyLightBar({r, g, b}, "L");
}

void GameController::ResetLightBar() {
	Common::LockGuard lock(m_mutex);
	ApplyLightBar(PLAYER_LIGHT_BARS[static_cast<size_t>(m_player)], "L reset");
}

// Caller holds m_mutex. The light with the brightness in the pad's profile, when that is another one than it was sent
// with. A pad no color has been set on shows its player's.
void GameController::UpdateLight() {
	const int percent = PadLightPercent(m_active_id);
	if (percent == m_light_percent) {
		return;
	}
	m_light_percent = percent;
	auto* pad       = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	if (pad == nullptr) {
		return;
	}
	const auto& fixed = Config::GetControllerColor();
	SetHostPadLED(pad, m_lightbar_valid ? m_last_lightbar : fixed ? *fixed : PLAYER_LIGHT_BARS[static_cast<size_t>(m_player)],
	              percent);
	if (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
		auto effect         = m_trigger_effect;
		effect.trigger_mask = 0x03;
		(void)SendTriggerEffect(effect); // carries the player lights' level
	}
}

void GameController::RefreshLight() {
	Common::LockGuard lock(m_mutex);
	UpdateLight();
}

// Caller holds m_mutex. A color set in the settings wins over the title's. The state is the player's: kept without a pad,
// for the one it gets, while the player takes part (PadsJoin); with KYTY_PAD_PLAYERS=all a change of pad drops it
// (SetDevices without carry_output).
void GameController::ApplyLightBar(std::array<uint8_t, 3> rgb, const char* record) {
	if (const auto& color = Config::GetControllerColor()) {
		rgb = *color;
	}
	UpdateLight(); // (the same color again after a change of the brightness)
	if (m_lightbar_valid && m_last_lightbar == rgb) {
		return;
	}
	PadRecord(m_player, "%s %d %d %d", record, rgb[0], rgb[1], rgb[2]);
	m_last_lightbar  = rgb;
	m_lightbar_valid = true;
	if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	    pad != nullptr) {
		SetHostPadLED(pad, rgb, m_light_percent);
	}
}

bool GameController::SetTriggerEffect(const PadTriggerEffectParam& param) {
	Common::LockGuard lock(m_mutex);
	for (int i = 0; i < 2; i++) {
		if ((param.trigger_mask & (1u << i)) != 0) {
			const auto& c = param.command[i];
			PadRecord(m_player, "E %d %u %u %u %u %u %u %u %u %u %u %u", i, c.mode, c.data[0], c.data[1], c.data[2],
			          c.data[3], c.data[4], c.data[5], c.data[6], c.data[7], c.data[8], c.data[9]);
		}
	}
	if (!SendTriggerEffect(param)) {
		return false;
	}
	for (int i = 0; i < 2; i++) {
		if ((param.trigger_mask & (1u << i)) != 0) {
			m_trigger_effect.trigger_mask |= static_cast<uint8_t>(1u << i);
			m_trigger_effect.command[i] = param.command[i];
		}
	}
	UpdateTriggerEffectState();
	return true;
}

void GameController::GetTriggerEffectState(PadTriggerEffectStateInformation* info) {
	Common::LockGuard lock(m_mutex);
	*info = m_trigger_state;
}

void GameController::UpdateTriggerEffectState() {
	// Track every input event so a weapon remains fired even when the game polls after release
	// starts. The pull is the one the title reads (behind the profile's start and end, and the mapping's L2@128), so
	// the state fits it; the resistance itself is where the pad has it.
	const auto before = m_trigger_state;
	for (int i = 0; i < 2; i++) {
		m_trigger_state.state[i] = TriggerEffectState(
		    m_trigger_effect.command[i], m_state.axes[static_cast<int>(Axis::TriggerLeft) + i],
		    m_trigger_state.state[i]);
	}
	if (before.state[0] != m_trigger_state.state[0] || before.state[1] != m_trigger_state.state[1]) {
		PadRecord(m_player, "S %d %d", m_trigger_state.state[0], m_trigger_state.state[1]);
	}
}

bool GameController::SendTriggerEffect(const PadTriggerEffectParam& param) {
	if ((param.trigger_mask & ~0x03u) != 0) {
		return false;
	}

	DualSenseEffects effect {};
	const auto       scale = GetPadSettingScale(Setting::TriggerEffectIntensity, m_active_id);
	if ((param.trigger_mask & 0x01u) != 0) {
		effect.enable_bits |= 0x08;
		if (!trigger_effect_to_dualsense(param.command[0], effect.left_trigger, scale)) {
			return false;
		}
	}
	if ((param.trigger_mask & 0x02u) != 0) {
		effect.enable_bits |= 0x04;
		if (!trigger_effect_to_dualsense(param.command[1], effect.right_trigger, scale)) {
			return false;
		}
	}
	if (effect.enable_bits == 0) {
		return true;
	}

	auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	if (pad != nullptr && SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
		// The player lights' level goes with the triggers', in every report once it has been in one: SDL lets a waiting
		// report be replaced by the next with the same enable bits, and its byte is not among those compared.
		effect.light_level = PadShaping::DualSenseLightLevel(PadLightPercent(m_active_id));
		m_light_level_sent = m_light_level_sent || effect.light_level != 0;
		effect.enable_bits3 = m_light_level_sent ? 0x01 : 0x00;
		(void)SDL_SendGamepadEffect(pad, &effect, m_light_level_sent ? static_cast<int>(sizeof(effect)) : DUALSENSE_TRIGGERS_SIZE);
	}
	return true;
}

void GameController::GetConnectionInfo(bool* flag, int* count) {
	EXIT_IF(flag == nullptr);
	EXIT_IF(count == nullptr);

	Common::LockGuard lock(m_mutex);

	*flag  = m_connected;
	*count = m_connected_count;
}

void GameController::ReadState(ControllerState* state, bool* flag, int* count) {
	EXIT_IF(flag == nullptr);
	EXIT_IF(count == nullptr);
	EXIT_IF(state == nullptr);

	Common::LockGuard lock(m_mutex);

	*flag  = m_connected;
	*count = m_connected_count;
	*state = m_state;
}

int GameController::ReadStates(ControllerState* states, int states_num, bool* flag, int* count) {
	EXIT_IF(flag == nullptr);
	EXIT_IF(count == nullptr);
	EXIT_IF(states == nullptr);
	EXIT_IF(states_num < 1 || states_num > STATES_MAX);

	Common::LockGuard lock(m_mutex);

	*flag  = m_connected;
	*count = m_connected_count;

	int ret_num = 0;

	if (m_connected) {
		if (m_states_num != 0) {
			for (uint32_t i = 0; i < m_states_num; i++) {
				if (ret_num >= states_num) {
					break;
				}
				auto index = (m_first_state + i) % STATES_MAX;
				if (!m_obtained[index]) {
					m_obtained[index] = true;

					states[ret_num++] = m_states[index];
				}
			}
		}
	}

	return ret_num;
}

// Keep every opened pad, including those waiting for a free player slot.
// Caller holds g_router_mutex.
static void RefreshPlayers(bool carry_output, int switched_on) {
	g_router_revision.fetch_add(1, std::memory_order_acq_rel);
	std::array<bool, Config::MAX_PLAYERS> taken {};
	const int keyboard = KeyboardPlayer();
	if (g_keyboard_player != 0) {
		taken[keyboard] = true;
	}
	for (auto& [id, player]: g_pad_players) {
		if (g_keyboard_player != 0 && player == keyboard) {
			player       = -1;
			g_pushed_out = {id, keyboard};
		}
		if (player >= 0) {
			taken[player] = true;
		}
		if (player == 0 && PadIsChosen(id)) {
			g_first_is_apps = true;
			g_taken_back    = false;
		}
	}
	taken[0] = taken[0] || g_first_is_apps;
	if (PadsJoin()) {
		for (int player = 1; player < Config::MAX_PLAYERS; player++) {
			taken[player] = taken[player] || !g_joined[player].load(std::memory_order_relaxed);
		}
	}
	for (auto& [id, player]: g_pad_players) {
		if (player >= 0 || (PadsJoin() && id != switched_on) || IsSense(id) || Watches(id)) {
			continue;
		}
		const auto free = std::find(taken.begin(), taken.end(), false);
		if (free != taken.end()) {
			player = static_cast<int>(free - taken.begin());
			*free  = true;
			LOGF("Controller %d assigned to player %d\n", id, player + 1);
		}
	}
	std::array<int, Config::MAX_PLAYERS> active;
	active.fill(-1);
	active[keyboard] = HOST_INPUT_CONTROLLER_ID;
	for (const auto& [id, player]: g_pad_players) {
		if (player >= 0) {
			active[player] = id;
		}
	}
	// Stop old owners before configuring new owners of the same physical pad.
	for (int player = 0; player < Config::MAX_PLAYERS; player++) {
		const int previous = g_players[player]->GetActiveControllerId();
		if (previous != active[player]) {
			if (player == 0) {
				(void)DualSenseHaptics::SetVibration(previous, 0, 0, 0);
			}
			if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(previous))) {
				StopHostPad(pad, previous);
			}
		}
	}
	for (int player = 0; player < Config::MAX_PLAYERS; player++) {
		if (g_players[player]->SetDevices(active[player], carry_output)) {
			BringHeld(*g_players[player], active[player]);
			if (player == keyboard && active[player] != HOST_INPUT_CONTROLLER_ID) { // (it plays along with that pad)
				BringHeld(*g_players[player], HOST_INPUT_CONTROLLER_ID);
			}
		}
		if (PadsJoin() && !HasPlayerJoined(player)) {
			g_players[player]->ForgetOutput();
		}
	}
	PublishPadPorts();
}

// The keyboard has player 1 to itself (keyboard player setting 1): no pad can take it.
static bool KeyboardOwnsPlayerOne() {
	return g_keyboard_player == 1;
}

static auto PadOf(int player) {
	return std::find_if(g_pad_players.begin(), g_pad_players.end(), [player](const auto& pad) { return pad.second == player; });
}

// Player 1 has lost the pad of a headset, or the app has gone: the one that lay beside it goes on, else, unless the place is an app's, who gave way to it. Not one that is another player by
// now, unless all are players without having asked for it. Caller holds g_router_mutex.
static void GiveBackPlayerOne() {
	for (int* const from: {&g_beside_headset, &g_gave_way}) {
		if (from == &g_gave_way && g_first_is_apps) {
			return;
		}
		const int other = std::exchange(*from, NO_PAD);
		if (other == HOST_INPUT_CONTROLLER_ID) {
			g_keyboard_player = 1;
			std::fprintf(stderr, "pad: the keyboard is player 1 again\n");
			return;
		}
		const auto pad = std::find_if(g_pad_players.begin(), g_pad_players.end(), [other](const auto& p) { return p.first == other; });
		if (pad != g_pad_players.end() && (pad->second < 0 || !PadsJoin())) {
			pad->second = 0;
			std::fprintf(stderr, "pad: controller %d is player 1 again\n", other);
			return;
		}
	}
}

static bool PadPut(int id, int player);

// A pad of an app gets the place that was chosen there: 0, player 1, from whoever has it, also from one that was put there in the menu, for this choice is the newer one; he has no pad then,
// and gets the place back (GiveBackPlayerOne). 1, player 2, only when nobody plays there. False: somebody does. Caller holds g_router_mutex, and refreshes the players.
static bool GiveChosen(int id, int player) {
	const auto holder = PadOf(player), first = PadOf(0);
	if (holder != g_pad_players.end() && holder->first == id) {
		return true;
	}
	if (player != 0) {
		if (holder != g_pad_players.end() || (g_keyboard_player != 0 && player == KeyboardPlayer())) {
			return false;
		}
		if (std::exchange(g_first_is_apps, false)) { // until now
			if (first != g_pad_players.end() && PadIsChosen(first->first)) {
				first->second    = -1;
				g_beside_headset = NO_PAD;
			}
			if (PadOf(0) == g_pad_players.end()) {
				GiveBackPlayerOne();
			}
		}
		(void)PadPut(id, player);
		std::fprintf(stderr, "pad: controller %d is player %d now (chosen at the app)\n", id, player + 1);
		return true;
	}
	int before = NO_PAD;
	if (KeyboardOwnsPlayerOne()) { // it is shared with player 1 meanwhile
		before            = HOST_INPUT_CONTROLLER_ID;
		g_keyboard_player = 0;
	} else if (first != g_pad_players.end()) {
		before = first->first;
		if (before == g_headset_pad && !PadIsPinned(before)) { // they are in the same hands, and take turns (ClaimPlayerOneIfSilent)
			g_gave_way       = g_beside_headset != NO_PAD ? g_beside_headset : g_gave_way;
			g_beside_headset = id;
			g_first_is_apps  = true;
			return true;
		}
		first->second = -1;
	}
	(void)PadPut(id, 0);
	g_gave_way = before != NO_PAD ? before : g_gave_way; // (the app had the place already: who gave way to it still waits)
	g_pads_heard.insert(id); // (nobody takes it over as one that is never used)
	std::fprintf(stderr, "pad: controller %d is player 1 now (chosen at the app)%s\n", id, before == NO_PAD ? "" : before == HOST_INPUT_CONTROLLER_ID ? ", in place of the keyboard" : fmt::format(", in place of controller {}", before).c_str());
	return true;
}

// The place of a far pad that has just come. False: the one that was chosen has somebody else. Caller holds g_router_mutex, and refreshes the players.
static bool SeatFarPad(int id, int seat, const FarPad::Choice& choice) {
	auto& mine = g_pad_players.back().second; // (nothing below adds or removes a pad)
	if (choice.player == 0) {
		mine = seat != 0 ? SeatPlayer(seat) : -1;
		return true;
	}
	const bool alone = g_pads_chosen.empty();
	g_pads_chosen.push_back(id); // removed in PadForget
	if (std::exchange(g_choice, choice.number) != choice.number) {
		g_seat_players.erase(seat); // the choice is newer than the place it had
		g_taken_back = false;
		g_watches    = choice.player == FarPad::WATCHES;
		if (g_watches) {
			ForgetSeats();
		}
	}
	// (who watches has asked for no place, but this pad may have joined before it went)
	const bool watches = choice.player == FarPad::WATCHES;
	const int  player  = watches ? 0 : choice.player - 1;
	// The app's first one, or the one that had the place and is back: it may be somebody else's meanwhile. Or any of them, while the place is the app's and has no pad: it is the same player.
	const auto before = g_seat_players.find(seat);
	const auto holder = PadOf(player);
	const bool ours   = holder != g_pad_players.end() && PadIsChosen(holder->first);
	const bool waits  = player == 0 && !watches && g_first_is_apps && holder == g_pad_players.end();
	const bool had    = (before != g_seat_players.end() ? before->second == player : alone && !watches) && !(player == 0 && g_taken_back);
	if (!ours && (waits || had)) {
		g_seat_players.erase(seat);
		return GiveChosen(id, player);
	}
	mine = SeatPlayer(seat);
	if (mine < 0 && player == 0 && !watches && g_first_is_apps && holder != g_pad_players.end() && holder->first == g_headset_pad && g_beside_headset == NO_PAD) {
		g_beside_headset = id; // whoever wears it takes this one in his hands as well
	}
	return true;
}

void Connect(int id) {
	const auto far     = FarPads::Find(id);
	bool       refused = false;
	bool       nobodys = false; // it was, when its connection was lost: it does not slip into the place of another pad that is not back yet
	{
		Common::LockGuard lock(g_router_mutex);
		if (std::any_of(g_pad_players.begin(), g_pad_players.end(),
		                [id](const auto& pad) { return pad.first == id; })) {
			return;
		}
		if (far != nullptr && FarPads::Find(id) != far) {
			return; // it has been pulled out since, and its app may have gone (AppPlayer): nobody would take the place from it again
		}
		g_pad_players.emplace_back(id, -1);
		if (far != nullptr && far->Now().headset) {
			g_headset_pad = id;
			PadProfiles::NoteHeadset(id, far->HandsKind());
		} else if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
			PadProfiles::NotePad(id, SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad), SDL_GetGamepadType(pad));
			if (far == nullptr) { // (Steam knows only those of this machine)
				g_steam_slots[id] = g_steam_order.SlotOf(SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad)); // removed in PadForget
			}
		}
		if (far != nullptr) {
			const int seat = far->Seat();
			if (seat != 0) {
				const auto before = g_seat_players.find(seat);
				g_seats[id]       = seat; // removed in PadForget
				nobodys           = before != g_seat_players.end() && before->second < 0;
			}
			refused = !SeatFarPad(id, seat, far->Chosen());
		}
		// At the start: the pads come in one by one, in no order that means anything.
		auto first = PadOf(0);
		const auto slot = [](int pad) {
			const auto it = g_steam_slots.find(pad);
			return it != g_steam_slots.end() ? it->second : SteamPadOrder::UNKNOWN;
		};
		if (g_pads_heard.empty() && first != g_pad_players.end() && !PadIsPinned(first->first) && slot(id) < slot(first->first)) {
			std::fprintf(stderr, "pad: controller %d is player 1 before controller %d, as in Steam (slot %d)\n", id, first->first, slot(id));
			first->second               = -1;
			g_pad_players.back().second = 0;
		}
		RefreshPlayers(PadsJoin(), refused || nobodys ? NO_PAD : id);
	}
	if (refused) { // (what it does then is not this lock's business)
		far->NoPlace();
	}
}

// He only looks on from now on: whoever gave way to him goes on, and his pads have no player. Caller holds g_router_mutex, and refreshes the players.
static void AppWatches() {
	ForgetSeats();
	for (auto& [id, player]: g_pad_players) {
		if (PadIsChosen(id) && player >= 0) {
			g_joined[static_cast<size_t>(player)].store(false, std::memory_order_relaxed); // (player 1's is not asked for)
			player = -1;
		}
	}
	if (std::exchange(g_first_is_apps, false) && PadOf(0) == g_pad_players.end()) {
		g_beside_headset = NO_PAD;
		GiveBackPlayerOne();
	}
	std::fprintf(stderr, "pad: the app only watches, and its controllers have no player\n");
}

bool PadWatches(int id) {
	if (!g_watches) { // (asked with every event of every pad)
		return false;
	}
	Common::LockGuard lock(g_router_mutex);
	return Watches(id);
}

void HeadsetHandsChanged() {
	Common::LockGuard lock(g_router_mutex); // (as in Connect: whichever of the two is later asks for the kind later)
	if (const auto far = FarPads::Find(g_headset_pad); far != nullptr) {
		PadProfiles::NoteHeadset(g_headset_pad, far->HandsKind());
	}
}

void PadChosen() {
	std::shared_ptr<FarPad> far;
	{
		Common::LockGuard lock(g_router_mutex);
		if (g_pads_chosen.empty()) {
			return; // (the first one that comes is asked)
		}
		far               = FarPads::Find(g_pads_chosen.front());
		const auto choice = far != nullptr ? far->Chosen() : FarPad::Choice {};
		if (choice.player == 0 || std::exchange(g_choice, choice.number) == choice.number) {
			return;
		}
		g_taken_back = false;
		g_watches    = choice.player == FarPad::WATCHES;
		if (g_watches) {
			AppWatches();
			RefreshPlayers(true);
			return;
		}
		int id = g_pads_chosen.front();
		for (const int other: {1, 0}) { // the one that has a place that can be chosen, player 1's before all
			if (const auto pad = PadOf(other); pad != g_pad_players.end() && PadIsChosen(pad->first)) {
				id = pad->first;
			}
		}
		if (GiveChosen(id, choice.player - 1)) {
			RefreshPlayers(true);
			return;
		}
	}
	far->NoPlace();
}

// The pad is not there any more. Caller holds g_router_mutex, and refreshes the players.
static void TakeOut(int id) {
	if (const auto seat = g_seats.find(id); seat != g_seats.end()) {
		for (const auto& [pad, player]: g_pad_players) {
			if (pad == id) {
				g_seat_players[seat->second] = player;
			}
		}
	}
	if (const auto first = PadOf(0); first != g_pad_players.end() && first->first == id && id == g_headset_pad && !PadIsChosen(id)) {
		GiveBackPlayerOne();
	}
	std::erase_if(g_pad_players, [id](const auto& pad) { return pad.first == id; });
	PadForget(id);
}

void AppPlayer(int player, uint32_t choice) {
	Common::LockGuard lock(g_router_mutex);
	if (player == 0) {
		// Its pads have been pulled out, and the window's thread may hear of that only later, when another app has pads here already. So they end now, and that one inherits nothing
		// of this one's end; Disconnect finds nothing of them.
		const auto gone    = g_pads_chosen;
		bool       changes = !gone.empty();
		for (const int id: gone) {
			TakeOut(id);
		}
		g_app_is_here    = false;
		g_first_is_apps  = false;
		const auto first = PadOf(0);
		if (g_gave_way != NO_PAD && first == g_pad_players.end() && !KeyboardOwnsPlayerOne()) {
			GiveBackPlayerOne();
			changes = true;
		} else if (first == g_pad_players.end() || first->first != g_headset_pad) { // (else it goes when that one does)
			g_gave_way = NO_PAD;
		}
		if (changes) {
			RefreshPlayers(PadsJoin());
		}
		return;
	}
	const bool was_here = std::exchange(g_app_is_here, true);
	if (!g_pads_chosen.empty()) {
		return; // (PadChosen does it)
	}
	const bool places = g_first_is_apps || !g_seat_players.empty(); // that wait for its pads
	if (player == FarPad::WATCHES) {
		if (std::exchange(g_choice, choice) != choice) { // (the same: its connection was lost, and he keeps them)
			g_taken_back = false;
			g_watches    = true;
			AppWatches();
			if (places) {
				RefreshPlayers(PadsJoin());
			}
		}
	} else if (player == 1) {
		if (was_here && places && !g_first_is_apps) { // he was another one until now. (At first it may be another app than the one whose places wait: those stay.)
			ForgetSeats();
			RefreshPlayers(PadsJoin());
		}
	} else if (std::exchange(g_first_is_apps, false) && PadOf(0) == g_pad_players.end()) {
		GiveBackPlayerOne();
		RefreshPlayers(PadsJoin());
	}
}

int AppPlays(int player, uint32_t choice) {
	Common::LockGuard lock(g_router_mutex);
	if (choice != g_choice || (g_pads_chosen.empty() && g_seat_players.empty())) {
		return std::max(player, 0); // no pad of his has come since
	}
	if (g_first_is_apps) {
		return 1;
	}
	int first = Config::MAX_PLAYERS;
	for (const auto& [id, its]: g_pad_players) {
		first = its >= 0 && PadIsChosen(id) ? std::min(first, its) : first;
	}
	for (const auto& [seat, its]: g_seat_players) { // (player 1's place he gets from whoever has it, as SeatFarPad says)
		first = its >= 0 && (PlaceWaits(its) || (its == 0 && player == 1 && !g_taken_back)) ? std::min(first, its) : first;
	}
	return first < Config::MAX_PLAYERS ? first + 1 : 0;
}

bool PlayerOneIsApps() {
	Common::LockGuard lock(g_router_mutex);
	return g_first_is_apps;
}

void Disconnect(int id) {
	Common::LockGuard lock(g_router_mutex);
	TakeOut(id);
	PadProfiles::ForgetPad(id);
	SteamGrip::Forget(id);
	RefreshPlayers(PadsJoin());
}

void CycleKeyboardPlayer() {
	Common::LockGuard lock(g_router_mutex);
	g_keyboard_player = (g_keyboard_player + 1) % (Config::MAX_PLAYERS + 1);
	g_gave_way        = g_gave_way == HOST_INPUT_CONTROLLER_ID ? NO_PAD : g_gave_way; // (this choice is the newer one)
	if (KeyboardOwnsPlayerOne()) {
		g_first_is_apps = false;
		g_taken_back    = true;
	}
	if (PadsJoin() && g_pushed_out.first != NO_PAD) {
		const auto [id, player] = g_pushed_out;
		g_pushed_out            = {NO_PAD, 0};
		const bool free = std::none_of(g_pad_players.begin(), g_pad_players.end(), [player = player](const auto& p) { return p.second == player; });
		for (auto& pad: g_pad_players) {
			if (pad.first == id && pad.second < 0 && free && (player == 0 || g_joined[player].load(std::memory_order_relaxed))) {
				pad.second = player;
			}
		}
	}
	RefreshPlayers(PadsJoin());
	if (g_keyboard_player == 0) {
		LOGF("Keyboard shared with player 1\n");
	} else {
		LOGF("Keyboard assigned to player %u\n", g_keyboard_player);
	}
}

// Pads that have been used: a button, or a stick (AxisUsed). A pad that never is (Steam Input's virtual pad while Kyty is
// not a Steam game, a wireless adapter that shows a pad nobody holds, a second pad left on the table) must not keep
// player 1: the first pad used while player 1's pad has stayed silent takes player 1 over. Caller holds g_router_mutex.
// (g_pads_heard is declared with the router state; a pad leaves it when it disconnects.)
static void ClaimPlayerOneIfSilent(int id) {
	if (id == HOST_INPUT_CONTROLLER_ID || IsSense(id) || Watches(id)) {
		return;
	}
	const bool first_use = g_pads_heard.insert(id).second;
	auto self  = std::find_if(g_pad_players.begin(), g_pad_players.end(), [id](const auto& p) { return p.first == id; });
	auto first = std::find_if(g_pad_players.begin(), g_pad_players.end(), [](const auto& p) { return p.second == 0; });
	// Who wears the headset is player 1, with its controllers in the hands or with the pad that was used before them: one of the two lies on the table, and the
	// one that is used has the place. A pad that was put there in the menu keeps it.
	// Where a place was chosen for them they take turns only with the other pads of that app.
	if (self != g_pad_players.end() && first != g_pad_players.end() && self != first && !PadIsPinned(first->first) && (!PadsJoin() || self->second < 0) &&
	    ((id == g_headset_pad && (!PadIsChosen(id) || PadIsChosen(first->first))) || (first->first == g_headset_pad && id == g_beside_headset))) {
		g_beside_headset = id == g_headset_pad ? first->first : NO_PAD;
		std::fprintf(stderr, "pad: controller %d takes player 1's place from controller %d (one of them is a headset's, and they take turns)\n", id, first->first);
		std::swap(self->second, first->second);
		RefreshPlayers(true);
		return;
	}
	if (first == g_pad_players.end() && g_first_is_apps && !PadIsChosen(id) && id != g_headset_pad) {
		return;
	}
	if (PadsJoin() && self != g_pad_players.end() && self->second < 0 && first == g_pad_players.end() && !KeyboardOwnsPlayerOne()) {
		self->second = 0;
		std::fprintf(stderr, "pad: controller %d takes player 1's place (it had no controller)\n", id);
		RefreshPlayers(true);
		return;
	}
	if (!first_use && !PadsJoin()) {
		return;
	}
	// A pad put on player 1 from the menu stays (its presses there went to the menu, not here).
	if (self == g_pad_players.end() || self->second == 0 || first == g_pad_players.end() ||
	    g_pads_heard.count(first->first) != 0 || PadIsPinned(first->first) || (PadsJoin() && self->second > 0)) {
		return;
	}
	std::swap(self->second, first->second);
	std::fprintf(stderr, "pad: controller %d takes player 1's place from controller %d (it was never used)\n", id, first->first);
	RefreshPlayers(PadsJoin());
}

// Whether an axis report says that somebody moves a stick or pulls a trigger: past half its way, and only after the same axis
// was near its rest position, so neither the noise and drift of a resting stick nor a pad that reports a corner all the time
// counts.
static bool AxisUsed(int id, Axis axis, int value) {
	const bool     trigger = axis == Axis::TriggerLeft || axis == Axis::TriggerRight;
	const uint32_t bit     = 1u << static_cast<uint32_t>(axis);
	const int      off     = std::abs(value - (trigger ? 0 : 128));
	const int      used    = trigger ? 128 : 64;
	if (off <= 32) {
		g_pads_rested[id] |= bit; // removed in PadForget
		return false;
	}
	const auto rested = g_pads_rested.find(id);
	return off > used && rested != g_pads_rested.end() && (rested->second & bit) != 0;
}

void PadUsed(int id) {
	if (PadWatches(id)) {
		return;
	}
	const bool headset = id == g_headset_pad;
	NoteLastPad(headset);
	if (headset) {
		g_headset_used = SDL_GetTicks();
	}
	Common::LockGuard lock(g_router_mutex);
	if (PadsJoin() || headset) {
		ClaimPlayerOneIfSilent(id);
	}
}

static void NoteTitlePress(bool down) {
	if (down) {
		g_title_pressed = std::max<uint64_t>(SDL_GetTicks(), 1);
	}
}

int64_t SincePressMs() {
	const uint64_t last = g_title_pressed;
	return last != 0 ? static_cast<int64_t>(SDL_GetTicks() - last) : -1;
}

void SetButton(int id, uint32_t button, bool down) {
	Common::LockGuard lock(g_router_mutex);
	if (auto* held = HeldOn(id)) {
		held->buttons = down ? held->buttons | button : held->buttons & ~button;
	}
	if (IsSense(id)) {
		NoteTitlePress(down); // (which it reads by itself)
		return;
	}
	if (down) {
		ClaimPlayerOneIfSilent(id);
	}
	if (auto* player = PlayerForDevice(id)) {
		NoteTitlePress(down);
		if (down && player == g_players[0].get()) {
			g_own_pad_used = SDL_GetTicks();
		}
		player->Button(id, button, down);
	}
}

void SetAxis(int id, Axis axis, int value) {
	Common::LockGuard lock(g_router_mutex);
	if (auto* held = HeldOn(id)) {
		held->axes[static_cast<size_t>(axis)] = value;
	}
	const bool headset = id == g_headset_pad;
	const bool used    = (PadsJoin() || g_headset_pad != NO_PAD) && id != HOST_INPUT_CONTROLLER_ID && !Watches(id) && AxisUsed(id, axis, value);
	if (used) {
		NoteLastPad(headset);
		if (headset) {
			g_headset_used = SDL_GetTicks();
		}
	}
	const bool pulled = (axis == Axis::TriggerLeft || axis == Axis::TriggerRight) && value > 128; // L2 and R2 are buttons, too
	if (IsSense(id)) {
		NoteTitlePress(pulled);
		return;
	}
	if (used && (PadsJoin() || headset || id == g_beside_headset)) {
		ClaimPlayerOneIfSilent(id);
	}
	if (auto* player = PlayerForDevice(id)) {
		NoteTitlePress(pulled);
		if (used && player == g_players[0].get()) { // (asked for only with a headset: SenseInUse)
			g_own_pad_used = SDL_GetTicks();
		}
		player->Axis(id, axis, value);
	}
}

void SetRightStick(int id, int x, int y) {
	Common::LockGuard lock(g_router_mutex);
	if (auto* player = PlayerForDevice(id)) {
		player->RightStick(id, x, y);
	}
}

void SetTouchPad(int id, int finger, bool down, float x, float y, bool click) {
	Common::LockGuard lock(g_router_mutex);
	if (auto* held = finger == 0 || finger == 1 ? HeldOn(id) : nullptr) {
		held->fingers[static_cast<size_t>(finger)] = {down, x, y};
		if (id == HOST_INPUT_CONTROLLER_ID && click) { // (as GameController::TouchPad)
			held->buttons = down ? held->buttons | PAD_BUTTON_TOUCH_PAD : held->buttons & ~PAD_BUTTON_TOUCH_PAD;
		}
	}
	if (auto* player = PlayerForDevice(id)) {
		NoteTitlePress(down && click && id == HOST_INPUT_CONTROLLER_ID); // (a pad's click comes by SetButton)
		player->TouchPad(id, finger, down, x, y, click);
	}
}

// KYTY_PAD_TRACKPADS, for a pad with two trackpads (Steam Controller (2026), Steam Deck). split (default): the left
// trackpad is the left half of the DualSense touch pad (finger 0), the right one the right half (finger 1), and a click
// of either clicks the touch pad, so a title that tells left from right clicks gets both. single: the left trackpad is
// the whole touch pad and the right one does nothing (before this switch).
bool SplitTrackpads(int touchpads) {
	static const bool split = [] {
		const char*       v = std::getenv("KYTY_PAD_TRACKPADS");
		const std::string s = v != nullptr ? v : "";
		if (s == "single") {
			std::fprintf(stderr, "pad: KYTY_PAD_TRACKPADS=single: the left trackpad is the whole touch pad\n");
			return false;
		}
		if (!s.empty() && s != "split") {
			std::fprintf(stderr, "pad: KYTY_PAD_TRACKPADS=%s not known (split, single): split\n", s.c_str());
		}
		return true;
	}();
	return split && touchpads >= 2;
}

void SetGamepadTouchPad(int id, int touchpads, int touchpad, int finger, bool down, float x, float y) {
	if (!SplitTrackpads(touchpads)) {
		if (touchpad == 0) {
			SetTouchPad(id, finger, down, x, y);
		}
		return;
	}
	// One finger per trackpad.
	if (touchpad > 1 || finger != 0) {
		return;
	}
	SetTouchPad(id, touchpad, down, (static_cast<float>(touchpad) + std::clamp(x, 0.0f, 1.0f)) * 0.5f, y);
}

void SetSensor(int id, Sensor sensor, const float* data, uint64_t time_us) {
	Common::LockGuard lock(g_router_mutex);
	if (auto* player = PlayerForDevice(id)) {
		player->Motion(id, sensor, data, time_us);
	}
}

void ToggleGyroEmulation(int id) {
	Common::LockGuard lock(g_router_mutex);
	if (auto* player = PlayerForDevice(id)) {
		player->ToggleGyroEmulation(id);
	}
}

void SetPadIntercepted(bool on) {
	g_pad_intercepted.store(on, std::memory_order_relaxed);
}

void ResetInputState() {
	Common::LockGuard lock(g_router_mutex);
	g_pads_held.clear();
	for (const auto& player: g_players) {
		if (player != nullptr) {
			player->ResetInputState();
		}
	}
}

int GetActiveControllerId() {
	return g_players[0] != nullptr ? g_players[0]->GetActiveControllerId() : -1;
}

int GetActiveControllerIdForUser(int user_id) {
	const int player = Config::GetPlayerFromUserId(user_id);
	if (player <= 0 || player >= Config::MAX_PLAYERS || g_players[player] == nullptr) {
		return GetActiveControllerId();
	}
	return g_players[player]->GetActiveControllerId();
}

// KYTY_PAD_SPEAKER_PORT=controller: the pad speaker port is advertised to every pad except a DualShock 4, as it
// was to all pads from 92374328 until 23bb9775. The title then feeds the port its controller-speaker sound
// (PPSA38500: phone calls), and audio.cpp plays a pad speaker port that no pad takes on the main output, at
// the speaker volume. Without it PPSA38500 plays those sounds through its own main mix for a pad without a
// speaker, which was heard far too loud with an Xbox pad on a BC-250 (2026-12-13). Read once.
static bool PadSpeakerPortForced() {
	static const bool forced = [] {
		const char* v = std::getenv("KYTY_PAD_SPEAKER_PORT");
		return v != nullptr && std::strcmp(v, "controller") == 0;
	}();
	return forced;
}

// The DualSense haptics backend drives a single pad (player 1's), so the pad speaker and vibration ports
// answer for that pad. The vibration port is advertised to every pad with rumble motors, but the pad speaker
// only to a DualSense (or a Steam Controller (2026) whose grips take it); a DualShock 4 keeps both on the
// main output (padPorts.h). A Steam Controller (2026) that the grip backend drives (KYTY_STEAM_GRIP_HAPTICS=1,
// its USB or dongle ids: SteamGrip::Supported) keeps both: its grips play the vibration port's haptics and,
// with the grip speaker on, the pad speaker port, so answering the main output there would leave them silent.
// Caller holds g_router_mutex.
// KYTY_PAD_GLYPHS (loader/padGlyphs.h): the icon set a pad calls for. Valve's own pads show the Steam Controller set;
// Steam's virtual gamepad (28de:11ff) stands for another pad and goes by its type. Any pad not PlayStation or Nintendo
// shows the Xbox set (the layout of nearly every PC pad).
static Loader::PadGlyphs::Pad GlyphsFor(uint16_t vendor, uint16_t product, SDL_GamepadType type) {
	using P = Loader::PadGlyphs::Pad;
	if (vendor == 0x28de && product != 0x11ff) {
		return P::Steam;
	}
	switch (type) {
		case SDL_GAMEPAD_TYPE_PS3:
		case SDL_GAMEPAD_TYPE_PS4:
		case SDL_GAMEPAD_TYPE_PS5: return P::Ps;
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return P::Switch;
		default: return P::Xbox;
	}
}

static void PublishPadPorts() {
	const int id        = g_players[0] != nullptr ? g_players[0]->GetActiveControllerId() : -1;
	const auto far      = FarPads::Find(id);
	const auto facts    = far != nullptr ? far->Now() : FarPad::Facts {};
	bool      speaker   = false;
	bool      vibration = false;
	bool      glyphs    = false;
	auto      glyph_pad = Loader::PadGlyphs::Pad::Ps;
	if (id >= 0 && id != HOST_INPUT_CONTROLLER_ID) {
		SDL_LockJoysticks();
		auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id));
		if (pad != nullptr) {
			const auto type = SDL_GetGamepadType(pad);
			// A DualShock 4 is the pad whose Bluetooth input stopped when a title fed both ports.
			vibration = type != SDL_GAMEPAD_TYPE_PS4;
			speaker   = far != nullptr ? facts.speaker : type == SDL_GAMEPAD_TYPE_PS5 || (PadSpeakerPortForced() && type != SDL_GAMEPAD_TYPE_PS4);
			glyph_pad = facts.steam_buttons ? Loader::PadGlyphs::Pad::Steam : GlyphsFor(SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad), type);
			glyphs    = true;
		}
		SDL_UnlockJoysticks();
		if (glyphs) {
			Loader::PadGlyphs::ActivePad(glyph_pad); // keyboard: the set stays
		}
		// Asked outside the joystick lock: SDL_GetGamepad*ForID takes it itself.
		if (SteamGrip::Supported(id)) {
			speaker   = true;
			vibration = true;
		}
	}
	if (PadSpeakerPortForced()) {
		static int last = -1; // (under g_router_mutex)
		if (last != static_cast<int>(speaker)) {
			last = static_cast<int>(speaker);
			std::fprintf(stderr, "[pad-ports] KYTY_PAD_SPEAKER_PORT=controller: the pad speaker port answers as %s\n",
			             speaker ? "the controller" : "the main output (no pad, or a DualShock 4)");
		}
	}
	SetActiveControllerPadPorts(speaker, vibration);
}

bool IsPlayerConnected(int player) {
	if (player < 0 || player >= Config::MAX_PLAYERS || g_players[player] == nullptr) {
		return false;
	}
	return g_players[player]->GetActiveControllerId() != -1;
}

bool HasPlayerJoined(int player) {
	if (player <= 0 || player >= Config::MAX_PLAYERS) {
		return player == 0;
	}
	if (!PadsJoin()) {
		return IsPlayerConnected(player);
	}
	return g_joined[player].load(std::memory_order_relaxed) ||
	       (g_players[player] != nullptr && g_players[player]->GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID);
}

int PadPlayer(int id) {
	Common::LockGuard lock(g_router_mutex);
	if (IsSense(id)) {
		return 0;
	}
	const auto self = std::find_if(g_pad_players.begin(), g_pad_players.end(), [id](const auto& p) { return p.first == id; });
	return self != g_pad_players.end() ? self->second : -1;
}

MenuButtons PadMenuButtons(int id) {
	if (id == g_headset_pad) { // (Vr::OpensMenu)
		return {((Vr::ReadController(0).has | Vr::ReadController(1).has) & Vr::VR_BUTTON_VIEW) != 0 ? "Menu + View" : "Menu + left stick pressed", ""};
	}
	auto*       pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id));
	MenuButtons has {"Select + Start", "Home button"}; // of a pad that SDL knows nothing more of
	switch (pad != nullptr ? SDL_GetGamepadType(pad) : SDL_GAMEPAD_TYPE_UNKNOWN) {
		case SDL_GAMEPAD_TYPE_PS3: has.alone = "PS button"; break;
		case SDL_GAMEPAD_TYPE_PS4:
		case SDL_GAMEPAD_TYPE_PS5: has = {}; break;
		case SDL_GAMEPAD_TYPE_XBOX360: // (most that say so are later ones, or Steam's)
		case SDL_GAMEPAD_TYPE_XBOXONE: has = {"View + Menu", "Xbox button"}; break;
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: has.pair = "Minus + Plus"; break;
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: has = {"Minus + Plus", "Capture button"}; break; // (what SDL has as its PS button)
		default:
			if (pad != nullptr && SDL_GetGamepadVendor(pad) == 0x28de) {
				has = {"View + Menu", "Steam button"};
			}
			break;
	}
	if (pad != nullptr) { // a single Joy-Con has one of the two, a GameCube pad Start alone, or that and Home
		if (!SDL_GamepadHasButton(pad, SDL_GAMEPAD_BUTTON_BACK) || !SDL_GamepadHasButton(pad, SDL_GAMEPAD_BUTTON_START)) {
			has.pair.clear();
		}
		if (!SDL_GamepadHasButton(pad, SDL_GAMEPAD_BUTTON_GUIDE)) {
			has.alone.clear();
		}
	}
	return has;
}

bool PadIsSteams(int id) {
	Uint16 vendor = 0, product = 0; // (SDL_GetGamepadVendor gives the real pad's, where Steam says it)
	SDL_GetJoystickGUIDInfo(SDL_GetJoystickGUIDForID(static_cast<SDL_JoystickID>(id)), &vendor, &product, nullptr, nullptr);
	return vendor == 0x28de && product == 0x11ff;
}

int NextPlayer() {
	Common::LockGuard lock(g_router_mutex);
	for (const bool joined: {true, false}) {
		for (int player = 1; player < Config::MAX_PLAYERS; player++) {
			if (!IsPlayerConnected(player) && HasPlayerJoined(player) == joined) {
				return player;
			}
		}
	}
	return -1;
}

int PadList(PadEntry* out, int max) {
	Common::LockGuard lock(g_router_mutex);
	if (out == nullptr) {
		return static_cast<int>(g_pad_players.size()); // the count alone: no SDL call
	}
	int n = 0;
	for (const auto& [id, player]: g_pad_players) {
		if (n >= max) {
			break;
		}
		PadEntry& e = out[n++];
		e           = {};
		e.id        = id;
		e.player    = IsSense(id) ? 0 : player;
		e.pinned    = PadIsPinned(id);
		e.battery   = -1;
		const auto far = FarPads::Find(id);
		if (far != nullptr) {
			e.way = id == g_headset_pad ? PadEntry::Way::Headset : PadEntry::Way::App;
		}
		if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)); pad != nullptr) {
			const char* name = SDL_GetGamepadName(pad);
			std::snprintf(e.name, sizeof(e.name), "%s", name != nullptr ? name : "Controller");
			if (far != nullptr) {
				e.battery = far->Now().battery;
				continue;
			}
			e.way       = SDL_GetGamepadConnectionState(pad) == SDL_JOYSTICK_CONNECTION_WIRELESS ? PadEntry::Way::Wireless : PadEntry::Way::Usb;
			int percent = -1;
			(void)SDL_GetGamepadPowerInfo(pad, &percent);
			e.battery = percent;
		} else {
			std::snprintf(e.name, sizeof(e.name), "Controller %d", id);
		}
	}
	return n;
}

// Caller holds g_router_mutex.
static bool PadPut(int id, int player) {
	if (IsSense(id) || player < 0 || player >= Config::MAX_PLAYERS || (g_keyboard_player != 0 && player == KeyboardPlayer())) {
		return false;
	}
	auto self = std::find_if(g_pad_players.begin(), g_pad_players.end(), [id](const auto& p) { return p.first == id; });
	if (self == g_pad_players.end()) {
		return false;
	}
	if (self->second != player) {
		const auto had = PadOf(0);
		const int  one = had != g_pad_players.end() ? had->first : NO_PAD; // player 1's pad until now
		for (auto& other: g_pad_players) {
			if (other.first != id && other.second == player) {
				other.second = self->second; // a swap; -1 (waiting) when this pad had no player
			}
		}
		const int left = self->second;
		self->second   = player;
		if (left > 0 && std::none_of(g_pad_players.begin(), g_pad_players.end(), [left](const auto& p) { return p.second == left; })) {
			g_joined[left].store(false, std::memory_order_relaxed);
		}
		// Somebody at this machine is player 1 because he wants to be: then the place is owed to nobody any more. It still is while it only goes from one pad of the app to another.
		if (const auto first = PadOf(0); player == 0 || left == 0) {
			if (first == g_pad_players.end()) {
				g_first_is_apps = false; // the app's went to another player
			} else if (!PadIsChosen(first->first) && first->first != g_headset_pad) {
				g_gave_way      = NO_PAD;
				g_first_is_apps = false;
				g_taken_back    = true;
			} else if (one != NO_PAD && !PadIsChosen(one) && one != g_headset_pad) {
				g_gave_way = one; // to the app, though it was chosen on its pad: he has the place again when that goes
			}
		}
	}
	if (player > 0) {
		g_joined[player].store(true, std::memory_order_relaxed);
	}
	return true;
}

bool PadAssign(int id, int player) {
	Common::LockGuard lock(g_router_mutex);
	if (!PadPut(id, player)) {
		return false;
	}
	if (!PadIsPinned(id)) {
		g_pads_pinned.push_back(id); // removed in PadForget: at most one entry per connected pad
	}
	std::fprintf(stderr, "pad: controller %d put on player %d from the menu\n", id, player + 1);
	RefreshPlayers(true);
	return true;
}

bool PadJoin(int id, int player) {
	Common::LockGuard lock(g_router_mutex);
	if (!PadPut(id, player)) {
		return false;
	}
	std::fprintf(stderr, "pad: controller %d is player %d now (chosen on it)\n", id, player + 1);
	RefreshPlayers(true);
	return true;
}

void PlayerLeave(int player) {
	Common::LockGuard lock(g_router_mutex);
	if (player <= 0 || player >= Config::MAX_PLAYERS || !PadsJoin()) {
		return;
	}
	g_joined[player].store(false, std::memory_order_relaxed);
	for (auto& pad: g_pad_players) {
		if (pad.second == player) {
			pad.second = -1;
			std::erase(g_pads_pinned, pad.first);
		}
	}
	std::fprintf(stderr, "pad: player %d left\n", player + 1);
	RefreshPlayers(true);
}

int KeyboardPlayerSetting() {
	Common::LockGuard lock(g_router_mutex);
	return static_cast<int>(g_keyboard_player);
}

void PadPartsChanged() {
	Common::LockGuard lock(g_router_mutex);
	const int         id = g_headset_pad;
	auto self = std::find_if(g_pad_players.begin(), g_pad_players.end(), [id](const auto& p) { return p.first == id; });
	if (self != g_pad_players.end() && self->second >= 0 && IsSense(id)) {
		if (std::exchange(self->second, -1) == 0) {
			GiveBackPlayerOne();
		}
		RefreshPlayers(true);
	}
	g_router_revision.fetch_add(1, std::memory_order_acq_rel);
	PublishPadPorts();
}

uint64_t PadRouterRevision() {
	return g_router_revision.load(std::memory_order_acquire);
}

bool GameController::PadOpenArgsAreValid(int user_id, int type, int index) const {
	return user_id == Config::GetPlayerUserId(m_player) && type == m_type && index == 0;
}

int GameController::InitPort() {
	Common::LockGuard lock(m_mutex);
	if (m_port_state == PortState::Uninitialized) {
		m_port_state = PortState::Closed;
	}
	return OK;
}

int GameController::OpenPort(int user_id, int type, int index) {
	Common::LockGuard lock(m_mutex);
	if (m_port_state == PortState::Uninitialized) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (!PadOpenArgsAreValid(user_id, type, index)) {
		return PAD_ERROR_INVALID_ARG;
	}
	if (m_port_state == PortState::Open) {
		return PAD_ERROR_ALREADY_OPENED;
	}
	m_port_state = PortState::Open;
	return Handle();
}

int GameController::GetPortHandle(int user_id, int type, int index) {
	Common::LockGuard lock(m_mutex);
	if (m_port_state == PortState::Uninitialized) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	return m_port_state == PortState::Open && PadOpenArgsAreValid(user_id, type, index)
	           ? Handle()
	           : PAD_ERROR_NO_HANDLE;
}

int GameController::CheckPortHandleLocked(int handle) const {
	if (m_port_state == PortState::Uninitialized) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	return m_port_state == PortState::Open && handle == Handle() ? OK : PAD_ERROR_INVALID_HANDLE;
}

int GameController::CheckPortHandle(int handle) {
	Common::LockGuard lock(m_mutex);
	return CheckPortHandleLocked(handle);
}

int GameController::ClosePort(int handle) {
	Common::LockGuard lock(m_mutex);
	if (const auto error = CheckPortHandleLocked(handle); error != OK) {
		return error;
	}
	m_port_state = PortState::Closed;
	return OK;
}

int PadCheckHandle(int handle) {
	if (g_players[0] == nullptr) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (PadVrHand(handle) >= 0) {
		return PadVrCheckHandle(handle);
	}
	auto* player = PlayerForHandle(handle);
	return player != nullptr ? player->CheckPortHandle(handle) : PAD_ERROR_INVALID_HANDLE;
}

// Handle 0 is never valid, so this only reports whether scePadInit has run.
bool PadInitialized() {
	return g_players[0] != nullptr && g_players[0]->CheckPortHandle(0) != PAD_ERROR_NOT_INITIALIZED;
}

// KYTY_PAD_RECORD's file played back (see PadRecord), once, on a thread of its own.
static void PadReplayStart() {
	static std::once_flag once;
	std::call_once(once, [] {
		const char* path = std::getenv("KYTY_PAD_REPLAY");
		if (path == nullptr || path[0] == '\0') {
			return;
		}
		const char*   shift_env = std::getenv("KYTY_PAD_REPLAY_SHIFT_MS");
		const int64_t shift_us  = shift_env != nullptr ? std::strtoll(shift_env, nullptr, 0) * 1000 : 0;
		std::thread([path = std::string(path), shift_us] {
			std::ifstream in(path);
			if (!in) {
				std::fprintf(stderr, "pad: replay file %s not readable\n", path.c_str());
				return;
			}
			std::fprintf(stderr, "pad: replaying input from %s (shift %lld ms); connected pads are ignored until it ends\n", path.c_str(), static_cast<long long>(shift_us / 1000));
			g_pad_replay_live = true;
			std::string line;
			uint32_t    events = 0;
			while (std::getline(in, line)) {
				std::istringstream ls(line);
				long long          t      = 0;
				int                player = 0;
				std::string        op;
				if (!(ls >> t >> player >> op) || player < 0 || player >= static_cast<int>(g_players.size()) || g_players[player] == nullptr) {
					continue;
				}
				const int64_t at = t + shift_us;
				for (int64_t now = static_cast<int64_t>(LibKernel::KernelGetProcessTime()); now < at;
				     now         = static_cast<int64_t>(LibKernel::KernelGetProcessTime())) {
					std::this_thread::sleep_for(std::chrono::microseconds(std::min<int64_t>(at - now, 5000)));
				}
				auto& pad = *g_players[player];
				if (op == "B") {
					std::string button;
					int         down = 0;
					if (ls >> button >> down) {
						pad.Button(HOST_INPUT_CONTROLLER_ID, static_cast<uint32_t>(std::strtoul(button.c_str(), nullptr, 0)), down != 0);
					}
				} else if (op == "A") {
					int axis = 0;
					int value = 0;
					if ((ls >> axis >> value) && axis >= 0 && axis < static_cast<int>(Axis::AxisMax)) {
						pad.Axis(HOST_INPUT_CONTROLLER_ID, static_cast<Axis>(axis), value);
					}
				} else if (op == "R") {
					int x = 0;
					int y = 0;
					if (ls >> x >> y) {
						pad.RightStick(HOST_INPUT_CONTROLLER_ID, x, y);
					}
				} else if (op == "T") {
					int   finger = 0;
					int   down   = 0;
					float x      = 0.0f;
					float y      = 0.0f;
					if (ls >> finger >> down >> x >> y) {
						pad.TouchPad(HOST_INPUT_CONTROLLER_ID, finger, down != 0, x, y, true);
					}
				}
				events++;
			}
			g_pad_replay_live = false;
			std::fprintf(stderr, "pad: replay done, %u events\n", events);
		}).detach();
	});
}

int KYTY_SYSV_ABI PadInit() {
	PRINT_NAME();
	for (int i = 0; i < Config::MAX_PLAYERS; i++) {
		(void)g_players[i]->InitPort();
		(void)g_special_ports[i]->InitPort();
	}
	PadReplayStart();
	return OK;
}

// Unsupported port types reach the standard port, which rejects them.
static GameController* PortForType(int player, int type) {
	return (type == PAD_PORT_TYPE_SPECIAL ? g_special_ports : g_players)[player].get();
}

int KYTY_SYSV_ABI PadOpen(int user_id, int type, int index, const void* param) {
	PRINT_NAME();

	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n"
	     "\t param   = 0x%016" PRIx64 "\n",
	     user_id, type, index, reinterpret_cast<uint64_t>(param));

	if (const int hand = PadVrPortHand(type); hand >= 0) {
		return PadVrPort(user_id, hand, index, true);
	}
	const int player = Config::GetPlayerFromUserId(user_id);
	return player >= 0 ? PortForType(player, type)->OpenPort(user_id, type, index)
	                   : PAD_ERROR_INVALID_ARG;
}

// Opens the port of a third-party controller chosen by vendor and product; none is ever connected.
int KYTY_SYSV_ABI PadOpenExt(int user_id, int type, int index, const void* param) {
	PRINT_NAME();

	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n"
	     "\t param   = 0x%016" PRIx64 "\n",
	     user_id, type, index, reinterpret_cast<uint64_t>(param));

	return PAD_ERROR_DEVICE_NOT_CONNECTED;
}

int KYTY_SYSV_ABI PadGetHandle(int user_id, int type, int index) {
	PRINT_NAME();

	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n",
	     user_id, type, index);

	if (const int hand = PadVrPortHand(type); hand >= 0) {
		return PadVrPort(user_id, hand, index, false);
	}
	const int player = Config::GetPlayerFromUserId(user_id);
	return player >= 0 ? PortForType(player, type)->GetPortHandle(user_id, type, index)
	                   : PAD_ERROR_NO_HANDLE;
}

int KYTY_SYSV_ABI PadClose(int handle) {
	PRINT_NAME();
	LOGF("\t handle = %d\n", handle);
	if (PadVrHand(handle) >= 0) {
		return PadVrClose(handle);
	}
	auto* player = PlayerForHandle(handle);
	if (player == nullptr) {
		return PAD_ERROR_INVALID_HANDLE;
	}
	return player->ClosePort(handle);
}

int KYTY_SYSV_ABI PadSetMotionSensorState(int handle, bool enable) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	LOGF("\t enable = %s\n", (enable ? "true" : "false"));
	PlayerForHandle(handle)->SetMotionSensorState(enable);

	return OK;
}

int KYTY_SYSV_ABI PadSetAngularVelocityDeadbandState(int handle, bool enable) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	LOGF("\t enable = %s\n", (enable ? "true" : "false"));

	return OK;
}

int KYTY_SYSV_ABI PadResetOrientation(int handle) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	PlayerForHandle(handle)->ResetOrientation();
	return OK;
}

// How far from the centre, of 128, a title should take a stick to be at rest. 13 is second-hand: a PS5 (13.40) was seen to give it, in
// AnyPS5's notes, read in Project Ariel's. KYTY_PAD_DEAD_ZONE=30 is what Kyty gave before, a value without a source.
uint8_t StickDeadZone() {
	static const uint8_t zone = [] {
		const char* v = std::getenv("KYTY_PAD_DEAD_ZONE");
		return static_cast<uint8_t>(v == nullptr || v[0] == '\0' ? 13 : std::clamp(std::atoi(v), 0, 127));
	}();
	return zone;
}

static std::atomic<uint32_t> g_headset_held {0}; // HoldHeadsetPads
static std::mutex            g_headset_mutex;    // changes of g_headset_held, _waiting, _menu; nothing is waited for under it
static uint32_t              g_headset_waiting[2] {}; // what was pressed under the menu and was not let go since
static Vr::MenuPresses       g_headset_menu;
static SenseHand             g_headset_sense[2];

void HoldHeadsetPads(uint32_t who, bool on) {
	if (on && !Vr::HeadsetHasMenu()) {
		return; // the menu is for the pads of this machine: a dialog that opens by itself would leave the player in the headset without any
	}
	std::lock_guard lock(g_headset_mutex);
	const uint32_t  before = g_headset_held;
	const uint32_t  now    = on ? before | who : before & ~who;
	if (before != 0 && now == 0) {
		// The press that closed the menu is still down, and the title may not have read the controllers since: what is down now is not for it.
		for (int hand = 0; hand < 2; hand++) {
			g_headset_waiting[hand] = Vr::HandPressed(Vr::ReadController(hand));
		}
		g_headset_menu = {}; // (nor is the one that opened it)
	}
	g_headset_held = now;
}

bool HeadsetPadsHeld() {
	return g_headset_held != 0;
}

// The Sense controllers as soon as the headset is worn, player 1's own pad once it was used after them.
bool SenseInUse() {
	return Vr::HeadsetVibrates() && PadVrPortsOpen() && Vr::HeadsetNow() == Vr::HeadsetState::Worn && (Vr::ReadController(0).connected || Vr::ReadController(1).connected) &&
	       g_headset_used.load() >= g_own_pad_used.load();
}

int HeadsetPadId() {
	return g_headset_pad;
}

bool HeadsetPadsUsedLast() {
	return g_headset_last && g_headset_pad != NO_PAD;
}

// Both controllers of the headset (left, right) as a title may see them: without what a menu holds back, and behind the settings of their
// profile. Only for a reading of the title (MenuPresses).
HeadsetHands HeadsetControllers() {
	HeadsetHands hands;
	const auto   grip = static_cast<GripUse>(std::max(PadProfiles::StrengthPercent(g_headset_pad, PadProfiles::Strength::Grip), 0));
	{
		std::lock_guard lock(g_headset_mutex); // (also around the reading: one from before the menu closed must not count after it)
		const bool      held = g_headset_held != 0;
		for (int i = 0; i < 2; i++) {
			auto&          in   = hands.hand[i];
			in                  = Vr::ReadController(i);
			const uint32_t down = Vr::HandPressed(in);
			const uint32_t off   = held ? down : g_headset_waiting[i] & down;
			g_headset_waiting[i] = off;
			Vr::HandWithout(in, off);
			if (held) {
				in.stick_x = in.stick_y = in.trigger = in.squeeze = in.second = 0.0f;
				in.felt = in.near_trigger = in.near_grip = 0;
			}
			in.shoulder = g_headset_sense[i].Shoulder(in, grip);
			if (g_vr_fingers.load(std::memory_order_relaxed)) {
				hands.fingers[i] = g_headset_sense[i].Feel(in, i);
			}
		}
		if (!held && Vr::HeadsetHasMenu()) { // (else the two open nothing)
			g_headset_menu.Step(SDL_GetTicks(), hands.hand);
		}
	}
	using PadProfiles::Strength;
	const auto percent = [](Strength what) { return PadProfiles::StrengthPercent(g_headset_pad, what); };
	for (auto& in: hands.hand) {
		if (in.connected) {
			ShapeHand(in, percent(Strength::StickDeadZone), percent(Strength::TriggerStart), percent(Strength::TriggerEnd));
		}
	}
	return hands;
}

// A Sense controller while there is no headset, or while the headset of the link does not have it: it is not connected, and player 1's pad does
// not stand in for it. The pad has a port of its own, and a title that found a connected pair here would follow controllers nobody holds.
// (Without the link nothing here reads a headset's controllers: there the pad is the pair, as with KYTY_VR_VIRTUAL.)
static bool SenseAbsent(int handle) {
	const int hand = PadVrHand(handle);
	return hand >= 0 && (Vr::HeadsetNow() == Vr::HeadsetState::Absent || (Vr::HeadsetVibrates() && !Vr::ReadController(hand).connected));
}

int KYTY_SYSV_ABI PadGetControllerInformation(int handle, PadControllerInformation* info) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (info == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	int  connected_count = 0;
	bool connected       = false;
	PlayerForHandle(handle)->GetConnectionInfo(&connected, &connected_count);
	if (SenseAbsent(handle)) {
		connected = false;
	}

	std::memset(info, 0, sizeof(*info));

	info->touch_pixel_density   = 44.86f;
	info->touch_resolution_x    = TOUCH_PAD_WIDTH;
	info->touch_resolution_y    = TOUCH_PAD_HEIGHT;
	info->stick_dead_zone_left  = StickDeadZone();
	info->stick_dead_zone_right = StickDeadZone();
	info->connection_type       = 0;
	info->connected_count       = static_cast<uint8_t>(std::min(connected_count, 255));
	info->connected             = connected;
	info->device_class          = 0;

	return OK;
}

int KYTY_SYSV_ABI PadIsRemoteController(int handle, bool* is_remote) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (is_remote == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	*is_remote = false;
	return OK;
}

// How long a press takes from KytyLink's app to the title is on the performance overlay: an app's pad, or a headset's two controllers, hears that it was read.
static void TellFarPads(int handle) {
	if (FarPads::g_count.load(std::memory_order_relaxed) == 0 || !Common::DebugCounters::Enabled()) {
		return;
	}
	if (const auto pad = FarPads::Find(PlayerForHandle(handle)->GetActiveControllerId()); pad != nullptr) {
		pad->WasRead();
	}
	if (const auto hands = PadVrHand(handle) >= 0 ? FarPads::Find(g_headset_pad) : nullptr; hands != nullptr) {
		hands->WasRead();
	}
}

// PAD_BUTTON_INTERCEPTED for what is read of this player's pad: every one's while the Home menu is open, and a far pad's while its player's own system has it.
static bool IsIntercepted(int handle) {
	if (g_pad_intercepted.load(std::memory_order_relaxed)) {
		return true;
	}
	if (FarPads::g_count.load(std::memory_order_relaxed) == 0) {
		return false;
	}
	const auto pad = FarPads::Find(PlayerForHandle(handle)->GetActiveControllerId());
	return pad != nullptr && pad->Intercepted();
}

int KYTY_SYSV_ABI PadReadState(int handle, PadData* data) {
	PRINT_NAME();
	const Common::DipRecorder::Scope dip(Common::DipRecorder::Kind::Pad, 500, Common::DipRecorder::Name("PadReadState"));

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (data == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	int             connected_count = 0;
	bool            connected       = false;
	ControllerState state;

	PlayerForHandle(handle)->ReadState(&state, &connected, &connected_count);
	if (SenseAbsent(handle)) {
		state      = {};
		state.time = LibKernel::KernelGetProcessTime();
		connected  = false;
	}

	pad_fill_data(data, state, connected, connected_count, IsIntercepted(handle));
	if (handle == PAD_HANDLE) {
		PadVrWatchOptions(OptionsOf::Pad, connected && (data->buttons & PAD_BUTTON_OPTIONS) != 0);
	}
	TellFarPads(handle);

	return OK;
}

int KYTY_SYSV_ABI PadRead(int handle, PadData* data, int num) {
	PRINT_NAME();

	EXIT_NOT_IMPLEMENTED(num < 1 || num > 64);
	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (data == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	std::memset(data, 0, sizeof(PadData) * static_cast<size_t>(num));

	int             connected_count = 0;
	bool            connected       = false;
	ControllerState states[64]      = {};

	if (SenseAbsent(handle)) {
		const int error = PadReadState(handle, data);
		return error == OK ? 1 : error;
	}
	auto* player  = PlayerForHandle(handle);
	int   ret_num = player->ReadStates(states, num, &connected, &connected_count);

	if (!connected || ret_num == 0) {
		if (connected) {
			player->ReadState(&states[0], &connected, &connected_count);
		}
		ret_num = 1;
	}

	const bool intercepted = IsIntercepted(handle);
	for (int i = 0; i < ret_num; i++) {
		pad_fill_data(&data[i], states[i], connected, connected_count, intercepted);
	}
	if (handle == PAD_HANDLE) {
		PadVrWatchOptions(OptionsOf::Pad, connected && (data[ret_num - 1].buttons & PAD_BUTTON_OPTIONS) != 0); // (the newest)
	}
	TellFarPads(handle);

	return ret_num;
}

int KYTY_SYSV_ABI PadSetVibration(int handle, const PadVibrationParam* param) {
	PRINT_NAME();
	const Common::DipRecorder::Scope dip(Common::DipRecorder::Kind::Pad, 500, Common::DipRecorder::Name("PadSetVibration"));
	Common::LockGuard lock(g_router_mutex);

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	LOGF("\t large_motor = %d\n"
	     "\t small_motor = %d\n",
	     static_cast<int>(param->large_motor), static_cast<int>(param->small_motor));

	if (SenseAbsent(handle)) {
		return OK;
	}
	// A Sense controller of the headset shakes itself; without the link player 1's pad stands in for the pair (padVr.cpp).
	if (const int hand = PadVrHand(handle); hand >= 0 && Vr::HeadsetVibrates() && Vr::ReadController(hand).connected) {
		const float strength = static_cast<float>(std::max(param->large_motor, param->small_motor)) / 255.0f;
		Vr::VibrateHand(hand, strength * GetPadSettingScale(Setting::VibrationIntensity, g_headset_pad));
		return OK;
	}
	PlayerForHandle(handle)->SetVibration(param->large_motor, param->small_motor);

	return OK;
}

int KYTY_SYSV_ABI PadResetLightBar(int handle) {
	PRINT_NAME();
	Common::LockGuard lock(g_router_mutex);

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	if (PadVrHand(handle) >= 0) {
		return OK; // no light bar on the host, and player 1's gamepad (PlayerForHandle) must not change for it
	}
	PlayerForHandle(handle)->ResetLightBar();

	return OK;
}

int KYTY_SYSV_ABI PadSetLightBar(int handle, const PadLightBarParam* param) {
	PRINT_NAME();
	Common::LockGuard lock(g_router_mutex);

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	if (PadVrHand(handle) >= 0) {
		return OK; // (as PadResetLightBar)
	}
	PlayerForHandle(handle)->SetLightBar(param->r, param->g, param->b);

	return OK;
}

int KYTY_SYSV_ABI PadSetTriggerEffect(int handle, const PadTriggerEffectParam* param) {
	PRINT_NAME();
	Common::LockGuard lock(g_router_mutex);

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	if (SenseAbsent(handle)) {
		return OK;
	}
	return PlayerForHandle(handle)->SetTriggerEffect(*param) ? OK : PAD_ERROR_INVALID_ARG;
}

int KYTY_SYSV_ABI PadGetTriggerEffectState(int handle, PadTriggerEffectStateInformation* info) {
	PRINT_NAME();

	LOGF("\t handle = %d\n", handle);

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (info == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	if (SenseAbsent(handle)) {
		*info = {};
		return OK;
	}
	PlayerForHandle(handle)->GetTriggerEffectState(info);

	return OK;
}

} // namespace Libs::Controller
