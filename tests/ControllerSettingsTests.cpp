// Exercise the production controller with deterministic host output and time.
#include <SDL3/SDL.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "ControllerSettingsTests: %s\n", text);
		std::abort();
	}
}

struct Rumble {
	Uint16 large, small;
	Uint32 duration;
};
Uint64                             now = 1000;
std::vector<Rumble>                rumble;
std::vector<Rumble>                haptics;
std::vector<std::array<Uint8, 43>> effects;
int                                effect_size = 0; // of the last one
bool                               haptics_handles_rumble = false;
std::array<Rumble, 6>               pad_rumble {};
std::vector<int>                    closed_pads;
std::array<std::array<Uint8, 3>, 6> pad_colors {};
std::array<bool, 6>                 mono_led {};
SDL_GamepadType                     fake_type      = SDL_GAMEPAD_TYPE_PS5;
std::array<std::array<Uint16, 2>, 6> pad_ids {}; // vendor, product
bool                                grip_supported = false;
} // namespace

int lights_sent = 0; // calls of SetGamepadLED
namespace Fake {
Uint64 GetTicks() {
	return now;
}
SDL_Gamepad* GetGamepadFromID(SDL_JoystickID id) {
	return id >= 1 && id <= 5 ? reinterpret_cast<SDL_Gamepad*>(static_cast<uintptr_t>(id))
	                          : nullptr;
}
Uint16 GetGamepadVendor(SDL_Gamepad* pad) {
	return pad_ids[reinterpret_cast<uintptr_t>(pad)][0];
}
Uint16 GetGamepadProduct(SDL_Gamepad* pad) {
	return pad_ids[reinterpret_cast<uintptr_t>(pad)][1];
}
SDL_GamepadType GetGamepadType(SDL_Gamepad*) {
	return fake_type;
}
bool RumbleGamepad(SDL_Gamepad* pad, Uint16 large, Uint16 small, Uint32 duration) {
	rumble.push_back({large, small, duration});
	pad_rumble[reinterpret_cast<uintptr_t>(pad)] = rumble.back();
	return true;
}
bool SendGamepadEffect(SDL_Gamepad*, const void* data, int size) {
	Check(size == 32 || size == 43, "unexpected DualSense effect size");
	std::array<Uint8, 43> effect {};
	std::memcpy(effect.data(), data, static_cast<size_t>(size));
	effect_size = size;
	effects.push_back(effect);
	return true;
}
bool SetGamepadLED(SDL_Gamepad* pad, Uint8 r, Uint8 g, Uint8 b) {
	pad_colors[reinterpret_cast<uintptr_t>(pad)] = {r, g, b};
	lights_sent++;
	return true;
}
std::array<bool, SDL_GAMEPAD_BUTTON_COUNT> lacks {};
bool GamepadHasButton(SDL_Gamepad*, SDL_GamepadButton button) {
	return !lacks[static_cast<size_t>(button)];
}
bool GamepadHasSensor(SDL_Gamepad*, SDL_SensorType) {
	return false;
}
bool SetGamepadSensorEnabled(SDL_Gamepad*, SDL_SensorType, bool) {
	return true;
}
void CloseGamepad(SDL_Gamepad* pad) {
	closed_pads.push_back(static_cast<int>(reinterpret_cast<uintptr_t>(pad)));
}
void Delay(Uint32) {}
const char* GetGamepadName(SDL_Gamepad*) {
	return "Fake pad";
}
SDL_JoystickConnectionState GetGamepadConnectionState(SDL_Gamepad* pad) {
	return reinterpret_cast<uintptr_t>(pad) == 2 ? SDL_JOYSTICK_CONNECTION_WIRELESS : SDL_JOYSTICK_CONNECTION_WIRED;
}
SDL_PowerState GetGamepadPowerInfo(SDL_Gamepad*, int* percent) {
	*percent = 50;
	return SDL_POWERSTATE_ON_BATTERY;
}
SDL_PropertiesID GetGamepadProperties(SDL_Gamepad* pad) {
	return static_cast<SDL_PropertiesID>(reinterpret_cast<uintptr_t>(pad));
}
bool GetBooleanProperty(SDL_PropertiesID pad, const char* name, bool) {
	return std::strcmp(name, SDL_PROP_GAMEPAD_CAP_MONO_LED_BOOLEAN) == 0 && mono_led[pad];
}
} // namespace Fake

#define SDL_GetTicks                Fake::GetTicks
#define SDL_GetGamepadFromID        Fake::GetGamepadFromID
#define SDL_GetGamepadType          Fake::GetGamepadType
#define SDL_GetGamepadVendor        Fake::GetGamepadVendor
#define SDL_GetGamepadProduct       Fake::GetGamepadProduct
#define SDL_RumbleGamepad           Fake::RumbleGamepad
#define SDL_SendGamepadEffect       Fake::SendGamepadEffect
#define SDL_SetGamepadLED           Fake::SetGamepadLED
#define SDL_GamepadHasSensor        Fake::GamepadHasSensor
#define SDL_GamepadHasButton        Fake::GamepadHasButton
#define SDL_SetGamepadSensorEnabled Fake::SetGamepadSensorEnabled
#define SDL_CloseGamepad            Fake::CloseGamepad
#define SDL_Delay                   Fake::Delay
#define SDL_GetGamepadProperties    Fake::GetGamepadProperties
#define SDL_GetBooleanProperty      Fake::GetBooleanProperty
#define SDL_GetGamepadName          Fake::GetGamepadName
#define SDL_GetGamepadConnectionState Fake::GetGamepadConnectionState
#define SDL_GetGamepadPowerInfo     Fake::GetGamepadPowerInfo
#include "libs/controller.cpp"
#include "libs/padProfiles.cpp"
#undef SDL_GetTicks
#undef SDL_GetGamepadFromID
#undef SDL_GetGamepadType
#undef SDL_GetGamepadVendor
#undef SDL_GetGamepadProduct
#undef SDL_RumbleGamepad
#undef SDL_SendGamepadEffect
#undef SDL_SetGamepadLED
#undef SDL_GamepadHasSensor
#undef SDL_GamepadHasButton
#undef SDL_SetGamepadSensorEnabled
#undef SDL_CloseGamepad
#undef SDL_Delay
#undef SDL_GetGamepadProperties
#undef SDL_GetBooleanProperty
#undef SDL_GetGamepadName
#undef SDL_GetGamepadConnectionState
#undef SDL_GetGamepadPowerInfo

#include "graphics/presentation/vrInput.h"
#include "libs/hmd2.h"
#include "libs/systemService.h"

namespace Libs::Hmd2 {
bool vr_mode = false;
bool InVrMode() {
	return vr_mode;
}
} // namespace Libs::Hmd2

std::vector<int32_t> system_events; // what a title was told by the system
namespace Libs::SystemService {
void NotifyEvent(int32_t event_type) {
	system_events.push_back(event_type);
}
} // namespace Libs::SystemService

namespace Libs::Vr {
// No headset runtime: each Sense controller reads the first player.
VrControllerInput headset_hands[2];
float             headset_shake[2] {};
uint64_t          headset_stalls = 0; // the link stalls: when the last state came
VrControllerInput ReadController(int hand) {
	auto in  = headset_hands[hand];
	in.at_ms = headset_stalls != 0 ? headset_stalls : now;
	return in;
}
void VibrateHand(int hand, float strength) {
	headset_shake[hand] = strength;
}
bool headset_vibrates = false;
std::string first_press; // as which kind of controller the title got one
void        TitleGotPresses(const char* as, uint32_t buttons) {
	if (buttons != 0) {
		first_press = as;
	}
}
bool HeadsetVibrates() {
	return headset_vibrates;
}
HeadsetState headset_state = HeadsetState::Absent;
HeadsetState HeadsetNow() {
	return headset_state;
}
bool     recentres       = false; // the headset can be asked to, and
uint32_t asked_recentres = 0;     // was, so often
uint32_t recentred = 0;
uint32_t Recentred() {
	return recentred;
}
bool AskToRecentre() {
	asked_recentres += recentres ? 1 : 0;
	return recentres;
}
bool overlay_allowed = true;
bool HeadsetHasMenu() {
	return overlay_allowed;
}
} // namespace Libs::Vr

namespace Libs::Controller::DualSenseHaptics {
bool SetVibration(int, uint8_t large_motor, uint8_t small_motor, uint32_t duration_ms) {
	haptics.push_back({large_motor, small_motor, duration_ms});
	return haptics_handles_rumble;
}
void Shutdown() {}
} // namespace Libs::Controller::DualSenseHaptics

// No Steam Controller (2026) grips here (steamGripHaptics.cpp is not linked).
struct GripTick {
	int controller, side, gain_db;
};
std::vector<GripTick> grip_ticks;
bool grip_busy = false;
namespace Libs::Controller::SteamGrip {
bool Busy(int) { return grip_busy; }
void Forget(int) {}
bool Supported(int) { return grip_supported; }
bool Tick(int controller, int side, int gain_db) {
	grip_ticks.push_back({controller, side, gain_db});
	return true;
}
} // namespace Libs::Controller::SteamGrip

namespace Libs::LibKernel {
std::function<void()> on_process_time; // done once, after the time was read and before it is given
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() {
	const uint64_t time = now * 1000;
	if (const auto then = std::exchange(on_process_time, nullptr)) {
		then();
	}
	return time;
}
} // namespace Libs::LibKernel

namespace Loader::Timer {
double GetTimeMs() {
	return static_cast<double>(now);
}
} // namespace Loader::Timer

// No controller-glyph switch here (padGlyphsRuntime.cpp is not linked); the pad change is only noted.
namespace Loader::PadGlyphs {
void ActivePad(Pad) {}
} // namespace Loader::PadGlyphs

namespace {
using namespace Libs::Controller;
namespace Vr = Libs::Vr;

struct Controller {
	Controller() {
		now                    = 1000;
		haptics_handles_rumble = false;
		Initialize();
		Check(PadInit() == 0 && PadOpen(Config::GetUserId(), 0, 0, nullptr) == 1,
		      "the standard controller port did not open");
		Connect(1);
		Check(GetSettingScale(Setting::SpeakerVolume) ==
		              Config::GetControllerSpeakerVolume() / 50.0f &&
		          GetSettingScale(Setting::VibrationIntensity) ==
		              Config::GetControllerVibrationIntensity() / 100.0f &&
		          GetSettingScale(Setting::TriggerEffectIntensity) == 1.0f,
		      "controller initialization retained old settings");
		rumble.clear();
		haptics.clear();
		effects.clear();
	}
	~Controller() { Shutdown(); }
};

// Pads that are not plugged in here (libs/farPad.h): an app's, and a headset's two controllers.
struct Far final: FarPad {
	Facts       facts;
	int         seat;
	Choice      choice;
	int         refused = 0;
	explicit Far(Facts facts, int seat, Choice choice): facts(facts), seat(seat), choice(choice) {}
	int         Seat() const override { return seat; }
	Choice      Chosen() const override { return choice; }
	void        NoPlace() override { refused++; }
	FarPadState Look() override { return {}; }
	void        Motors(uint16_t, uint16_t) override {}
	Facts       Now() const override { return facts; }
};
struct Plugged {
	int                  id;
	std::shared_ptr<Far> pad;
	Plugged(int id, FarPad::Facts facts, int seat = 0, FarPad::Choice choice = {}): id(id), pad(std::make_shared<Far>(facts, seat, choice)) {
		FarPads::Add(id, pad);
		Connect(id);
	}
	~Plugged() {
		FarPads::Remove(id);
		Disconnect(id);
	}
};

// The app itself, around its pads: its connection has ended when this goes.
struct App {
	App() = default;
	~App() { AppPlayer(0, 0); }
	App(const App&)            = delete;
	App& operator=(const App&) = delete;
};

DualSenseEffects LastEffect() {
	Check(!effects.empty(), "missing trigger output");
	DualSenseEffects effect {};
	std::memcpy(&effect, effects.back().data(), sizeof(effect));
	return effect;
}

int ZoneStrength(const uint8_t* effect, int zone) {
	const unsigned active = effect[1] | (effect[2] << 8u);
	const uint32_t packed = effect[3] | (effect[4] << 8u) | (effect[5] << 16u) |
	                        (static_cast<uint32_t>(effect[6]) << 24u);
	return (active & (1u << zone)) != 0 ? 1 + ((packed >> (3 * zone)) & 7u) : 0;
}

void SetRumble(uint8_t large, uint8_t small) {
	const PadVibrationParam param {large, small};
	Check(PadSetVibration(1, &param) == 0, "vibration request failed");
}

void TestPadPortOwnership() {
	Initialize();
	const int user = Config::GetUserId();
	constexpr auto not_initialized = static_cast<int32_t>(0x80920005u);
	constexpr auto already_opened = static_cast<int32_t>(0x80920004u);
	constexpr auto invalid_handle = static_cast<int32_t>(0x80920003u);
	constexpr auto no_handle = static_cast<int32_t>(0x80920008u);
	PadData data {};
	Check(PadOpen(user, 0, 0, nullptr) == not_initialized &&
	          PadGetHandle(user, 0, 0) == not_initialized &&
	          PadReadState(1, &data) == not_initialized,
	      "an uninitialized library exposed a controller port");
	Check(PadInit() == 0 && PadGetHandle(user, 0, 0) == no_handle,
	      "initializing the library opened a controller port");
	const int handle = PadOpen(user, 0, 0, nullptr);
	Check(handle == 1 && PadInit() == 0 && PadGetHandle(user, 0, 0) == handle,
	      "reinitializing the library lost the open port");
	for (int duplicate = 0; duplicate < 4; duplicate++) {
		const int rejected = PadOpen(user, 0, 0, nullptr);
		Check(rejected == already_opened,
		      "opening one pad five times exposed duplicate connected controllers");
		Check(PadClose(rejected) == invalid_handle && PadGetHandle(user, 0, 0) == handle,
		      "closing a rejected duplicate released the original owner");
	}
	Check(PadGetHandle(user + 1, 0, 0) == no_handle &&
	          PadGetHandle(user, 2, 0) == no_handle && PadGetHandle(user, 0, 1) == no_handle,
	      "a different port tuple aliased the open standard pad");
	SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_CROSS, true);
	Check(PadReadState(handle, &data) == 0 && data.connected &&
	          data.buttons == PAD_BUTTON_CROSS,
	      "keyboard Cross did not reach the owned port");
	SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_CROSS, false);
	Connect(1);
	SetButton(1, PAD_BUTTON_CROSS, true);
	Check(PadReadState(handle, &data) == 0 && data.buttons == PAD_BUTTON_CROSS,
	      "the physical controller did not share the owned port");
	// The system took the controller (Home menu, unless KYTY_MENU_PAUSE=0): every sample carries the mark, and loses it after.
	SetPadIntercepted(true);
	Check(PadReadState(handle, &data) == 0 && data.buttons == (PAD_BUTTON_CROSS | PAD_BUTTON_INTERCEPTED),
	      "an intercepted pad did not carry the mark");
	SetPadIntercepted(false);
	Check(PadReadState(handle, &data) == 0 && data.buttons == PAD_BUTTON_CROSS, "the intercepted mark stayed after release");
	Disconnect(1);
	Check(PadGetHandle(user, 0, 0) == handle && PadOpen(user, 0, 0, nullptr) == already_opened,
	      "host disconnection released guest port ownership");
	Check(PadClose(handle) == 0 && PadGetHandle(user, 0, 0) == no_handle &&
	          PadReadState(handle, &data) == invalid_handle &&
	          PadRead(handle, &data, 1) == invalid_handle && PadClose(handle) == invalid_handle,
	      "a closed port retained a usable handle");
	Check(PadOpen(user, 0, 0, nullptr) == handle && PadReadState(handle, &data) == 0,
	      "a closed port could not reopen");
	Shutdown();
}

void TestSpecialPortWithoutDevice() {
	Controller controller;
	const int user = Config::GetUserId();
	Check(PadOpenExt(user, 2, 0, nullptr) == PAD_ERROR_DEVICE_NOT_CONNECTED,
	      "a third-party controller port opened without a device");
	const int special = PadOpen(user, 2, 0, nullptr);
	Check(special > 1 && PadGetHandle(user, 2, 0) == special,
	      "the special port did not open its own handle");
	SetButton(1, PAD_BUTTON_CROSS, true);
	PadData data {};
	Check(PadReadState(special, &data) == OK && !data.connected && data.buttons == 0,
	      "host input reached the special port");
	Check(PadReadState(1, &data) == OK && data.connected && data.buttons == PAD_BUTTON_CROSS,
	      "the special port took the standard pad");
	Check(PadClose(special) == OK && PadGetHandle(user, 2, 0) == PAD_ERROR_NO_HANDLE &&
	          PadGetHandle(user, 0, 0) == 1,
	      "closing the special port changed the standard one");
}

void TestSettingCycles() {
	Controller controller;
	for (auto setting:
	     {Setting::SpeakerVolume, Setting::VibrationIntensity, Setting::TriggerEffectIntensity}) {
		Check(GetSettingScale(setting) == 1.0f, "initial setting is not strong");
		const std::vector<float> levels = setting == Setting::SpeakerVolume
		                                      ? std::vector<float> {0.0f, 0.02f, 0.12f, 0.42f, 1.0f}
		                                      : std::vector<float> {0.0f, 0.33f, 0.66f, 1.0f};
		for (int cycle = 0; cycle < 2; ++cycle) {
			for (float level: levels) {
				CycleSetting(setting);
				Check(GetSettingScale(setting) == level, "setting did not cycle or wrap");
			}
		}
	}
	CycleSetting(Setting::SpeakerVolume);
	CycleSetting(Setting::VibrationIntensity);
	CycleSetting(Setting::TriggerEffectIntensity);
}

void TestGlobalControllerLevels() {
	Config::ConfigOptions options;
	options.controller_speaker_volume      = 25;
	options.controller_vibration_intensity = 25;
	Config::Load(options);
	{
		Controller controller;
		Check(GetSettingScale(Setting::SpeakerVolume) == 0.5f &&
		          GetSettingScale(Setting::VibrationIntensity) == 0.25f &&
		          GetSettingScale(Setting::TriggerEffectIntensity) == 1.0f,
		      "global controller levels did not scale their outputs independently");
		SetRumble(200, 100);
		Check(rumble.back().large == 50 * 257 && rumble.back().small == 25 * 257,
		      "global vibration level did not scale rumble");
		CycleSetting(Setting::SpeakerVolume);
		CycleSetting(Setting::VibrationIntensity);
		Check(GetSettingScale(Setting::SpeakerVolume) == 0.0f &&
		          GetSettingScale(Setting::VibrationIntensity) == 0.0f,
		      "cycle hotkeys did not mute globally scaled outputs");
		CycleSetting(Setting::SpeakerVolume);
		CycleSetting(Setting::VibrationIntensity);
		Check(GetSettingScale(Setting::SpeakerVolume) == 0.01f &&
		          GetSettingScale(Setting::VibrationIntensity) == 0.0825f,
		      "cycle hotkeys did not multiply the global controller levels");
		Check(rumble.back().large == 17 * 257 && rumble.back().small == 8 * 257,
		      "cycling vibration did not apply the combined intensity to cached rumble");
	}
	options.controller_speaker_volume = 50;
	Config::Load(options);
	{
		Controller controller;
		Check(GetSettingScale(Setting::SpeakerVolume) == 1.0f,
		      "speaker midpoint did not preserve the previous default level");
	}
	options.controller_speaker_volume = 100;
	Config::Load(options);
	{
		Controller controller;
		Check(GetSettingScale(Setting::SpeakerVolume) == 2.0f,
		      "speaker maximum did not add 6 dB of gain");
		CycleSetting(Setting::SpeakerVolume);
		Check(GetSettingScale(Setting::SpeakerVolume) == 0.0f,
		      "speaker maximum prevented the hotkey from muting");
	}
	options.controller_speaker_volume      = 0;
	options.controller_vibration_intensity = 0;
	Config::Load(options);
	{
		Controller controller;
		Check(GetSettingScale(Setting::SpeakerVolume) == 0.0f &&
		          GetSettingScale(Setting::VibrationIntensity) == 0.0f,
		      "zero global controller levels did not mute outputs");
		SetRumble(200, 100);
		Check(rumble.back().large == 0 && rumble.back().small == 0,
		      "zero global vibration level did not mute motors");
	}
	Config::Load(Config::ConfigOptions {});
}

void TestVibrationLifetime() {
	Controller controller;
	SetRumble(255, 1);
	Check(rumble.size() == 1 && rumble.back().large == 65535 && rumble.back().small == 257 &&
	          rumble.back().duration == 65535,
	      "full vibration changed");
	now += 100;
	CycleSetting(Setting::VibrationIntensity);
	Check(rumble.back().large == 0 && rumble.back().small == 0, "muting did not stop vibration");
	now += 100;
	CycleSetting(Setting::VibrationIntensity);
	Check(rumble.back().large == 84 * 257 && rumble.back().small == 257 &&
	          rumble.back().duration == 65335,
	      "changing intensity lost a small motor or extended the vibration deadline");
	Check(effects.empty(), "vibration intensity resent triggers");
	now              = 1000 + 65535;
	const auto calls = rumble.size();
	CycleSetting(Setting::VibrationIntensity);
	CycleSetting(Setting::VibrationIntensity);
	Check(rumble.size() == calls || (rumble.back().large == 0 && rumble.back().small == 0),
	      "expired vibration was resurrected");
	SetRumble(0, 0);
	const auto stopped = rumble.size();
	CycleSetting(Setting::VibrationIntensity);
	CycleSetting(Setting::VibrationIntensity);
	Check(rumble.size() == stopped || (rumble.back().large == 0 && rumble.back().small == 0),
	      "explicitly stopped vibration was resurrected");
}

// While a Steam Controller's grips play haptics its rumble changes are held, but a running rumble is stopped.
void TestGripsBusyStopsRumble() {
	Controller controller;
	SetRumble(200, 100);
	Check(rumble.back().large != 0, "rumble did not start");
	grip_busy = true;
	now += 100;
	SetRumble(150, 100);
	Check(rumble.back().large == 0 && rumble.back().small == 0, "busy grips did not stop the running rumble");
	const auto calls = rumble.size();
	SetRumble(0, 0);
	SetRumble(120, 0);
	Check(rumble.size() == calls, "busy grips let a rumble change through");
	grip_busy = false;
	now += 100;
	SetRumble(0, 0);
	Check(rumble.back().large == 0 && rumble.back().small == 0, "a stop did not reach idle grips' motors");
}

// What a title is told about the pad speaker and vibration ports follows the active pad: a DualSense has
// both, an Xbox/XInput pad has the vibration port (its rumble motors), and a Steam Controller (2026) with
// grip haptics has both. A DualShock 4 keeps both on the main output (PPSA38500, its Bluetooth input stopped).
void TestPadPortsFollowTheActivePad() {
	Controller controller;
	Check(ActiveControllerHasPadSpeakerPort() && ActiveControllerHasVibrationPort(),
	      "a DualSense did not report both pad ports");

	auto set_pad = [](SDL_GamepadType type, bool grips) {
		Disconnect(1);
		fake_type      = type;
		grip_supported = grips;
		Connect(1);
	};
	set_pad(SDL_GAMEPAD_TYPE_XBOXONE, false);
	Check(!ActiveControllerHasPadSpeakerPort() && ActiveControllerHasVibrationPort(),
	      "an Xbox pad did not report its vibration port alone");
	set_pad(SDL_GAMEPAD_TYPE_PS4, false);
	Check(!ActiveControllerHasPadSpeakerPort() && !ActiveControllerHasVibrationPort(),
	      "a DualShock 4 reported a pad port");
	set_pad(SDL_GAMEPAD_TYPE_STANDARD, true);
	Check(ActiveControllerHasPadSpeakerPort() && ActiveControllerHasVibrationPort(),
	      "a Steam Controller with grips did not report both pad ports");
	Disconnect(1);
	Check(!ActiveControllerHasPadSpeakerPort() && !ActiveControllerHasVibrationPort(),
	      "a host with no pad reported a pad port");
	fake_type      = SDL_GAMEPAD_TYPE_PS5;
	grip_supported = false;
	Connect(1);
}

void TestMaskedTriggersAndValidation() {
	Controller            controller;
	PadTriggerEffectParam param {};
	param.trigger_mask       = 3;
	param.command[0].mode    = 1;
	param.command[0].data[0] = 2;
	param.command[0].data[1] = 8;
	param.command[1].mode    = 2;
	param.command[1].data[0] = 2;
	param.command[1].data[1] = 7;
	param.command[1].data[2] = 6;
	Check(PadSetTriggerEffect(1, &param) == 0, "initial trigger request failed");
	CycleSetting(Setting::TriggerEffectIntensity);
	Check(LastEffect().left_trigger[0] == 5 && LastEffect().right_trigger[0] == 5,
	      "muting did not disable both triggers");
	for (uint32_t mode = 1; mode <= 7; ++mode) {
		auto invalid            = param;
		invalid.command[1]      = {};
		invalid.command[1].mode = mode;
		std::memset(invalid.command[1].data, 255, sizeof(invalid.command[1].data));
		const auto calls = effects.size();
		Check(PadSetTriggerEffect(1, &invalid) == PAD_ERROR_INVALID_ARG && effects.size() == calls,
		      "muting bypassed trigger validation or sent a partial invalid request");
	}
	param.trigger_mask = 4;
	Check(PadSetTriggerEffect(1, &param) == PAD_ERROR_INVALID_ARG, "invalid trigger mask accepted");
	param.trigger_mask       = 1;
	param.command[0].data[1] = 6;
	Check(PadSetTriggerEffect(1, &param) == 0 && LastEffect().enable_bits == 8,
	      "left-only update touched the right trigger");
	CycleSetting(Setting::TriggerEffectIntensity);
	auto effect = LastEffect();
	Check(effect.enable_bits == 12 && effect.left_trigger[0] == 0x21 &&
	          ZoneStrength(effect.left_trigger, 1) == 0 &&
	          ZoneStrength(effect.left_trigger, 2) == 2 && effect.right_trigger[0] == 0x25 &&
	          effect.right_trigger[1] == 0x84 && effect.right_trigger[3] == 1,
	      "masked updates lost a cached trigger or failed to scale its strength");
	CycleSetting(Setting::TriggerEffectIntensity);
	CycleSetting(Setting::TriggerEffectIntensity);
	effect = LastEffect();
	Check(ZoneStrength(effect.left_trigger, 2) == 6 && effect.right_trigger[3] == 5,
	      "restoring strong intensity did not recover original trigger strengths");
	Check(rumble.empty() && haptics.empty(), "trigger intensity resent vibration");
}

void TestIndependentOutputsAndPadSwitch() {
	Controller controller;
	haptics_handles_rumble = true;
	SetRumble(200, 100);
	now += 100;
	CycleSetting(Setting::VibrationIntensity);
	CycleSetting(Setting::VibrationIntensity);
	Check(rumble.empty() && haptics.back().large == 66 && haptics.back().small == 33 &&
	          haptics.back().duration == 65435,
	      "haptics rumble did not receive scaled motors and remaining duration");
	PadTriggerEffectParam param {};
	param.trigger_mask       = 1;
	param.command[0].mode    = 1;
	param.command[0].data[1] = 8;
	Check(PadSetTriggerEffect(1, &param) == 0, "trigger request failed");
	const auto vibration_calls = haptics.size();
	const auto trigger_calls   = effects.size();
	CycleSetting(Setting::SpeakerVolume);
	Check(haptics.size() == vibration_calls && effects.size() == trigger_calls,
	      "speaker volume resent controller effects");
	Connect(2);
	Disconnect(1);
	Check(GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID,
	      "disconnecting player 1 stole player 2's pad");
	Disconnect(2);
	Connect(2);
	Check(GetActiveControllerId() == 2, "active controller did not change");
	haptics.clear();
	effects.clear();
	CycleSetting(Setting::VibrationIntensity);
	CycleSetting(Setting::TriggerEffectIntensity);
	CycleSetting(Setting::TriggerEffectIntensity);
	Check(effects.empty(), "previous controller's trigger effects leaked to new pad");
	for (const auto& request: haptics) {
		Check(request.large == 0 && request.small == 0,
		      "previous controller's vibration leaked to new pad");
	}
	SetRumble(200, 100);
	Check(PadSetTriggerEffect(1, &param) == 0, "replacement pad trigger request failed");
	EmergencyShutdown();
	Check(GetActiveControllerId() == -1, "released controller remained active");
	haptics.clear();
	effects.clear();
	CycleSetting(Setting::VibrationIntensity);
	CycleSetting(Setting::TriggerEffectIntensity);
	Check(effects.empty(), "released controller received a trigger request");
	for (const auto& request: haptics) {
		Check(request.large == 0 && request.small == 0,
		      "released controller retained a cached vibration");
	}
}

void TestMonoLedPadGetsNoLightBar() {
	Controller             controller;
	const PadLightBarParam first {10, 20, 30, 0};
	const PadLightBarParam second {40, 50, 60, 0};
	Check(PadSetLightBar(1, &first) == 0 && pad_colors[1] == std::array<Uint8, 3> {10, 20, 30},
	      "a pad without an LED capability did not receive the light bar");
	mono_led[1] = true;
	Check(PadSetLightBar(1, &second) == 0 && pad_colors[1] == std::array<Uint8, 3> {10, 20, 30},
	      "a mono-LED pad received the light bar");
	mono_led[1] = false;
}

// A title that lets go of the light bar (PadResetLightBar) must not leave its last color on.
void TestResetLightBar() {
	using Color = std::array<Uint8, 3>;
	const PadLightBarParam police {0, 0, 255, 0};
	{
		Controller controller;
		Check(PadSetLightBar(1, &police) == OK && pad_colors[1] == Color {0, 0, 255}, "light bar request failed");
		Check(PadResetLightBar(1) == OK && pad_colors[1] == Color {0, 0, 64}, "the reset left the title's color on player 1's pad");
		Check(PadSetLightBar(1, &police) == OK && pad_colors[1] == Color {0, 0, 255}, "the color from before the reset was taken for a repeat");
		Check(PadResetLightBar(1) == OK, "second reset failed");
		Connect(2);
		Check(PadOpen(Config::GetPlayerUserId(1), 0, 0, nullptr) == 2, "player 2's port did not open");
		Check(PadJoin(2, 1) && PadSetLightBar(2, &police) == OK && PadResetLightBar(2) == OK, "player 2's reset failed");
		Check(pad_colors[2] == Color {64, 0, 0} && pad_colors[1] == Color {0, 0, 64}, "player 2's reset gave the wrong color or pad");
		Check(PadResetLightBar(77) != OK, "a handle that is none was reset");
	}
	{
		Controller controller;
		Check(PadSetLightBar(1, &police) == OK, "light bar request failed");
		EmergencyShutdown();
		Check(pad_colors[1] == Color {0, 0, 64}, "closing the game left the light bar dark or in the title's color");
	}
	Config::ConfigOptions options;
	options.controller_color = Config::ControllerColor {30, 40, 50};
	Config::Load(options);
	{
		Controller controller;
		Check(PadSetLightBar(1, &police) == OK && PadResetLightBar(1) == OK && pad_colors[1] == Color {30, 40, 50},
		      "the reset replaced the user's fixed color");
	}
	Config::Load(Config::ConfigOptions {});
}

void TestPlayerUserIds() {
	Check(Config::IsConfiguredUserIdValid(Config::MAX_USER_ID) &&
	          !Config::IsConfiguredUserIdValid(Config::MAX_USER_ID + 1) &&
	          !Config::IsConfiguredUserIdValid(254) && !Config::IsConfiguredUserIdValid(255),
	      "configured user IDs did not reserve a valid range for guests");
	Config::ConfigOptions options;
	options.user_id = Config::MAX_USER_ID;
	Config::Load(options);
	for (int player = 0; player < Config::MAX_PLAYERS; player++) {
		Check(Config::GetPlayerFromUserId(Config::GetPlayerUserId(player)) == player,
		      "player user ID did not round-trip at the upper limit");
	}
	Check(Config::GetPlayerUserId(3) == std::numeric_limits<int32_t>::max() &&
	          Config::GetPlayerFromUserId(-1) == -1,
	      "guest user ID overflowed or accepted an unknown user");
	Config::Load(Config::ConfigOptions {});
}

void TestMultiplayerRouting() {
	Controller controller;
	for (int player = 1; player < Config::MAX_PLAYERS; player++) {
		Check(PadOpen(Config::GetPlayerUserId(player), 0, 0, nullptr) == player + 1,
		      "a guest could not open its own pad port");
	}
	for (int id = 2; id <= 5; id++) {
		Connect(id);
	}
	Connect(2); // Duplicate device reports must not consume another port.
	const auto read = [](int handle) {
		PadData data {};
		Check(PadReadState(handle, &data) == OK, "player pad read failed");
		return data;
	};
	SetButton(1, PAD_BUTTON_CROSS, true);
	SetButton(2, PAD_BUTTON_CIRCLE, true);
	SetButton(5, PAD_BUTTON_TRIANGLE, true);
	Check(read(1).buttons == PAD_BUTTON_CROSS && read(2).buttons == PAD_BUTTON_CIRCLE &&
	          read(3).buttons == 0 && read(4).buttons == 0,
	      "physical pads did not route independently or overflow reached a player");

	SetRumble(100, 50);
	CycleKeyboardPlayer(); // Dedicated player 1; physical pad 1 waits.
	Check(GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID &&
	          read(2).buttons == PAD_BUTTON_CIRCLE && pad_rumble[1].large == 0 &&
	          pad_rumble[1].small == 0,
	      "keyboard reassignment changed an unaffected player or left pad output "
	      "running");
	for (int mode = 2; mode <= Config::MAX_PLAYERS; mode++) {
		CycleKeyboardPlayer();
	}
	CycleKeyboardPlayer(); // Shared player 1; all original pads must return.
	ResetInputState();
	SetAxis(2, Axis::LeftX, 128);
	SetAxis(2, Axis::LeftX, 255);
	PadUsed(2);
	Check(GetActiveControllerId() == 1, "with every pad a player, a stick or the menu's button took player 1");
	SetAxis(2, Axis::LeftX, 128);
	for (int id = 1; id <= 5; id++) {
		SetButton(id, 1u << id, true);
	}
	for (int handle = 1; handle <= Config::MAX_PLAYERS; handle++) {
		Check(read(handle).buttons == (1u << handle),
		      "cycling keyboard players lost or duplicated a connected pad");
	}

	// Moving the keyboard clears its held input from the old player.
	SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_TRIANGLE, true);
	CycleKeyboardPlayer();
	CycleKeyboardPlayer();
	SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_TRIANGLE, true);
	CycleKeyboardPlayer(); // Keyboard now moves from player 2 to player 3.
	Check((read(2).buttons & PAD_BUTTON_TRIANGLE) == 0,
	      "moving the keyboard retained a held button on its old player");
	CycleKeyboardPlayer();
	CycleKeyboardPlayer();
	Disconnect(2);
	SetButton(5, PAD_BUTTON_SQUARE, true);
	Check(read(2).buttons == (PAD_BUTTON_SQUARE | 1u << 5) && GetActiveControllerId() == 1, // (what was held on it all the time comes with it)
	      "waiting pad did not fill a free slot or an unaffected pad moved");
	Disconnect(99);
	Check(PadCheckHandle(std::numeric_limits<int>::min()) == PAD_ERROR_INVALID_HANDLE &&
	          PadClose(std::numeric_limits<int>::max()) == PAD_ERROR_INVALID_HANDLE,
	      "an extreme handle aliased a player port");
	closed_pads.clear();
	EmergencyShutdown();
	std::sort(closed_pads.begin(), closed_pads.end());
	Check(closed_pads == std::vector<int> {1, 3, 4, 5},
	      "shutdown did not close each registered host pad exactly once");
}

// KYTY_PAD_PLAYERS=all: every pad is a player, and what is chosen at an app counts all the same.
void TestChosenPlaceAmongAll() {
	Controller controller;
	Connect(2);
	{
		App app;
		Plugged far(3, {}, 1, FarPad::Choice {1, 1});
		Check(PadPlayer(3) == 0 && PadPlayer(1) == 2 && PadPlayer(2) == 1 && far.pad->refused == 0, "all: the app's pad is not player 1, or the one that gave way is no player");
	}
	Check(PadPlayer(1) == 0 && PadPlayer(2) == 1, "all: the pad that gave way is not player 1 again");
	{
		App app;
		Plugged far(3, {}, 1, FarPad::Choice {2, 2});
		Check(far.pad->refused == 1 && PadPlayer(1) == 0 && PadPlayer(2) == 1, "all: player 2 lost its place to the app");
	}
	{
		App     app;
		Plugged far(3, {}, 1, FarPad::Choice {FarPad::WATCHES, 4});
		SetButton(3, PAD_BUTTON_CROSS, true);
		Connect(4);
		Check(PadPlayer(3) == -1 && PadPlayer(4) == 2 && PadPlayer(1) == 0, "all: a watcher's pad is a player");
		Disconnect(4);
	}
	Disconnect(2);
	App app;
	Plugged far(3, {}, 1, FarPad::Choice {2, 3});
	Check(far.pad->refused == 0 && PadPlayer(1) == 0 && PadPlayer(3) == 1, "all: the app's pad is not player 2");
}

void TestDedicatedKeyboardOutputs() {
	Config::ConfigOptions options;
	options.keyboard_player  = 1;
	options.controller_color = Config::ControllerColor {30, 40, 50};
	Config::Load(options);
	Initialize();
	PadInit();
	for (int player = 0; player < Config::MAX_PLAYERS; player++) {
		Check(PadOpen(Config::GetPlayerUserId(player), 0, 0, nullptr) == player + 1,
		      "dedicated keyboard port did not open");
	}
	Connect(1);
	Connect(2);
	const PadVibrationParam request {100, 50};
	Check(PadSetVibration(3, &request) == OK, "player three vibration failed");
	SetButton(2, PAD_BUTTON_CROSS, true);
	CycleKeyboardPlayer(); // Pad 1 moves from player 2 to player 1.
	PadData data {};
	Check(GetActiveControllerId() == 1 && pad_colors[1] == *options.controller_color,
	      "moving a pad to an earlier slot cleared its configured lightbar");
	Check(PadReadState(3, &data) == OK && data.buttons == PAD_BUTTON_CROSS &&
	          pad_rumble[2].large == 100 * 257 && pad_rumble[2].small == 50 * 257,
	      "keyboard reassignment reset an unaffected player's input or output");
	haptics_handles_rumble = true;
	SetRumble(200, 100);
	for (int mode = 0; mode < 4; mode++) {
		CycleKeyboardPlayer();
	}
	Check(GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID && haptics.back().large == 0 &&
	          haptics.back().small == 0 && haptics.back().duration == 0,
	      "moving player one's pad retained its DualSense vibration request");
	Shutdown();
	Config::Load(Config::ConfigOptions {});
}

void TestTriggerTravel() {
	Check(controller_get_trigger(0) == 0 && controller_get_trigger(-5) == 0 && controller_get_trigger(127) == 0,
	      "a trigger at rest is not zero");
	Check(controller_get_trigger(128) == 1, "the first step of trigger travel is lost");
	Check(controller_get_trigger(32766) == 255 && controller_get_trigger(32767) == 255 &&
	          controller_get_trigger(40000) == 255,
	      "a full pull does not reach 255");
	for (int byte = 0; byte <= 255; byte++) {
		// A pad's byte widened to 15 bits comes back as the same byte.
		Check(controller_get_trigger((byte * 257) / 2) == byte, "a trigger byte changes on the way through");
	}
}

void TestTriggerEffectState() {
	Controller                       controller;
	PadTriggerEffectStateInformation info {{-1, -1}};
	const auto check_state = [&](int32_t left, int32_t right, const char* message) {
		Check(PadGetTriggerEffectState(1, &info) == OK && info.state[0] == left &&
		          info.state[1] == right,
		      message);
	};
	const auto axis = [&](int left, int right) {
		SetAxis(1, Axis::TriggerLeft, left);
		SetAxis(1, Axis::TriggerRight, right);
	};
	PadTriggerEffectParam param {};
	const auto            set_effect = [&] {
		Check(PadSetTriggerEffect(1, &param) == OK, "trigger request failed");
	};
	Check(PadGetTriggerEffectState(2, &info) == PAD_ERROR_INVALID_HANDLE && info.state[0] == -1 &&
	          info.state[1] == -1,
	      "invalid trigger handle changed the output");
	Check(PadGetTriggerEffectState(2, nullptr) == PAD_ERROR_INVALID_HANDLE,
	      "trigger state checked the output before the handle");
	Check(PadGetTriggerEffectState(1, nullptr) == PAD_ERROR_INVALID_ARG,
	      "trigger state accepted a null output");
	check_state(0, 0, "unset trigger effects did not report off");

	param.trigger_mask       = 3;
	param.command[0].mode    = 1;
	param.command[0].data[0] = 7;
	param.command[0].data[1] = 8;
	param.command[1].mode    = 2;
	param.command[1].data[0] = 2;
	param.command[1].data[1] = 7;
	param.command[1].data[2] = 6;
	set_effect();
	axis(191, 63);
	check_state(1, 3, "triggers activated before the documented start positions");
	axis(192, 64);
	check_state(2, 4, "triggers did not activate at the documented start positions");
	axis(255, 223);
	check_state(2, 4, "weapon fired before its end position");
	SetAxis(1, Axis::TriggerRight, 224);
	SetAxis(1, Axis::TriggerRight, 100);
	check_state(2, 5, "unpolled weapon firing was lost on partial release");
	check_state(2, 5, "reading trigger state changed the weapon latch");
	set_effect();
	check_state(2, 5, "repeating a weapon request rearmed a held trigger");
	CycleSetting(Setting::TriggerEffectIntensity);
	check_state(2, 5, "muting trigger effects changed their reported states");

	// A rejected two-trigger request must leave both cached commands and states intact.
	auto invalid               = param;
	invalid.command[0].mode    = 0;
	invalid.command[1].data[1] = 2;
	Check(PadSetTriggerEffect(1, &invalid) == PAD_ERROR_INVALID_ARG,
	      "invalid weapon end position was accepted");
	SetAxis(1, Axis::TriggerLeft, 255);
	check_state(2, 5, "an invalid request changed cached trigger commands or states");
	SetAxis(1, Axis::TriggerRight, 63);
	SetAxis(1, Axis::TriggerRight, 100);
	check_state(2, 4, "unpolled release did not rearm the weapon");
	param.trigger_mask       = 2;
	param.command[1].data[1] = 8;
	set_effect();
	axis(255, 253);
	check_state(2, 4, "weapon end position 8 fired before output 254");
	SetAxis(1, Axis::TriggerRight, 254);
	check_state(2, 5, "weapon end position 8 did not fire at output 254");

	// Masked updates preserve the other trigger, including its fired state.
	param.trigger_mask       = 1;
	param.command[0].data[0] = 9;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 254);
	check_state(1, 5, "feedback position 9 activated before full travel");
	SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::TriggerLeft, 255);
	check_state(2, 5, "keyboard trigger travel did not activate feedback");
	param.command[0].data[0] = 0;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 8);
	check_state(2, 5, "pressed feedback at position 0 was suppressed");
	param.command[0].data[1] = 0;
	set_effect();
	check_state(0, 5, "zero-strength feedback reported an effect state");

	param.command[0]         = {};
	param.command[0].mode    = 1;
	param.command[0].data[0] = 0;
	param.command[0].data[1] = 8;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 0);
	check_state(1, 5, "feedback from position 0 reported active at rest");
	SetAxis(1, Axis::TriggerLeft, 7);
	check_state(1, 5, "feedback from position 0 reported active below the press threshold");
	SetAxis(1, Axis::TriggerLeft, 8);
	check_state(2, 5, "feedback from position 0 did not activate when pressed");

	param.command[0]         = {};
	param.command[0].mode    = 4;
	param.command[0].data[0] = 4;
	param.command[0].data[2] = 4;
	param.command[0].data[8] = 4;
	set_effect();
	const int feedback_cases[][2] = {{0, 2},  {1, 1},   {31, 1},  {32, 2},  {63, 2},
	                                 {64, 1}, {223, 1}, {224, 2}, {254, 2}, {255, 1}};
	for (const auto& test: feedback_cases) {
		SetAxis(1, Axis::TriggerLeft, test[0]);
		check_state(test[1], 5, "multi-position feedback used the wrong position");
	}

	param.command[0]         = {};
	param.command[0].mode    = 5;
	param.command[0].data[0] = 3;
	param.command[0].data[1] = 7;
	param.command[0].data[2] = 2;
	param.command[0].data[3] = 6;
	set_effect();
	const int slope_cases[][2] = {{63, 1}, {64, 2}, {191, 2}, {192, 1}, {255, 1}};
	for (const auto& test: slope_cases) {
		SetAxis(1, Axis::TriggerLeft, test[0]);
		check_state(test[1], 5, "slope feedback did not respect its start and end");
	}
	param.command[0].data[0] = 0;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 0);
	check_state(2, 5, "slope feedback at position 0 was suppressed");

	param.command[0]         = {};
	param.command[0].mode    = 3;
	param.command[0].data[0] = 6;
	param.command[0].data[1] = 4;
	param.command[0].data[2] = 20;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 159);
	check_state(6, 5, "vibration activated before position 6");
	SetAxis(1, Axis::TriggerLeft, 160);
	check_state(7, 5, "vibration did not activate at position 6");
	param.command[0].data[0] = 0;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 0);
	check_state(7, 5, "vibration at position 0 was suppressed");
	param.command[0].data[2] = 0;
	set_effect();
	check_state(0, 5, "zero-frequency vibration reported an effect state");

	param.command[0]          = {};
	param.command[0].mode     = 6;
	param.command[0].data[0]  = 20;
	param.command[0].data[10] = 4;
	set_effect();
	SetAxis(1, Axis::TriggerLeft, 254);
	check_state(6, 5, "multi-position vibration activated before position 9");
	SetAxis(1, Axis::TriggerLeft, 255);
	check_state(7, 5, "multi-position vibration did not activate at position 9");
	param.command[0].data[0] = 0;
	set_effect();
	check_state(0, 5, "zero-frequency multi-position vibration reported an effect state");

	ResetInputState();
	check_state(0, 3, "input reset retained a fired weapon");
	param.command[0].mode = 0;
	set_effect();
	check_state(0, 3, "off mode retained an effect state");
	Connect(2);
	Disconnect(1);
	check_state(0, 0, "switching controllers retained effect states");
	param.trigger_mask       = 3;
	param.command[0].mode    = 4;
	param.command[1].data[2] = 0;
	set_effect();
	check_state(0, 0, "forceless multi-position feedback and weapon reported effect states");
}

void TestUnreadPressSurvivesStickBurst() {
	Controller              controller;
	std::array<PadData, 64> data {};
	SetButton(1, PAD_BUTTON_CROSS, true);
	for (int value = 0; value < 100; value++) {
		SetAxis(1, Axis::LeftX, value);
	}
	SetButton(1, PAD_BUTTON_CROSS, false);
	for (int value = 100; value < 200; value++) {
		SetAxis(1, Axis::LeftX, value);
	}
	Check(PadRead(1, data.data(), 64) == 2 && data[0].buttons == PAD_BUTTON_CROSS &&
	          data[0].left_stick_x == 99 && data[1].buttons == 0 && data[1].left_stick_x == 199,
	      "a stick burst pushed an unread press out of the pad history");
	SetAxis(1, Axis::LeftX, 50);
	SetButton(1, PAD_BUTTON_CROSS, true);
	Check(PadRead(1, data.data(), 64) == 2 && data[0].buttons == 0 &&
	          data[0].left_stick_x == 50 && data[1].buttons == PAD_BUTTON_CROSS,
	      "a stick move after a read did not add a sample");
}

void TestTouchWithoutClick() {
	Controller controller;
	PadData    data {};
	SetTouchPad(HOST_INPUT_CONTROLLER_ID, 1, true, 0.2f, 0.5f, false);
	Check(PadReadState(1, &data) == 0 && data.touch_data.touch_num == 1 && data.buttons == 0,
	      "a touch without a click pressed the touch pad button");
	SetTouchPad(HOST_INPUT_CONTROLLER_ID, 0, true, 0.25f, 0.5f);
	Check(PadReadState(1, &data) == 0 && data.buttons == PAD_BUTTON_TOUCH_PAD,
	      "a host input touch did not press the touch pad button");
	// The size a title is told is the size the touches are in, up to the last corner.
	PadControllerInformation info {};
	Check(PadGetControllerInformation(1, &info) == 0 && info.touch_resolution_x == 1920 && info.touch_resolution_y == 1080 &&
	          info.stick_dead_zone_left == 13 && info.stick_dead_zone_right == 13,
	      "the touch pad's size or the dead zones");
	SetTouchPad(HOST_INPUT_CONTROLLER_ID, 0, true, 1.0f, 1.0f);
	Check(PadReadState(1, &data) == 0 && data.touch_data.touch[0].x == info.touch_resolution_x && data.touch_data.touch[0].y == info.touch_resolution_y,
	      "the corner of the touch pad is not at its size");
}

// KYTY_PAD_TRACKPADS unset (split): each of two trackpads is its half of the touch pad, one finger each; a pad with one
// touch pad (DualSense) is unchanged.
// A trackpad click on a Steam Controller (2026) ticks its side, as strong as the profile says; other pads do not.
void TestTrackpadClickFeedback() {
	namespace Profiles = Libs::Controller::PadProfiles;
	const std::string dir = "/tmp/controller_settings_profiles." + std::to_string(getpid());
	setenv("KYTY_PAD_PROFILES", dir.c_str(), 1);
	Profiles::ResetForTests();
	grip_ticks.clear();
	Profiles::NotePad(41, 0x28de, 0x1304, SDL_GAMEPAD_TYPE_STANDARD);
	Profiles::NotePad(42, 0x054c, 0x0ce6, SDL_GAMEPAD_TYPE_PS5);
	TrackpadClickFeedback(41, false, true);
	TrackpadClickFeedback(41, true, false);
	TrackpadClickFeedback(42, false, true);
	Check(grip_ticks.size() == 2 && grip_ticks[0].controller == 41 && grip_ticks[0].side == 1 &&
	          grip_ticks[0].gain_db == 0 && grip_ticks[1].side == 2 && grip_ticks[1].gain_db == -6,
	      "a click did not tick its side at 0 dB (release -6 dB), or a DualSense ticked");
	grip_ticks.clear();
	Profiles::SetStrengthPercent(41, Profiles::Strength::TrackpadClick, 50);
	TrackpadClickFeedback(41, false, true);
	Profiles::SetStrengthPercent(41, Profiles::Strength::TrackpadClick, 0);
	TrackpadClickFeedback(41, false, true);
	Check(grip_ticks.size() == 1 && grip_ticks[0].gain_db == -6, "the profile's click strength was not applied");
	Profiles::ResetForTests();
	unsetenv("KYTY_PAD_PROFILES");
	std::string rm = "rm -rf " + dir;
	(void)std::system(rm.c_str());
}

// Per-game strengths and switches: "<title>.<key>=" lines win over the line for every game, which wins over the global
// setting; each layer is set on its own; other games' lines and unknown lines are kept on rewrite.
void TestPerGameStrengths() {
	namespace Profiles = Libs::Controller::PadProfiles;
	using S            = Profiles::Strength;
	using O            = Profiles::Option;
	const std::string dir = "/tmp/controller_settings_pergame." + std::to_string(getpid());
	(void)std::system(("mkdir -p " + dir).c_str());
	const std::string file = dir + "/steam";
	{
		FILE* f = std::fopen(file.c_str(), "w");
		Check(f != nullptr, "cannot write the test profile");
		std::fputs("vibration=50\nspeaker_volume=12\ngrip_speaker=0\nPPSA07631.vibration=30\n"
		           "PPSA07631.grip_speaker=1\nPPSA07631.trigger_effects=abc\nPPSA99999.vibration=80\n"
		           "PPSA99999.map.South=Circle\nPPSA99999.receiver_mono=1\n",
		           f);
		std::fclose(f);
	}
	const auto read_file = [&] {
		std::string s = "\n";
		FILE*       f = std::fopen(file.c_str(), "r");
		Check(f != nullptr, "the profile was not written");
		for (int c; (c = std::fgetc(f)) != EOF;) {
			s += static_cast<char>(c);
		}
		std::fclose(f);
		return s;
	};
	const auto has = [&](const std::string& s, const char* line) {
		return s.find(std::string("\n") + line + "\n") != std::string::npos;
	};
	setenv("KYTY_PAD_PROFILES", dir.c_str(), 1);
	setenv("KYTY_MENU_SETTINGS", "/nonexistent/menu/PPSA07631", 1);
	Profiles::ResetForTests();
	Profiles::NotePad(41, 0x28de, 0x1302, SDL_GAMEPAD_TYPE_STANDARD);
	Check(Profiles::StrengthPercent(41, S::Vibration) == 30 && Profiles::StrengthPercentIn(41, S::Vibration, true) == 30 &&
	          Profiles::StrengthPercentIn(41, S::Vibration, false) == 50,
	      "this game's vibration line did not win over the line for every game");
	Check(GetPadSettingScale(Setting::VibrationIntensity, 41) == 0.30f, "the pad's scale did not use this game's line");
	Check(Profiles::StrengthPercent(41, S::SpeakerVolume) == 12, "a key without a game line lost the line for every game");
	Check(Profiles::StrengthPercent(41, S::TriggerEffects) == -1, "an invalid game line was not ignored");
	Check(Profiles::OptionValue(41, O::GripSpeaker) == 1 && Profiles::OptionValueIn(41, O::GripSpeaker, false) == 0,
	      "this game's switch did not win over the line for every game");
	Check(Profiles::OptionValue(41, O::ReceiverMono) == -1, "another game's switch applied to this game");
	// Each layer on its own (the menu's "Applies to" scope); the plain setter is the line for every game.
	Profiles::SetStrengthPercentIn(41, S::Vibration, true, 40);
	Profiles::SetStrengthPercent(41, S::SpeakerVolume, 25);
	Check(Profiles::StrengthPercent(41, S::Vibration) == 40 &&
	          Profiles::StrengthPercentIn(41, S::Vibration, false) == 50 &&
	          Profiles::StrengthPercentIn(41, S::SpeakerVolume, true) == -1 &&
	          Profiles::StrengthPercent(41, S::SpeakerVolume) == 25,
	      "a setter changed the wrong layer");
	Profiles::SetStrengthPercentIn(41, S::Vibration, true, -1);
	Check(Profiles::StrengthPercent(41, S::Vibration) == 50 && Profiles::StrengthPercentIn(41, S::Vibration, true) == -1,
	      "removing this game's line did not hand back to the line for every game");
	Profiles::SetStrengthPercentIn(41, S::TrackpadClick, true, 999);
	Profiles::SetOptionValueIn(41, O::GripSpeaker, true, 0);
	Check(Profiles::StrengthPercent(41, S::TrackpadClick) == 200 && Profiles::OptionValueIn(41, O::GripSpeaker, true) == 0,
	      "a game line was not set or not bounded");
	auto s = read_file();
	Check(has(s, "vibration=50") && has(s, "speaker_volume=25") && has(s, "grip_speaker=0") &&
	          has(s, "PPSA07631.trackpad_click=200") && has(s, "PPSA07631.grip_speaker=0") &&
	          s.find("PPSA07631.vibration") == std::string::npos && s.find("PPSA07631.trigger_effects") == std::string::npos,
	      "the rewritten file does not hold this game's lines as set");
	Check(has(s, "PPSA99999.vibration=80") && has(s, "PPSA99999.map.South=Circle") && has(s, "PPSA99999.receiver_mono=1"),
	      "another game's lines were not kept");
	// Read back.
	Profiles::ResetForTests();
	Profiles::NotePad(41, 0x28de, 0x1302, SDL_GAMEPAD_TYPE_STANDARD);
	Check(Profiles::StrengthPercent(41, S::TrackpadClick) == 200 && Profiles::StrengthPercent(41, S::Vibration) == 50 &&
	          Profiles::OptionValue(41, O::GripSpeaker) == 0,
	      "the saved game lines did not read back");
	// No title: game lines do not apply, cannot be set, and are kept.
	unsetenv("KYTY_MENU_SETTINGS");
	Profiles::ResetForTests();
	Profiles::NotePad(41, 0x28de, 0x1302, SDL_GAMEPAD_TYPE_STANDARD);
	Check(Profiles::StrengthPercent(41, S::TrackpadClick) == -1 && Profiles::OptionValue(41, O::GripSpeaker) == 0,
	      "a game's line applied without a title");
	Profiles::SetStrengthPercentIn(41, S::Vibration, true, 70);
	Check(Profiles::StrengthPercentIn(41, S::Vibration, true) == -1, "a game line was set without a title");
	Profiles::SetStrengthPercent(41, S::SpeakerVolume, 42);
	s = read_file();
	Check(has(s, "speaker_volume=42") && has(s, "PPSA07631.trackpad_click=200") && has(s, "PPSA99999.vibration=80"),
	      "game lines were lost when the file was rewritten without a title");
	// A Steam Controller's vibration line of 50 (shown as 100%) plays as before; without a line it plays at half the
	// global setting (also shown as 100%). Other kinds and strengths keep the global setting.
	Check(GetPadSettingScale(Setting::VibrationIntensity, 41) == 0.5f, "a steam vibration line of 50 changed");
	Profiles::SetStrengthPercent(41, S::Vibration, -1);
	Profiles::NotePad(42, 0x054c, 0x0ce6, SDL_GAMEPAD_TYPE_PS5);
	Check(Profiles::StrengthPercent(41, S::Vibration) == -1 &&
	          GetPadSettingScale(Setting::VibrationIntensity, 41) == GetSettingScale(Setting::VibrationIntensity) * 0.5f &&
	          GetPadSettingScale(Setting::VibrationIntensity, 42) == GetSettingScale(Setting::VibrationIntensity) &&
	          GetPadSettingScale(Setting::TriggerEffectIntensity, 41) ==
	              GetSettingScale(Setting::TriggerEffectIntensity),
	      "a steam pad without a vibration line did not play at half the global setting, or another kind changed");
	Profiles::ResetForTests();
	unsetenv("KYTY_PAD_PROFILES");
	(void)std::system(("rm -rf " + dir).c_str());
}

// A folder for controller profiles, gone at the end.
struct ProfileFolder {
	explicit ProfileFolder(const char* name): dir(std::string("/tmp/") + name + "." + std::to_string(getpid())) {
		(void)std::system(("mkdir -p " + dir).c_str());
		setenv("KYTY_PAD_PROFILES", dir.c_str(), 1);
		PadProfiles::ResetForTests();
	}
	~ProfileFolder() {
		unsetenv("KYTY_PAD_PROFILES");
		unsetenv("KYTY_MENU_SETTINGS");
		PadProfiles::ResetForTests();
		(void)std::system(("rm -rf " + dir).c_str());
	}
	std::string dir;
};

PadData ReadPad() {
	PadData data {};
	Check(PadReadState(1, &data) == OK, "pad read failed");
	return data;
}

// The profile's light, dead zone and trigger lines: bounds, layers, and a file from before them.
void TestShapingLines() {
	namespace Profiles = PadProfiles;
	using S            = Profiles::Strength;
	ProfileFolder     folder("controller_settings_shaping");
	const std::string file = folder.dir + "/xbox";
	const auto        read = [&] {
		std::ifstream in(file);
		return "\n" + std::string(std::istreambuf_iterator<char>(in), {});
	};
	const auto pad = [] {
		Profiles::ResetForTests();
		Profiles::NotePad(41, 0x045e, 0x028e, SDL_GAMEPAD_TYPE_XBOX360);
	};
	constexpr S keys[] = {S::LightBrightness, S::StickDeadZone, S::TriggerStart, S::TriggerEnd};
	setenv("KYTY_MENU_SETTINGS", "/nonexistent/menu/PPSA07631", 1);

	std::ofstream(file) << "vibration=50\nmap.South=Circle\n";
	pad();
	for (const S key: keys) {
		Check(Profiles::StrengthPercent(41, key) == -1, "an old file gave a setting it does not have");
	}
	Profiles::SetStrengthPercent(41, S::Vibration, 60);
	Check(read().find("_zone") == std::string::npos && read().find("trigger_") == std::string::npos && read().find("light_") == std::string::npos,
	      "an old file got lines nobody set");

	std::ofstream(file) << "light_brightness=9\nstick_dead_zone=31\ntrigger_start=51\ntrigger_end=49\n"
	                       "PPSA07631.light_brightness=101\nPPSA07631.stick_dead_zone=-1\nPPSA07631.trigger_end=50x\n";
	pad();
	for (const S key: keys) {
		Check(Profiles::StrengthPercent(41, key) == -1, "a line out of its bounds was taken");
	}

	std::ofstream(file) << "light_brightness=20\nstick_dead_zone=10\ntrigger_start=5\ntrigger_end=80\n"
	                       "PPSA07631.stick_dead_zone=0\nPPSA07631.trigger_end=100\nPPSA99999.trigger_start=50\n";
	pad();
	Check(Profiles::StrengthPercent(41, S::LightBrightness) == 20 && Profiles::StrengthPercent(41, S::StickDeadZone) == 0 &&
	          Profiles::StrengthPercent(41, S::TriggerStart) == 5 && Profiles::StrengthPercent(41, S::TriggerEnd) == 100 &&
	          Profiles::StrengthPercentIn(41, S::StickDeadZone, false) == 10,
	      "this game's lines did not win over the lines for every game");
	Profiles::SetStrengthPercentIn(41, S::StickDeadZone, true, -1);
	Profiles::SetStrengthPercentIn(41, S::TriggerEnd, true, 0);
	Profiles::SetStrengthPercentIn(41, S::TriggerStart, true, 99);
	Profiles::SetStrengthPercentIn(41, S::LightBrightness, false, 1);
	Check(Profiles::StrengthPercent(41, S::StickDeadZone) == 10 && Profiles::StrengthPercent(41, S::TriggerEnd) == 50 &&
	          Profiles::StrengthPercent(41, S::TriggerStart) == 50 && Profiles::StrengthPercent(41, S::LightBrightness) == 10,
	      "a value was not kept in its bounds, or Default did not give the line for every game");
	const auto text = read();
	for (const char* line: {"light_brightness=10", "stick_dead_zone=10", "trigger_start=5", "trigger_end=80", "PPSA07631.trigger_end=50",
	                        "PPSA07631.trigger_start=50", "PPSA99999.trigger_start=50"}) {
		Check(text.find(std::string("\n") + line + "\n") != std::string::npos, "a line was not written");
	}
	Check(text.find("PPSA07631.stick_dead_zone") == std::string::npos, "a removed line was written");
	pad();
	Check(Profiles::StrengthPercent(41, S::TriggerEnd) == 50 && Profiles::StrengthPercent(41, S::StickDeadZone) == 10,
	      "the written lines did not read back");
}

void TestStickDeadZone() {
	namespace Profiles = PadProfiles;
	ProfileFolder folder("controller_settings_stick");
	Controller    controller;
	const auto    left = [](int x, int y) {
		const auto data = ReadPad();
		return data.left_stick_x == x && data.left_stick_y == y;
	};
	const auto right = [](int x, int y) {
		const auto data = ReadPad();
		return data.right_stick_x == x && data.right_stick_y == y;
	};
	// Without a setting every value goes through.
	for (int value = 0; value < 256; value++) {
		SetAxis(1, Axis::LeftX, value);
		SetAxis(1, Axis::RightY, 255 - value);
		Check(left(value, 128) && right(128, 255 - value), "a stick value changed without a dead zone");
	}
	SetAxis(1, Axis::LeftX, 128);
	SetAxis(1, Axis::RightY, 128);
	Profiles::SetStrengthPercent(1, Profiles::Strength::StickDeadZone, 20);
	SetAxis(1, Axis::LeftX, 145);
	SetAxis(1, Axis::RightY, 110);
	Check(left(128, 128) && right(128, 128), "a stick inside its dead zone moved");
	std::array<PadData, 64> samples {};
	const int               n = PadRead(1, samples.data(), 64);
	Check(n > 0 && samples[static_cast<size_t>(n) - 1].left_stick_x == 128, "PadRead gave another value than PadReadState");
	// Round: the other axis takes the stick out of the zone, and this one comes with it.
	SetAxis(1, Axis::LeftY, 255);
	Check(left(145, 255), "the rim was moved, or one axis was cut on its own");
	SetAxis(1, Axis::LeftY, 128);
	Check(left(128, 128), "a stick back inside its dead zone stayed out");
	SetAxis(1, Axis::LeftX, 128 + 26);
	Check(left(129, 128), "the movement does not begin at 0 behind the dead zone");
	SetAxis(1, Axis::LeftX, 255);
	Check(left(255, 128), "a full tilt is not full");
	SetAxis(1, Axis::LeftX, 128);
	// The keyboard and the mouse have none, and a pad at rest does not leak into them.
	SetAxis(1, Axis::LeftX, 140);
	SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftY, 120);
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 135, 128);
	Check(left(128, 120) && right(135, 128), "host input went through the pad's dead zone");
	SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftY, 128);
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 128, 128);
	// A pad at rest reports its noise all the time: the mouse keeps what it gave, on both axes.
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 220, 60);
	for (const int noise: {130, 126, 140, 128}) {
		SetAxis(1, Axis::RightX, noise);
		SetAxis(1, Axis::RightY, 256 - noise);
		Check(right(220, 60), "a pad at rest cut the stick the mouse gave");
	}
	// Moved out of its zone the pad has the stick, and lets go of it at rest.
	SetAxis(1, Axis::RightX, 0);
	Check(right(0, 60), "a pad that is moved did not take the stick from the mouse");
	SetAxis(1, Axis::RightX, 128);
	Check(right(128, 60), "a pad back at rest did not let go of the stick");
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 128, 128);
	// The tilt taken over from the mouse goes back to it as it was.
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 140, 128);
	ToggleGyroEmulation(1);
	ToggleGyroEmulation(1);
	Check(right(140, 128), "the pad's dead zone cut the mouse after the tilt");
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 128, 128);
	// The tilt is the whole stick; the dead zone is back after it.
	SetAxis(1, Axis::RightX, 140);
	ToggleGyroEmulation(1);
	Check(right(128, 128) && ReadPad().orientation_z != 0.0f, "the dead zone cut the emulated tilt");
	SetAxis(1, Axis::RightX, 145);
	const float tilt = ReadPad().orientation_z;
	ToggleGyroEmulation(1);
	Check(tilt != 0.0f && right(128, 128), "the stick came back from the tilt without its dead zone");
	SetAxis(1, Axis::RightX, 255);
	Check(right(255, 128), "the right stick was lost after the tilt");
	ResetInputState();
	SetAxis(1, Axis::RightY, 129);
	Check(right(128, 128), "a reset kept a stick");
	Profiles::SetStrengthPercent(1, Profiles::Strength::StickDeadZone, -1);
	SetAxis(1, Axis::RightY, 130);
	Check(right(128, 130), "the dead zone stayed after it was taken away");
	// Without a dead zone the noise of one axis leaves the mouse's other one alone, as it did.
	SetRightStick(HOST_INPUT_CONTROLLER_ID, 220, 60);
	SetAxis(1, Axis::RightY, 131);
	Check(right(220, 131), "without a dead zone a pad's axis moved the other one");
}

void TestLightBrightness() {
	namespace Profiles = PadProfiles;
	using Color        = std::array<Uint8, 3>;
	ProfileFolder          folder("controller_settings_light");
	const PadLightBarParam orange {200, 100, 0, 0};
	const auto             set = [](int percent) { Profiles::SetStrengthPercent(1, Profiles::Strength::LightBrightness, percent); };
	const auto             level = [] {
		return effect_size == 43 && effects.back()[38] == 1 ? static_cast<int>(effects.back()[42]) : -1;
	};
	{
		Controller            controller;
		PadTriggerEffectParam param {};
		param.trigger_mask       = 1;
		param.command[0].mode    = 1;
		param.command[0].data[1] = 8;
		Check(PadSetLightBar(1, &orange) == OK && PadSetTriggerEffect(1, &param) == OK && pad_colors[1] == Color {200, 100, 0} &&
		          effect_size == 32,
		      "without a setting the light or the trigger report changed");
		PadLightChanged();
		Check(effects.size() == 1, "the light was sent again without a change");
		set(20);
		PadLightChanged();
		Check(pad_colors[1] == Color {40, 20, 0} && level() == 2 && LastEffect().enable_bits == 0x0c && LastEffect().left_trigger[0] == 0x21 &&
		          LastEffect().right_trigger[0] == 5,
		      "Dim did not reach the light at once, or it changed a trigger");
		// Changed without a call: the same color again is right all the same.
		set(50);
		Check(PadSetLightBar(1, &orange) == OK && pad_colors[1] == Color {100, 50, 0} && level() == 1, "the same color again kept the old brightness");
		Check(PadResetLightBar(1) == OK && pad_colors[1] == Color {0, 0, 32}, "the player's own color is not at the set brightness");
		Check(PadSetLightBar(1, &orange) == OK && PadSetTriggerEffect(1, &param) == OK && level() == 1, "a trigger report lost the level");
		set(-1);
		PadLightChanged();
		Check(pad_colors[1] == Color {200, 100, 0} && level() == 0, "back to Bright is not the title's color");
		Check(PadSetTriggerEffect(1, &param) == OK && level() == 0, "a trigger report could take the way back to Bright from the queue");
		set(20);
		// Another pad of the kind has it from the start; at the end it is left bright.
		lights_sent = 0;
		effects.clear();
		Connect(2);
		Check(lights_sent == 1 && effects.size() == 1, "a dimmed pad's light was not sent once to a new player");
		Check(level() == 2 && pad_colors[2] == Color {13, 0, 0}, "a second pad does not start at the set brightness");
		Disconnect(1);
	}
	Check(effect_size == 43 && effects.back()[38] == 1 && effects.back()[42] == 0, "a pad was left dim");
	{
		Controller controller; // connects a pad that no title has given a color
		Check(pad_colors[1] == Color {0, 0, 13} && effects.empty(), "a new pad does not show its player's color at the set brightness");
		haptics.clear();
	}
	fake_type = SDL_GAMEPAD_TYPE_PS4;
	Profiles::ResetForTests();
	{
		Controller controller; // another kind: no line
		Check(PadSetLightBar(1, &orange) == OK && pad_colors[1] == Color {200, 100, 0}, "another kind of controller was dimmed");
		effects.clear();
		set(50);
		PadLightChanged();
		Check(pad_colors[1] == Color {100, 50, 0} && effects.empty(), "a light bar without a DualSense's level was not dimmed");
	}
	fake_type = SDL_GAMEPAD_TYPE_PS5;
}

void TestSplitTrackpads() {
	Controller controller;
	PadData    data {};
	Check(SplitTrackpads(2) && !SplitTrackpads(1), "two trackpads are not split by default");
	SetGamepadTouchPad(1, 2, 0, 0, true, 1.0f, 0.5f);
	SetGamepadTouchPad(1, 2, 1, 0, true, 0.5f, 0.5f);
	Check(PadReadState(1, &data) == 0 && data.touch_data.touch_num == 2 && data.touch_data.touch[0].x == 960 &&
	          data.touch_data.touch[1].x == 1440 && data.buttons == 0,
	      "the trackpads did not land on their halves of the touch pad");
	SetGamepadTouchPad(1, 2, 0, 0, false, 1.0f, 0.5f);
	SetGamepadTouchPad(1, 2, 1, 1, true, 0.1f, 0.5f);
	Check(PadReadState(1, &data) == 0 && data.touch_data.touch_num == 1 && data.touch_data.touch[0].x == 1440,
	      "a lifted trackpad stayed down or a trackpad took a second finger");
	SetGamepadTouchPad(1, 2, 1, 0, false, 0.5f, 0.5f);
	SetGamepadTouchPad(1, 1, 0, 1, true, 0.5f, 0.5f);
	Check(PadReadState(1, &data) == 0 && data.touch_data.touch_num == 1 && data.touch_data.touch[0].x == 960,
	      "a DualSense touch was moved by the trackpad split");
}

void TestVrControllerInformation() {
	constexpr int                    left  = PAD_HANDLE_VR_LEFT;
	constexpr int                    right = PAD_HANDLE_VR_LEFT + 1;
	PadVrControllerDeviceInformation info {};
	PadTriggerEffectStateInformation triggers {};
	Check(PadVrControllerGetDeviceInformation(left, nullptr) == PAD_ERROR_NOT_INITIALIZED &&
	          PadVrControllerGetTriggerEffectStates(left, right, nullptr) ==
	              PAD_ERROR_NOT_INITIALIZED &&
	          PadVrControllerSetVibrationMode(left, 0) == PAD_ERROR_NOT_INITIALIZED,
	      "an uninitialized library checked a Sense controller call's argument first");
	Config::ConfigOptions options;
	options.vr_enabled      = true;
	options.keyboard_player = 2; // Only host pad 1 connects the first player.
	Config::Load(options);
	Vr::headset_state = Vr::HeadsetState::Worn; // Without controllers of its own: each reads the first player.
	{
		Controller controller;
		const int  user = Config::GetUserId();
		Check(PadOpen(user, 3, 0, nullptr) == left && PadOpen(user, 4, 0, nullptr) == right,
		      "the Sense controller ports did not open");
		// The output starts filled, so every byte, reserve included, must be written.
		const auto info_is = [&](int handle, uint32_t hand_type, uint8_t dead_zone) {
			PadVrControllerDeviceInformation expected {};
			expected.hand_type       = hand_type;
			expected.stick_dead_zone = dead_zone;
			expected.connected_count = 1;
			expected.connected       = hand_type != 0;
			std::memset(&info, 0xff, sizeof(info));
			return PadVrControllerGetDeviceInformation(handle, &info) == OK &&
			       std::memcmp(&info, &expected, sizeof(info)) == 0;
		};
		// A rejected handle leaves the output untouched.
		const auto info_rejected = [&](int handle) {
			std::memset(&info, 0xff, sizeof(info));
			const auto filled = info;
			return PadVrControllerGetDeviceInformation(handle, &info) == PAD_ERROR_INVALID_HANDLE &&
			       std::memcmp(&info, &filled, sizeof(info)) == 0;
		};
		const auto triggers_off = [&] {
			triggers = {{-1, -1}};
			return PadVrControllerGetTriggerEffectStates(left, right, &triggers) == OK &&
			       triggers.state[0] == 0 && triggers.state[1] == 0;
		};
		Check(info_is(left, 1, 13) && info_is(right, 2, 13) && triggers_off(),
		      "connected Sense controllers reported the wrong information");
		Check(PadVrControllerGetDeviceInformation(1, nullptr) == PAD_ERROR_INVALID_ARG &&
		          info_rejected(1) &&
		          PadVrControllerGetTriggerEffectStates(right, left, nullptr) ==
		              PAD_ERROR_INVALID_ARG &&
		          PadVrControllerGetTriggerEffectStates(right, left, &triggers) ==
		              PAD_ERROR_INVALID_HANDLE,
		      "a Sense controller query accepted a null output or a wrong handle");
		Check(PadVrControllerSetVibrationMode(left, 1) == OK &&
		          PadVrControllerSetVibrationMode(right, 5) == OK &&
		          PadVrControllerSetVibrationMode(1, 0) == PAD_ERROR_INVALID_ARG &&
		          PadVrControllerSetVibrationMode(1, 6) == PAD_ERROR_INVALID_ARG &&
		          PadVrControllerSetVibrationMode(1, 1) == PAD_ERROR_INVALID_HANDLE,
		      "a Sense controller vibration mode or handle was checked wrongly");
		Disconnect(1);
		Check(info_is(left, 0, 0) && info_is(right, 0, 0) && triggers_off(),
		      "disconnected Sense controllers reported the wrong information");
		Check(PadClose(right) == OK && info_rejected(right) &&
		          PadVrControllerSetVibrationMode(right, 1) == PAD_ERROR_INVALID_HANDLE &&
		          PadVrControllerGetTriggerEffectStates(left, right, &triggers) ==
		              PAD_ERROR_INVALID_HANDLE &&
		          PadClose(left) == OK,
		      "a closed Sense controller port kept a usable handle");
	}
	Vr::headset_state = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

// Sense controllers opened before a headset is there: not connected, and nothing of player 1's pad in them; they come and go with it.
void TestSenseControllersComeWithTheHeadset() {
	constexpr int         left = PAD_HANDLE_VR_LEFT;
	Config::ConfigOptions options;
	options.vr_enabled      = true;
	options.keyboard_player = 2;
	Config::Load(options);
	{
		Controller controller;
		const int  user = Config::GetUserId();
		Check(PadOpen(user, 3, 0, nullptr) == left && PadOpen(user, 4, 0, nullptr) == left + 1, "the ports did not open without a headset");
		SetButton(1, PAD_BUTTON_CROSS, true);
		SetButton(1, PAD_BUTTON_L1, true);
		SetAxis(1, Axis::LeftX, 255);
		struct Told {
			uint8_t bytes[104];
			[[nodiscard]] uint32_t Buttons() const {
				uint32_t v = 0;
				std::memcpy(&v, bytes, sizeof(v));
				return v;
			}
			[[nodiscard]] int  StickX() const { return bytes[4]; }
			[[nodiscard]] bool Connected() const { return bytes[64] != 0; }
			[[nodiscard]] int  Count() const { return bytes[65]; }
		};
		const auto read = [](int handle) {
			Told told {};
			Check(PadVrControllerReadState(handle, reinterpret_cast<PadVrControllerData*>(&told)) == OK, "a Sense controller could not be read");
			return told;
		};
		const auto absent = [&](int count) {
			for (int handle = left; handle < left + 2; handle++) {
				const auto                       told = read(handle);
				PadVrControllerDeviceInformation info {};
				PadControllerInformation         pad_info {};
				PadData                          data {};
				if (told.Connected() || told.Buttons() != 0 || told.StickX() != 128 || told.Count() != count) return false;
				if (PadVrControllerGetDeviceInformation(handle, &info) != OK || info.connected || info.hand_type != 0) return false;
				if (PadGetControllerInformation(handle, &pad_info) != OK || pad_info.connected) return false;
				if (PadReadState(handle, &data) != OK || data.connected || data.buttons != 0) return false;
				if (PadRead(handle, &data, 1) != 1 || data.connected || data.buttons != 0) return false;
			}
			return true;
		};
		const int before = read(left).Count(); // (an earlier test had them)
		Check(absent(before), "without a headset the Sense controllers are connected, or player 1's pad stands in for them");
		const PadVibrationParam shake {200, 200};
		rumble.clear();
		haptics.clear();
		Check(PadSetVibration(left, &shake) == OK && rumble.empty() && haptics.empty(), "a Sense controller that is not there shook player 1's pad");
		// Its light, its trigger effects and their state are nobody's either.
		const PadLightBarParam light {200, 100, 50, 0};
		PadTriggerEffectParam  effect {};
		effect.trigger_mask       = 3;
		effect.command[0].mode    = effect.command[1].mode = 1;
		effect.command[0].data[1] = effect.command[1].data[1] = 8;
		PadTriggerEffectStateInformation state {{-1, -1}};
		Check(PadSetTriggerEffect(1, &effect) == OK && PadGetTriggerEffectState(1, &state) == OK && state.state[0] != 0 && state.state[1] != 0, "player 1's pad has no trigger effect");
		pad_colors[1] = {1, 2, 3};
		effects.clear();
		Check(PadSetLightBar(left, &light) == OK && PadSetTriggerEffect(left, &effect) == OK && pad_colors[1] == std::array<Uint8, 3> {1, 2, 3} && effects.empty(),
		      "a Sense controller that is not there changed player 1's light or triggers");
		Check(PadGetTriggerEffectState(left, &state) == OK && state.state[0] == 0 && state.state[1] == 0, "a Sense controller that is not there has a trigger effect");
		// The title's own pad is as it was.
		PadData own {};
		Check(PadReadState(1, &own) == OK && own.connected && own.buttons == (PAD_BUTTON_CROSS | PAD_BUTTON_L1) && own.left_stick_x == 255, "player 1's pad changed");
		for (int round = 1; round <= 2; round++) {
			Vr::headset_state              = Vr::HeadsetState::Worn;
			Vr::headset_hands[0].connected = Vr::headset_hands[1].connected = true;
			Vr::headset_hands[0].trigger = 1.0f;
			Check(read(left).Connected() && read(left).Buttons() == PAD_BUTTON_L2 && read(left).Count() == before + round && read(left + 1).Connected(),
			      "the Sense controllers did not come with the headset");
			// The player's switch: the headset's app is still there, the title has to see nothing of it.
			Vr::headset_state = Vr::HeadsetState::Absent;
			Check(absent(before + round), "the Sense controllers stayed when the headset went");
		}
		// The dead zone and the triggers' ends of their own kind.
		namespace Profiles = PadProfiles;
		Vr::headset_state  = Vr::HeadsetState::Worn;
		auto& hand         = Vr::headset_hands[0];
		hand.trigger       = 0.6f;
		hand.stick_x       = 0.1f;
		struct Hands final: FarPad {
			FarPadState Look() override { return {}; }
			void        Motors(uint16_t, uint16_t) override {}
			Facts       Now() const override { return {.headset = true}; }
		};
		FarPads::Add(5, std::make_shared<Hands>());
		Connect(5);
		const auto plain = read(left);
		Check(Profiles::PadKind(5) == "headset" && plain.StickX() == 140 && plain.bytes[8] == 153, "the headset's controllers have no kind, or are changed without a setting");
		{
			ProfileFolder folder("controller_settings_headset");
			Profiles::NoteHeadset(5);
			Profiles::SetStrengthPercent(5, Profiles::Strength::StickDeadZone, 20);
			Profiles::SetStrengthPercent(5, Profiles::Strength::TriggerEnd, 50);
			Check(read(left).StickX() == 128 && read(left).bytes[8] == 255, "the headset's controllers do not have the settings of their kind");
			Profiles::SetStrengthPercent(5, Profiles::Strength::TriggerStart, 50);
			hand.trigger = 0.4f;
			Check(read(left).bytes[8] == 0 && read(left).Buttons() == 0, "a pull before the start reached the title");
			Profiles::SetStrengthPercent(5, Profiles::Strength::Vibration, 50);
			Vr::headset_vibrates = true;
			Check(PadSetVibration(left, &shake) == OK && std::abs(Vr::headset_shake[0] - 100.0f / 255.0f) < 1e-6f, "a Sense controller does not shake as strongly as was set");
			Vr::headset_vibrates = false;
		}
		Disconnect(5);
		FarPads::Remove(5);
		Check(PadClose(left) == OK && PadClose(left + 1) == OK, "the ports did not close");
	}
	Vr::headset_hands[0] = Vr::headset_hands[1] = {};
	Vr::headset_state    = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

// A title that set an effect on a Sense controller's trigger hears how far the pull is in it, as from a pad's.
void TestSenseTriggerStates() {
	constexpr int         left = PAD_HANDLE_VR_LEFT, right = PAD_HANDLE_VR_LEFT + 1;
	Config::ConfigOptions options;
	options.vr_enabled      = true;
	options.keyboard_player = 2;
	Config::Load(options);
	{
		Controller controller;
		const auto open = [] { return PadOpen(Config::GetUserId(), 3, 0, nullptr) == left && PadOpen(Config::GetUserId(), 4, 0, nullptr) == right; };
		Check(open(), "the ports did not open");
		Vr::headset_state = Vr::HeadsetState::Worn;
		auto& [l, r]      = Vr::headset_hands;
		l.connected = r.connected = true;
		const auto says = [&](int32_t on_left, int32_t on_right) {
			PadTriggerEffectStateInformation info {{-1, -1}};
			return PadVrControllerGetTriggerEffectStates(left, right, &info) == OK && info.state[0] == on_left && info.state[1] == on_right;
		};
		const auto pull = [&](float on_left, float on_right) {
			std::array<uint8_t, 128> pair {};
			l.trigger = on_left;
			r.trigger = on_right;
			Check(PadVrControllerReadCombinedState(left, right, reinterpret_cast<PadVrControllerCombinedState*>(pair.data())) == OK, "the pair could not be read");
		};
		pull(1.0f, 1.0f);
		Check(says(0, 0), "a trigger without an effect has a state");
		pull(0.0f, 0.0f);
		PadTriggerEffectParam gun {};
		gun.trigger_mask       = 2;
		gun.command[1].mode    = 2;
		gun.command[1].data[0] = 2;
		gun.command[1].data[1] = 7;
		gun.command[1].data[2] = 6;
		effects.clear();
		Check(PadVrControllerSetTriggerEffects(left, right, &gun) == OK && says(0, 3) && effects.empty(), "a gun at rest is not ready, or player 1's pad got it");
		pull(1.0f, 0.5f);
		Check(says(0, 4), "a trigger that is half pulled");
		pull(1.0f, 1.0f);
		Check(says(0, 5) && says(0, 5), "a full pull does not fire");
		pull(0.0f, 0.5f);
		Check(PadVrControllerSetTriggerEffects(left, right, &gun) == OK && says(0, 5), "a gun was ready again before the trigger was let go");
		pull(0.0f, 0.0f);
		Check(says(0, 3), "a trigger that was let go is not ready");
		// Refused: nothing of it counts.
		auto wrong            = gun;
		wrong.trigger_mask    = 3;
		wrong.command[0].mode    = 1;
		wrong.command[0].data[1] = 8;
		wrong.command[1].data[1] = 2;
		Check(PadVrControllerSetTriggerEffects(left, right, &wrong) == PAD_ERROR_INVALID_ARG && says(0, 3), "an effect that cannot be was taken");
		wrong.trigger_mask = 4;
		Check(PadVrControllerSetTriggerEffects(left, right, &wrong) == PAD_ERROR_INVALID_ARG && PadVrControllerSetTriggerEffects(left, right, nullptr) == PAD_ERROR_INVALID_ARG &&
		          PadVrControllerSetTriggerEffects(right, left, &gun) == PAD_ERROR_INVALID_HANDLE,
		      "a wrong request was taken");
		// The one that goes has none; the effect is there again with it.
		r.connected = false;
		pull(0.0f, 1.0f);
		Check(says(0, 3), "player 1's pad, which stands in and is at rest, has not its own pull");
		Vr::headset_state = Vr::HeadsetState::Absent;
		pull(0.0f, 1.0f);
		Check(says(0, 0), "a controller that is not there has a trigger state");
		Vr::headset_state = Vr::HeadsetState::Worn;
		r.connected       = true;
		pull(0.0f, 1.0f);
		Check(says(0, 5), "the effect did not come back with the controller");
		// Ports that were closed start anew.
		Check(PadClose(left) == OK && PadClose(right) == OK && open(), "the ports did not open again");
		pull(1.0f, 1.0f);
		Check(says(0, 0), "an effect outlived its port");
		Check(PadClose(left) == OK && PadClose(right) == OK, "the ports did not close");
	}
	Vr::headset_hands[0] = Vr::headset_hands[1] = {};
	Vr::headset_state    = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

// Where fingers are on a Sense controller, and how its L1 and R1 come from the grip, for a title that reads them.
void TestSenseFingers() {
	using Profiles = PadProfiles::Strength;
	constexpr int left = PAD_HANDLE_VR_LEFT, right = PAD_HANDLE_VR_LEFT + 1;
	ProfileFolder         folder("controller_settings_fingers");
	Config::ConfigOptions options;
	options.vr_enabled = true;
	Config::Load(options);
	Controller controller;
	Check(PadOpen(Config::GetUserId(), 3, 0, nullptr) == left && PadOpen(Config::GetUserId(), 4, 0, nullptr) == right, "the ports did not open");
	struct Hands final: FarPad {
		FarPadState Look() override { return {}; }
		void        Motors(uint16_t, uint16_t) override {}
		Facts       Now() const override { return {.headset = true}; }
		std::string HandsKind() const override { return kind; }
		std::string kind = "frame_controller_valve";
	};
	const auto far = std::make_shared<Hands>();
	HeadsetHandsChanged(); // (none is there yet)
	FarPads::Add(5, far);
	Connect(5);
	Check(PadProfiles::PadKind(5) == "headset-frame_controller_valve", "the headset's controllers have not the kind they say");
	Vr::headset_state = Vr::HeadsetState::Worn;
	auto& [l, r]      = Vr::headset_hands;
	struct Got {
		uint32_t               buttons, touch;
		std::array<uint8_t, 4> near_by;
		bool                   operator==(const Got&) const = default;
	};
	// Both ways of reading have to say the same.
	const auto read = [&] {
		std::array<uint8_t, 128> pair;
		pair.fill(0xff);
		Got got {}, one[2];
		for (int hand = 0; hand < 2; hand++) {
			std::array<uint8_t, 104> bytes;
			bytes.fill(0xff);
			Check(PadVrControllerReadState(left + hand, reinterpret_cast<PadVrControllerData*>(bytes.data())) == OK, "one controller could not be read");
			std::memcpy(&one[hand].buttons, bytes.data(), 4);
			std::memcpy(&one[hand].touch, bytes.data() + 12, 4);
			std::memcpy(one[hand].near_by.data(), bytes.data() + 16, 4);
		}
		Check(PadVrControllerReadCombinedState(left, right, reinterpret_cast<PadVrControllerCombinedState*>(pair.data())) == OK, "the pair could not be read");
		std::memcpy(&got.buttons, pair.data(), 4);
		std::memcpy(&got.touch, pair.data() + 16, 4);
		std::memcpy(got.near_by.data(), pair.data() + 20, 4);
		Check((one[0].touch & one[1].touch) == 0 && (one[0].touch | one[1].touch) == got.touch && one[0].near_by == std::array<uint8_t, 4> {got.near_by[0], 0, got.near_by[2], 0} &&
		          one[1].near_by == std::array<uint8_t, 4> {0, got.near_by[1], 0, got.near_by[3]},
		      "one controller says something else than the pair");
		return got;
	};
	const auto rest = [&] {
		l = r       = {};
		l.connected = r.connected = true;
		l.has = r.has = Vr::VR_BUTTON_BUMPER;
		l.stages = r.stages = true;
		l.feels = r.feels = 0xffffu;
		(void)read();
	};
	// Each part alone. On the right hand X and Y are the right thumb; the bumper, Menu and View are nothing that a Sense controller feels.
	struct Part {
		uint32_t part, on_left, on_right;
	};
	for (const Part& p: {Part {Vr::VR_PART_TRIGGER, 0x100, 0x200}, Part {Vr::VR_PART_GRIP, 0x400, 0x800}, Part {Vr::VR_PART_BUMPER, 0, 0}, Part {Vr::VR_PART_STICK, 0x2, 0x4},
	                     Part {Vr::VR_PART_A, 0x8000, 0x4000}, Part {Vr::VR_PART_B, 0x1000, 0x2000}, Part {Vr::VR_PART_X, 0x8000, 0x4000}, Part {Vr::VR_PART_Y, 0x1000, 0x2000},
	                     Part {Vr::VR_PART_UP, 0x1000, 0x2000}, Part {Vr::VR_PART_DOWN, 0x8000, 0x4000}, Part {Vr::VR_PART_LEFT, 0x8000, 0x4000}, Part {Vr::VR_PART_RIGHT, 0x1000, 0x2000},
	                     Part {Vr::VR_PART_MENU, 0, 0}, Part {Vr::VR_PART_VIEW, 0, 0}, Part {Vr::VR_PART_THUMB_REST, 0x8000, 0x4000}, Part {Vr::VR_PART_TRACKPAD, 0x8000, 0x4000}}) {
		const auto near_by = [&p](size_t hand) {
			std::array<uint8_t, 4> bytes {};
			bytes[hand]     = p.part == Vr::VR_PART_GRIP ? 255 : 0;
			bytes[2 + hand] = p.part == Vr::VR_PART_TRIGGER ? 255 : 0;
			return bytes;
		};
		rest();
		l.felt = p.part;
		Check(read() == Got {0, p.on_left, near_by(0)}, "a finger on the left controller is somewhere else, or presses");
		l.felt = 0;
		r.felt = p.part;
		Check(read() == Got {0, p.on_right, near_by(1)}, "a finger on the right controller is somewhere else, or presses");
	}
	// What is pressed is touched, also by controllers that feel nothing.
	rest();
	l.feels = r.feels = 0;
	l.primary = r.secondary = r.stick_click = true;
	l.trigger                               = 0.04f;
	Check(read() == Got {0x8000 | 0x2000 | 0x4, 0x8000 | 0x2000 | 0x4, {}}, "a press is no touch");
	l.primary = r.secondary = r.stick_click = false;
	l.trigger                               = 0.05f;
	r.squeeze                               = 0.06f;
	Check(read() == Got {0, 0x100 | 0x800, {0, 255, 255, 0}}, "a pull is no touch");
	l.trigger = r.squeeze = 0.03f;
	Check(read().touch == (0x100 | 0x800), "a pull that is not over yet ended");
	l.trigger = r.squeeze = 0.01f;
	Check(read().touch == 0, "a pull that is over goes on");
	l.stick_x = 0.5f;
	Check(read().touch == 0x2, "a stick that is pushed has no thumb on it");
	l.feels = 0xffffu;
	Check(read().touch == 0, "the stick's own sensor does not decide");
	// The sensors, in the controller's own axes: here it points at the ceiling, so that what is up in the room is ahead (-z) of it.
	const auto sensors = [&] {
		std::array<uint8_t, 104> bytes {};
		std::array<uint8_t, 128> pair {};
		std::array<float, 6>     one {}, both {};
		Check(PadVrControllerReadState(right, reinterpret_cast<PadVrControllerData*>(bytes.data())) == OK &&
		          PadVrControllerReadCombinedState(left, right, reinterpret_cast<PadVrControllerCombinedState*>(pair.data())) == OK,
		      "the right one could not be read");
		std::memcpy(one.data(), &bytes[20], sizeof(one));
		std::memcpy(both.data(), &pair[24 + 12], 12);
		std::memcpy(&both[3], &pair[48 + 12], 12);
		Check(one == both, "one controller says another movement than the pair");
		return one;
	};
	const auto near_to = [](const std::array<float, 6>& is, const std::array<float, 6>& want) {
		return std::equal(is.begin(), is.end(), want.begin(), [](float a, float b) { return std::abs(a - b) < 1e-4f; });
	};
	const auto held = r;
	r.pose          = {true, {std::sqrt(0.5f), 0.0f, 0.0f, std::sqrt(0.5f)}, {0.0f, 0.0f, 0.0f}};
	Check(near_to(sensors(), {0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f}), "a controller at rest does not feel its weight alone");
	r.motion = {true, {5.0f, 5.0f, 5.0f}, {9.80665f, 0.0f, 0.0f}, {1.0f, 2.0f, 3.0f}};
	Check(near_to(sensors(), {1.0f, 0.0f, -1.0f, 1.0f, 3.0f, -2.0f}), "a movement is not told in the controller's own axes");
	r = held;
	// At the rim an axis is at its end stop within 24 degrees of straight. A straight push is what the headset tells until shortly before that.
	const auto told = [&](float x, float y) {
		r.stick_x = x;
		r.stick_y = y;
		std::array<uint8_t, 104> bytes {};
		Check(PadVrControllerReadState(right, reinterpret_cast<PadVrControllerData*>(bytes.data())) == OK, "the right one could not be read");
		return std::array<int, 2> {bytes[4], bytes[5]};
	};
	const auto axes = [&](float degrees, float way) {
		const float at = degrees * 3.14159265f / 180.0f;
		return told(std::cos(at) * way, std::sin(at) * way);
	};
	Check(axes(0.0f, 0.0f) == std::array {128, 128}, "a stick at rest is not in the middle");
	Check(axes(24.0f, 1.0f)[0] == 255 && axes(-24.0f, 1.0f)[0] == 255 && axes(156.0f, 1.0f)[0] == 0 && axes(204.0f, 1.0f)[0] == 0 && axes(90.0f, 1.0f)[1] == 0 &&
	          axes(-114.0f, 1.0f)[1] == 255,
	      "an axis is not at its end stop near the straight way");
	Check(axes(30.0f, 1.0f)[0] < 255 && axes(0.0f, 0.9f)[0] < 255 && axes(45.0f, 1.0f)[0] == 233, "the end stop is too near");
	Check(axes(0.0f, 0.5f)[0] == 191 && axes(180.0f, 0.5f)[0] == 64 && axes(0.0f, 0.8f)[0] == 230, "a straight push is not what the headset tells");
	// Controllers differ: a rim that ends a little early, and one that is a square, of which nothing is taken away.
	for (int degrees = -24; degrees <= 24; degrees++) {
		Check(axes(static_cast<float>(degrees), 0.95f)[0] == 255 && axes(static_cast<float>(180 + degrees), 0.95f)[0] == 0, "a rim that ends early does not get to the end stop");
	}
	Check(told(1.0f, 1.0f) == std::array {255, 0} && told(1.0f, 0.6f)[0] == 255 && told(-1.0f, -0.6f)[0] == 0 && told(0.8f, 0.8f)[0] >= 230, "a square rim lost its corners");
	for (int degrees = 0; degrees < 90; degrees += 5) {
		int before = 0;
		for (int way = 0; way <= 140; way++) {
			const float at    = static_cast<float>(degrees) * 3.14159265f / 180.0f;
			const float x     = std::min(std::cos(at) * static_cast<float>(way) / 100.0f, 1.0f);
			const auto  is    = told(x, std::min(std::sin(at) * static_cast<float>(way) / 100.0f, 1.0f));
			Check(is[0] >= before && is[0] + 1 >= static_cast<int>(std::lround((x * 0.5f + 0.5f) * 255.0f)), "a longer push gives less, or less than the headset tells");
			before = is[0];
		}
	}
	g_vr_stick_edge = false; // KYTY_VR_STICK_EDGE=0
	Check(axes(8.0f, 1.0f)[0] == 254 && axes(0.0f, 1.0f)[0] == 255 && axes(0.0f, 0.5f)[0] == 191, "without it the stick is not as the headset tells it");
	g_vr_stick_edge = true;
	// How near a finger is, where they tell it.
	rest();
	l.near_grip = 10, l.near_trigger = 20, r.near_grip = 30, r.near_trigger = 40;
	Check(read() == Got {0, 0, {10, 30, 20, 40}}, "how near a finger is went to another place");
	r.felt = Vr::VR_PART_TRIGGER;
	Check(read().near_by == std::array<uint8_t, 4> {10, 30, 20, 255}, "a finger that is on it is only near");
	// The grip, light: from the half on, until 0.4. The bumper beside it.
	rest();
	const auto r1 = [&](float pull, float second = 0.0f) {
		r.squeeze = pull;
		r.second  = second;
		return (read().buttons & 0x800) != 0;
	};
	Check(!r1(0.5f) && r1(0.51f) && r1(0.41f) && !r1(0.4f) && !r1(0.45f), "a light grip has other marks");
	r.buttons = Vr::VR_BUTTON_BUMPER;
	Check(r1(0.0f) && read().touch == 0x800, "the bumper is no R1");
	r.has = 0;
	Check(!r1(0.3f) && r1(0.6f), "a grip that stands in for the bumper counts by its press and not by its pull");
	// Firm: by the second stage alone; without one it is light.
	PadProfiles::SetStrengthPercent(5, Profiles::Grip, 1);
	rest();
	Check(!r1(1.0f) && r1(1.0f, 1.0f) && !r1(1.0f, 0.0f) && read().touch == 0x800, "a firm grip");
	r.stages = false;
	Check(r1(1.0f) && !r1(0.0f), "a firm grip without a second stage is not light");
	// Off: the bumper alone; without one it is light.
	PadProfiles::SetStrengthPercent(5, Profiles::Grip, 2);
	rest();
	Check(!r1(1.0f, 1.0f), "a grip that is off");
	r.buttons = Vr::VR_BUTTON_BUMPER;
	Check(r1(0.0f), "the bumper went with the grip");
	r.buttons = r.has = 0;
	Check(r1(1.0f) && !r1(0.0f), "off without a bumper is not light");
	PadProfiles::SetStrengthPercent(5, Profiles::Grip, -1);
	// Under the menu nothing is touched; after it a finger is there at once, and a grip that was held waits.
	rest();
	r.felt    = Vr::VR_PART_A | Vr::VR_PART_GRIP;
	r.squeeze = 0.8f;
	Check(read().touch == (0x4000 | 0x800) && read().buttons == 0x800, "before the menu");
	HoldHeadsetPads(1, true);
	Check(read() == Got {}, "a finger was felt under the menu");
	HoldHeadsetPads(1, false);
	Check(read() == Got {0, 0x4000 | 0x800, {0, 255, 0, 0}}, "after the menu");
	Check(!r1(0.35f) && r1(0.6f), "a hand that rests on the grip kept it from the title after the menu");
	// One that goes away takes its fingers with it, and leaves the other its own.
	l.felt = Vr::VR_PART_STICK;
	r      = {};
	Check(read() == Got {0, 0x2, {}}, "a controller that is gone is still touched");
	rest();
	r.felt       = 0xffffu;
	g_vr_fingers = false;
	Check(read() == Got {}, "KYTY_VR_FINGERS=0 tells fingers");
	g_vr_fingers = true;
	Vr::first_press.clear();
	r.primary = true;
	(void)read();
	Check(Vr::first_press == "Sense controllers", "the first press was not noted");
	// The player takes others in his hands: the same pad, with the settings of their kind.
	rest();
	PadProfiles::SetStrengthPercent(5, Profiles::Grip, 2);
	Check(!r1(1.0f), "off for the first kind");
	far->kind = "touch_controller";
	HeadsetHandsChanged();
	Check(HeadsetPadId() == 5 && PadProfiles::PadKind(5) == "headset-touch_controller" && r1(1.0f), "other controllers have the settings of those before");
	far->kind = "frame_controller_valve";
	HeadsetHandsChanged();
	(void)r1(0.0f);
	Check(!r1(1.0f), "the first ones have lost theirs");
	Disconnect(5);
	FarPads::Remove(5);
	Check(PadClose(left) == OK && PadClose(right) == OK, "the ports did not close");
	l = r             = {};
	Vr::headset_state = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

// Each kind of a headset's controllers has settings of its own, which begin with those of all of them; and a game's defaults.
void TestHeadsetProfiles() {
	namespace Profiles = PadProfiles;
	using S            = Profiles::Strength;
	ProfileFolder folder("controller_settings_kinds");
	const auto    read = [&](const char* name) {
		std::ifstream in(folder.dir + "/" + name);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	setenv("KYTY_MENU_SETTINGS", "/nonexistent/menu/PPSA07631", 1);
	std::ofstream(folder.dir + "/headset") << "vibration=30\nmap.South=Circle\nPPSA07631.hand_angle=-30\n";
	Profiles::ResetForTests();
	Profiles::NoteHeadset(7, "touch_controller");
	Profiles::NoteHeadset(8, "frame_controller_valve");
	Profiles::NoteHeadset(9, "../steam"); // (what another machine says does not become a path)
	Profiles::NoteHeadset(10);
	Check(Profiles::PadKind(7) == "headset-touch_controller" && Profiles::PadKind(9) == "headset" && Profiles::PadKind(10) == "headset" && Profiles::IsHeadset("headset") &&
	          !Profiles::IsHeadset("headsets") && Profiles::KindLabel("headset-frame_controller_valve") == "Steam Frame controllers",
	      "the kinds");
	Check(Profiles::KindLabel("headset") == "VR controllers" && Profiles::KindLabel("headset-touch_controller_plus") == "Touch Plus controllers" &&
	          Profiles::KindLabel("headset-motion_controller") == "Windows Mixed Reality controllers" && Profiles::KindLabel("headset-touch_controller_quest_2") == "VR controllers (touch controller quest 2)",
	      "the kinds' names");
	Check(Profiles::StrengthPercent(7, S::Vibration) == 30 && Profiles::Target(8, "South") == "Circle" && Profiles::HandAngle(7) == -30, "a kind does not begin with the lines of all");
	Profiles::SetStrengthPercent(7, S::Vibration, 60);
	Profiles::SetStrengthPercentIn(7, S::HandAngle, true, 35);
	Profiles::SetStrengthPercentIn(7, S::HandAngle, false, 99);
	Check(Profiles::HandAngle(7) == 5 && Profiles::HandAngle(8) == -30 && Profiles::StrengthPercent(8, S::Vibration) == 30 && read("headset").starts_with("vibration=30\n"), "a kind changed another one");
	Check(read("headset-touch_controller").find("\nPPSA07631.hand_angle=5\n") != std::string::npos && read("headset-touch_controller").find("\nhand_angle=30\n") != std::string::npos,
	      "the angle is not written in degrees, or not kept in its bounds");
	Profiles::ResetForTests();
	Profiles::NoteHeadset(7, "touch_controller");
	Check(Profiles::HandAngle(7) == 5 && Profiles::StrengthPercent(7, S::Vibration) == 60, "a kind's own file was not read again");
	// The game's defaults: under this game's line, over the line for every game. The kind's own block, else the one for all of them.
	setenv("KYTY_TITLE_DEFAULTS_DIR", folder.dir.c_str(), 1);
	std::ofstream(folder.dir + "/PPSA07631.json") << R"({"controllers": {"headset": {"grip": 1, "hand_angle": -5, "trigger_start": 20, "South": "Cross"}, "dualsense": {"vibration": 10, "South": "Cross"},
		"headset-frame_controller_valve": {"grip": 2, "hand_angle": "7"}}})";
	std::ofstream(folder.dir + "/headset-touch_controller") << "grip=0\n";
	std::ofstream(folder.dir + "/headset-frame_controller_valve") << "PPSA07631.grip=0\n";
	Profiles::ResetForTests();
	Profiles::NoteHeadset(7, "touch_controller");
	Profiles::NoteHeadset(8, "frame_controller_valve");
	Check(Profiles::StrengthPercent(7, S::Grip) == 1 && Profiles::ShippedStrength(7, S::Grip) == 1 && Profiles::HandAngle(7) == -5 && Profiles::StrengthPercent(7, S::TriggerStart) == -1 &&
	          Profiles::ShippedTarget(7, "South") == "Cross",
	      "the game's defaults for all kinds");
	Check(Profiles::StrengthPercent(8, S::Grip) == 0 && Profiles::ShippedStrength(8, S::Grip) == 2 && Profiles::HandAngle(8) == 0 && Profiles::ShippedTarget(8, "South").empty(),
	      "the game's defaults for one kind, or the player's line under them");
	unsetenv("KYTY_TITLE_DEFAULTS_DIR");
	// (a pad's strengths are the player's: the game's defaults have no say in them)
	Check(Profiles::ShippedStrength(7, S::TriggerStart) == -1, "the game's defaults set another strength");
	setenv("KYTY_TITLE_DEFAULTS_DIR", folder.dir.c_str(), 1);
	std::ofstream(folder.dir + "/dualsense") << "vibration=70\n";
	Profiles::NotePad(12, 0x054c, 0x0ce6, SDL_GAMEPAD_TYPE_PS5);
	Check(Profiles::StrengthPercent(12, S::Vibration) == 70 && Profiles::ShippedStrength(12, S::Vibration) == -1 && Profiles::ShippedTarget(12, "South") == "Cross",
	      "a DualSense has not the strength its player set");
	unsetenv("KYTY_TITLE_DEFAULTS_DIR");
	// The same again is nothing new; another kind is, for whoever keeps a pad's mapping.
	const auto revision = Profiles::Revision();
	Profiles::NoteHeadset(8, "frame_controller_valve");
	Profiles::NoteHeadset(11, "touch_controller");
	Check(Profiles::Revision() == revision, "a pad that is as it was changed something");
	Profiles::NoteHeadset(8, "touch_controller");
	Check(Profiles::Revision() != revision && Profiles::ShippedTarget(8, "South") == "Cross", "a pad of another kind keeps its mapping");
}

// Both Sense controllers read at once, and shaken one by one, as PPSA01556 does.
void TestSenseControllersCombined() {
	constexpr int left = PAD_HANDLE_VR_LEFT, right = PAD_HANDLE_VR_LEFT + 1;
	std::array<uint8_t, 128> bytes;
	const auto               state = reinterpret_cast<PadVrControllerCombinedState*>(bytes.data());
	const auto               at    = [&]<typename T>(size_t offset, T) {
		T v {};
		std::memcpy(&v, bytes.data() + offset, sizeof(v));
		return v;
	};
	Check(PadVrControllerReadCombinedState(left, right, state) == PAD_ERROR_NOT_INITIALIZED && PadVrControllerSetVibration(left, 1) == PAD_ERROR_NOT_INITIALIZED,
	      "an uninitialized library answered for the Sense controllers");
	Config::ConfigOptions options;
	options.vr_enabled      = true;
	options.keyboard_player = 2;
	Config::Load(options);
	{
		Controller controller;
		const int  user = Config::GetUserId();
		Check(PadOpen(user, 3, 0, nullptr) == left, "the left port did not open");
		bytes.fill(0xff);
		const auto untouched = bytes;
		Check(PadVrControllerReadCombinedState(left, right, state) == PAD_ERROR_INVALID_HANDLE && PadVrControllerSetVibration(right, 1) == PAD_ERROR_INVALID_HANDLE, "a port that is not open was taken");
		Check(PadOpen(user, 4, 0, nullptr) == right, "the right port did not open");
		Check(PadVrControllerReadCombinedState(left, right, nullptr) == PAD_ERROR_INVALID_ARG && PadVrControllerReadCombinedState(right, left, state) == PAD_ERROR_INVALID_HANDLE &&
		          PadVrControllerReadCombinedState(1, 1, state) == PAD_ERROR_INVALID_HANDLE && PadVrControllerSetVibration(1, 1) == PAD_ERROR_INVALID_HANDLE && bytes == untouched,
		      "a wrong argument was taken, or wrote the output");
		// No headset: neither is connected, and nothing is pressed (the title then reads player 1's pad).
		SetButton(1, PAD_BUTTON_CROSS, true);
		Check(PadVrControllerReadCombinedState(left, right, state) == OK && at(0, uint32_t {}) == 0 && bytes[4] == 128 && bytes[5] == 128 && bytes[8] == 128 && bytes[9] == 128 && bytes[112] == 0 && bytes[113] == 0,
		      "Sense controllers without a headset");
		rumble.clear();
		haptics.clear();
		Check(PadVrControllerSetVibration(left, 90) == OK && rumble.empty() && haptics.empty(), "a Sense controller that is not there shook player 1's pad");
		// The headset is there, taken off or worn.
		for (const auto there: {Vr::HeadsetState::NotWorn, Vr::HeadsetState::Worn}) {
			Vr::headset_state = there;
			auto& [l, r]      = Vr::headset_hands;
			l = r       = {};
			l.connected = r.connected = true;
			l.pose = r.pose = {true, {0.0f, 0.0f, 0.0f, 1.0f}, {}};
			l.pose.orientation[0] = 0.5f;
			r.pose.orientation[0] = 0.25f;
			l.trigger   = 1.0f;
			l.stick_x   = -1.0f;
			l.secondary = true;
			r.squeeze   = 1.0f;
			r.stick_y   = 1.0f;
			r.primary   = true;
			bytes.fill(0xff);
			Check(PadVrControllerReadCombinedState(left, right, state) == OK, "the pair could not be read");
			Check(at(0, uint32_t {}) == (PAD_BUTTON_L2 | PAD_BUTTON_TRIANGLE | PAD_BUTTON_R1 | PAD_BUTTON_CROSS), "the buttons of the pair");
			Check(bytes[4] == 0 && bytes[5] == 128 && bytes[8] == 128 && bytes[9] == 0 && bytes[12] == 255 && bytes[13] == 0, "the sticks and triggers of the pair");
			Check(at(72, 0.0f) == 0.5f && at(88, 0.0f) == 0.25f && at(84, 0.0f) == 1.0f, "the directions of the pair");
			Check(bytes[112] == 1 && bytes[113] == 1 && bytes[114] != 0 && bytes[115] != 0 && at(120, uint64_t {}) == now * 1000, "the pair is not connected");
			Check(at(16, uint32_t {}) == (0x1000 | 0x100 | 0x2 | 0x4000 | 0x800 | 0x4) && at(20, uint32_t {}) == 0x00ffff00, "what is pressed has no finger on it");
			Check(at(104, uint64_t {}) == 0 && at(116, uint32_t {}) == 0, "bytes that say nothing are not 0");
			r.connected = false;
			Check(PadVrControllerReadCombinedState(left, right, state) == OK && bytes[112] == 1, "one controller alone");
			r.connected = true;
		}
		Vr::headset_vibrates = true;
		Check(PadVrControllerSetVibration(left, 255) == OK && PadVrControllerSetVibration(right, 51) == OK && Vr::headset_shake[0] == 1.0f && std::abs(Vr::headset_shake[1] - 0.2f) < 1e-6f, "each controller shakes itself");
		Check(PadVrControllerSetVibration(left, 0) == OK && Vr::headset_shake[0] == 0.0f && Vr::headset_shake[1] > 0.0f, "one controller stops alone");
		// The link's headset without its controllers, or with one of them: player 1's pad is no Sense controller, and keeps its own port.
		rumble.clear();
		for (const bool one: {false, true}) {
			Vr::headset_hands[0] = Vr::headset_hands[1] = {};
			Vr::headset_hands[1].connected              = one;
			bytes.fill(0xff);
			Check(PadVrControllerReadCombinedState(left, right, state) == OK && bytes[112] == 0 && bytes[113] == (one ? 1 : 0) && at(0, uint32_t {}) == 0 && bytes[4] == 128,
			      "player 1's pad stands in for a controller the link's headset does not have");
			PadControllerInformation info {};
			PadData                  own {};
			Check(PadGetControllerInformation(left, &info) == OK && !info.connected && PadReadState(left, &own) == OK && !own.connected && own.buttons == 0, "a controller that is not there is connected");
			Check(PadVrControllerSetVibration(left, 90) == OK && rumble.empty(), "a controller that is not there shook player 1's pad");
			Check(PadReadState(1, &own) == OK && own.connected && own.buttons == PAD_BUTTON_CROSS, "player 1's pad lost its port");
		}
		(void)PadVrControllerSetVibration(left, 0);
		Vr::headset_vibrates = false;
		// A headset without the link and without controllers: player 1's pad stands in, its motors for the hands.
		Vr::headset_hands[0] = Vr::headset_hands[1] = {};
		rumble.clear();
		Check(PadVrControllerSetVibration(left, 100) == OK && PadVrControllerSetVibration(right, 40) == OK && !rumble.empty() && rumble.back().large == 100 * 257 && rumble.back().small == 40 * 257,
		      "the pad that stands in does not shake for both hands");
		Check(PadVrControllerSetVibration(left, 0) == OK && PadVrControllerSetVibration(right, 0) == OK && rumble.back().large == 0 && rumble.back().small == 0, "the pad that stands in does not stop");
		Check(PadClose(left) == OK && PadClose(right) == OK && PadVrControllerReadCombinedState(left, right, state) == PAD_ERROR_INVALID_HANDLE, "closed ports were read");
	}
	Vr::headset_hands[0] = Vr::headset_hands[1] = {};
	Vr::headset_shake[0] = Vr::headset_shake[1] = 0.0f;
	Vr::headset_state    = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

// A headset's controllers with Menu on the right one and View on the left one: a title that has the Sense controllers gets Options for either, as long as it is held.
void TestViewIsOptions() {
	constexpr int         left = PAD_HANDLE_VR_LEFT, right = PAD_HANDLE_VR_LEFT + 1;
	Config::ConfigOptions options;
	options.vr_enabled = true;
	Config::Load(options);
	{
		Controller controller;
		const int  user = Config::GetUserId();
		Check(PadOpen(user, 3, 0, nullptr) == left && PadOpen(user, 4, 0, nullptr) == right, "the Sense controllers' ports did not open");
		Vr::headset_state = Vr::HeadsetState::Worn;
		auto& [l, r]      = Vr::headset_hands;
		l = r       = {};
		l.connected = r.connected = true;
		l.has       = Vr::VR_BUTTON_VIEW;
		r.has       = Vr::VR_BUTTON_MENU;
		// What the title reads of the pair, `after` ms later; and Options is a button of the right controller alone.
		const auto read = [&](uint64_t after) {
			now += after;
			std::array<uint8_t, 128> pair {};
			std::array<uint8_t, 104> one {};
			uint32_t                 buttons = 0, own = 0;
			Check(PadVrControllerReadCombinedState(left, right, reinterpret_cast<PadVrControllerCombinedState*>(pair.data())) == OK &&
			          PadVrControllerReadState(left, reinterpret_cast<PadVrControllerData*>(one.data())) == OK,
			      "the Sense controllers could not be read");
			std::memcpy(&buttons, pair.data(), sizeof(buttons));
			std::memcpy(&own, one.data(), sizeof(own));
			Check((own & PAD_BUTTON_OPTIONS) == 0, "the left Sense controller has an Options button");
			return buttons;
		};
		Check(read(10) == 0, "Sense controllers at rest");
		l.buttons = Vr::VR_BUTTON_VIEW;
		Check(read(10) == 0 && read(100) == PAD_BUTTON_OPTIONS && read(5000) == PAD_BUTTON_OPTIONS, "View held is not Options held");
		l.buttons = 0;
		Check(read(10) == 0, "Options stayed after View was let go");
		r.buttons = Vr::VR_BUTTON_MENU;
		l.menu    = true; // (SenseButtons)
		Check(read(10) == 0 && read(100) == PAD_BUTTON_OPTIONS, "Menu is not Options any more");
		r.buttons = 0;
		l.menu    = false;
		Check(read(10) == 0, "Options stayed after Menu was let go");
		// Together they open Kyty's menu, and the title gets neither.
		l.buttons = Vr::VR_BUTTON_VIEW;
		Check(read(10) == 0, "View reached the title before it was known to be alone");
		r.buttons = Vr::VR_BUTTON_MENU;
		l.menu    = true;
		Check(read(30) == 0 && read(200) == 0, "Menu and View together are Options");
		l.buttons = r.buttons = 0;
		l.menu                = false;
		Check(read(10) == 0 && read(200) == 0, "Menu and View came out when they were let go");
		Check(PadClose(left) == OK && PadClose(right) == OK, "the ports did not close");
	}
	Vr::headset_hands[0] = Vr::headset_hands[1] = {};
	Vr::headset_state    = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

// A title in VR mode with both Sense controllers and player 1's pad, which reads all of them ten times a second.
struct VrTitle {
	static constexpr int LEFT = PAD_HANDLE_VR_LEFT, RIGHT = PAD_HANDLE_VR_LEFT + 1;

	VrTitle() {
		const int user = Config::GetUserId();
		Check(PadOpen(user, 3, 0, nullptr) == LEFT && PadOpen(user, 4, 0, nullptr) == RIGHT, "the Sense controllers' ports did not open");
		Vr::headset_state = Vr::HeadsetState::Worn;
		Hands(true);
		Libs::Hmd2::vr_mode = true;
		(void)Read(100);
		system_events.clear();
	}
	~VrTitle() {
		(void)PadClose(LEFT);
		(void)PadClose(RIGHT);
		Libs::Hmd2::vr_mode  = false;
		Vr::headset_vibrates = false;
		Vr::headset_state    = Vr::HeadsetState::Absent;
		Vr::headset_hands[0] = Vr::headset_hands[1] = {};
		system_events.clear();
	}
	static void Hands(bool there) {
		Vr::headset_hands[0] = Vr::headset_hands[1] = {};
		Vr::headset_hands[0].connected = Vr::headset_hands[1].connected = there;
	}
	static void Menu(bool down) {
		Vr::headset_hands[1].buttons = down ? Vr::VR_BUTTON_MENU : 0u;
		Vr::headset_hands[0].menu    = down; // (SenseButtons)
	}
	static void View(bool down) { Vr::headset_hands[0].buttons = down ? Vr::VR_BUTTON_VIEW : 0u; }
	// For `ms`; whether the title is told at last that Options of the pair is down.
	static bool Read(int ms) {
		uint32_t buttons = 0;
		for (int i = 0; i < ms; i += 100) {
			now += 100;
			std::array<uint8_t, 128> state {};
			PadData                  pad {};
			Check(PadVrControllerReadCombinedState(LEFT, RIGHT, reinterpret_cast<PadVrControllerCombinedState*>(state.data())) == OK && PadReadState(1, &pad) == OK,
			      "the controllers could not be read");
			std::memcpy(&buttons, state.data(), sizeof(buttons));
		}
		return (buttons & PAD_BUTTON_OPTIONS) != 0;
	}
	// How often it was asked to reset the view, and nothing else.
	static size_t Asked() {
		for (const auto event: system_events) {
			Check(event == Libs::SystemService::SYSTEM_SERVICE_EVENT_RESET_VR_POSITION, "another event than the one for a reset of the view");
		}
		return system_events.size();
	}

private:
	struct VrConfig {
		VrConfig() {
			Config::ConfigOptions options;
			options.vr_enabled = true;
			Config::Load(options);
		}
		~VrConfig() { Config::Load(Config::ConfigOptions {}); }
	} m_config; // (before the controller comes, and until it has gone)
	Controller m_controller;
};

// Options held for a second in VR mode asks the title to reset the view, once for each time it is held. On the right Sense controller, and on player 1's
// pad, whichever of its two calls reads it.
void TestOptionsHeldAsksForReset() {
	VrTitle title;
	Libs::Hmd2::vr_mode = false;
	title.Menu(true);
	Check(title.Read(3000) && title.Asked() == 0, "a title that is not in VR mode was asked to reset the view");
	// VR mode begins, ends and begins again while the button is down: only what is held in it counts.
	Libs::Hmd2::vr_mode = true;
	Check(title.Read(900) && title.Asked() == 0, "what was held before VR mode counted");
	Libs::Hmd2::vr_mode = false;
	Check(title.Read(200) && title.Asked() == 0, "the end of VR mode asked for a reset of the view");
	Libs::Hmd2::vr_mode = true;
	Check(title.Read(900) && title.Asked() == 0, "what was held before VR mode ended counted when it began again");
	Check(title.Read(300) && title.Asked() == 1, "Options held since VR mode began did not ask for a reset of the view");
	title.Menu(false);
	Check(!title.Read(200), "Options stayed");
	system_events.clear();

	title.Menu(true);
	Check(title.Read(900), "Menu is not Options");
	title.Menu(false);
	Check(!title.Read(200) && title.Asked() == 0, "a press of less than a second asked for a reset of the view");
	title.Menu(true);
	Check(title.Read(1000) && title.Asked() == 0, "it was asked for too early");
	Check(title.Read(500) && title.Asked() == 1, "Options was held, and the title was not asked to reset the view");
	Check(title.Read(5000) && title.Asked() == 1, "it was asked for again while Options was held on");
	title.Menu(false);
	Check(!title.Read(200), "Options stayed after it was let go");
	// A headset that can move its center is asked, once, and not the title: that is told when the center has moved.
	Vr::recentres = true;
	title.Menu(true);
	Check(title.Read(1300) && title.Asked() == 1 && Vr::asked_recentres == 1, "Options was held, and not the headset alone was asked to recentre");
	Vr::recentred++;
	Check(title.Read(5000) && title.Asked() == 1 && Vr::asked_recentres == 1, "the headset has recentred, and the title was asked here as well");
	title.Menu(false);
	Check(!title.Read(200), "Options stayed after it was let go");
	// One that does not do it after all: the title is asked, once, also when the button is up again.
	title.Menu(true);
	Check(title.Read(1200) && title.Asked() == 1 && Vr::asked_recentres == 2, "the headset was not asked again");
	title.Menu(false);
	Check(!title.Read(2000) && title.Asked() == 2, "the headset did not recentre, and the title was not asked once");
	system_events.resize(1);
	Vr::recentres = false;
	Check(!title.Read(200), "Options stayed after it was let go");
	title.Menu(true);
	Check(title.Read(1500) && title.Asked() == 2, "Options held again did not ask again");
	title.Menu(false);
	Check(!title.Read(200), "Options stayed after it was let go again");
	system_events.clear();

	// Kyty's menu, opened meanwhile, has the controllers.
	title.Menu(true);
	Check(title.Read(600), "Menu is not Options any more");
	HoldHeadsetPads(1, true);
	Check(!title.Read(2000) && title.Asked() == 0, "Options was held for the title under Kyty's menu");
	HoldHeadsetPads(1, false);
	Check(!title.Read(2000) && title.Asked() == 0, "what was held through Kyty's menu asked for a reset of the view");
	title.Menu(false);
	Check(!title.Read(200), "Options came out of Kyty's menu");

	// View takes over from Menu: two presses, and each has its own time.
	title.Menu(true);
	Check(title.Read(900), "Menu is not Options after Kyty's menu");
	title.Menu(false);
	title.View(true);
	Check(title.Read(1100) && title.Asked() == 0, "the time of Menu counted for View");
	Check(title.Read(300) && title.Asked() == 1, "View held did not ask for a reset of the view");
	title.View(false);
	Check(!title.Read(200), "Options stayed after View was let go");

	// Player 1's pad, with either call.
	const auto pad = [](bool all, int ms) {
		for (int i = 0; i < ms; i += 100) {
			now += 100;
			std::array<PadData, 8> data {};
			Check(all ? PadRead(1, data.data(), 8) > 0 : PadReadState(1, data.data()) == OK, "the pad could not be read");
		}
	};
	for (const bool all: {false, true}) {
		system_events.clear();
		SetButton(1, PAD_BUTTON_OPTIONS, true);
		pad(all, 900);
		Check(title.Asked() == 0, "the pad's Options asked for a reset too early");
		pad(all, 600);
		Check(title.Asked() == 1, "the pad's Options was held, and the title was not asked to reset the view");
		SetButton(1, PAD_BUTTON_OPTIONS, false);
		pad(all, 200);
	}
}

// Two threads of the title read at the same time: one has the time, and the other one's reading comes first.
void TestOptionsReadByTwoThreads() {
	VrTitle            title;
	std::promise<void> done;
	std::thread        other;
	Libs::LibKernel::on_process_time = [&] {
		other = std::thread([&] {
			now += 5;
			PadVrWatchOptions(OptionsOf::Sense, true);
			done.set_value();
		});
		(void)done.get_future().wait_for(std::chrono::milliseconds(200)); // (it may have to wait for this one)
	};
	PadVrWatchOptions(OptionsOf::Sense, true);
	other.join();
	Check(title.Asked() == 0, "a tap that two threads read asked for a reset of the view");
	PadVrWatchOptions(OptionsOf::Sense, false);
}

// The title does not read for a while (it loads): Options may have been let go and pressed anew, so the hold begins again.
void TestOptionsHoldEndsWithTheReadings() {
	VrTitle title;
	title.Menu(true);
	Check(title.Read(900) && title.Asked() == 0, "Menu is not Options");
	now += 3000;
	Check(title.Read(100) && title.Asked() == 0, "a press after a time without a reading counted from the press before it");
	Check(title.Read(900) && title.Asked() == 0, "the hold did not begin again after a time without a reading");
	Check(title.Read(200) && title.Asked() == 1, "Options held after a time without a reading did not ask for a reset of the view");
	now += 3000; // held or pressed again: nobody knows, and it counts as a press of its own
	Check(title.Read(1200) && title.Asked() == 2, "a hold after a time without a reading did not ask again");
	title.Menu(false);
	Check(!title.Read(200), "Options stayed");
}

// One hold is one reset, however many ports tell of it.
void TestOptionsHeldTwiceIsOneHold() {
	{
		VrTitle title; // Menu in the hand and Options on the pad
		title.Menu(true);
		SetButton(1, PAD_BUTTON_OPTIONS, true);
		Check(title.Read(2000) && title.Asked() == 1, "Options held on the Sense controller and on the pad did not ask once");
		title.Menu(false);
		Check(!title.Read(2000) && title.Asked() == 1, "the pad's Options, still held, asked again");
		SetButton(1, PAD_BUTTON_OPTIONS, false);
		(void)title.Read(200);
		title.Menu(true);
		Check(title.Read(1500) && title.Asked() == 2, "Options held again did not ask again");
	}
	{
		VrTitle title; // a headset that is not the link's, without its controllers: the pad stands for them and keeps its own port
		title.Hands(false);
		SetButton(1, PAD_BUTTON_OPTIONS, true);
		Check(title.Read(2000) && title.Asked() == 1, "the pad that stands for the Sense controllers did not ask once");
		SetButton(1, PAD_BUTTON_OPTIONS, false);
		Check(!title.Read(200) && title.Asked() == 1, "the pad's Options asked when it was let go");
	}
}

// The controllers go away while Options is held, and come back with it.
void TestOptionsHoldEndsWithTheController() {
	{
		VrTitle title;
		SetButton(1, PAD_BUTTON_OPTIONS, true);
		(void)title.Read(900);
		Disconnect(1);
		(void)title.Read(100);
		Check(title.Asked() == 0, "a pad that went away asked for a reset of the view");
		Connect(1);
		SetButton(1, PAD_BUTTON_OPTIONS, true);
		(void)title.Read(900);
		Check(title.Asked() == 0, "the time before the pad went away counted");
		(void)title.Read(200);
		Check(title.Asked() == 1, "the pad that came back does not ask for a reset of the view");
		SetButton(1, PAD_BUTTON_OPTIONS, false);
	}
	{
		VrTitle title;
		Vr::headset_vibrates = true; // the link's: nothing stands for them
		title.Menu(true);
		Check(title.Read(900), "Menu is not Options");
		title.Hands(false);
		Check(!title.Read(100) && title.Asked() == 0, "controllers that went away have Options");
		title.Hands(true);
		title.Menu(true);
		Check(title.Read(1000) && title.Asked() == 0, "the time before the controllers went away counted");
		Check(title.Read(300) && title.Asked() == 1, "the controllers that came back do not ask for a reset of the view");
	}
}

} // namespace

#ifdef KYTY_PAD_PLAYERS_TESTS
// pad_players_tests: this file built again without KYTY_PAD_PLAYERS (read once per process), so a second pad joins.
namespace {
uint32_t Buttons(int handle) {
	PadData data {};
	Check(PadReadState(handle, &data) == OK, "player pad read failed");
	return data.buttons;
}
bool Joined(bool two, bool three = false, bool four = false) {
	return HasPlayerJoined(0) && HasPlayerJoined(1) == two && HasPlayerJoined(2) == three && HasPlayerJoined(3) == four;
}
int OpenPort2() { return PadOpen(Config::GetPlayerUserId(1), 0, 0, nullptr); }

void TestSparePadIsNoPlayer() {
	Controller controller; // pad 1 on player 1
	Check(OpenPort2() == 2, "player 2's port did not open");
	Connect(2);
	Check(PadPlayer(1) == 0 && PadPlayer(2) == -1 && PadPlayer(9) == -1 && Joined(false), "a second pad became a player by being there");
	SetButton(1, PAD_BUTTON_CROSS, true);
	SetButton(2, PAD_BUTTON_CIRCLE, true);
	Check(Buttons(1) == PAD_BUTTON_CROSS && Buttons(2) == 0, "a pad without a player reached the game");
	Check(!HasPlayerJoined(-1) && !HasPlayerJoined(Config::MAX_PLAYERS), "a player out of range takes part");
}

// Whether the title's own way out can have been somebody's: by a press that it got, and not one that went to the menu or was nobody's.
void TestSincePress() {
	Controller controller; // pad 1 on player 1
	Connect(2);
	g_title_pressed = 0;
	const auto pressed = [] { return g_title_pressed.exchange(0) != 0; };
	Check(SincePressMs() == -1, "a press before any");
	SetButton(1, PAD_BUTTON_CROSS, true);
	now += 30000;
	Check(SincePressMs() == 30000, "a press was not 30 seconds ago");
	SetButton(1, PAD_BUTTON_CROSS, false);
	Check(SincePressMs() == 30000 && pressed(), "a button that is let go was a press");
	PadUsed(1); // (what the menu takes)
	SetButton(2, PAD_BUTTON_CROSS, true);
	SetAxis(1, Axis::LeftX, 255);
	SetAxis(1, Axis::TriggerRight, 40);
	SetTouchPad(1, 0, true, 0.5f, 0.5f);
	Check(!pressed(), "the menu's press, one of a pad without a player, a stick or a touch went for a button of the title's");
	SetAxis(1, Axis::TriggerRight, 255);
	Check(pressed(), "R2 is no button");
	SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_CROSS, true);
	Check(pressed(), "a key that stands for a button is none");
	SetTouchPad(HOST_INPUT_CONTROLLER_ID, 0, true, 0.25f, 0.5f);
	Check(pressed(), "the key for the touch pad's click is no button");
}

void TestJoinAndLeave() {
	Controller controller;
	Check(OpenPort2() == 2, "player 2's port did not open");
	Connect(2);
	Connect(3);
	Check(NextPlayer() == 1 && PadJoin(2, 1) && Joined(true) && PadPlayer(2) == 1 && PadPlayer(3) == -1, "pad 2 did not join");
	Check(NextPlayer() == 2 && !PadJoin(9, 2) && Joined(true), "an unknown pad joined");
	SetButton(2, PAD_BUTTON_SQUARE, true);
	Check(Buttons(2) == PAD_BUTTON_SQUARE && Buttons(1) == 0, "player 2's press did not reach player 2 alone");
	// Its pad goes off: the player stays, pad 3 does not slip in, and a pad that is switched on takes the place.
	Disconnect(2);
	Check(Joined(true) && !IsPlayerConnected(1) && PadPlayer(3) == -1, "player 2 went with its pad, or a spare pad took its place");
	Connect(4);
	Check(PadPlayer(4) == 1 && Joined(true), "a pad switched on did not take player 2's place");
	PlayerLeave(1);
	Check(Joined(false) && PadPlayer(4) == -1 && NextPlayer() == 1, "player 2 did not leave");
	PlayerLeave(0);
	Check(HasPlayerJoined(0) && PadPlayer(1) == 0, "player 1 left");
}

// What the buttons are called that open Kyty's menu, or its question of who plays.
void TestMenuButtonNames() {
	Controller controller;
	const auto was   = fake_type;
	const auto named = [](int id, const char* pair, const char* alone) {
		const auto has = PadMenuButtons(id);
		Check(has.pair == pair && has.alone == alone, (std::string("not ") + pair + " and " + alone + ", but " + has.pair + " and " + has.alone).c_str());
	};
	struct Kind {
		SDL_GamepadType                type;
		const char *                   pair, *alone;
		std::vector<SDL_GamepadButton> lacks;
	};
	constexpr auto BACK = SDL_GAMEPAD_BUTTON_BACK, START = SDL_GAMEPAD_BUTTON_START, GUIDE = SDL_GAMEPAD_BUTTON_GUIDE;
	for (const Kind& kind: {Kind {SDL_GAMEPAD_TYPE_PS5, "Share + Options", "PS button", {}}, Kind {SDL_GAMEPAD_TYPE_PS4, "Share + Options", "PS button", {}},
	                        Kind {SDL_GAMEPAD_TYPE_PS3, "Select + Start", "PS button", {}}, Kind {SDL_GAMEPAD_TYPE_XBOX360, "View + Menu", "Xbox button", {}},
	                        Kind {SDL_GAMEPAD_TYPE_XBOXONE, "View + Menu", "Xbox button", {}}, Kind {SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO, "Minus + Plus", "Home button", {}},
	                        Kind {SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR, "Minus + Plus", "Home button", {}}, Kind {SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT, "", "Capture button", {BACK}},
	                        Kind {SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT, "", "Home button", {BACK}}, Kind {SDL_GAMEPAD_TYPE_GAMECUBE, "", "Home button", {BACK}},
	                        Kind {SDL_GAMEPAD_TYPE_GAMECUBE, "", "", {BACK, GUIDE}}, Kind {SDL_GAMEPAD_TYPE_STANDARD, "Select + Start", "Home button", {}},
	                        Kind {SDL_GAMEPAD_TYPE_STANDARD, "Select + Start", "", {GUIDE}}, Kind {SDL_GAMEPAD_TYPE_STANDARD, "", "Home button", {START}}}) {
		fake_type   = kind.type;
		Fake::lacks = {};
		for (const auto button: kind.lacks) Fake::lacks[static_cast<size_t>(button)] = true;
		named(1, kind.pair, kind.alone);
	}
	Fake::lacks = {};
	fake_type   = SDL_GAMEPAD_TYPE_STANDARD;
	pad_ids[1]  = {0x28de, 0x1304};
	named(1, "View + Menu", "Steam button");
	pad_ids[1] = {};
	fake_type  = was;
	const Plugged hands(3, {.headset = true});
	named(3, "Menu + left stick pressed", "");
	Vr::headset_hands[0].has = Vr::VR_BUTTON_VIEW;
	named(3, "Menu + View", "");
	Vr::headset_hands[0] = {};
}

void TestTakingPlayerOne() {
	Controller controller;
	Connect(2);
	SetButton(1, PAD_BUTTON_CROSS, true); // player 1's pad is in use
	SetButton(1, PAD_BUTTON_CROSS, false);
	Check(PadJoin(2, 0) && GetActiveControllerId() == 2 && PadPlayer(1) == -1 && Joined(false), "pad 2 did not take player 1's place");
	Disconnect(2);
	Check(GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID && PadPlayer(1) == -1, "a pad became player 1 without a press");
	SetButton(1, PAD_BUTTON_CIRCLE, true); // (not its first press)
	Check(GetActiveControllerId() == 1 && Buttons(1) == PAD_BUTTON_CIRCLE, "a press did not take the place player 1's pad had left");
	SetButton(1, PAD_BUTTON_CIRCLE, false);
	// A pad that joined keeps its place although player 1's has not been pressed.
	Connect(3);
	Check(PadJoin(3, 1), "pad 3 did not join");
	SetButton(3, PAD_BUTTON_CROSS, true);
	Check(PadPlayer(3) == 1 && GetActiveControllerId() == 1, "player 2's first press took player 1");
}

// A wireless adapter shows a pad nobody holds; it is there first and gets player 1.
void TestFirstPadUsedIsPlayerOne() {
	const auto stick = [](int id, std::initializer_list<int> values) {
		for (const int v: values) SetAxis(id, Axis::LeftX, v);
	};
	{
		Controller controller; // pad 1: the adapter's
		Connect(2);
		stick(2, {128, 131, 124, 140, 118, 150, 100, 170, 90}); // noise, drift
		for (const int v: {0, 12, 60, 0}) SetAxis(2, Axis::TriggerLeft, v);
		SetAxis(2, Axis::TriggerRight, 255); // never at rest
		Check(GetActiveControllerId() == 1 && PadPlayer(2) == -1, "a resting stick or trigger took player 1");
		stick(2, {128, 230});
		Check(GetActiveControllerId() == 2 && PadPlayer(1) == -1 && Joined(false), "the first stick moved did not make player 1");
		stick(1, {128, 0});
		SetButton(1, PAD_BUTTON_CROSS, true);
		Check(GetActiveControllerId() == 2, "a second pad took player 1 from one in use");
	}
	{
		Controller controller;
		Connect(2);
		stick(2, {0, 0, 255, 0}); // a corner from the start: never at rest
		Check(GetActiveControllerId() == 1, "a stick stuck in a corner took player 1");
		PadUsed(2); // its PS button, which the menu takes
		Check(GetActiveControllerId() == 2 && Joined(false), "the first pad used by its PS button is not player 1");
	}
	{
		Controller controller;
		stick(1, {128, 10}); // player 1 plays with the stick alone
		stick(1, {128});
		Connect(2);
		SetButton(2, PAD_BUTTON_CROSS, true);
		Check(GetActiveControllerId() == 1 && PadPlayer(2) == -1, "a press took player 1 from a pad whose stick was used");
		// Player 1's pad goes off and the adapter is plugged in: the pad on the table is used, not for the first time.
		SetButton(2, PAD_BUTTON_CROSS, false);
		Disconnect(1);
		Connect(3);
		Check(GetActiveControllerId() == 3, "a pad switched on did not take player 1's place");
		SetButton(2, PAD_BUTTON_CROSS, true);
		Check(GetActiveControllerId() == 2 && PadPlayer(3) == -1, "a pad nobody holds kept player 1");
	}
}

void TestSteamOrder() {
	using Order = SteamPadOrder;
	const Order order("[slot 0]\nname=#x\nVID=0x054c\nPID=0x0ce6\nhandle=0x1\ntype=ps5\n\n[slot 1]\r\nVID=0x28de\r\nPID=0x1302\r\n[slot 99]\nVID=0x1\nPID=0x1\n"
	                  "[slot 2]\nVID=0x045e\nPID=0x0291");
	Check(order.SlotOf(0x054c, 0x0ce6) == 0 && order.SlotOf(0x28de, 0x1302) == 1 && order.SlotOf(0x28de, 0x1304) == 1 && order.SlotOf(0x045e, 0x0291) == 2,
	      "a pad's slot in Steam was not found, or a Steam Controller behind its receiver was not");
	Check(order.SlotOf(0x28de, 0x11ff) == Order::UNKNOWN && order.SlotOf(1, 1) == Order::UNKNOWN && order.SlotOf(0, 0) == Order::UNKNOWN &&
	          order.SlotOf(0x054c, 0x05c4) == Order::UNKNOWN && Order("").SlotOf(0x054c, 0x0ce6) == Order::UNKNOWN &&
	          Order("VID=0x054c\nPID=0x0ce6\n[slot x]").SlotOf(0x054c, 0x0ce6) == Order::UNKNOWN,
	      "a pad Steam has no slot for got one");

	const std::string file = "/tmp/pad_players_tests_steam." + std::to_string(getpid());
	std::FILE*        f    = std::fopen(file.c_str(), "w");
	Check(f != nullptr, "no file for Steam's order");
	std::fputs("[slot 0]\nVID=0x054c\nPID=0x0ce6\n[slot 1]\nVID=0x28de\nPID=0x1302\n", f);
	std::fclose(f);
	setenv("SteamVirtualGamepadInfo", file.c_str(), 1);
	pad_ids[1] = {0x045e, 0x0291}; // the adapter's: not in the file
	pad_ids[2] = {0x28de, 0x1304};
	pad_ids[3] = {0x054c, 0x0ce6};
	pad_ids[4] = {0x054c, 0x0ce6};
	{
		Controller controller;
		Check(PadPlayer(1) == 0, "a pad that is alone is not player 1");
		Connect(2);
		Check(PadPlayer(2) == 0 && PadPlayer(1) == -1, "a pad Steam knows did not come before one it does not");
		Connect(3);
		Check(PadPlayer(3) == 0 && PadPlayer(2) == -1 && Joined(false), "the first pad in Steam is not player 1");
		Connect(4);
		Check(PadPlayer(3) == 0 && PadPlayer(4) == -1, "a second pad of a model took the first one's place");
		SetButton(2, PAD_BUTTON_CROSS, true);
		Check(PadPlayer(2) == 0 && PadPlayer(3) == -1, "Steam's order held against the first pad used");
		Disconnect(3);
		Connect(3);
		Check(PadPlayer(2) == 0, "Steam's order took player 1 from a pad in use");
	}
	unsetenv("SteamVirtualGamepadInfo");
	std::remove(file.c_str());
	{
		Controller controller;
		Connect(3);
		Check(PadPlayer(1) == 0 && PadPlayer(3) == -1, "without Steam's file the pads changed places");
	}
	pad_ids = {};
}

// The game sets the light bar once; the adapter's pad has player 1 then. Later player 1's pad goes off for a while.
void TestLightBarStaysThePlayers() {
	Controller controller;
	const PadLightBarParam blue {0, 0, 255, 0};
	const std::array<Uint8, 3> want {0, 0, 255};
	Check(PadSetLightBar(1, &blue) == OK && pad_colors[1] == want, "light bar request failed");
	Connect(2);
	SetAxis(2, Axis::TriggerRight, 0);
	SetAxis(2, Axis::TriggerRight, 200);
	Check(GetActiveControllerId() == 2 && pad_colors[2] == want, "the light bar did not go to the pad that is used, or a trigger is no use");
	Disconnect(2);
	Connect(3);
	Check(GetActiveControllerId() == 3 && pad_colors[3] == want, "the light bar was lost while player 1 had no pad");
	Check(PadJoin(1, 1) && pad_colors[1] != want, "player 2 joined with player 1's light bar");
}

// The same with a brightness in the profile: the title's color comes with it to the next pad.
void TestDimmedLightStaysThePlayers() {
	ProfileFolder folder("pad_players_light");
	Controller    controller;
	PadProfiles::SetStrengthPercent(1, PadProfiles::Strength::LightBrightness, 20);
	const PadLightBarParam blue {0, 0, 255, 0};
	Check(PadSetLightBar(1, &blue) == OK && pad_colors[1] == std::array<Uint8, 3> {0, 0, 51}, "light bar request failed");
	PadTriggerEffectParam param {};
	param.trigger_mask       = 1;
	param.command[0].mode    = 1;
	param.command[0].data[1] = 8;
	Check(PadSetTriggerEffect(1, &param) == OK, "trigger request failed");
	Disconnect(1);
	lights_sent = 0;
	effects.clear();
	Connect(3);
	Check(GetActiveControllerId() == 3 && pad_colors[3] == std::array<Uint8, 3> {0, 0, 51} && effect_size == 43 && effects.back()[42] == 2,
	      "the next pad is not at the set brightness");
	Check(lights_sent == 1 && effects.size() == 1 && LastEffect().left_trigger[0] == 0x21, "a dimmed pad that takes a player over got its light twice, or lost the trigger effect");
	// Bright: once as well, also with a color fixed in the settings.
	PadProfiles::SetStrengthPercent(3, PadProfiles::Strength::LightBrightness, -1);
	Disconnect(3);
	Config::ConfigOptions options;
	options.controller_color = Config::ControllerColor {30, 40, 50};
	Config::Load(options);
	lights_sent = 0;
	effects.clear();
	Connect(4);
	Check(lights_sent == 1 && effects.size() == 1 && pad_colors[4] == std::array<Uint8, 3> {0, 0, 255}, "a bright pad that takes a player over did not get its light once");
	Config::Load({});
}

// The game's reset gives the player's own color back, also to the pad that comes while the player has none.
void TestLightBarReset() {
	Controller controller;
	const PadLightBarParam     red {255, 0, 0, 0};
	const std::array<Uint8, 3> first {0x00, 0x00, 0x40};
	const std::array<Uint8, 3> second {0x40, 0x00, 0x00};
	Check(PadSetLightBar(1, &red) == OK && PadResetLightBar(1) == OK && pad_colors[1] == first,
	      "a reset did not give player 1's color back");
	Connect(2);
	Check(PadJoin(2, 1), "player 2 did not join");
	const PadLightBarParam green {0, 255, 0, 0};
	const int              handle = OpenPort2();
	Check(handle > 0 && PadSetLightBar(handle, &green) == OK && PadResetLightBar(handle) == OK && pad_colors[2] == second && pad_colors[1] == first,
	      "a reset did not give player 2's color back, or changed player 1's");
	Check(PadSetLightBar(1, &red) == OK, "light bar request failed");
	Disconnect(1);
	Check(PadResetLightBar(1) == OK, "a reset without a pad failed");
	Connect(3);
	Check(GetActiveControllerId() == 3 && pad_colors[3] == first, "a reset while player 1 had no pad was lost");
	Check(PadSetLightBar(1, &red) == OK && PadResetLightBar(3) != OK && PadResetLightBar(77) != OK && pad_colors[3] == std::array<Uint8, 3> {255, 0, 0},
	      "a reset took a port that is not open, or a handle of none");
}

// A color fixed in the settings stays, whatever the title sets or resets.
void TestLightBarResetKeepsFixedColor() {
	Config::ConfigOptions options;
	options.controller_color = Config::ControllerColor {30, 40, 50};
	Config::Load(options);
	{
		Controller             controller;
		const PadLightBarParam red {255, 0, 0, 0};
		Check(PadSetLightBar(1, &red) == OK && PadResetLightBar(1) == OK && pad_colors[1] == *options.controller_color,
		      "a reset replaced the color fixed in the settings");
	}
	Config::Load({});
}

// A pad of its own that was there all along takes the place of a player whose pad is off, before a new player joins.
void TestPlaceOfAPadThatIsOff() {
	Controller controller;
	for (int id = 2; id <= 5; id++) Connect(id);
	Check(PadJoin(2, 1) && PadJoin(3, 2), "two pads did not join");
	Disconnect(3);
	Check(NextPlayer() == 2 && HasPlayerJoined(2) && PadJoin(4, 2) && NextPlayer() == 3 && !HasPlayerJoined(3), "the place of a pad that is off was not the next");
	Check(PadJoin(5, 3) && NextPlayer() == -1, "a fourth player did not fit");
	Disconnect(2);
	Check(NextPlayer() == 1, "with four players the place of a pad that is off was not offered");
}

void TestKeyboardGivesPlacesBack() {
	Controller controller; // pad 1 is player 1
	Connect(2);            // the adapter's
	Connect(3);
	Check(PadJoin(3, 1), "pad 3 did not join");
	for (int i = 0; i <= Config::MAX_PLAYERS; i++) {
		CycleKeyboardPlayer();
		const int own = KeyboardPlayerSetting() - 1;
		Check(PadPlayer(1) == (own == 0 ? -1 : 0) && PadPlayer(2) == -1 && PadPlayer(3) == (own == 1 ? -1 : 1), "the keyboard mixed up the pads' players");
	}
	Check(Joined(true), "the keyboard left a player behind or took one away");
}

void TestPadListAndPin() {
	Controller controller;
	Connect(2);
	PadEntry list[8];
	Check(PadList(list, 8) == 2 && list[0].id == 1 && list[0].player == 0 && list[1].id == 2 && list[1].player == -1 && list[1].way == PadEntry::Way::Wireless &&
	          list[0].way == PadEntry::Way::Usb && list[0].battery == 50 && PadList(nullptr, 0) == 2,
	      "the pad list did not show both pads with their players");
	const uint64_t revision = PadRouterRevision();
	Check(PadAssign(2, 0) && GetActiveControllerId() == 2 && PadRouterRevision() != revision && PadList(list, 8) == 2 && list[1].pinned && list[0].player == -1,
	      "the menu could not put pad 2 on player 1");
	SetButton(1, PAD_BUTTON_CROSS, true);
	Check(GetActiveControllerId() == 2, "a press took player 1 from a pad set in the menu");
	Check(!PadAssign(7, 0) && !PadAssign(1, Config::MAX_PLAYERS), "an unknown pad or player was accepted");
}

void TestMenuMoves() {
	Controller controller;
	Connect(2);
	Check(PadAssign(2, 1) && Joined(true) && PadAssign(2, 2) && Joined(false, true), "a pad moved in the menu left a player behind");
	Check(PadAssign(1, 2) && PadPlayer(1) == 2 && PadPlayer(2) == 0 && Joined(false, true), "two pads did not change places");
	for (int id = 3; id <= 5; id++) {
		Connect(id);
	}
	Check(PadJoin(3, 1) && PadJoin(4, 3) && NextPlayer() == -1 && Joined(true, true, true) && PadPlayer(5) == -1, "four players did not fit");
}

void TestKeyboardPlayer() {
	Controller controller;
	CycleKeyboardPlayer(); // the keyboard is player 1
	Check(PadPlayer(1) == -1 && Joined(false), "a pad the keyboard pushed out became a player");
	CycleKeyboardPlayer(); // the keyboard is player 2
	Check(PadPlayer(1) == 0 && Joined(true) && NextPlayer() == 2 && !PadJoin(1, 1), "player 1's pad did not come back, or the keyboard is no player");
	for (int player = 3; player <= Config::MAX_PLAYERS + 1; player++) {
		CycleKeyboardPlayer();
	}
	Check(PadPlayer(1) == 0 && Joined(false), "the keyboard left a player behind");
	Connect(2);
	Check(PadJoin(2, 1) && Joined(true), "pad 2 did not join");
	Shutdown();
	Initialize();
	Check(Joined(false), "a player was carried over");
}
} // namespace

// KYTY_PAD_TRACKPADS=single (this binary sets it): the left trackpad is the whole touch pad, the right one does nothing.
static void TestSingleTrackpad() {
	Controller controller;
	PadData    data {};
	Check(!SplitTrackpads(2), "KYTY_PAD_TRACKPADS=single still split the trackpads");
	SetGamepadTouchPad(1, 2, 0, 0, true, 1.0f, 0.5f);
	SetGamepadTouchPad(1, 2, 1, 0, true, 0.5f, 0.5f);
	Check(PadReadState(1, &data) == 0 && data.touch_data.touch_num == 1 && data.touch_data.touch[0].x == 1920,
	      "single: the left trackpad is not the whole touch pad, or the right one touched it");
}

// KYTY_PAD_RECORD (this binary sets it): a trigger effect request is recorded as an "E" line, raw.
static void TestTriggerEffectRecorded(const char* path) {
	Controller            controller;
	PadTriggerEffectParam param {};
	param.trigger_mask       = 0x01;
	param.command[0].mode    = 2; // weapon: start, end, strength
	param.command[0].data[0] = 3;
	param.command[0].data[1] = 6;
	param.command[0].data[2] = 7;
	Check(PadSetTriggerEffect(1, &param) == OK, "trigger request failed");
	std::FILE* f = std::fopen(path, "r");
	Check(f != nullptr, "the pad record file was not written");
	char line[256];
	bool found = false;
	while (f != nullptr && std::fgets(line, sizeof(line), f) != nullptr) {
		found |= std::strstr(line, " E 0 2 3 6 7 0 0 0 0 0 0 0") != nullptr;
	}
	if (f != nullptr) {
		std::fclose(f);
	}
	Check(found, "a trigger effect request was not recorded as an E line");
}

// The light bar as the title changes it, one line a change, and which of them was a reset.
static void TestLightBarRecorded(const char* path) {
	Controller             controller;
	const PadLightBarParam red {255, 0, 0, 0};
	Check(PadSetLightBar(1, &red) == OK && PadSetLightBar(1, &red) == OK && PadResetLightBar(1) == OK, "light bar request failed");
	int                sets = 0;
	int                resets = 0;
	std::ifstream      in(path);
	for (std::string line; std::getline(in, line);) {
		sets += line.ends_with(" 0 L 255 0 0") ? 1 : 0;
		resets += line.ends_with(" 0 L reset 0 0 64") ? 1 : 0;
	}
	// (TestLightBarReset set red three times and reset it twice before)
	Check(sets == 4 && resets == 3, "a light bar change was not recorded once, as an L line");
}

// The headset's controllers for a title that has them as Sense controllers: at rest while the menu has the pads, and what was held through it counts once let go.
static void SenseControllersUnderTheMenu() {
	using namespace Libs;
	using namespace Libs::Controller;
	g_headset_used = g_own_pad_used = 0;
	auto& left = Vr::headset_hands[0];
	auto& right = Vr::headset_hands[1];
	left.connected = right.connected = true;
	right.buttons  = Vr::VR_BUTTON_A;
	right.trigger  = 1.0f;
	left.stick_x   = 1.0f;
	Vr::headset_state = Vr::HeadsetState::Worn;
	struct Got {
		uint32_t buttons;
		float    trigger, stick;
	};
	const auto pad = [] {
		const auto hands = HeadsetControllers();
		return Got {hands.hand[0].buttons | hands.hand[1].buttons, hands.hand[1].trigger, hands.hand[0].stick_x};
	};
	auto got = pad();
	Check(got.buttons == Vr::VR_BUTTON_A && got.trigger == 1.0f && got.stick == 1.0f, "headset controllers do not reach the title");
	Check(!HeadsetPadsHeld(), "the headset's controllers are held without a menu");
	HoldHeadsetPads(1, true);
	HoldHeadsetPads(2, true);
	got = pad();
	Check(got.buttons == 0 && got.trigger == 0.0f && got.stick == 0.0f, "headset controllers are at rest under the menu");
	HoldHeadsetPads(1, false);
	Check(HeadsetPadsHeld(), "a dialog under the menu lost the headset's controllers");
	Check(pad().buttons == 0, "a dialog still has them");
	HoldHeadsetPads(2, false);
	Check(!HeadsetPadsHeld(), "the headset's controllers stayed held");
	got = pad();
	Check(got.buttons == 0 && got.trigger == 0.0f && got.stick == 1.0f, "what was held through the menu waits, the stick is back");
	right.buttons = 0;
	right.trigger = 0.0f;
	(void)pad();
	right.buttons = Vr::VR_BUTTON_A;
	Check(pad().buttons == Vr::VR_BUTTON_A, "pressed again it counts");
	// The press that closes the menu does so before the title reads the controllers again: it is not the title's either.
	right.buttons = 0;
	(void)pad();
	HoldHeadsetPads(1, true);
	(void)pad();
	right.buttons = Vr::VR_BUTTON_B;
	right.trigger = 1.0f;
	HoldHeadsetPads(1, false);
	got = pad();
	Check(got.buttons == 0 && got.trigger == 0.0f, "the press that closed the menu reached the title");
	right.buttons = Vr::VR_BUTTON_B | Vr::VR_BUTTON_A; // (still down; another one comes)
	Check(pad().buttons == Vr::VR_BUTTON_A, "a press after the menu closed counts at once");
	right.buttons = 0;
	right.trigger = 0.0f;
	Check(pad().buttons == 0, "let go");
	right.buttons = Vr::VR_BUTTON_B;
	Check(pad().buttons == Vr::VR_BUTTON_B, "pressed again it counts, too");
	// Pressed while the title does not read at all, and closed by it: the same. With two that hold, the last one counts.
	right.buttons = 0;
	(void)pad();
	HoldHeadsetPads(1, true);
	HoldHeadsetPads(2, true);
	HoldHeadsetPads(1, false);
	right.buttons = Vr::VR_BUTTON_MENU;
	right.menu    = true;
	HoldHeadsetPads(2, false);
	Check(pad().buttons == 0, "the press that closed the last dialog reached the title");
	right.buttons = 0;
	right.menu    = false;
	(void)pad();
	HoldHeadsetPads(1, false); // (nobody held them: nothing waits)
	right.buttons = Vr::VR_BUTTON_A;
	HoldHeadsetPads(1, false);
	Check(pad().buttons == Vr::VR_BUTTON_A, "letting go of what was not held swallowed a press");
	// KYTY_VR_OVERLAY=0: the menu cannot be answered in the headset, so a dialog that opens by itself does not take its controllers.
	Vr::overlay_allowed = false;
	HoldHeadsetPads(2, true);
	Check(!HeadsetPadsHeld() && pad().buttons == Vr::VR_BUTTON_A, "a dialog nobody can see in the headset took its controllers");
	HoldHeadsetPads(2, false);
	Check(pad().buttons == Vr::VR_BUTTON_A, "the end of that dialog swallowed a press");
	Vr::overlay_allowed = true;
	// View first, Menu a moment later: Kyty's menu, and the title gets neither, also when the menu closes with one still down.
	const auto read = [&pad](uint64_t after) {
		now += after;
		return pad().buttons;
	};
	right.buttons = 0;
	left.stick_x  = 0.0f;
	Check(read(10) == 0, "let go");
	left.buttons = Vr::VR_BUTTON_VIEW;
	Check(read(10) == 0, "View reached the title before it was known to be alone");
	right.buttons = Vr::VR_BUTTON_MENU;
	left.menu     = true;
	Check(read(30) == 0, "Menu and View together reached the title");
	HoldHeadsetPads(1, true);
	right.buttons = 0;
	left.menu     = false;
	Check(read(200) == 0, "under the menu");
	HoldHeadsetPads(1, false);
	Check(read(10) == 0 && read(200) == 0, "View came out when the menu closed");
	left.buttons = 0;
	Check(read(10) == 0, "View came out when it was let go");
	// The link stalls between the two: no time passes for View, which is still not known to be alone.
	left.buttons = Vr::VR_BUTTON_VIEW;
	Check(read(10) == 0, "View waits, too");
	Vr::headset_stalls = now;
	Check(read(60) == 0 && read(60) == 0 && read(60) == 0, "View reached the title while the link stalled");
	Vr::headset_stalls = 0;
	right.buttons      = Vr::VR_BUTTON_MENU;
	left.menu          = true;
	Check(read(10) == 0, "Menu and View reached the title after the link stalled");
	right.buttons = left.buttons = 0;
	left.menu                    = false;
	Check(read(10) == 0 && read(10) == 0, "Menu and View came out when they were let go");
	// View held is one press, though the title does not read for a while, and though a dialog that never had the pads ends.
	left.buttons = Vr::VR_BUTTON_VIEW;
	Check(read(10) == 0 && read(100) == Vr::VR_BUTTON_VIEW && read(600) == Vr::VR_BUTTON_VIEW, "View was let go while the title did not read");
	HoldHeadsetPads(2, false);
	Check(read(10) == Vr::VR_BUTTON_VIEW, "the end of a dialog without the pads let go of View");
	left.buttons = 0;
	Check(read(10) == 0, "View stayed");
	// One that waits when a dialog opens by itself is not given after it.
	left.buttons = Vr::VR_BUTTON_VIEW;
	Check(read(10) == 0, "View waits");
	HoldHeadsetPads(2, true);
	left.buttons = 0;
	HoldHeadsetPads(2, false);
	Check(read(10) == 0, "a press from before the dialog came out after it");
	// A short press of one alone: once.
	left.menu = true;
	right.buttons = Vr::VR_BUTTON_MENU;
	Check(read(10) == 0, "Menu reached the title before it was known to be alone");
	left.menu     = false;
	right.buttons = 0;
	Check(read(16) == Vr::VR_BUTTON_MENU && read(16) == 0, "a short press of Menu did not reach the title once");
	// With KYTY_VR_OVERLAY=0 the two open nothing: at once, as before.
	Vr::overlay_allowed = false;
	left.buttons        = Vr::VR_BUTTON_VIEW;
	Check(read(1) == Vr::VR_BUTTON_VIEW, "View waits for a menu that does not open");
	Vr::overlay_allowed = true;
	left.buttons        = 0;
	(void)read(600);
	Vr::headset_hands[0] = Vr::headset_hands[1] = {};
	Vr::headset_state    = Vr::HeadsetState::Absent;
}

static void Press(int id, uint32_t button = PAD_BUTTON_CROSS) {
	now += 10;
	PadUsed(id); // (as the menu sees it first)
	SetButton(id, button, true);
	SetButton(id, button, false);
}

// An app's pad is one like others.
static void FarPadIsAPad() {
	pad_ids[1] = {0x054c, 0x0ce6};
	pad_ids[3] = {0x054c, 0x0ce6};
	fake_type  = SDL_GAMEPAD_TYPE_PS5;
	::Controller controller;
	Press(1);
	Plugged far(3, {.speaker = true, .battery = 40});
	PadEntry list[8];
	Check(PadList(list, 8) == 2 && list[0].way == PadEntry::Way::Usb && list[1].way == PadEntry::Way::App && list[1].battery == 40 && list[1].player == -1, "an app's pad is not in the list as it is");
	Check(PadProfiles::PadKind(3) == "dualsense", "an app's DualSense is another kind of pad than one that is plugged in");
	Press(3);
	Check(PadPlayer(1) == 0 && PadPlayer(3) == -1, "an app's pad took player 1 from a pad in use");
	Check(PadJoin(3, 0) && PadPlayer(3) == 0 && ActiveControllerHasPadSpeakerPort() && ActiveControllerHasVibrationPort(), "an app's pad could not become player 1, or has not its parts");
	const uint64_t revision = PadRouterRevision();
	far.pad->facts.speaker  = false;
	PadPartsChanged();
	Check(!ActiveControllerHasPadSpeakerPort() && PadRouterRevision() != revision, "a speaker that is gone is still told to the title");
	const PadLightBarParam blue {0, 0, 255, 0};
	pad_colors[1] = {9, 9, 9};
	Check(PadSetLightBar(1, &blue) == OK && pad_colors[3] == std::array<Uint8, 3> {0, 0, 255} && pad_colors[1] == std::array<Uint8, 3> {9, 9, 9}, "the light did not go to the pad it belongs to");
	pad_ids = {};
}

// An app's connection is lost and comes back: its pads have new ids, come in the order of their numbers, and are the players' they were.
static void PlayersKeepTheirFarPads() {
	::Controller controller;
	Disconnect(1);
	{
		Plugged second(12, {}, 2);
		Press(12);
		Plugged first(11, {}, 1);
		Check(PadJoin(11, 2) && PadPlayer(12) == 0, "two of an app's pads could not be players 1 and 3");
	}
	Check(PadPlayer(11) == -1 && PadPlayer(12) == -1, "pads that are gone are players");
	{
		Plugged first(21, {}, 1), second(22, {}, 2);
		Check(PadPlayer(21) == 2 && PadPlayer(22) == 0, "the players' pads changed places with a lost connection");
	}
	{ // Somebody else has the place, or the player has left: as any pad that is switched on.
		Connect(3);
		Press(3);
		PlayerLeave(2);
		Plugged first(31, {}, 1), second(32, {}, 2);
		Check(PadPlayer(3) == 0 && PadPlayer(31) == -1 && PadPlayer(32) == -1, "an app's pad took a place that is not free");
	}
}

// What the title has of player 1 now.
static PadData Held(int handle = 1) {
	PadData data {};
	Check(PadReadState(handle, &data) == 0, "the title cannot read its pad");
	return data;
}

// A pad that gets a player's place brings what is held on it: SDL says a stick only when it moves.
static void WhatIsHeldGoesWithThePlace() {
	const auto hold = [](int id, int x, int trigger, uint32_t button, bool down = true) {
		SetAxis(id, Axis::LeftX, down ? x : 128);
		SetAxis(id, Axis::TriggerRight, down ? trigger : 0);
		SetButton(id, button, down);
	};
	{ // Both are held when they change places, and back.
		::Controller controller;
		Press(1);
		Connect(2);
		hold(1, 255, 200, PAD_BUTTON_CROSS);
		hold(2, 0, 90, PAD_BUTTON_CIRCLE);
		SetTouchPad(2, 0, true, 0.5f, 0.5f, false);
		Check(PadPlayer(2) == -1 && Held().left_stick_x == 255 && Held().touch_data.touch_num == 0, "a pad without a player reaches the title");
		Check(PadJoin(2, 0), "pad 2 could not become player 1");
		auto now_held = Held();
		Check(now_held.left_stick_x == 0 && now_held.analog_buttons_r2 == 90 && now_held.buttons == (PAD_BUTTON_CIRCLE | PAD_BUTTON_R2), "what is held on the new pad is not with the title, or what was on the old one still is");
		Check(now_held.touch_data.touch_num == 1 && now_held.touch_data.touch[0].x == 960, "the finger on the new pad is not with the title");
		hold(1, 255, 200, PAD_BUTTON_CROSS, false); // let go while it is nobody's
		SetAxis(1, Axis::LeftX, 255);
		Check(PadJoin(1, 0), "pad 1 could not become player 1");
		now_held = Held();
		Check(now_held.left_stick_x == 255 && now_held.analog_buttons_r2 == 0 && now_held.buttons == 0 && now_held.touch_data.touch_num == 0, "what was let go came back with the pad");
		hold(2, 0, 90, PAD_BUTTON_CIRCLE, false);
		Check(Held().left_stick_x == 255, "the other pad's release reached the title");
	}
	{ // A question or the menu has the pads: they are at rest from its opening on, and what is pressed in it is not for the title. When it closes the sticks are said again (SyncPadsForMenu), a button counts
	  // once it is pressed anew.
		::Controller controller;
		Press(1);
		Connect(2);
		hold(2, 0, 90, PAD_BUTTON_CIRCLE);
		ResetInputState();
		Check(PadJoin(2, 0) && Held().left_stick_x == 128 && Held().analog_buttons_r2 == 0 && Held().buttons == 0, "what is held under the menu reached the title");
		for (const auto& [axis, value]: {std::pair {Axis::LeftX, 0}, {Axis::TriggerRight, 90}}) {
			SetAxis(2, axis, value);
		}
		Check(Held().left_stick_x == 0 && Held().analog_buttons_r2 == 90 && Held().buttons == PAD_BUTTON_R2, "the stick and the trigger did not come back with the end of the menu");
		SetButton(2, PAD_BUTTON_CIRCLE, false);
		SetButton(2, PAD_BUTTON_CIRCLE, true);
		Check(Held().buttons == (PAD_BUTTON_CIRCLE | PAD_BUTTON_R2), "a button that is pressed after the menu does not count");
	}
	{ // The keyboard plays along with player 1: its keys stay down whoever has the pad, and go up when they do.
		::Controller controller;
		Press(1);
		Connect(2);
		SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftY, 0);
		SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_SQUARE, true);
		SetTouchPad(HOST_INPUT_CONTROLLER_ID, 0, true, 0.25f, 0.5f);
		SetButton(2, PAD_BUTTON_CIRCLE, true);
		constexpr uint32_t KEYS = PAD_BUTTON_SQUARE | PAD_BUTTON_TOUCH_PAD;
		Check(Held().buttons == KEYS && PadJoin(2, 0), "the keyboard does not play along");
		Check(Held().buttons == (KEYS | PAD_BUTTON_CIRCLE) && Held().left_stick_y == 0 && Held().touch_data.touch_num == 1, "the keys were let go when the pad changed");
		Disconnect(2);
		Check(Held().buttons == KEYS && Held().left_stick_y == 0, "the keys were let go when the pad went");
		SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_SQUARE, false);
		SetTouchPad(HOST_INPUT_CONTROLLER_ID, 0, false, 0.25f, 0.5f);
		SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftY, 128);
		Check(Held().buttons == 0 && Held().left_stick_y == 128, "a key is stuck");
	}
	{ // As another player it has nothing to do with it.
		Config::ConfigOptions options;
		options.keyboard_player = 2;
		Config::Load(options);
		{
			::Controller controller;
			const int    second = PadOpen(Config::GetPlayerUserId(1), 0, 0, nullptr);
			Press(1);
			Connect(2);
			SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_SQUARE, true);
			SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftY, 0);
			Check(second == 2 && PadJoin(2, 0) && Held(second).buttons == PAD_BUTTON_SQUARE && Held(second).left_stick_y == 0 && Held().buttons == 0 && Held().left_stick_y == 128, "player 2's keys changed with player 1's pad");
		}
		Config::Load(Config::ConfigOptions {});
	}
}

static bool IsOne(int id) {
	return PadPlayer(id) == 0 && GetActiveControllerId() == id;
}
static bool IsPinned(int id) {
	PadEntry  list[8];
	const int n = PadList(list, 8);
	return std::any_of(list, list + n, [id](const PadEntry& p) { return p.id == id && p.pinned; });
}

// "Play" at the app: its first pad is player 1 from the moment it comes, and whoever had the place gets it back.
static void PlayAtTheApp() {
	using Choice = FarPad::Choice;
	{ // From a pad that is played. Nothing has to be pressed, and nobody has to rest.
		::Controller controller;
		Press(1);
		SetAxis(1, Axis::LeftX, 0);
		{
			App app;
			Plugged far(3, {}, 1, Choice {1, 1});
			Check(IsOne(3) && PadPlayer(1) == -1 && Held().left_stick_x == 128, "the app's pad is not player 1 as soon as it comes");
			Press(1);
			SetAxis(1, Axis::LeftX, 128);
			SetAxis(1, Axis::LeftX, 255);
			SetButton(1, PAD_BUTTON_CROSS, true);
			Check(IsOne(3) && PadPlayer(1) == -1 && Held().buttons == 0 && Held().left_stick_x == 128, "the pad that gave way is not silent");
			SetButton(3, PAD_BUTTON_CIRCLE, true);
			Check(Held().buttons == PAD_BUTTON_CIRCLE, "a press at the app does not reach the title");
		}
		Check(IsOne(1) && Held().buttons == PAD_BUTTON_CROSS && Held().left_stick_x == 255, "the pad that gave way did not get its place back at once, or not with what is held on it");
	}
	{ // Its PS button brings it back at any time: then nothing is owed to it any more.
		::Controller controller;
		Press(1);
		{
			App app;
			Plugged far(3, {}, 1, Choice {1, 2});
			Check(PadJoin(1, 0) && IsOne(1) && PadPlayer(3) == -1, "the PS button did not give the machine's pad its place back");
			Press(3);
			Check(IsOne(1), "the app's pad took the place by a press");
		}
		Check(IsOne(1), "player 1 changed with a pad that was nobody's");
		{
			App app;
			Plugged far(3, {}, 1, Choice {1, 3});
			Check(PadJoin(1, 1) && IsOne(3), "the pad that gave way could not be player 2");
		}
		Check(PadPlayer(1) == 1 && GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID, "player 2 was made player 1 when the app went");
	}
	{ // One that was put there in the menu gives way as well, and is there again as it was.
		::Controller controller;
		Connect(2);
		Check(PadAssign(1, 0), "pad 1 could not be put on player 1");
		{
			App app;
			Plugged far(3, {}, 1, Choice {1, 4});
			Check(IsOne(3), "a pad put there in the menu did not give way");
		}
		Press(2);
		Check(IsOne(1) && IsPinned(1), "a pad put there in the menu is not there again as it was");
	}
	{ // It is switched off and on again meanwhile: a new one, that has to press something when the app has gone.
		::Controller controller;
		Press(1);
		{
			App app;
			Plugged far(3, {}, 1, Choice {1, 5});
			Disconnect(1);
			Connect(2);
			Press(2);
			Check(IsOne(3) && PadPlayer(2) == -1, "a pad that is switched on took player 1 from the app");
			SetAxis(2, Axis::LeftY, 0);
		}
		Check(PadPlayer(2) == -1 && Held().left_stick_y == 128, "a pad that was not player 1 got the place without a press");
		SetButton(2, PAD_BUTTON_SQUARE, true);
		Check(IsOne(2) && Held().buttons == PAD_BUTTON_SQUARE && Held().left_stick_y == 0, "the place was not free after the app had gone");
	}
	{ // Nobody was there.
		::Controller controller;
		Disconnect(1);
		{
			App app;
			Plugged far(3, {}, 1, Choice {1, 6});
			Check(IsOne(3), "the app's pad did not take the free place");
			Connect(2);
			Press(2);
			Check(IsOne(3) && PadPlayer(2) == -1, "a pad that came later took the place");
		}
		Press(2);
		Check(IsOne(2), "the place was not free");
	}
	{ // The keyboard had it to itself.
		Config::ConfigOptions options;
		options.keyboard_player = 1;
		Config::Load(options);
		{
			::Controller controller;
			{
				App app;
				Plugged far(3, {}, 1, Choice {1, 7});
				Check(IsOne(3) && KeyboardPlayerSetting() == 0, "the keyboard did not give way");
			}
			Check(KeyboardPlayerSetting() == 1 && PadPlayer(1) == -1 && GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID, "the keyboard is not player 1 again");
			App app;
			Plugged far(3, {}, 1, Choice {1, 8});
			CycleKeyboardPlayer(); // chosen at the machine: it stays so
			Disconnect(3);
			Check(KeyboardPlayerSetting() == 1, "the keyboard changed by itself after somebody had chosen");
		}
		Config::Load(Config::ConfigOptions {});
	}
	{ // The menu is open when it comes, and a button of the app's is still down when it closes.
		::Controller controller;
		Press(1);
		ResetInputState();
		App app;
		Plugged far(3, {}, 1, Choice {1, 9});
		Check(IsOne(3) && Held().buttons == 0, "the app's pad is not player 1 under the menu"); // (its Cross goes down in the menu: that gets nowhere here)
		SetAxis(3, Axis::LeftX, 0);
		SetAxis(3, Axis::TriggerLeft, 255); // SyncPadsForMenu
		Check(Held().left_stick_x == 0 && Held().buttons == PAD_BUTTON_L2, "the app's stick did not come with the end of the menu");
		SetButton(3, PAD_BUTTON_CROSS, false);
		SetButton(3, PAD_BUTTON_CROSS, true);
		Check(Held().buttons == (PAD_BUTTON_L2 | PAD_BUTTON_CROSS), "a press after the menu does not count");
	}
}

// "Play as Player 2" at the app, and another choice while it is there.
static void PlayAsTwoAtTheApp() {
	using Choice = FarPad::Choice;
	{
		::Controller controller;
		Press(1);
		SetButton(1, PAD_BUTTON_CROSS, true);
		{
			App app;
			Plugged far(3, {}, 1, Choice {2, 11});
			Check(IsOne(1) && PadPlayer(3) == 1 && Joined(true) && far.pad->refused == 0 && Held().buttons == PAD_BUTTON_CROSS, "the app's pad is not player 2, or player 1 noticed it");
			// Player 1 after all: the place at the machine is taken, and player 2 has left.
			far.pad->choice = {1, 12};
			PadChosen();
			Check(IsOne(3) && PadPlayer(1) == -1 && Joined(false), "the app's pad did not become player 1");
			PadChosen();
			Check(IsOne(3), "the same choice once more changed something");
			// And back: whoever gave way goes on.
			far.pad->choice = {2, 13};
			PadChosen();
			Check(IsOne(1) && PadPlayer(3) == 1 && Joined(true) && Held().buttons == PAD_BUTTON_CROSS, "the machine's pad did not get its place back");
		}
		Check(IsOne(1) && Joined(true) && !IsPlayerConnected(1), "player 2 does not keep its place while its pad is off"); // as every player
	}
	{ // Somebody is player 2 already: the app hears it, and gets no other place.
		::Controller controller;
		Connect(2);
		Press(1);
		Check(PadJoin(2, 1), "pad 2 did not join");
		App app;
		Plugged far(3, {}, 1, Choice {2, 14});
		Check(far.pad->refused == 1 && PadPlayer(3) == -1 && IsOne(1) && PadPlayer(2) == 1, "the app's pad was not refused, or somebody lost his place");
		far.pad->choice = {1, 15};
		PadChosen();
		Check(IsOne(3) && far.pad->refused == 1, "after a refusal the app could not be player 1");
		far.pad->choice = {2, 16};
		PadChosen();
		Check(far.pad->refused == 2 && IsOne(3) && PadPlayer(2) == 1, "a refusal while the app is there took its place");
	}
	{ // Player 1's controller is off: that place is not given in its stead.
		::Controller controller;
		Connect(2);
		Check(PadJoin(2, 1), "pad 2 did not join");
		Disconnect(1);
		App app;
		Plugged far(3, {}, 1, Choice {2, 17});
		Check(far.pad->refused == 1 && PadPlayer(3) == -1, "a refused pad got player 1's place");
	}
	{ // Player 2's controller is off: the place is free. The keyboard's is not.
		::Controller controller;
		Connect(2);
		Press(1);
		Check(PadJoin(2, 1), "pad 2 did not join");
		Disconnect(2);
		{
			App app;
			Plugged far(3, {}, 1, Choice {2, 18});
			Check(PadPlayer(3) == 1 && far.pad->refused == 0, "the place of a player whose controller is off was not given");
		}
		CycleKeyboardPlayer();
		CycleKeyboardPlayer();
		App app;
		Plugged far(3, {}, 1, Choice {2, 19});
		Check(far.pad->refused == 1 && IsPlayerConnected(1), "the app's pad took the keyboard's place");
	}
}

// More than one pad of the app, and a connection that is lost.
static void TheAppsPadsAndALostConnection() {
	using Choice = FarPad::Choice;
	::Controller controller;
	Press(1);
	{
		App app;
		Plugged first(3, {}, 1, Choice {1, 21}), second(4, {}, 2, Choice {1, 21});
		Press(4);
		Check(IsOne(3) && PadPlayer(4) == -1, "a second pad of the app got a place without its PS button");
		Check(PadJoin(4, 2), "the app's second pad did not join");
	}
	Check(IsOne(1), "the machine's pad did not get its place back");
	{ // Back after a lost connection: each has what it had.
		App app;
		Plugged first(3, {}, 1, Choice {1, 21}), second(4, {}, 2, Choice {1, 21});
		Check(IsOne(3) && PadPlayer(4) == 2 && PadPlayer(1) == -1, "the app's pads did not come back to their places");
		Check(PadJoin(1, 0) && PadPlayer(3) == -1, "the machine's pad could not come back");
	}
	{ // Somebody at the machine had taken the place back with his PS button: a lost connection is no new choice.
		App app;
		Plugged first(3, {}, 1, Choice {1, 21});
		Check(IsOne(1) && PadPlayer(3) == -1, "a lost connection took player 1 away from the machine once more");
	}
	{ // But "Play" is.
		App app;
		Plugged first(3, {}, 1, Choice {1, 22});
		Check(IsOne(3), "the app was not player 1 when it had chosen again");
		first.pad->choice = {2, 23};
		PadChosen();
		Check(PadPlayer(3) == 1 && IsOne(1), "the app did not become player 2");
	}
	{
		App app;
		Plugged first(3, {}, 1, Choice {2, 23});
		Check(PadPlayer(3) == 1 && first.pad->refused == 0, "player 2 lost its place with the connection");
	}
	{ // Somebody has it by the time the app is back.
		Connect(2);
		Check(PadJoin(2, 1), "pad 2 did not join");
		App app;
		Plugged first(3, {}, 1, Choice {2, 23});
		Check(first.pad->refused == 1 && PadPlayer(3) == -1 && PadPlayer(2) == 1, "the app was not told that its place is taken");
	}
}

// Player 1 goes from one pad of the app to another, by its PS button or in the menu: whoever gave way to the app is still owed the place.
static void BetweenTheAppsPads() {
	using Choice = FarPad::Choice;
	::Controller controller;
	Press(1);
	for (const bool in_menu: {false, true}) {
		const uint32_t number = in_menu ? 25 : 24;
		{
			App app;
			Plugged first(3, {}, 1, Choice {1, number}), second(4, {}, 2, Choice {1, number});
			Check(IsOne(3) && (in_menu ? PadAssign(4, 0) : PadJoin(4, 0)) && IsOne(4) && PadPlayer(3) == -1 && PadPlayer(1) == -1, "the app's second pad did not become player 1");
		}
		Check(IsOne(1), "the machine's pad did not get its place back from the app's second pad");
		{ // A lost connection in between: the second one is player 1 again, and the place is owed as before.
			App app;
			Plugged first(3, {}, 1, Choice {1, number}), second(4, {}, 2, Choice {1, number});
			Check(IsOne(4) && PadPlayer(3) == -1, "the app's second pad is not player 1 again after a lost connection");
			first.pad->choice = second.pad->choice = {2, number + 10};
			PadChosen();
			Check(IsOne(1) && PadPlayer(4) == 1, "the machine's pad did not get its place back when the app chose player 2");
			PlayerLeave(1);
		}
	}
	{ // Two of the app's change places, and then somebody at the machine takes the first one: nothing is owed any more.
		App app;
		Plugged first(3, {}, 1, Choice {1, 26}), second(4, {}, 2, Choice {1, 26});
		Connect(2);
		Check(PadJoin(4, 2) && PadAssign(3, 2) && IsOne(4) && PadPlayer(3) == 2, "two pads of the app did not change places");
		Check(PadJoin(2, 0) && IsOne(2) && PadPlayer(1) == -1, "pad 2 did not become player 1");
	}
	Check(IsOne(2) && PadPlayer(1) == -1, "player 1 changed when the app went, though it had not been its own any more");
}

// The place is the app's for as long as that is there, whether its pad is or not: a headset's controllers go when nobody holds them for some seconds, and a battery is empty at any time.
static void WhileTheAppsPadIsAway() {
	using Choice = FarPad::Choice;
	::Controller controller;
	Press(1);
	SetAxis(1, Axis::LeftX, 0); // it lies on its stick
	const auto silent = [] {
		Press(1);
		return PadPlayer(1) == -1 && GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID && Held().left_stick_x == 128;
	};
	{ // Hands down for some seconds, and up again.
		App app;
		for (int i = 0; i < 2; i++) {
			{
				Plugged hands(5, {.headset = true}, -1, Choice {1, 41});
				Check(IsOne(5) && PadPlayer(1) == -1, "the headset's controllers are not player 1 when they come (again)");
			}
			Check(silent(), "the machine's pad is player 1 while the app's hands are down, or with a press");
		}
		Connect(2);
		Press(2);
		Check(PadPlayer(2) == -1 && silent(), "a pad that is switched on at the machine took the place of the app's hands");
		Disconnect(2);
	}
	Check(IsOne(1) && Held().left_stick_x == 0, "the machine's pad did not get its place back when the app went without a pad");
	{ // Its PS button brings it back all the same, and then the place is not the app's any more.
		App app;
		{
			Plugged hands(5, {.headset = true}, -1, Choice {1, 42});
		}
		Check(PadJoin(1, 0) && IsOne(1), "the PS button did not bring the machine's pad back while the app's was away");
		Plugged hands(5, {.headset = true}, -1, Choice {1, 42}), pad(3, {}, 1, Choice {1, 42});
		Press(5);
		Press(3);
		Check(IsOne(1), "the app's pads took the place back from somebody who had asked for it");
	}
	Check(IsOne(1), "player 1 changed with an app that was not it any more");
	{ // The pad dies. Another one of the app is the same player: one that comes, or one that was there and is pressed.
		App app;
		{
			Plugged first(3, {}, 1, Choice {1, 43});
		}
		Check(silent(), "the machine's pad took the place of a pad that died");
		{
			Plugged second(4, {}, 2, Choice {1, 43});
			Check(IsOne(4), "another pad of the app did not get the place when it came");
		}
		auto    first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {1, 43});
		Plugged third(2, {}, 3, Choice {1, 43});
		Check(IsOne(3) && PadPlayer(2) == -1, "the app's pad is not player 1 when it is back");
		first.reset();
		Check(silent(), "the machine's pad was quicker than the app's");
		Press(2);
		Check(IsOne(2), "another pad of the app did not get the place by a press");
	}
	Check(IsOne(1), "the machine's pad did not get its place back from the app's last pad");
	{ // The connection is given up before the window's thread hears that its pads were pulled out: they are nobody's at once.
		Plugged first(3, {}, 1, Choice {1, 44}), second(4, {}, 2, Choice {1, 44});
		AppPlayer(0, 0);
		Check(IsOne(1) && PadPlayer(3) == -1 && PadPlayer(4) == -1 && !PlayerOneIsApps(), "the pads of an app that has gone keep the place");
		SetButton(3, PAD_BUTTON_CROSS, true); // (what SDL had in its queue still)
		Check(IsOne(1) && PadPlayer(3) == -1, "a pad of an app that has gone took the place");
	}
	Check(IsOne(1), "the machine's pad did not get its place back from an app that vanished");
	{ // It is player 2 from now on, with its hands down.
		App app;
		{
			Plugged hands(5, {.headset = true}, -1, Choice {1, 45});
		}
		AppPlayer(2, 46);
		Check(IsOne(1), "the machine's pad did not get its place back when the app chose player 2 without a pad");
		Plugged hands(5, {.headset = true}, -1, Choice {2, 46});
		Check(IsOne(1) && PadPlayer(5) == 1, "the headset's controllers are not player 2");
	}
	PlayerLeave(1);
	{ // One app after the other, the first one without its pad at the end.
		{
			App app;
			Plugged first(3, {}, 1, Choice {1, 47});
			Disconnect(3);
		}
		Check(IsOne(1), "the machine's pad did not get its place back between two apps");
		{
			App app;
			Plugged first(4, {}, 1, Choice {1, 48});
			Check(IsOne(4) && PadPlayer(1) == -1, "the second app is not player 1");
		}
		Check(IsOne(1), "the machine's pad did not get its place back from the second app");
	}
	{ // Both in a moment: the second one's pads come behind the end of the first one's.
		auto first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {1, 49});
		AppPlayer(0, 0);
		first.reset();
		App     app;
		Plugged second(4, {}, 1, Choice {1, 50});
		Check(IsOne(4), "the second app is not player 1 behind the first one");
	}
	Check(IsOne(1), "the machine's pad did not get its place back from two apps in a row");
	for (const bool pad_first: {true, false}) { // The second app is there before the window's thread hears of the first one's pads, with a pad or with its word alone.
		App app;
		{
			auto first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {1, 51});
			AppPlayer(0, 0);
			auto second = pad_first ? std::make_unique<Plugged>(4, FarPad::Facts {}, 1, Choice {1, 52}) : nullptr;
			AppPlayer(1, 52);
			first.reset();
			Check(IsOne(pad_first ? 4 : 1), "the end of the first app's pads changed something for the second one");
			if (pad_first) {
				second.reset(); // an empty battery: the app is still there
				Check(!IsOne(1) && PlayerOneIsApps(), "the second app lost the place with the first one's end");
			}
		}
		AppPlayer(0, 0);
		Check(IsOne(1) && !PlayerOneIsApps(), "the machine's pad did not get its place back from the second app");
		{ // And one that is player 2, without a pad.
			auto first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {1, 53});
			if (pad_first) {
				AppPlayer(0, 0);
				AppPlayer(2, 54);
				first.reset();
			} else {
				first.reset();
				AppPlayer(0, 0);
				AppPlayer(2, 54);
			}
			Check(IsOne(1) && !PlayerOneIsApps(), "an app's end was lost with the next one's choice");
		}
	}
}

// A pad of the app that is player 1 because that was chosen on it itself: whoever had the place gets it back when the app goes, all the same.
static void AnAppsPadThatJoins() {
	using Choice = FarPad::Choice;
	::Controller controller;
	Press(1);
	Check(PadAssign(1, 0), "pad 1 could not be put on player 1");
	{
		App     app;
		Plugged first(3, {}, 1, Choice {2, 51});
		Check(PadPlayer(3) == 1 && PadJoin(3, 0) && IsOne(3) && PadPlayer(1) == 1, "the app's pad did not change places with player 1");
		Check(PadJoin(3, 1) && IsOne(1) && PadPlayer(3) == 1, "the two did not change back");
	}
	Check(IsOne(1), "player 1 changed when the app went");
	PlayerLeave(1);
	{
		App     app;
		Plugged first(3, {}, 1, Choice {1, 52});
		Check(PadJoin(1, 0) && IsOne(1) && PadJoin(3, 0) && IsOne(3) && PadPlayer(1) == -1, "the app's pad could not take the place back");
	}
	Check(IsOne(1) && IsPinned(1), "whoever gave way to a pad that joined did not get his place back when the app went");
}

// "Watch" at the app: its pads are there and are nobody's, whatever is pressed on them.
static void WhoeverOnlyWatches() {
	using Choice             = FarPad::Choice;
	constexpr int WATCHES    = FarPad::WATCHES;
	const auto    everything = [](int id) {
        Press(id);
        for (const auto axis: {Axis::LeftX, Axis::RightY, Axis::TriggerRight}) {
            SetAxis(id, axis, axis == Axis::TriggerRight ? 0 : 128);
            SetAxis(id, axis, 255);
        }
        SetButton(id, PAD_BUTTON_CIRCLE, true); // and stays so
        SetTouchPad(id, 0, true, 0.5f, 0.5f, false);
	};
	{ // The machine's pad plays on, and nothing of the watcher's gets to the title.
		::Controller controller;
		Press(1);
		SetButton(1, PAD_BUTTON_CROSS, true);
		{
			App app;
			Plugged first(3, {}, 1, Choice {WATCHES, 61}), second(4, {}, 2, Choice {WATCHES, 61});
			for (const int id: {3, 4}) {
				everything(id);
				Check(IsOne(1) && PadPlayer(id) == -1 && PadWatches(id) && Joined(false), "a watcher's pad has a player, or took a place");
				Check(Held().buttons == PAD_BUTTON_CROSS && Held().left_stick_x == 128 && Held().touch_data.touch_num == 0 && first.pad->refused == 0, "a watcher's press or stick reached the title");
			}
			Check(!PadWatches(1), "the machine's pad watches");
		}
		Check(IsOne(1) && Held().buttons == PAD_BUTTON_CROSS, "player 1 noticed that the watcher went");
	}
	{ // Not even a place that nobody has, nor that of a pad that was never used, which a first press takes otherwise.
		::Controller controller;
		App     app;
		Plugged first(3, {}, 1, Choice {WATCHES, 62});
		everything(3);
		Check(IsOne(1) && PadPlayer(3) == -1, "a watcher took the place of a pad that was never used");
		Disconnect(1);
		everything(3);
		Check(PadPlayer(3) == -1 && GetActiveControllerId() == HOST_INPUT_CONTROLLER_ID, "a watcher took a place that nobody has");
		Connect(2);
		Check(IsOne(2), "a pad that is switched on at the machine did not get the free place beside a watcher");
	}
	{ // He joins on his pad, and is a player then as any other; the app stays, and he watches again by choosing that.
		::Controller controller;
		Press(1);
		{
			App     app;
			Plugged first(3, {}, 1, Choice {WATCHES, 63}), second(4, {}, 2, Choice {WATCHES, 63});
			SetAxis(3, Axis::LeftX, 0);
			Check(PadJoin(3, 1) && IsOne(1) && PadPlayer(3) == 1 && Joined(true) && !PadWatches(3), "a watcher could not join as player 2");
			everything(4); // his other pad still watches
			Check(PadWatches(4) && PadPlayer(4) == -1, "all pads of the app play when one of them has joined");
			PlayerLeave(1);
			everything(3);
			Check(IsOne(1) && PadPlayer(3) == -1 && Joined(false) && PadWatches(3), "a watcher who had joined and left does not watch again");
			Check(PadJoin(3, 1) && !PadWatches(3), "he could not join a second time");
			const auto watch = [&](uint32_t number) {
				first.pad->choice = second.pad->choice = {WATCHES, number};
				AppPlayer(WATCHES, number);
				PadChosen();
				Check(IsOne(1) && PadPlayer(3) == -1 && PadPlayer(4) == -1 && Joined(false) && PadWatches(3), "a player who only watches from now on kept a place");
				everything(3);
				Check(IsOne(1), "he took it back with a press");
			Check(PadWatches(4), "one of his pads does not watch");
			};
			watch(64);
			SetAxis(3, Axis::LeftX, 0);
			Check(PadJoin(3, 0) && IsOne(3) && PadPlayer(1) == -1 && Held().left_stick_x == 0, "a watcher could not join as player 1, or not with what he holds");
			Disconnect(3); // a battery is empty: his place waits for this one, and is not his other pad's, which watches
			Disconnect(4);
			Connect(4);
			everything(4);
			Check(PadPlayer(4) == -1 && PadWatches(4) && PlayerOneIsApps(), "a pad that watches took the place of the one that had joined");
			Connect(3);
			Check(IsOne(3) && !PadWatches(3), "the pad that had joined did not get its place back");
			Disconnect(4); // (they came in this order)
			Connect(4);
			watch(71);
			first.pad->choice = second.pad->choice = {1, 72};
			PadChosen();
			Check(IsOne(3) && !PadWatches(3) && !PadWatches(4), "a watcher who chose Play is not player 1");
		}
		Check(IsOne(1), "the machine's pad did not get its place back when the app went");
	}
	{ // Both of the app's pads play, one of them beside player 1's: from now on neither does.
		::Controller controller;
		Press(1);
		App     app;
		Plugged first(3, {}, 1, Choice {1, 66}), second(4, {}, 2, Choice {1, 66});
		Check(PadJoin(4, 2) && IsOne(3) && Joined(false, true), "two pads of the app do not play");
		first.pad->choice = second.pad->choice = {WATCHES, 67};
		PadChosen();
		Check(IsOne(1) && PadPlayer(3) == -1 && PadPlayer(4) == -1 && Joined(false), "one of the watcher's pads still plays");
	}
	{ // A lost connection: he goes on watching, or playing if he had joined.
		::Controller controller;
		Press(1);
		{
			App     app;
			Plugged first(3, {}, 1, Choice {WATCHES, 68});
		}
		{
			App     app;
			Plugged first(3, {}, 1, Choice {WATCHES, 68});
			everything(3);
			Check(IsOne(1) && PadPlayer(3) == -1, "a watcher who is back plays");
			Check(PadJoin(3, 0) && IsOne(3), "a watcher who is back could not join");
		}
		Check(IsOne(1), "the machine's pad did not get its place back from a watcher who had joined");
		{
			App     app;
			Plugged first(3, {}, 1, Choice {WATCHES, 68}), second(4, {}, 2, Choice {WATCHES, 68});
			Check(IsOne(3) && PadPlayer(4) == -1, "a watcher who had joined does not play when he is back");
		}
		{
			App     app;
			Plugged first(3, {}, 1, Choice {WATCHES, 69});
			Check(IsOne(1) && PadPlayer(3) == -1, "who chose to watch has the place that he had before");
		}
	}
	for (const bool off: {false, true}) { // His second pad was player 2. It is not again when he is back and only watches, nor when it is switched on after he has chosen that.
		::Controller controller;
		Press(1);
		{
			App     app;
			Plugged first(3, {}, 1, Choice {1, 73}), second(4, {}, 2, Choice {1, 73});
			Check(PadJoin(4, 1) && IsOne(3) && Joined(true), "the app's second pad is not player 2");
		}
		{
			App     app;
			Plugged first(3, {}, 1, Choice {off ? 1 : WATCHES, off ? 73u : 74u});
			if (off) {
				Check(IsOne(3) && Joined(true), "player 2's place does not wait for his pad");
				first.pad->choice = {WATCHES, 74};
				PadChosen();
			}
			Check(IsOne(1) && Joined(false), "the place of a pad that is away stays taken, though its player only watches");
			Plugged second(4, {}, 2, Choice {WATCHES, 74});
			everything(4);
			Check(IsOne(1) && PadPlayer(4) == -1 && PadWatches(4) && Joined(false), "a watcher's second pad is player 2 again");
		}
	}
	{ // Player 2's place has somebody else by now: he keeps it.
		::Controller controller;
		Press(1);
		{
			App     app;
			Plugged first(3, {}, 1, Choice {1, 75}), second(4, {}, 2, Choice {1, 75});
			Check(PadJoin(4, 1), "the app's second pad is not player 2");
		}
		Connect(2);
		Check(PadJoin(2, 1), "a pad of the machine could not become player 2");
		App     app;
		Plugged first(3, {}, 1, Choice {WATCHES, 76}), second(4, {}, 2, Choice {WATCHES, 76});
		Check(IsOne(1) && PadPlayer(2) == 1 && Joined(true) && PadPlayer(4) == -1, "who watches took player 2 from somebody at the machine");
		Disconnect(2);
	}
	for (const bool back: {false, true}) { // He was player 2, and watches from now on with all his pads switched off, beside the app or while its connection was lost: he is that no more, at once.
		::Controller controller;
		Press(1);
		auto app    = std::make_unique<App>();
		auto first  = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {2, 77});
		auto second = std::make_unique<Plugged>(4, FarPad::Facts {}, 2, Choice {2, 77});
		Check(PadPlayer(3) == 1 && PadJoin(4, 2) && Joined(true, true), "the app's pads are not players 2 and 3");
		first.reset();
		second.reset();
		if (back) {
			app = nullptr;
			app = std::make_unique<App>();
			AppPlayer(2, 77);
		}
		Check(Joined(true, true), "the places do not wait for the pads");
		AppPlayer(WATCHES, 78);
		PadChosen();
		Check(IsOne(1) && Joined(false, false), "who watches keeps the places of his pads that are off");
		first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {WATCHES, 78});
		everything(3);
		Check(PadPlayer(3) == -1 && PadWatches(3) && Joined(false), "the pad of a watcher is a player when it is back");
		// He joins, his connection is lost, and he is back without a pad: the same choice takes nothing from him.
		Check(PadJoin(3, 1), "a watcher could not join");
		app = nullptr;
		app = std::make_unique<App>();
		first.reset();
		AppPlayer(WATCHES, 78);
		PadChosen();
		Check(Joined(true), "a lost connection took his place from who had joined");
		first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {WATCHES, 78});
		Check(PadPlayer(3) == 1, "he does not have it back");
	}
	for (const bool same: {true, false}) { // Player 2 chooses Play with his pad off: he is not both. When it is another app that comes, the place still waits.
		::Controller controller;
		Press(1);
		auto app = std::make_unique<App>();
		AppPlayer(2, 81);
		{
			Plugged first(3, {}, 1, Choice {2, 81});
			Check(PadPlayer(3) == 1, "the app is not player 2");
		}
		if (!same) {
			app = nullptr;
			app = std::make_unique<App>();
		}
		AppPlayer(1, 82);
		PadChosen();
		Check(IsOne(1) && Joined(!same), same ? "who chose Play with his pad off is player 2 as well" : "another app took player 2's place from whoever is away");
		Plugged first(3, {}, 1, Choice {1, 82});
		Check(IsOne(3) && Joined(!same), "who chose Play with his pad off is not player 1 alone with it");
	}
	{ // Player 1 with his pad off: whoever gave way has the place.
		::Controller controller;
		Press(1);
		App app;
		{
			Plugged first(3, {}, 1, Choice {1, 79});
			Check(IsOne(3), "the app is not player 1");
		}
		AppPlayer(WATCHES, 80);
		Check(IsOne(1) && !PlayerOneIsApps(), "the machine's pad did not get its place back from a watcher whose pad is off");
	}
	{ // His controllers in the headset, on a screen there: the same.
		::Controller controller;
		Press(1);
		const uint64_t revision = PadRouterRevision();
		App            app;
		Plugged        hands(5, {.headset = true}, -1, Choice {WATCHES, 70});
		const uint64_t came = PadRouterRevision();
		everything(5);
		Check(IsOne(1) && PadPlayer(5) == -1 && came != revision && PadRouterRevision() == came && !HeadsetPadsUsedLast(), "the watcher's hands took a turn, or changed the names of the buttons");
		Press(1);
		Check(IsOne(1), "player 1 is out of turn");
	}
}

// What the app is told of itself: the player that it is now, whatever has made it so.
static void WhichPlayerTheAppIs() {
	using Choice          = FarPad::Choice;
	constexpr int WATCHES = FarPad::WATCHES;
	::Controller  controller;
	Press(1);
	{ // Before its first pad it is what was chosen; then what that pad is.
		App app;
		Check(AppPlays(1, 90) == 1 && AppPlays(2, 90) == 2 && AppPlays(WATCHES, 90) == 0, "an app without a pad is not what was chosen");
		auto first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {1, 90});
		Check(AppPlays(1, 90) == 1, "the app is not player 1");
		first.reset();
		Check(AppPlays(1, 90) == 1, "the app is not player 1 while its pad is off");
		first = std::make_unique<Plugged>(3, FarPad::Facts {}, 1, Choice {1, 90});
		Check(PadJoin(1, 0) && AppPlays(1, 90) == 0, "the app is still player 1 when somebody at the machine has taken the place");
		Check(PadJoin(3, 1) && AppPlays(1, 90) == 2, "the app is not player 2 when its pad has joined as that");
		first.reset();
		Check(AppPlays(1, 90) == 2, "the app is not player 2 while its pad is off");
		PlayerLeave(1);
		Check(AppPlays(1, 90) == 0, "the app is still player 2 when that one was made to leave");
	}
	{ // One that watches: a pad joins, changes places, is made to leave.
		App     app;
		Plugged first(3, {}, 1, Choice {WATCHES, 91}), second(4, {}, 2, Choice {WATCHES, 91});
		Check(AppPlays(WATCHES, 91) == 0, "a watcher is a player");
		Check(PadJoin(4, 1) && AppPlays(WATCHES, 91) == 2, "a watcher whose second pad has joined is not player 2");
		Check(PadJoin(4, 0) && AppPlays(WATCHES, 91) == 1, "a watcher whose pad has taken player 1's place is not that");
		Check(PadAssign(1, 0) && AppPlays(WATCHES, 91) == 2, "he has not changed places with player 1");
		Check(PadJoin(3, 2) && PadJoin(4, 1) && AppPlays(WATCHES, 91) == 2, "with two players he is not the first of them");
		PlayerLeave(1);
		Check(AppPlays(WATCHES, 91) == 3, "with the first one gone he is not the other");
		PlayerLeave(2);
		Check(AppPlays(WATCHES, 91) == 0, "he is still a player");
	}
	{ // Its connection is lost and there again, and its pads are not yet: it gets back what it had, and that is what it is.
		{
			App     app;
			Plugged first(3, {}, 1, Choice {1, 92});
			Check(IsOne(3), "the app is not player 1");
		}
		App app;
		Check(IsOne(1) && AppPlays(1, 92) == 1, "an app that is back is not what it will be with its first pad");
		Plugged first(3, {}, 1, Choice {1, 92});
		Check(IsOne(3) && AppPlays(1, 92) == 1, "an app that is back is not what it was");
	}
}

// The app is in a headset. A title in VR: its controllers have no choice, and are player 1's by turns. Another one: the choice counts for them, too.
static void AHeadsetAndTheChoice() {
	using Choice = FarPad::Choice;
	Config::ConfigOptions options;
	options.vr_enabled      = true;
	options.keyboard_player = 2;
	Config::Load(options);
	{ // In VR, with a pad beside the controllers.
		::Controller controller;
		Press(1);
		{
			App app;
			Plugged headset(5, {.headset = true});
			Press(5);
			Plugged pad(3, {}, 1, Choice {1, 31});
			Check(IsOne(5) && PadPlayer(3) == -1, "a pad of the app took player 1 from the headset's controllers without being used");
			Press(3);
			Check(IsOne(3), "a pad of the app does not take turns with the headset's controllers");
			Press(5);
			Check(IsOne(5) && PadPlayer(1) == -1, "the headset's controllers do not take turns with a pad of the app");
			Press(1);
			Check(IsOne(5), "the machine's pad takes turns as a third one");
		}
		Check(IsOne(1), "the machine's pad did not get its place back when headset and pad had gone");
		{
			App app;
			Plugged pad(3, {}, 1, Choice {1, 32}); // the other order
			Plugged headset(5, {.headset = true});
			Check(IsOne(3), "the app's pad is not player 1 in VR");
			Press(5);
			Check(IsOne(5), "the headset's controllers do not take turns with a pad of the app that came first");
		}
		Check(IsOne(1), "the machine's pad did not get its place back in the other order");
	}
	{ // On a screen in the headset.
		::Controller controller;
		Press(1);
		{
			App app;
			Plugged headset(5, {.headset = true}, -1, Choice {1, 33});
			Check(IsOne(5) && PadPlayer(1) == -1, "the headset's controllers are not player 1 as soon as they come");
			Press(1);
			Check(IsOne(5), "the machine's pad is not silent");
			Plugged pad(3, {}, 1, Choice {1, 33});
			Check(IsOne(5) && PadPlayer(3) == -1, "a second pad of the app took the place");
			Press(3);
			Check(IsOne(3), "the app's pad does not take turns with the controllers of the same player");
			Press(5);
			Check(IsOne(5), "the controllers do not take turns with the app's pad");
			Check(PadJoin(1, 0), "the machine's pad could not come back");
			Press(5);
			Press(3);
			Check(IsOne(1), "the headset's controllers took player 1 from somebody who had asked for it");
		}
		Check(IsOne(1), "player 1 changed when the headset went");
	}
	Config::Load(Config::ConfigOptions {});
	{
		::Controller controller;
		Press(1);
		App app;
		Plugged headset(5, {.headset = true}, -1, Choice {2, 34});
		Press(5);
		Check(PadPlayer(5) == 1 && IsOne(1), "the headset's controllers are not player 2 as chosen");
	}
	Check(HeadsetPadId() == -1, "a headset is left");
}

// Who wears the headset is player 1, with its controllers or with the pad that was used before them.
static void HeadsetTakesTurns() {
	Config::ConfigOptions options;
	options.vr_enabled      = true;
	options.keyboard_player = 2; // (else player 1 is connected without a pad)
	Config::Load(options);
	{
		::Controller controller; // pad 1 on player 1
		g_headset_used = g_own_pad_used = 0;
		Vr::headset_state               = Vr::HeadsetState::Worn;
		Press(1);
		Plugged    headset(5, {.headset = true});
		const auto turn = [](bool hers) { return PadPlayer(5) == (hers ? 0 : -1) && PadPlayer(1) == (hers ? -1 : 0); };
		PadEntry   list[8];
		Check(HeadsetPadId() == 5 && PadProfiles::PadKind(5) == "headset" && turn(false) && PadList(list, 8) == 2 && list[1].way == PadEntry::Way::Headset, "a headset's controllers are not a pad of their own");
		// Which one was used last, for the names of the buttons in Kyty's menu.
		auto last = [revision = PadRouterRevision()](bool hers, bool changed) mutable {
			const bool ok = HeadsetPadsUsedLast() == hers && (PadRouterRevision() != revision) == changed;
			revision      = PadRouterRevision();
			return ok;
		};
		Check(last(false, false), "controllers that lie still count as used");
		SetAxis(5, Axis::TriggerRight, 255); // it lies on its trigger
		SetAxis(5, Axis::LeftX, 255);
		SetAxis(5, Axis::LeftX, 254);
		Check(turn(false) && last(false, false), "a controller that lies on its trigger counts as used");
		SetButton(5, PAD_BUTTON_CROSS, true);
		Check(turn(true) && Buttons(1) == (PAD_BUTTON_CROSS | PAD_BUTTON_R2), "a press of the headset's controllers did not reach the title, or what they lie on"); // (that is how they are)
		SetButton(5, PAD_BUTTON_CROSS, false);
		PadUsed(5);
		Check(last(true, true), "a press of the headset's controllers does not count");
		SetAxis(1, Axis::LeftX, 130);
		SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftX, 255);
		SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_CROSS, true);
		SetButton(HOST_INPUT_CONTROLLER_ID, PAD_BUTTON_CROSS, false);
		SetAxis(HOST_INPUT_CONTROLLER_ID, Axis::LeftX, 128);
		Check(turn(true) && last(true, false), "a pad at rest or the keyboard counts as a pad that was used");
		// What the title set goes with player 1, and what it sets shakes the pad in the hands alone.
		SetRumble(255, 51);
		Check(pad_rumble[5].large == 0xffff && pad_rumble[5].small == 0x3333 && pad_rumble[1].large == 0, "the vibration did not go to the headset's controllers alone");
		SetAxis(1, Axis::LeftX, 255);
		Check(turn(false) && last(false, true) && pad_rumble[5].large == 0 && pad_rumble[1].large == 0xffff, "a stick of the machine's own pad does not count, or the vibration stayed");
		SetAxis(1, Axis::LeftX, 128);
		// In Kyty's menu, where no press gets here.
		PadUsed(5);
		Check(turn(true) && last(true, true), "a press in the menu does not count");
		PadUsed(1);
		Check(turn(false), "a press of the own pad in the menu does not count");
		// Another player's pad and one that waits stay what they are.
		Connect(2);
		Connect(3);
		Check(PadJoin(2, 2), "pad 2 did not join");
		Press(5);
		Press(2);
		Press(3);
		Check(turn(true) && PadPlayer(2) == 2 && PadPlayer(3) == -1, "a third pad took a turn");
		// Put there from the menu a pad stays.
		Check(PadAssign(1, 0), "pad 1 could not be put on player 1");
		Press(5);
		Check(turn(false), "the headset's controllers took player 1 from a pad set in the menu");
		Disconnect(1);
		Press(5);
		Check(PadPlayer(5) == 0, "the headset's controllers did not take the place of a pad that is gone");
	}
	{ // A title that opens the Sense controllers: they are those, and nobody's ordinary pad.
		::Controller controller;
		Press(1);
		Plugged headset(5, {.headset = true});
		Press(5);
		Check(PadPlayer(5) == 0 && PadPlayer(1) == -1, "the headset's controllers did not take a turn");
		const int user = Config::GetUserId();
		Vr::headset_hands[0].connected = Vr::headset_hands[1].connected = true;
		Check(PadOpen(user, 3, 0, nullptr) == PAD_HANDLE_VR_LEFT && PadOpen(user, 4, 0, nullptr) == PAD_HANDLE_VR_LEFT + 1, "the Sense controllers' ports did not open");
		Check(GetActiveControllerId() == 1, "the pad that lay beside them did not get its place back");
		g_title_pressed = 0;
		SetButton(5, PAD_BUTTON_CROSS, true);
		Check(g_title_pressed.exchange(0) != 0, "a Sense controller's press is none of the title's");
		SetAxis(5, Axis::TriggerLeft, 255);
		Check(g_title_pressed != 0, "a Sense controller's trigger is no button");
		SetAxis(5, Axis::TriggerLeft, 0);
		SetAxis(5, Axis::LeftX, 128);
		SetAxis(5, Axis::LeftX, 255);
		Check(GetActiveControllerId() == 1 && Buttons(1) == 0 && PadPlayer(5) == 0 && !PadAssign(5, 1), "a Sense controller's press is player 1's pad's as well");
		// Vibration and sound for them.
		Vr::headset_vibrates = true;
		g_own_pad_used       = 0;
		Check(SenseInUse(), "worn: the headset's controllers");
		Vr::headset_state = Vr::HeadsetState::NotWorn;
		Check(!SenseInUse(), "not worn: the machine's pad");
		Vr::headset_state = Vr::HeadsetState::Worn;
		g_own_pad_used    = g_headset_used + 1;
		Check(!SenseInUse(), "the machine's pad was used after them");
		// The player's switch: the title has no headset, and they are a pad again.
		Vr::headset_state = Vr::HeadsetState::Absent;
		PadPartsChanged();
		Press(5);
		Check(GetActiveControllerId() == 5 && PadPlayer(1) == -1, "without a headset its controllers are nothing");
		Vr::headset_state = Vr::HeadsetState::Worn;
		PadPartsChanged();
		Check(GetActiveControllerId() == 1, "with the headset plugged in again its controllers are still an ordinary pad");
		Check(PadClose(PAD_HANDLE_VR_LEFT) == OK && PadClose(PAD_HANDLE_VR_LEFT + 1) == OK && !SenseInUse(), "the ports did not close");
		Vr::headset_hands[0] = Vr::headset_hands[1] = {};
		Vr::headset_vibrates = false;
	}
	{ // The headset goes in the middle of it: the pad that lay beside its controllers goes on.
		::Controller controller;
		Press(1);
		{
			Plugged headset(5, {.headset = true});
			Press(5);
			Check(GetActiveControllerId() == 5, "the headset's controllers did not take a turn");
		}
		Check(GetActiveControllerId() == 1 && PadPlayer(1) == 0, "player 1 has no pad after the headset went");
	}
	Check(HeadsetPadId() == -1 && !HeadsetPadsUsedLast(), "a headset that is gone still names the buttons");
	Vr::headset_state = Vr::HeadsetState::Absent;
	Config::Load(Config::ConfigOptions {});
}

int main() {
	const std::string record = "/tmp/pad_players_tests_record." + std::to_string(getpid());
	unsetenv("KYTY_PAD_PLAYERS");
	setenv("HOME", "/nonexistent", 1); // no Steam of the build host's
	setenv("KYTY_PAD_RECORD", record.c_str(), 1);
	setenv("KYTY_PAD_TRACKPADS", "single", 1);
	Config::Initialize();
	TestSparePadIsNoPlayer();
	TestSincePress();
	TestJoinAndLeave();
	TestMenuButtonNames();
	TestTakingPlayerOne();
	TestFirstPadUsedIsPlayerOne();
	TestSteamOrder();
	TestLightBarStaysThePlayers();
	TestDimmedLightStaysThePlayers();
	TestLightBarReset();
	TestLightBarResetKeepsFixedColor();
	TestPlaceOfAPadThatIsOff();
	TestKeyboardGivesPlacesBack();
	TestPadListAndPin();
	TestMenuMoves();
	TestKeyboardPlayer();
	TestSingleTrackpad();
	TestTriggerEffectRecorded(record.c_str());
	TestLightBarRecorded(record.c_str());
	SenseControllersUnderTheMenu();
	FarPadIsAPad();
	PlayersKeepTheirFarPads();
	WhatIsHeldGoesWithThePlace();
	PlayAtTheApp();
	PlayAsTwoAtTheApp();
	TheAppsPadsAndALostConnection();
	BetweenTheAppsPads();
	WhileTheAppsPadIsAway();
	AnAppsPadThatJoins();
	WhoeverOnlyWatches();
	WhichPlayerTheAppIs();
	HeadsetTakesTurns();
	AHeadsetAndTheChoice();
	Config::Shutdown();
	std::remove(record.c_str());
	return 0;
}
#else
int main() {
	setenv("KYTY_PAD_PLAYERS", "all", 1); // the routing of many pads; joining: pad_players_tests
	Config::Initialize();
	TestPlayerUserIds();
	TestPadPortOwnership();
	TestSpecialPortWithoutDevice();
	TestSettingCycles();
	TestGlobalControllerLevels();
	// Each following test initializes another controller and requires strong defaults.
	TestVibrationLifetime();
	TestMaskedTriggersAndValidation();
	TestIndependentOutputsAndPadSwitch();
	TestMonoLedPadGetsNoLightBar();
	TestResetLightBar();
	TestTriggerTravel();
	TestTriggerEffectState();
	TestUnreadPressSurvivesStickBurst();
	TestTouchWithoutClick();
	TestSplitTrackpads();
	TestTrackpadClickFeedback();
	TestPerGameStrengths();
	TestShapingLines();
	TestStickDeadZone();
	TestLightBrightness();
	TestGripsBusyStopsRumble();
	TestPadPortsFollowTheActivePad();
	TestMultiplayerRouting();
	TestChosenPlaceAmongAll();
	TestDedicatedKeyboardOutputs();
	TestVrControllerInformation();
	TestSenseControllersComeWithTheHeadset();
	TestSenseControllersCombined();
	TestSenseTriggerStates();
	TestSenseFingers();
	TestHeadsetProfiles();
	TestViewIsOptions();
	TestOptionsHeldAsksForReset();
	TestOptionsReadByTwoThreads();
	TestOptionsHoldEndsWithTheReadings();
	TestOptionsHeldTwiceIsOneHold();
	TestOptionsHoldEndsWithTheController();
	Config::Shutdown();
	return 0;
}
#endif // KYTY_PAD_PLAYERS_TESTS
