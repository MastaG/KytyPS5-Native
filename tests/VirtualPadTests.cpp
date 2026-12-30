// Pads that are not plugged into this machine, as SDL's (libs/virtualPad.h): on SDL itself, with no device.
#include "libs/virtualPad.h"

#include <SDL3/SDL.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using namespace Libs::Controller;

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("VirtualPadTests.cpp:%d: failed: %s (%s)\n", __LINE__, #x, SDL_GetError());                    \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

struct MadeUp final: FarPad {
	FarPadState          now;
	uint16_t             low = 0, high = 0;
	int                  light[3] {-1, -1, -1};
	std::vector<uint8_t> effect;

	FarPadState Look() override { return now; }
	void        Motors(uint16_t l, uint16_t h) override {
        low  = l;
        high = h;
	}
	void Light(uint8_t red, uint8_t green, uint8_t blue) override {
		light[0] = red;
		light[1] = green;
		light[2] = blue;
	}
	void Effect(std::span<const uint8_t> bytes) override { effect.assign(bytes.begin(), bytes.end()); }
	void Press(SDL_GamepadButton b, bool down) {
		now.held = down ? now.held | 1u << b : now.held & ~(1u << b);
		now.presses[static_cast<size_t>(b)] += down ? 1 : 0;
	}
};

VirtualPadKind DualSense() {
	return {.vendor = 0x054c, .product = 0x0ce6, .type = SDL_GAMEPAD_TYPE_PS5, .name = "DualSense Wireless Controller", .touchpad = true, .motion = true, .light = true, .effects = true};
}

// All events of a time, as Kyty's window gets them.
std::vector<SDL_Event> Events(int ms = 0) {
	std::vector<SDL_Event> out;
	const auto             end = SDL_GetTicks() + static_cast<Uint64>(ms);
	do {
		SDL_Event e;
		while (SDL_PollEvent(&e)) {
			out.push_back(e);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (SDL_GetTicks() < end);
	return out;
}

SDL_Gamepad* Open(int id) {
	bool added = false;
	for (const auto& e: Events()) {
		added |= e.type == SDL_EVENT_GAMEPAD_ADDED && static_cast<int>(e.gdevice.which) == id;
	}
	CHECK(added);
	auto* pad = SDL_OpenGamepad(static_cast<SDL_JoystickID>(id));
	CHECK(pad != nullptr);
	return pad;
}

// How often a button went down and up.
struct Turns {
	int down = 0, up = 0;
	bool operator==(const Turns&) const = default;
};
Turns Of(const std::vector<SDL_Event>& events, SDL_GamepadButton b) {
	Turns t;
	for (const auto& e: events) {
		if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) && e.gbutton.button == b) {
			(e.gbutton.down ? t.down : t.up)++;
		}
	}
	return t;
}

void Shown() {
	ShownPress p;
	uint64_t   now = 1000000;
	CHECK(!p.Step(now, false, 0) && p.Step(now, true, 1));           // at once
	CHECK(p.Step(now + 1000, false, 0) && p.Step(now + 33999, false, 0) && !p.Step(now + 34000, false, 0)); // a title sees it
	now += 1000000;
	CHECK(p.Step(now, true, 1) && p.Step(now + 5000000, true, 0) && !p.Step(now + 5000001, false, 0));
	now += 10000000;
	CHECK(p.Step(now, false, 1) && !p.Step(now + 34000, false, 0) && !p.Step(now + 60000, false, 0)); // over before anybody looked
	now += 1000000;
	CHECK(p.Step(now, true, 1) && p.Step(now + 1000, true, 1) && !p.Step(now + 34000, true, 0)); // pressed again in between
	CHECK(!p.Step(now + 40000, true, 0) && p.Step(now + 51000, true, 0) && p.Step(now + 90000, true, 0));
	CHECK(!p.Step(now + 100000, false, 0));
	now += 1000000;
	int downs = 0;
	for (bool was = false; now < 20000000; now += 1000) { // a flood: not for seconds afterwards
		const bool is = p.Step(now, false, now % 1000000 == 0 && now < 14000000 ? 200 : 0);
		downs += is && !was ? 1 : 0;
		was = is;
	}
	CHECK(downs <= 3);
}

void WhatItIs() {
	auto       pad = std::make_shared<MadeUp>();
	VirtualPad virtual_pad;
	CHECK(virtual_pad.Plug(DualSense(), pad) && virtual_pad.Id() != 0 && FarPads::Find(virtual_pad.Id()) == pad && FarPads::Find(virtual_pad.Id() + 1) == nullptr);
	auto* is = Open(virtual_pad.Id());
	CHECK(SDL_GetGamepadVendor(is) == 0x054c && SDL_GetGamepadProduct(is) == 0x0ce6 && SDL_GetGamepadType(is) == SDL_GAMEPAD_TYPE_PS5);
	CHECK(SDL_GetGamepadTypeForID(static_cast<SDL_JoystickID>(virtual_pad.Id())) == SDL_GAMEPAD_TYPE_PS5);
	CHECK(std::strcmp(SDL_GetGamepadName(is), "DualSense Wireless Controller") == 0);
	CHECK(SDL_GetNumGamepadTouchpads(is) == 1 && SDL_GetNumGamepadTouchpadFingers(is, 0) == 2 && SDL_GamepadHasSensor(is, SDL_SENSOR_GYRO) && SDL_GamepadHasSensor(is, SDL_SENSOR_ACCEL));
	CHECK(SDL_GetBooleanProperty(SDL_GetGamepadProperties(is), SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false));
	// A second one of the same numbers with other buttons, and one whose type SDL does not know by its numbers.
	auto       other = std::make_shared<MadeUp>();
	VirtualPad second, third;
	auto       kind = DualSense();
	kind.buttons    = 1u << SDL_GAMEPAD_BUTTON_SOUTH | 1u << SDL_GAMEPAD_BUTTON_START;
	kind.name       = "One, with a comma and a Keyboard";
	CHECK(second.Plug(kind, other));
	auto* has_two = Open(second.Id());
	CHECK(SDL_GamepadHasButton(has_two, SDL_GAMEPAD_BUTTON_START) && !SDL_GamepadHasButton(has_two, SDL_GAMEPAD_BUTTON_EAST) && SDL_GamepadHasButton(is, SDL_GAMEPAD_BUTTON_EAST));
	CHECK(std::strcmp(SDL_GetGamepadName(has_two), "One  with a comma and a Keyboard") == 0);
	CHECK(third.Plug({.vendor = 0x7777, .product = 1, .type = SDL_GAMEPAD_TYPE_PS4, .name = "Clone"}, other));
	auto* clone = Open(third.Id());
	CHECK(SDL_GetGamepadType(clone) == SDL_GAMEPAD_TYPE_PS4 && !SDL_GamepadHasSensor(clone, SDL_SENSOR_GYRO) && SDL_GetNumGamepadTouchpads(clone) == 0);
	CHECK(!SDL_GetBooleanProperty(SDL_GetGamepadProperties(clone), SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false));
	// Each button is the one that it is.
	other->now = {};
	(void)Events(5);
	for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++) {
		const auto button = static_cast<SDL_GamepadButton>(b);
		pad->Press(button, true);
		const auto down = Events(3);
		CHECK((Of(down, button) == Turns {1, 0}) && SDL_GetGamepadButton(is, button) && !SDL_GetGamepadButton(clone, button));
		pad->Press(button, false);
	}
	(void)Events(40);
	// It goes.
	const int id = virtual_pad.Id();
	virtual_pad.Unplug();
	CHECK(virtual_pad.Id() == 0 && FarPads::Find(id) == nullptr && pad.use_count() == 1);
	bool removed = false;
	for (const auto& e: Events(3)) {
		removed |= e.type == SDL_EVENT_GAMEPAD_REMOVED && static_cast<int>(e.gdevice.which) == id;
	}
	CHECK(removed && !SDL_RumbleGamepad(is, 1, 1, 100));
	SDL_CloseGamepad(is);
	SDL_CloseGamepad(has_two);
	SDL_CloseGamepad(clone);
}

void WhatItDoes() {
	auto       pad = std::make_shared<MadeUp>();
	VirtualPad virtual_pad;
	pad->Press(SDL_GAMEPAD_BUTTON_EAST, true); // before it was plugged in
	pad->Press(SDL_GAMEPAD_BUTTON_EAST, false);
	CHECK(virtual_pad.Plug(DualSense(), pad));
	auto* is = Open(virtual_pad.Id());
	CHECK((Of(Events(5), SDL_GAMEPAD_BUTTON_EAST) == Turns {}));
	// Pressed and let go before anybody looked, twice: a title gets both.
	for (int i = 0; i < 2; i++) {
		pad->Press(SDL_GAMEPAD_BUTTON_SOUTH, true);
		pad->Press(SDL_GAMEPAD_BUTTON_SOUTH, false);
	}
	CHECK((Of(Events(130), SDL_GAMEPAD_BUTTON_SOUTH) == Turns {2, 2}));
	// Sticks and triggers, to the last step.
	pad->now.sticks = {-32768, 32767, 1234, -1};
	(void)Events(3);
	CHECK(SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_LEFTX) == -32768 && SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_LEFTY) == 32767 && SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_RIGHTX) == 1234 &&
	      SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_RIGHTY) == -1);
	for (uint32_t pull = 0; pull <= 32767; pull += pull < 300 || pull > 32400 ? 1 : 13) {
		pad->now.triggers = {static_cast<uint16_t>(pull), static_cast<uint16_t>(32767 - pull)};
		SDL_UpdateGamepads();
		CHECK(SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == static_cast<int>(pull) && SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == static_cast<int>(32767 - pull));
	}
	(void)Events();
	// Fingers.
	pad->now.touches[1] = {.down = true, .count = 1, .x = 0.25f, .y = 0.75f};
	int  downs = 0, ups = 0;
	auto touched = [&](int ms) {
		downs = ups = 0;
		for (const auto& e: Events(ms)) {
			if (e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN) {
				downs++;
				CHECK(e.gtouchpad.finger == 1 && e.gtouchpad.x == pad->now.touches[1].x && e.gtouchpad.y == 0.75f);
			}
			ups += e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_UP ? 1 : 0;
		}
	};
	touched(3);
	CHECK(downs == 1 && ups == 0);
	pad->now.touches[1].count = 2; // lifted and put down elsewhere in between
	pad->now.touches[1].x     = 0.5f;
	touched(80);
	CHECK(downs == 1 && ups == 1);
	pad->now.touches[1].down = false;
	touched(50);
	CHECK(ups == 1);
	// How it is held.
	SDL_SetGamepadSensorEnabled(is, SDL_SENSOR_GYRO, true);
	SDL_SetGamepadSensorEnabled(is, SDL_SENSOR_ACCEL, true);
	pad->now.motion = FarPadState::Motion {.at_us = 5000000000, .gyro = {1, 2, 3}, .acceleration = {0, 9.5f, 0}};
	int turns = 0, pulls = 0;
	for (const auto& e: Events(10)) {
		if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE) {
			CHECK(e.gsensor.sensor_timestamp == 5000000000000);
			(e.gsensor.sensor == SDL_SENSOR_GYRO ? turns : pulls)++;
			CHECK(e.gsensor.data[1] == (e.gsensor.sensor == SDL_SENSOR_GYRO ? 2.0f : 9.5f));
		}
	}
	CHECK(turns == 1 && pulls == 1); // (once, however often it is looked at)
	// What goes back.
	CHECK(SDL_RumbleGamepad(is, 1000, 2000, 60) && pad->low == 1000 && pad->high == 2000);
	(void)Events(80);
	CHECK(pad->low == 0 && pad->high == 0); // SDL ends it
	CHECK(SDL_SetGamepadLED(is, 1, 2, 3) && pad->light[0] == 1 && pad->light[1] == 2 && pad->light[2] == 3);
	const uint8_t effect[] = {9, 8, 7};
	CHECK(SDL_SendGamepadEffect(is, effect, 3) && pad->effect == std::vector<uint8_t>({9, 8, 7}));
	SDL_CloseGamepad(is);
}

// A menu of its player's system has the pad (FarPadState::taken): it rests, whatever is done on it. Afterwards what is held is held, but for the buttons: those count from the next press.
void WhenItIsTaken() {
	auto       pad = std::make_shared<MadeUp>();
	VirtualPad virtual_pad;
	CHECK(virtual_pad.Plug(DualSense(), pad));
	auto* is = Open(virtual_pad.Id());
	SDL_SetGamepadSensorEnabled(is, SDL_SENSOR_GYRO, true);
	(void)Events(20);
	const auto turned = [](const std::vector<SDL_Event>& events) {
		std::vector<float> out;
		for (const auto& e: events) {
			if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE && e.gsensor.sensor == SDL_SENSOR_GYRO) {
				out.push_back(e.gsensor.data[0]);
			}
		}
		return out;
	};
	const auto finger = [&] {
		bool down = false;
		return SDL_GetGamepadTouchpadFinger(is, 0, 0, &down, nullptr, nullptr, nullptr) && down;
	};
	pad->Press(SDL_GAMEPAD_BUTTON_SOUTH, true);
	pad->now.sticks[0]   = 32767;
	pad->now.triggers[1] = 32767;
	pad->now.touches[0]  = {.down = true, .count = 1, .x = 0.5f, .y = 0.5f};
	pad->now.motion      = FarPadState::Motion {.at_us = 1000, .gyro = {1, 0, 0}, .acceleration = {0, 9.5f, 0}};
	CHECK(turned(Events(50)) == std::vector {1.0f} && SDL_GetGamepadButton(is, SDL_GAMEPAD_BUTTON_SOUTH) && finger());
	for (int i = 0; i < 3; i++) { // (two of them are still to be shown when it is taken)
		pad->Press(SDL_GAMEPAD_BUTTON_NORTH, true);
		pad->Press(SDL_GAMEPAD_BUTTON_NORTH, false);
	}
	(void)Events(5);
	pad->now.taken = true;
	CHECK(turned(Events(10)) == std::vector {0.0f}); // (once)
	const auto rests = [&] {
		return !SDL_GetGamepadButton(is, SDL_GAMEPAD_BUTTON_SOUTH) && !SDL_GetGamepadButton(is, SDL_GAMEPAD_BUTTON_NORTH) && !finger() && SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_LEFTX) == 0 &&
		       SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 0;
	};
	CHECK(rests());
	pad->Press(SDL_GAMEPAD_BUTTON_WEST, true);
	pad->Press(SDL_GAMEPAD_BUTTON_WEST, false);
	pad->Press(SDL_GAMEPAD_BUTTON_EAST, true);
	pad->now.motion->at_us = 2000;
	const auto none = [](const std::vector<SDL_Event>& events) { return std::none_of(events.begin(), events.end(), [](const SDL_Event& e) { return e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN; }); };
	const auto over = Events(100);
	CHECK(none(over) && turned(over).empty() && rests());
	// It is the title's again, with two buttons held.
	pad->now.taken         = false;
	pad->now.motion->at_us = 3000;
	const auto after       = Events(100);
	CHECK(none(after) && turned(after) == std::vector {1.0f} && finger() && SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_LEFTX) == 32767 && SDL_GetGamepadAxis(is, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 32767);
	pad->Press(SDL_GAMEPAD_BUTTON_EAST, false);
	CHECK(none(Events(50)));
	pad->Press(SDL_GAMEPAD_BUTTON_EAST, true);
	CHECK((Of(Events(50), SDL_GAMEPAD_BUTTON_EAST) == Turns {1, 0}));
	SDL_CloseGamepad(is);
}

// A stick or a trigger that is held already when the pad comes is said like any other movement; one that rests is not.
void WhatIsHeldWhenItComes() {
	auto       pad = std::make_shared<MadeUp>();
	VirtualPad virtual_pad;
	pad->now.sticks   = {-32768, 32767, 9000, 0};
	pad->now.triggers = {16384, 32767};
	CHECK(virtual_pad.Plug(DualSense(), pad));
	auto*              is   = Open(virtual_pad.Id());
	std::array<int, 6> said = {}, times = {};
	const auto         hear = [&](int ms) {
        for (const auto& e: Events(ms)) {
            if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
                said[e.gaxis.axis] = e.gaxis.value;
                times[e.gaxis.axis]++;
            }
        }
	};
	hear(20);
	CHECK((said == std::array {-32768, 32767, 9000, 0, 16384, 32767}) && times[3] <= 1);
	pad->now.sticks   = {};
	pad->now.triggers = {};
	hear(20);
	CHECK((said == std::array<int, 6> {}));
	SDL_CloseGamepad(is);
}

// The press for which a pad came, an app's keyboard for one: it is there before SDL has opened the pad.
void TheFirstPress() {
	const auto held = [](SDL_GamepadButton b, bool fresh, int late_ms = 0) { // held when it comes, and let go later
		auto       pad = std::make_shared<MadeUp>();
		VirtualPad virtual_pad;
		pad->Press(b, true);
		CHECK(virtual_pad.Plug(DualSense(), pad, fresh));
		std::this_thread::sleep_for(std::chrono::milliseconds(late_ms));
		auto*      is   = Open(virtual_pad.Id());
		const auto down = Of(Events(60), b);
		pad->Press(b, false);
		const auto up = Of(Events(b == SDL_GAMEPAD_BUTTON_GUIDE ? 300 : 60), b); // (SDL holds its end back for a quarter of a second)
		SDL_CloseGamepad(is);
		return down == Turns {1, 0} && up == Turns {0, 1};
	};
	CHECK(held(SDL_GAMEPAD_BUTTON_GUIDE, true) && held(SDL_GAMEPAD_BUTTON_START, false) && held(SDL_GAMEPAD_BUTTON_START, true, 1100));
	const auto over = [](bool fresh, int late_ms) { // let go before it was opened
		auto       pad = std::make_shared<MadeUp>();
		VirtualPad virtual_pad;
		pad->Press(SDL_GAMEPAD_BUTTON_START, true);
		pad->now.touches[0].count = 1;
		CHECK(virtual_pad.Plug(DualSense(), pad, fresh));
		pad->Press(SDL_GAMEPAD_BUTTON_START, false);
		std::this_thread::sleep_for(std::chrono::milliseconds(late_ms));
		auto* is      = Open(virtual_pad.Id());
		int   touched = 0;
		const auto all = Events(130);
		for (const auto& e: all) {
			touched += e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN ? 1 : 0;
		}
		SDL_CloseGamepad(is);
		CHECK(touched == (Of(all, SDL_GAMEPAD_BUTTON_START) == Turns {1, 1} ? 1 : 0));
		return Of(all, SDL_GAMEPAD_BUTTON_START);
	};
	CHECK((over(true, 0) == Turns {1, 1}));
	CHECK((over(false, 0) == Turns {})); // it was there before, under another id: those are old
	CHECK((over(true, 1100) == Turns {})); // nobody waits for it any more
}

} // namespace

int main() {
	Shown();
	VirtualPad early;
	CHECK(!early.Plug(DualSense(), std::make_shared<MadeUp>()) && early.Id() == 0); // SDL has no pads yet
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	// As Steam starts a program: without the pads that it looks after itself.
	SDL_setenv_unsafe("SDL_GAMECONTROLLER_IGNORE_DEVICES", "0x054c/0x0ce6,0x7777/0x0001", 1);
	CHECK(SDL_Init(SDL_INIT_GAMEPAD));
	WhatItIs();
	WhatItDoes();
	WhatIsHeldWhenItComes();
	WhenItIsTaken();
	TheFirstPress();
	const char* hint = SDL_GetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES);
	CHECK(hint != nullptr && std::strcmp(hint, "0x054c/0x0ce6,0x7777/0x0001") == 0); // (it holds for the others as before)
	SDL_Quit();
	std::printf("VirtualPadTests: ok\n");
	return 0;
}
