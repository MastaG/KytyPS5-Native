#include "libs/virtualPad.h"

#include <SDL3/SDL.h>
#include <fmt/format.h>
#include <functional>
#include <utility>

namespace Libs::Controller {

namespace {

constexpr int AXES    = SDL_GAMEPAD_AXIS_COUNT;
constexpr int BUTTONS = SDL_GAMEPAD_BUTTON_COUNT;
static_assert(BUTTONS <= 32);
constexpr uint64_t WAITED_FOR_US = 1000000; // for a press that long ago nobody waits any more, if SDL opens the pad as late as that

// SDL makes 0 to 32767 of a trigger's axis, which goes from end to end, and cuts what is left over off: so the next whole number up.
Sint16 TriggerAxis(uint16_t pull) {
	return static_cast<Sint16>((std::min<uint32_t>(pull, 32767) * 65535u + 32766u) / 32767u - 32768u);
}

// The mapping of a pad whose buttons and axes have the numbers that SDL gives them. SDL makes one by itself, but keeps it for the next pad of the same
// numbers, which may have other buttons, and knows only by the numbers which type a pad is.
std::string MappingOf(SDL_JoystickID id, const VirtualPadKind& kind) {
	char guid[33];
	SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
	std::string name = kind.name.empty() ? "Controller" : kind.name;
	std::replace(name.begin(), name.end(), ',', ' ');
	std::string text = fmt::format("{},{},", guid, name);
	for (int b = 0; b < BUTTONS; b++) {
		if ((kind.buttons >> b & 1u) != 0) {
			text += fmt::format("{}:b{},", SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(b)), b);
		}
	}
	for (int a = 0; a < AXES; a++) {
		text += fmt::format("{}:a{},", SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(a)), a);
	}
	if (const char* type = SDL_GetGamepadStringForType(kind.type); type != nullptr) {
		text += fmt::format("type:{},", type);
	}
	return text;
}

} // namespace

struct VirtualPad::Plugged {
	std::shared_ptr<FarPad>         pad;
	SDL_JoystickID                  id = 0;
	bool                            touchpad = false, motion = false;
	int                             looks = 0; // so many of the first two
	std::array<uint8_t, 32>         presses {}; // as of the last look
	std::array<uint8_t, 2>          touches {};
	std::array<ShownPress, BUTTONS> buttons;
	std::array<ShownPress, 2>       fingers;
	uint64_t                        moved_us = 0;
	bool                            taken = false; // FarPadState::taken, as of the last look
	uint32_t                        waits = 0;     // held since then: no presses until they are let go
	const uint64_t                  made_us  = Now();

	static uint64_t Now() { return SDL_GetTicksNS() / 1000 + 1000000; } // (so that nothing is too soon after the start)
	static void Update(void* self) { static_cast<Plugged*>(self)->Look(); }
	void        Look();
	void        Rest(FarPadState& state);
	void        AreOld(const FarPadState& state) {
        presses = state.presses;
        touches = {state.touches[0].count, state.touches[1].count};
	}
};

// As every pad is for the title while Kyty's Home menu is open (SyncPadsForMenu, window.cpp), and as it is after that: sticks and triggers as they are then, buttons once they are pressed again.
void VirtualPad::Plugged::Rest(FarPadState& state) {
	AreOld(state);
	buttons        = {};
	fingers        = {};
	waits          = state.held;
	state.sticks   = {};
	state.triggers = {};
	state.motion.reset();
	for (auto& touch: state.touches) {
		touch.down = false;
	}
}

void VirtualPad::Plugged::Look() {
	auto* joystick = SDL_GetJoystickFromID(id);
	if (joystick == nullptr) {
		return;
	}
	auto           state = pad->Look();
	const uint64_t now   = Now();
	if (looks == 0 && now - made_us > WAITED_FOR_US) {
		AreOld(state);
	}
	if (state.taken) {
		Rest(state);
	}
	if (state.taken != std::exchange(taken, state.taken) && taken && motion) {
		constexpr std::array<float, 3> STILL {};
		SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_GYRO, moved_us * 1000, STILL.data(), 3);
	}
	waits &= state.held;
	state.held &= ~waits;
	// SDL looks once while it opens the pad, before there is a gamepad that could say what is pressed: so buttons and fingers begin after the two looks at rest, as the axes do.
	const bool rests = looks < 2;
	for (int b = 0; !rests && b < BUTTONS; b++) {
		const auto i = static_cast<size_t>(b);
		SDL_SetJoystickVirtualButton(joystick, b, buttons[i].Step(now, (state.held >> i & 1u) != 0, static_cast<uint8_t>(state.presses[i] - presses[i])));
	}
	// SDL takes the first value of an axis for its place of rest, and says nothing of it; of an axis that begins at its end, a trigger's, also the second, if that is near the middle
	// (SDL_SendJoystickAxis). So what is held when the pad comes is said after two looks at rest, the second one a hair away, which is no pull yet.
	for (int a = 0; a < 4; a++) {
		SDL_SetJoystickVirtualAxis(joystick, a, rests ? Sint16 {0} : state.sticks[static_cast<size_t>(a)]);
	}
	for (int t = 0; t < 2; t++) {
		SDL_SetJoystickVirtualAxis(joystick, SDL_GAMEPAD_AXIS_LEFT_TRIGGER + t, rests ? static_cast<Sint16>(SDL_JOYSTICK_AXIS_MIN + looks) : TriggerAxis(state.triggers[static_cast<size_t>(t)]));
	}
	looks += rests ? 1 : 0;
	for (int f = 0; !rests && touchpad && f < 2; f++) {
		const auto  i    = static_cast<size_t>(f);
		const auto& at   = state.touches[i];
		const bool  down = fingers[i].Step(now, at.down, static_cast<uint8_t>(at.count - touches[i]));
		SDL_SetJoystickVirtualTouchpad(joystick, 0, f, down, at.x, at.y, down ? 1.0f : 0.0f);
	}
	if (!rests) {
		AreOld(state);
	}
	if (motion && state.motion && state.motion->at_us != moved_us) {
		moved_us = state.motion->at_us;
		// (gravity first: Kyty turns the pad by both)
		SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_ACCEL, moved_us * 1000, state.motion->acceleration.data(), 3);
		SDL_SendJoystickVirtualSensorData(joystick, SDL_SENSOR_GYRO, moved_us * 1000, state.motion->gyro.data(), 3);
	}
}

VirtualPad::VirtualPad() = default;

VirtualPad::~VirtualPad() {
	Unplug();
}

bool VirtualPad::Plug(const VirtualPadKind& kind, std::shared_ptr<FarPad> pad, bool fresh) {
	Unplug();
	if (SDL_WasInit(SDL_INIT_GAMEPAD) == 0) {
		return false;
	}
	auto plugged      = std::make_unique<Plugged>();
	plugged->pad      = pad;
	plugged->touchpad = kind.touchpad;
	plugged->motion   = kind.motion;

	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type       = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.vendor_id  = kind.vendor;
	desc.product_id = kind.product;
	desc.naxes      = AXES;
	desc.nbuttons   = BUTTONS;
	// Its own name goes into the mapping. This one is only looked at by SDL, which would leave out a pad with " Keyboard" in it, and keeps mappings apart by it.
	const auto name = fmt::format("Far pad {:x}", std::hash<std::string> {}(fmt::format("{} {} {}", kind.name, static_cast<int>(kind.type), kind.buttons)));
	desc.name       = name.c_str();
	const SDL_VirtualJoystickTouchpadDesc touchpad {.nfingers = 2, .padding = {}};
	const SDL_VirtualJoystickSensorDesc   sensors[2] {{SDL_SENSOR_ACCEL, 250.0f}, {SDL_SENSOR_GYRO, 250.0f}};
	desc.ntouchpads = kind.touchpad ? 1 : 0;
	desc.touchpads  = &touchpad;
	desc.nsensors   = kind.motion ? 2 : 0;
	desc.sensors    = sensors;
	desc.userdata   = plugged.get();
	desc.Update     = Plugged::Update;
	desc.Rumble     = [](void* self, Uint16 low, Uint16 high) {
        static_cast<Plugged*>(self)->pad->Motors(low, high);
        return true;
	};
	if (kind.light) {
		desc.SetLED = [](void* self, Uint8 red, Uint8 green, Uint8 blue) {
			static_cast<Plugged*>(self)->pad->Light(red, green, blue);
			return true;
		};
	}
	if (kind.effects) {
		desc.SendEffect = [](void* self, const void* data, int size) {
			static_cast<Plugged*>(self)->pad->Effect({static_cast<const uint8_t*>(data), static_cast<size_t>(std::max(size, 0))});
			return true;
		};
	}

	SDL_LockJoysticks(); // (until it is complete: the window's thread opens it as soon as it hears of it)
	if (!fresh) {
		plugged->AreOld(pad->Look());
	}
	// Steam has SDL leave out all pads of the kinds that it looks after itself. It does not know this one.
	constexpr const char* LEFT_OUT[] = {SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT};
	for (const char* hint: LEFT_OUT) {
		SDL_SetHintWithPriority(hint, "", SDL_HINT_OVERRIDE);
	}
	const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
	for (const char* hint: LEFT_OUT) {
		SDL_ResetHint(hint);
	}
	if (id != 0) {
		SDL_SetGamepadMapping(id, MappingOf(id, kind).c_str());
		plugged->id = id;
		m_id        = static_cast<int>(id);
		m_plugged   = std::move(plugged);
		FarPads::Add(m_id, std::move(pad));
	}
	SDL_UnlockJoysticks();
	return id != 0;
}

void VirtualPad::Unplug() {
	if (m_plugged == nullptr) {
		return;
	}
	SDL_LockJoysticks(); // (none of the calls above is on its way then, and none comes after it)
	SDL_DetachVirtualJoystick(m_plugged->id);
	m_plugged.reset();
	SDL_UnlockJoysticks();
	FarPads::Remove(std::exchange(m_id, 0));
}

} // namespace Libs::Controller
