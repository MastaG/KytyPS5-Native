// Exercise production host input with deterministic gamepads and guest output.
#include <SDL3/SDL.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
void Check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "HostInputTests: %s\n", message);
		std::abort();
	}
}

std::array<Sint16, 2> physical_stick {};
std::array<int, 2>    guest_stick {128, 128};
uint32_t              guest_buttons = 0;
bool                  guest_touch   = false;
Uint64                now           = 1000;
Sint32                wait_timeout  = 0;

struct Touch {
	bool  down;
	float x;
	float y;
	bool  click;
};
// Finger 1 of the host input controller.
std::vector<Touch> host_touches;
// Pad 3 is a Steam Controller (2026) on its dongle (28DE:1304), whose profile main writes; pad 1 is an Xbox pad and pad
// 2 a DualSense, which have no profile.
uint32_t           steam_buttons = 0;
std::array<int, 2> steam_triggers {};
} // namespace

namespace Fake {
SDL_Gamepad* GetGamepadFromID(SDL_JoystickID id) {
	return id >= 1 && id <= 3 ? reinterpret_cast<SDL_Gamepad*>(static_cast<uintptr_t>(id))
	                          : nullptr;
}
Uint16 GetGamepadVendor(SDL_Gamepad* pad) {
	const auto id = reinterpret_cast<uintptr_t>(pad);
	return id == 3 ? 0x28de : id == 2 ? 0x054c : 0x045e;
}
Uint16 GetGamepadProduct(SDL_Gamepad* pad) {
	const auto id = reinterpret_cast<uintptr_t>(pad);
	return id == 3 ? 0x1304 : id == 2 ? 0x0ce6 : 0x028e;
}
SDL_GamepadType GetGamepadType(SDL_Gamepad* pad) {
	const auto id = reinterpret_cast<uintptr_t>(pad);
	return id == 3 ? SDL_GAMEPAD_TYPE_STANDARD : id == 2 ? SDL_GAMEPAD_TYPE_PS5 : SDL_GAMEPAD_TYPE_XBOX360;
}
// The Xbox pad has no touch pad, the DualSense one and the Steam Controller two.
int GetNumGamepadTouchpads(SDL_Gamepad* pad) {
	return static_cast<int>(reinterpret_cast<uintptr_t>(pad)) - 1;
}
bool GamepadHasButton(SDL_Gamepad* pad, SDL_GamepadButton button) {
	return button != SDL_GAMEPAD_BUTTON_TOUCHPAD || GetNumGamepadTouchpads(pad) > 0;
}
Sint16 GetGamepadAxis(SDL_Gamepad*, SDL_GamepadAxis axis) {
	return physical_stick[axis == SDL_GAMEPAD_AXIS_LEFTY ? 1 : 0];
}
Uint64 GetTicks() {
	return now;
}
bool WaitEventTimeout(SDL_Event*, Sint32 timeout) {
	wait_timeout = timeout;
	return false;
}
bool HideCursor() {
	return true;
}
bool ShowCursor() {
	return true;
}
SDL_MouseButtonFlags GetMouseState(float* x, float* y) {
	*x = *y = 0.0f;
	return 0;
}
} // namespace Fake

#define SDL_GetGamepadFromID Fake::GetGamepadFromID
#define SDL_GetGamepadVendor  Fake::GetGamepadVendor
#define SDL_GetGamepadProduct Fake::GetGamepadProduct
#define SDL_GetGamepadType    Fake::GetGamepadType
#define SDL_GetGamepadAxis   Fake::GetGamepadAxis
#define SDL_GetNumGamepadTouchpads Fake::GetNumGamepadTouchpads
#define SDL_GamepadHasButton       Fake::GamepadHasButton
#define SDL_GetTicks         Fake::GetTicks
#define SDL_WaitEventTimeout Fake::WaitEventTimeout
#define SDL_HideCursor       Fake::HideCursor
#define SDL_ShowCursor       Fake::ShowCursor
#define SDL_GetMouseState    Fake::GetMouseState
#include "graphics/presentation/window/hostInput.cpp"
#undef SDL_GetGamepadFromID
#undef SDL_GetGamepadVendor
#undef SDL_GetGamepadProduct
#undef SDL_GetGamepadType
#undef SDL_GetGamepadAxis
#undef SDL_GetNumGamepadTouchpads
#undef SDL_GamepadHasButton
#undef SDL_GetTicks
#undef SDL_WaitEventTimeout
#undef SDL_HideCursor
#undef SDL_ShowCursor
#undef SDL_GetMouseState
#include "libs/padProfiles.cpp"

namespace Libs::Controller {
void SetButton(int id, uint32_t button, bool down) {
	if (id == 3) {
		steam_buttons = down ? steam_buttons | button : steam_buttons & ~button;
	}
	if (id == 1) {
		guest_buttons = down ? guest_buttons | button : guest_buttons & ~button;
	}
}
void SetAxis(int id, Axis axis, int value) {
	if (id == 3 && (axis == Axis::TriggerLeft || axis == Axis::TriggerRight)) {
		steam_triggers[axis == Axis::TriggerRight ? 1 : 0] = value;
	}
	if (id == 1 && (axis == Axis::LeftX || axis == Axis::LeftY)) {
		guest_stick[axis == Axis::LeftY ? 1 : 0] = value;
	}
}
void SetTouchPad(int id, int finger, bool down, float x, float y, bool click) {
	if (id == 1 && finger == 1) {
		guest_touch = down;
	}
	if (id == HOST_INPUT_CONTROLLER_ID && finger == 1) {
		host_touches.push_back({down, x, y, click});
	}
}
void SetRightStick(int, int, int) {}
void ResetInputState() {
	guest_buttons = 0;
	guest_stick   = {128, 128};
	guest_touch   = false;
}
void ToggleGyroEmulation(int) {}
void CycleSetting(Setting) {}
} // namespace Libs::Controller

namespace {
using namespace Libs::Graphics;
using namespace Libs::Controller;

struct Inputs {
	Inputs() {
		physical_stick = {};
		guest_stick    = {128, 128};
		guest_buttons  = 0;
		guest_touch    = false;
		HostInputInit(nullptr);
	}
	~Inputs() { HostInputShutdown(); }
};

void TestTouchPadStickHandoff() {
	Inputs inputs;
	physical_stick = {SDL_JOYSTICK_AXIS_MAX, SDL_JOYSTICK_AXIS_MIN};
	guest_stick    = {255, 0};
	HostInputToggleGamepadTouchPad(1);
	Check(guest_stick == std::array {128, 128}, "entering touchpad mode retained guest movement");
	PollGamepadTouchPad(1008);
	const auto cursor = GetHostInputTouchPadVisualState();
	Check(cursor.x > 0.5f && cursor.y < 0.5f,
	      "entering touchpad mode did not sample an already-held stick");
	Check(HostInputGamepadAxis(1, true, 127) && HostInputGamepadAxis(1, false, 127),
	      "touchpad mode did not capture stick releases");
	Check(guest_stick == std::array {128, 128}, "touchpad movement leaked to guest axes");
	// Sample current physical axes on exit even if an event was consumed elsewhere.
	physical_stick = {SDL_JOYSTICK_AXIS_MIN, SDL_JOYSTICK_AXIS_MAX};
	HostInputToggleGamepadTouchPad(1);
	Check(guest_stick == std::array {0, 255}, "leaving touchpad mode did not restore current axes");
	Check(!HostInputGamepadAxis(1, true, 127), "leaving touchpad mode retained stick capture");
}

void TestKeyboardSwitchesFromGamepadTouchPad() {
	Inputs inputs;
	physical_stick = {SDL_JOYSTICK_AXIS_MIN, SDL_JOYSTICK_AXIS_MAX};
	HostInputToggleGamepadTouchPad(1);
	Check(HostInputGamepadDrawButton(1, true) && guest_touch, "gamepad drawing did not start");
	HostInputKey(SDLK_F6, true);
	Check(GetHostInputTouchPadVisualState().enabled && !HostInputGamepadAxis(1, true, 127),
	      "F6 failed to switch from gamepad to mouse touchpad mode");
	Check(!guest_touch && guest_stick == std::array {0, 255},
	      "switching to mouse touchpad mode retained gamepad input capture");
	HostInputKey(SDLK_F6, false);
	HostInputKey(SDLK_F6, true);
	Check(!GetHostInputTouchPadVisualState().enabled, "F6 failed to disable mouse touchpad mode");
}

void TestIndependentTriggerEdges() {
	Inputs inputs;
	HostInputPadTrigger(2, true, 255);
	HostInputPadTrigger(1, true, 255);
	Check(guest_buttons == PAD_BUTTON_CROSS, "an inactive pad suppressed the active trigger press");
	HostInputPadTrigger(2, true, 0);
	HostInputPadTrigger(1, true, 0);
	Check(guest_buttons == 0, "an inactive pad suppressed the active trigger release");
	HostInputPadTrigger(1, false, 255);
	HostInputPadTrigger(1, true, 255);
	HostInputPadTrigger(1, true, 0);
	Check(guest_buttons == PAD_BUTTON_CIRCLE, "left and right trigger edges were mixed");
	HostInputPadTrigger(1, false, 0);
	Check(guest_buttons == 0, "right trigger release was lost");
}

void TestTriggerLifecycleReset() {
	Inputs inputs;
	HostInputPadTrigger(1, true, 255);
	HostInputDisconnectGamepad(1);
	guest_buttons = 0;
	HostInputPadTrigger(1, true, 255);
	Check(guest_buttons == PAD_BUTTON_CROSS, "disconnect retained a previous trigger press");
	HostInputShutdown();
	guest_buttons = 0;
	HostInputInit(nullptr);
	HostInputPadTrigger(1, true, 255);
	Check(guest_buttons == PAD_BUTTON_CROSS, "shutdown retained a previous trigger press");
}

void TestRemapReleasesHeldInput() {
	Inputs inputs;
	physical_stick = {SDL_JOYSTICK_AXIS_MIN, SDL_JOYSTICK_AXIS_MAX};
	HostInputPadTrigger(1, true, 255);
	HostInputToggleGamepadTouchPad(1);
	Check(HostInputGamepadDrawButton(1, true) && guest_touch, "gamepad drawing did not start");
	HostInputRemapGamepad(1);
	Check(guest_buttons == 0 && !guest_touch && guest_stick == std::array {0, 255} &&
	          !HostInputGamepadAxis(1, true, 127),
	      "remap did not release held input or restore the current stick");
	HostInputPadTrigger(1, true, 255);
	Check(guest_buttons == PAD_BUTTON_CROSS, "remap retained a previous trigger press");
}

// Runs one window loop iteration at time_ms and returns its event wait.
Sint32 WaitAt(Uint64 time_ms) {
	now = time_ms;
	SDL_Event event {};
	(void)HostInputWaitEvent(&event, 1000);
	return wait_timeout;
}

bool Near(float a, float b) {
	return std::abs(a - b) < 0.001f;
}

void TestTouchPadSwipes() {
	Inputs               inputs;
	constexpr std::array keys = {SDLK_U, SDLK_N, SDLK_B, SDLK_M};
	constexpr std::array dx   = {0.0f, 0.0f, -0.3f, 0.3f};
	constexpr std::array dy   = {-0.3f, 0.3f, 0.0f, 0.0f};
	for (std::size_t i = 0; i < keys.size(); i++) {
		host_touches.clear();
		now = 1000;
		HostInputKey(keys[i], true);
		HostInputKey(keys[i], false);
		Check(WaitAt(1000) == 8 && WaitAt(1200) == 8 && WaitAt(1201) == 1000,
		      "a swipe did not poll every 8 ms for 200 ms");
		const auto& t = host_touches;
		Check(t.size() == 3 && t[0].down && t[1].down && !t[2].down && !t[0].click && !t[1].click &&
		          !t[2].click,
		      "a swipe clicked or did not lift its finger after 200 ms");
		Check(Near(t[0].x, 0.5f - dx[i]) && Near(t[0].y, 0.5f - dy[i]) &&
		          Near(t[1].x, 0.5f + dx[i]) && Near(t[1].y, 0.5f + dy[i]),
		      "a swipe moved the wrong way");
	}
	host_touches.clear();
	now = 1000;
	HostInputKey(SDLK_U, true);
	WaitAt(1100);
	HostInputKey(SDLK_M, true);
	WaitAt(1100);
	Check(host_touches.size() == 3 && !host_touches[1].down && !host_touches[1].click &&
	          host_touches[2].down && Near(host_touches[2].x, 0.2f),
	      "a new swipe did not lift the unfinished one first");
}

void TestDisabledMappingTabs() {
	Config::ConfigOptions options;
	const auto south = InputMap::SourceFromButton(SDL_GAMEPAD_BUTTON_SOUTH);
	Config::Load(options);
	const InputMap defaults;
	Check(!defaults.Custom() && defaults.PadControl(south) == ControlFromName("Cross"),
	      "empty configuration lost its default mappings");
	options.keymap = {"Keyboard=Disabled"};
	Config::Load(options);
	const InputMap keyboard_disabled;
	Check(keyboard_disabled.Custom() && keyboard_disabled.FindKey(SDLK_J) == INVALID_CONTROL &&
	          keyboard_disabled.PadControl(south) == ControlFromName("Cross"),
	      "disabling keyboard mappings changed gamepad defaults or restored keyboard input");
	for (const auto& keymap: {Config::Keymap {"Pad=Disabled"},
	                          Config::Keymap {"Keyboard=Disabled", "Pad=Disabled"}}) {
		options.keymap = keymap;
		Config::Load(options);
		const InputMap disabled;
		Check(disabled.Custom() == (keymap.size() == 2),
		      "disabling gamepad mappings changed keyboard defaults");
		for (std::size_t source = 0; source < PAD_SOURCES.size(); source++) {
			Check(disabled.PadControl(source) == INVALID_CONTROL,
			      "a disabled gamepad mapping reverted to its default");
		}
	}
	options.keymap = {"Cross=J", "Pad:Circle=South"};
	Config::Load(options);
	const InputMap mapped;
	Check(mapped.Custom() && mapped.FindKey(SDLK_J) == ControlFromName("Cross") &&
	          mapped.PadControl(south) == ControlFromName("Circle"),
	      "explicit mappings no longer override defaults");
}
std::string g_profile_dir;

std::string ReadFile(const std::string& path) {
	std::string text;
	if (FILE* f = std::fopen(path.c_str(), "r")) {
		char buf[512];
		size_t n = 0;
		while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
			text.append(buf, n);
		}
		std::fclose(f);
	}
	return text;
}

// The profile main writes for Steam Controllers: Saros (PPSA07631, the game in KYTY_MENU_SETTINGS) gets a soft pull on
// the trigger and the full pull on a back button; every game gets Square on R4.
void TestProfileSoftAndFullPull() {
	Inputs inputs;
	steam_buttons  = 0;
	steam_triggers = {};
	HostInputPadTrigger(3, true, 255);
	Check(steam_triggers[0] == 128, "the game's trigger mapping did not win over every game's, or was not scaled");
	HostInputPadTrigger(3, true, 128);
	Check(steam_triggers[0] == 64, "a half pull of a mapped trigger was not scaled");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, true);
	Check(steam_triggers[0] == 255, "a back button mapped to L2 did not give the full pull");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, false);
	Check(steam_triggers[0] == 64, "releasing the back button lost the trigger's soft pull");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, true);
	Check(steam_buttons == PAD_BUTTON_SQUARE, "a back button mapped to a face button for every game did not press it");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, false);
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_NORTH, true);
	Check(steam_buttons == 0, "a source Disabled for the game still gave its mapping for every game");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_NORTH, false);
	HostInputPadTrigger(3, false, 255);
	Check(steam_buttons == PAD_BUTTON_CIRCLE, "an invalid mapping did not fall back to the keymap");
	HostInputPadTrigger(3, false, 0);
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, true);
	HostInputDisconnectGamepad(3);
	HostInputPadTrigger(3, true, 0);
	Check(steam_triggers[0] == 0 && g_pad_trigger_values.size() == 1,
	      "a disconnect kept the old back button's L2 value");
	HostInputDisconnectGamepad(3);
	Check(g_pad_maps.count(3) == 0 && g_pad_trigger_values.empty(), "a disconnect kept the pad's mapping state");
	HostInputPadTrigger(2, true, 255);
	Check(g_pad_maps.count(2) == 1 && g_pad_trigger_values.empty(), "a pad without a mapping got mapping state");
	HostInputPadTrigger(2, true, 0);
}

// The View button is the touch pad's click on a pad without one (#85), and a keymap of the player's own is left alone.
void TestViewButtonWithoutTouchPad() {
	Inputs inputs;
	Check(PadLacksTouchPad(1) && !PadLacksTouchPad(2) && !PadLacksTouchPad(3), "which pads have a touch pad");
	Check(!PadLacksTouchPad(9) && !PadLacksTouchPad(HOST_INPUT_CONTROLLER_ID), "no pad: nothing to replace");
	const auto back = InputMap::SourceFromButton(SDL_GAMEPAD_BUTTON_BACK);
	Check(GetInputMap().CustomPad() && KeymapPadControl(GetInputMap(), 1, back) == GetInputMap().PadControl(back),
	      "the player's own keymap was changed");
	Config::Load({}); // last: the other tests' keymap goes
	const InputMap defaults;
	Check(!defaults.CustomPad(), "a keymap of the player's own is left");
	Check(KeymapPadControl(defaults, 1, back) == ControlFromName("TouchPad"), "View did not click the touch pad on an Xbox pad");
	Check(KeymapPadControl(defaults, 2, back) == ControlFromName("GyroToggle"), "a DualSense lost its gyro toggle");
	Check(KeymapPadControl(defaults, 3, back) == ControlFromName("GyroToggle"), "a Steam Controller lost its gyro toggle");
}

// title-defaults/<title id>.json "controllers": the running game's block for the pad's kind applies under the user's
// own lines for that game and over the user's lines for every game; other kinds' blocks are not read, nothing is saved.
void TestShippedDefaults() {
	namespace Profiles = Libs::Controller::PadProfiles;
	Inputs inputs;
	steam_buttons = 0;
	HostInputPadTrigger(3, true, 0); // notes pad 3
	Check(Profiles::ShippedTarget(3, "LeftPaddle2") == "Circle" && Profiles::Target(3, "LeftPaddle2") == "Circle",
	      "a shipped line for the game was not read");
	Check(Profiles::Target(3, "North") == "Disabled", "a shipped line won over the user's line for the game");
	Check(Profiles::Target(3, "LeftStick") == "Triangle", "the user's line for every game won over a shipped one");
	Check(Profiles::ShippedTarget(3, "East").empty() && Profiles::ShippedTarget(3, "South").empty(),
	      "another kind's block or a non-string value was read");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, true);
	Check(steam_buttons == PAD_BUTTON_CIRCLE, "a shipped mapping did not press its control");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, false);
	Profiles::SetTarget(3, "LeftPaddle2", true, "Disabled");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, true);
	Check(steam_buttons == 0, "the user's Disabled did not turn a shipped mapping off");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, false);
	Profiles::SetTarget(3, "LeftPaddle2", true, "");
	Check(Profiles::Target(3, "LeftPaddle2") == "Circle", "removing the user's line did not bring the shipped one back");
	const auto file = ReadFile(g_profile_dir + "/steam");
	Check(file.find("LeftPaddle2") == std::string::npos && file.find("\nmap.LeftStick=Square\n") != std::string::npos,
	      "the user's file got a shipped line, or lost one of its own");
}

void TestProfileStore() {
	namespace Profiles = Libs::Controller::PadProfiles;
	Inputs inputs;
	steam_buttons = 0;
	HostInputPadTrigger(3, true, 0); // notes pad 3
	Check(Profiles::PadKind(3) == "steam" && Profiles::Title() == "PPSA07631", "the pad's kind or the game is wrong");
	Check(Profiles::StrengthPercent(3, Profiles::Strength::Vibration) == 30 &&
	          Profiles::StrengthPercent(3, Profiles::Strength::SpeakerVolume) == -1 &&
	          Profiles::StrengthPercent(2, Profiles::Strength::Vibration) == -1,
	      "a strength was not read, or a missing one is not -1");
	Check(Profiles::Target(3, "LeftTrigger") == "L2@128" && Profiles::TargetIn(3, "LeftTrigger", false) == "L2@200",
	      "the layers were not read");
	const auto revision = Profiles::Revision();
	Profiles::SetTarget(3, "East", true, "Cross");
	Check(Profiles::Revision() != revision, "a change did not move the revision");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_EAST, true);
	Check(steam_buttons == PAD_BUTTON_CROSS, "a mapping set from the menu did not apply at once");
	HostInputPadButton(3, SDL_GAMEPAD_BUTTON_EAST, false);
	Check(Profiles::OptionValue(3, Profiles::Option::GripSpeaker) == -1, "a missing switch is not -1");
	Profiles::SetOptionValue(3, Profiles::Option::GripSpeaker, 7);
	Check(Profiles::OptionValue(3, Profiles::Option::GripSpeaker) == 1, "a switch is not bounded to 0-1");
	Profiles::SetOptionValue(3, Profiles::Option::ReceiverMono, 0);
	const auto file = ReadFile(g_profile_dir + "/steam");
	Check(file.find("\nvibration=30\n") != std::string::npos && file.find("\nPPSA07631.map.East=Cross\n") != std::string::npos &&
	          file.find("\nPPSA00001.map.South=Circle\n") != std::string::npos &&
	          file.find("\nmap.RightPaddle1=Square\n") != std::string::npos &&
	          file.find("\ngrip_speaker=1\n") != std::string::npos &&
	          file.find("\nreceiver_mono=0\n") != std::string::npos,
	      "the saved file lost a line or lacks the new one");
	Profiles::ResetMapping(3, true);
	Check(Profiles::Target(3, "LeftTrigger") == "L2@200", "resetting the game's layer did not expose every game's");
	Profiles::SetStrengthPercent(3, Profiles::Strength::Vibration, 500);
	Check(Profiles::StrengthPercent(3, Profiles::Strength::Vibration) == 100, "a strength is not bounded");
	for (int i = 0; i < 100; i++) {
		Profiles::SetTarget(3, "S" + std::to_string(i), false, "Cross");
	}
	Check(Profiles::TargetIn(3, "S99", false).empty(), "the mapping lines per layer are not bounded");
	Profiles::ResetForTests();
	Profiles::NotePad(3, 0x28de, 0x1304, SDL_GAMEPAD_TYPE_STANDARD);
	Check(Profiles::Target(3, "LeftTrigger") == "L2@200" && Profiles::TargetIn(3, "East", true).empty() &&
	          Profiles::StrengthPercent(3, Profiles::Strength::Vibration) == 100 &&
	          Profiles::OptionValue(3, Profiles::Option::GripSpeaker) == 1 &&
	          Profiles::OptionValue(3, Profiles::Option::ReceiverMono) == 0,
	      "the file read back differs from what was saved");
	Check(Profiles::KindFor(0x054c, 0x0ce6, SDL_GAMEPAD_TYPE_PS5) == "dualsense" &&
	          Profiles::KindFor(0x045e, 0x028e, SDL_GAMEPAD_TYPE_XBOX360) == "xbox" &&
	          Profiles::KindFor(0x2dc8, 0x3106, SDL_GAMEPAD_TYPE_STANDARD) == "usb-2dc8-3106",
	      "a kind is wrong");
}

// What the menu offers must be what the input code accepts.
void TestMenuLists() {
	namespace Profiles = Libs::Controller::PadProfiles;
	for (int i = 0; i < Profiles::kSourceCount; i++) {
		const auto& info   = Profiles::kSources[i];
		const auto  source = InputMap::SourceFromName(info.name);
		Check(source < PAD_SOURCES.size(), "the menu offers a source the keymap does not know");
		Check(PAD_SOURCES[source].button == (info.button != SDL_GAMEPAD_BUTTON_INVALID ? info.button : -1),
		      "a menu source has another SDL button than the keymap's");
	}
	for (int i = 0; i < Profiles::kTargetCount; i++) {
		PadBind bind;
		Check(Profiles::kTargets[i].target[0] == '\0' || ParsePadTarget(Profiles::kTargets[i].target, &bind),
		      "the menu offers a target the input code rejects");
	}
	PadBind bind;
	Check(!ParsePadTarget("Cross@5", &bind) && !ParsePadTarget("L2@300", &bind) && !ParsePadTarget("Nope", &bind) &&
	          ParsePadTarget("R2@0", &bind) && bind.value == 0,
	      "a target was parsed wrongly");
}
} // namespace

int main() {
	g_profile_dir = "/tmp/host_input_tests_profiles." + std::to_string(getpid());
	std::filesystem::create_directories(g_profile_dir);
	if (FILE* f = std::fopen((g_profile_dir + "/steam").c_str(), "w")) {
		std::fputs("# test\nvibration=30\nmap.RightPaddle1=Square\nmap.LeftTrigger=L2@200\nmap.RightTrigger=Bogus\n"
		           "map.North=Triangle\nmap.LeftStick=Square\n"
		           "PPSA07631.map.LeftTrigger=L2@128\nPPSA07631.map.LeftPaddle1=L2\nPPSA07631.map.North=Disabled\n"
		           "PPSA00001.map.South=Circle\n",
		           f);
		std::fclose(f);
	}
	std::filesystem::create_directories(g_profile_dir + "/title-defaults");
	if (FILE* f = std::fopen((g_profile_dir + "/title-defaults/PPSA07631.json").c_str(), "w")) {
		std::fputs(R"({"env": {"KYTY_X": "1"}, "controllers": {)"
		           R"("steam": {"LeftPaddle2": "Circle", "North": "Square", "LeftStick": "Triangle", "South": 5},)"
		           R"("dualsense": {"East": "Square"}}})",
		           f);
		std::fclose(f);
	}
	setenv("KYTY_PAD_PROFILES", g_profile_dir.c_str(), 1);
	setenv("KYTY_TITLE_DEFAULTS_DIR", (g_profile_dir + "/title-defaults").c_str(), 1);
	setenv("KYTY_MENU_SETTINGS", "/nonexistent/menu/PPSA07631", 1);
	Config::Initialize();
	Config::ConfigOptions options;
	options.keymap = {"Pad:Cross=LeftTrigger", "Pad:Circle=RightTrigger", "TouchPadMode=F6",
	                  "TouchPadSwipeUp=U",     "TouchPadSwipeDown=N",     "TouchPadSwipeLeft=B",
	                  "TouchPadSwipeRight=M"};
	Config::Load(options);
	TestTouchPadStickHandoff();
	TestKeyboardSwitchesFromGamepadTouchPad();
	TestIndependentTriggerEdges();
	TestTriggerLifecycleReset();
	TestRemapReleasesHeldInput();
	TestTouchPadSwipes();
	TestDisabledMappingTabs();
	TestProfileSoftAndFullPull();
	TestShippedDefaults();
	TestProfileStore();
	TestMenuLists();
	TestViewButtonWithoutTouchPad();
	std::filesystem::remove_all(g_profile_dir);
	Config::Shutdown();
	return 0;
}
