// A headset's two controllers as one pad (graphics/presentation/headsetGamepad.h): which button is which, in Kyty's menu too, and plugged into SDL as Kyty has it.
#include "graphics/presentation/headsetGamepad.h"
#include "graphics/presentation/headsetShared.h"
#include "libs/controller.h"

#include <SDL3/SDL.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace Libs::Vr;

namespace {
HeadsetShared shared;
bool          held      = false; // a menu has the pads
bool          allowed   = true;
float         shaken[2] = {};
HandTouch     felt[2];
int           sounds = 0;
bool          may_leave = true;
int           refused   = 0;
Libs::Controller::FarPad::Choice chosen; // at the app
} // namespace

namespace Libs::Vr {
HeadsetShared& Shared() {
	return shared;
}
uint64_t HeadsetNowMs() {
	return SDL_GetTicks() + 1000;
}
VrControllerInput ReadController(int hand) {
	std::lock_guard lock(shared.input_mutex);
	auto            in = shared.input[hand];
	in.at_ms           = HeadsetNowMs();
	return in;
}
bool HeadsetHasMenu() {
	return allowed;
}
void VibrateHand(int hand, float strength) {
	shaken[hand] = strength;
}
void VibrateSound(const HandTouch& left, const HandTouch& right) {
	felt[0] = left;
	felt[1] = right;
	sounds++;
}
bool HeadsetMayLeave() {
	return may_leave;
}
Libs::Controller::FarPad::Choice HeadsetChosen() {
	return chosen;
}
std::string presses; // that reached the title, as what
void        TitleGotPresses(const char* as, uint32_t buttons) {
	if (buttons != 0) {
		presses = as;
	}
}
void HeadsetNoPlace() {
	refused++;
}
} // namespace Libs::Vr
namespace Libs::Controller {
bool HeadsetPadsHeld() {
	return held;
}
bool sense = false; // the title has them as Sense controllers
bool PadVrPortsOpen() {
	return sense;
}
} // namespace Libs::Controller

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("HeadsetGamepadTests.cpp:%d: failed: %s\n", __LINE__, #x);                                     \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

constexpr uint32_t Bit(SDL_GamepadButton b) {
	return HandsAsPad::Bit(b);
}

void WhichIsWhich() {
	HandsAsPad pad;
	uint64_t   now  = 1000;
	const auto step = [&](VrControllerInput left, VrControllerInput right) {
		VrControllerInput hands[2] {left, right};
		hands[0].at_ms = hands[1].at_ms = now += 10;
		return pad.Step(now, hands, false, true);
	};
	VrControllerInput left, right;
	CHECK(step(left, right).held == 0);
	left.connected = right.connected = true;
	left.buttons   = VR_BUTTON_UP | VR_BUTTON_BUMPER;
	right.buttons  = VR_BUTTON_A;
	right.trigger  = 1.0f;
	left.trigger   = 0.05f; // a finger resting on it
	left.stick_x   = -1.0f;
	left.stick_y   = 1.0f;
	right.stick_y  = -0.5f;
	const auto got = step(left, right);
	CHECK(got.held == (Bit(SDL_GAMEPAD_BUTTON_DPAD_UP) | Bit(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) | Bit(SDL_GAMEPAD_BUTTON_SOUTH)));
	CHECK(got.triggers[1] == 32767 && got.triggers[0] == 1638 && got.sticks[0] == -32767 && got.sticks[1] == -32767 && got.sticks[2] == 0 && got.sticks[3] == 16384);
	left = right = {};
	left.connected = right.connected = true;
	const std::pair<uint32_t, SDL_GamepadButton> buttons[] = {{VR_BUTTON_A, SDL_GAMEPAD_BUTTON_SOUTH}, {VR_BUTTON_B, SDL_GAMEPAD_BUTTON_EAST}, {VR_BUTTON_X, SDL_GAMEPAD_BUTTON_WEST},
	                                                          {VR_BUTTON_Y, SDL_GAMEPAD_BUTTON_NORTH}, {VR_BUTTON_UP, SDL_GAMEPAD_BUTTON_DPAD_UP}, {VR_BUTTON_DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
	                                                          {VR_BUTTON_LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {VR_BUTTON_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
	                                                          {VR_BUTTON_BUMPER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}};
	for (const auto& [button, as]: buttons) {
		const auto before = step(left, right).presses[static_cast<size_t>(as)];
		right.buttons     = button;
		CHECK(step(left, right).held == Bit(as) && step(left, right).presses[static_cast<size_t>(as)] == before + 1); // once
		right.buttons = 0;
	}
	left.stick_click = true;
	CHECK(step(left, right).held == Bit(SDL_GAMEPAD_BUTTON_LEFT_STICK));
	left.stick_click  = false;
	right.stick_click = true;
	CHECK(step(left, right).held == Bit(SDL_GAMEPAD_BUTTON_RIGHT_STICK));
	right.stick_click = false;
	// Menu and View alone: Options and Share, a little later.
	for (const auto& [button, as]: {std::pair {VR_BUTTON_MENU, SDL_GAMEPAD_BUTTON_START}, std::pair {VR_BUTTON_VIEW, SDL_GAMEPAD_BUTTON_BACK}}) {
		left.has      = VR_BUTTON_VIEW;
		right.buttons = button;
		CHECK(step(left, right).held == 0);
		now += MenuPresses::WAIT_MS;
		CHECK(step(left, right).held == Bit(as));
		right.buttons = 0;
		CHECK(step(left, right).held == 0);
	}
	// Together, one a moment after the other: PS, and neither of them, until both were let go.
	left.buttons = VR_BUTTON_VIEW;
	CHECK(step(left, right).held == 0);
	right.buttons = VR_BUTTON_MENU;
	CHECK(step(left, right).held == Bit(SDL_GAMEPAD_BUTTON_GUIDE));
	now += 500;
	CHECK(step(left, right).held == Bit(SDL_GAMEPAD_BUTTON_GUIDE));
	right.buttons = 0;
	CHECK(step(left, right).held == 0);
	now += 500;
	CHECK(step(left, right).held == 0);
	left.buttons = 0;
	CHECK(step(left, right).held == 0);
	// Controllers with View: the left stick pressed with Menu is only that (a player who runs and wants Options). Without View it stands for it.
	left.stick_click = true;
	left.buttons     = VR_BUTTON_MENU;
	now += 500;
	(void)step(left, right);
	now += 500;
	CHECK(step(left, right).held == (Bit(SDL_GAMEPAD_BUTTON_START) | Bit(SDL_GAMEPAD_BUTTON_LEFT_STICK)));
	left.buttons = 0;
	left.has     = VR_BUTTON_MENU | VR_BUTTON_STICK;
	CHECK(step(left, right).held == Bit(SDL_GAMEPAD_BUTTON_LEFT_STICK));
	left.buttons = VR_BUTTON_MENU;
	CHECK((step(left, right).held & (Bit(SDL_GAMEPAD_BUTTON_GUIDE) | Bit(SDL_GAMEPAD_BUTTON_START))) == Bit(SDL_GAMEPAD_BUTTON_GUIDE));
	// Where the two open nothing they are only themselves, at once.
	HandsAsPad        other;
	VrControllerInput hands[2] {left, right};
	CHECK((other.Step(now, hands, false, false).held & Bit(SDL_GAMEPAD_BUTTON_START)) != 0);
	CHECK(step({}, {}).held == 0); // the headset goes: nothing stays pressed
}

// In Kyty's menu.
void InTheMenu() {
	HandsAsPad        pad;
	uint64_t          now = 1000;
	VrControllerInput left, right;
	left.connected = right.connected = true;
	uint32_t   was  = 0;
	const auto step = [&](bool menu) {
		VrControllerInput hands[2] {left, right};
		hands[0].at_ms = hands[1].at_ms = now += 10;
		const auto  state = pad.Step(now, hands, menu, true);
		std::string log;
		const auto  names = [&](uint32_t of, const char* sign) {
            for (const auto& [b, name]: {std::pair {SDL_GAMEPAD_BUTTON_SOUTH, "A"}, std::pair {SDL_GAMEPAD_BUTTON_DPAD_UP, "up"}, std::pair {SDL_GAMEPAD_BUTTON_DPAD_DOWN, "down"},
			                             std::pair {SDL_GAMEPAD_BUTTON_DPAD_LEFT, "left"}, std::pair {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, "right"}}) {
                log += (of & Bit(b)) != 0 ? std::string(sign) + name + " " : "";
            }
		};
		names(was & ~state.held, "-");
		names(state.held & ~was, "+");
		was = state.held;
		CHECK(!menu || (state.sticks[0] == 0 && state.sticks[1] == 0));
		return log;
	};
	left.stick_y = 1.0f;
	CHECK(step(false).empty()); // (the title's stick)
	CHECK(step(true).empty());  // pushed before it opened: no step in it
	left.stick_y = 0.0f;
	CHECK(step(true).empty());
	left.stick_y = 1.0f;
	CHECK(step(true) == "+up ");
	left.stick_y = 0.0f;
	CHECK(step(true) == "-up ");
	// It does not flutter; from one way to the other the first is let go.
	left.stick_x = 0.5f;
	CHECK(step(true).empty());
	left.stick_x = 0.7f;
	CHECK(step(true) == "+right ");
	left.stick_x = 0.5f;
	CHECK(step(true).empty());
	left.stick_x = -0.9f;
	CHECK(step(true) == "-right +left ");
	left.stick_x = 0.0f;
	left.stick_y = -0.8f;
	CHECK(step(true) == "-left +down ");
	CHECK(step(false) == "-down "); // the menu is left with the stick pushed: the title has it as a stick
	left.stick_y = 0.0f;
	(void)step(true);
	left           = {}; // one controller alone: its stick steps
	right.stick_y  = 1.0f;
	CHECK(step(true) == "+up ");
	right = {};
	CHECK(step(true) == "-up ");
}

std::vector<SDL_Event> Events(int ms) {
	std::vector<SDL_Event> out;
	for (const auto end = SDL_GetTicks() + static_cast<Uint64>(ms); SDL_GetTicks() < end; std::this_thread::sleep_for(std::chrono::milliseconds(1))) {
		for (SDL_Event e; SDL_PollEvent(&e);) {
			out.push_back(e);
		}
	}
	return out;
}

void Plugged() {
	namespace FarPads = Libs::Controller::FarPads;
	StepHeadsetGamepad();
	CHECK(FarPads::g_pads.empty()); // no headset
	shared.running            = true;
	StepHeadsetGamepad();
	CHECK(FarPads::g_pads.empty()); // one without controllers
	shared.input[1].connected = true;
	StepHeadsetGamepad();
	StepHeadsetGamepad();
	CHECK(FarPads::g_pads.size() == 1);
	const int  id  = FarPads::g_pads.begin()->first;
	const auto far = FarPads::Find(id);
	CHECK(far->Now().headset && !far->Now().steam_buttons && !far->Now().speaker);
	CHECK(far->Chosen().player == 0 && far->Seat() == 0);
	chosen = {.player = 2, .number = 1};
	far->NoPlace();
	CHECK(far->Chosen().player == 2 && far->Seat() != 0 && refused == 1);
	chosen = {};
	CHECK(far->MayLeave() && !(may_leave = false) && !far->MayLeave() && (may_leave = true)); // (as its source says)
	auto* pad = SDL_OpenGamepad(static_cast<SDL_JoystickID>(id));
	CHECK(pad != nullptr && std::string(SDL_GetGamepadName(pad)) == "VR controllers" && SDL_GetNumGamepadTouchpads(pad) == 0);
	(void)Events(5);
	const auto put = [](uint32_t left, uint32_t right) {
		std::lock_guard lock(shared.input_mutex);
		shared.input[0].buttons = left;
		shared.input[1].buttons = right;
	};
	// What is pressed reaches the title as a pad: not while a menu has it, nor in a title that has them as Sense controllers.
	put(0, VR_BUTTON_A);
	(void)far->Look();
	CHECK(presses == "a pad");
	for (bool* const not_the_titles: {&held, &Libs::Controller::sense}) {
		*not_the_titles = true;
		presses.clear();
		(void)far->Look();
		CHECK(presses.empty());
		*not_the_titles = false;
	}
	(void)far->Look();
	CHECK(presses == "a pad");
	put(0, 0);
	(void)Events(30);
	// Menu and View together, as the window's thread sees it: PS once, and never one of the two.
	shared.input[0].connected = true;
	shared.input[0].has       = VR_BUTTON_VIEW;
	put(VR_BUTTON_VIEW, 0);
	auto events = Events(30);
	put(VR_BUTTON_VIEW, VR_BUTTON_MENU);
	for (const auto& more: {Events(120), (put(0, 0), Events(120))}) {
		events.insert(events.end(), more.begin(), more.end());
	}
	int guide = 0;
	for (const auto& e: events) {
		if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
			CHECK(e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE);
			guide++;
		}
	}
	CHECK(guide == 1 && far->Now().steam_buttons);
	// What shakes.
	CHECK(SDL_RumbleGamepad(pad, 65535, 13107, 100) && shaken[0] == 1.0f && shaken[1] == 0.2f);
	std::vector<float> tone(512), silence(512);
	for (size_t i = 0; i < 256; i++) {
		tone[i * 2] = std::sin(6.2831853f * 200.0f * static_cast<float>(i) / 48000.0f);
	}
	using Port = Libs::Controller::FarPad::Port;
	const int one = 1, two = 2; // two ports of a title, one of them silent
	for (int i = 0; i < 4; i++) {
		CHECK(far->Play(Port::Vibration, &one, tone, 48000) && far->Play(Port::Vibration, &two, silence, 48000));
		CHECK(felt[0].strength > 0.4f && felt[1].strength == 0.0f);
	}
	CHECK(!far->Play(Port::Speaker, &one, tone, 48000));
	// It says nothing any more: the pad stays, at rest. (Its app's session decides when it is gone.)
	{
		std::lock_guard lock(shared.input_mutex);
		shared.input[0].connected = shared.input[1].connected = false;
	}
	StepHeadsetGamepad();
	CHECK(FarPads::g_pads.empty() && !SDL_GamepadConnected(pad)); // the controllers are switched off
	shared.input[0].connected = true;
	StepHeadsetGamepad();
	CHECK(FarPads::g_pads.size() == 1 && FarPads::g_pads.begin()->first != id);
	shared.running = false;
	StepHeadsetGamepad();
	CHECK(FarPads::g_pads.empty());
	SDL_CloseGamepad(pad);
}

} // namespace

int main() {
	WhichIsWhich();
	InTheMenu();
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	CHECK(SDL_Init(SDL_INIT_GAMEPAD));
	Plugged();
	SDL_Quit();
	std::printf("HeadsetGamepadTests: ok\n");
	return 0;
}
