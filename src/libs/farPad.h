#ifndef EMULATOR_SRC_LIBS_FARPAD_H_
#define EMULATOR_SRC_LIBS_FARPAD_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>

namespace Libs::Controller {

// All that matters about a pad now, as SDL has it: a stick's right and down are positive, a trigger goes from 0 to 32767, a finger's place from 0 to 1.
struct FarPadState {
	struct Touch {
		bool    down  = false;
		uint8_t count = 0; // of touches, as `presses`
		float   x = 0.0f, y = 0.0f;
	};
	struct Motion {
		uint64_t             at_us = 0; // any clock that goes on
		std::array<float, 3> gyro {}, acceleration {};
	};
	uint32_t                held = 0;    // a bit for each SDL_GamepadButton
	std::array<uint8_t, 32> presses {}; // so often was each pressed so far (after 255 comes 0): one that is over before anybody looked shows here
	std::array<int16_t, 4>  sticks {};
	std::array<uint16_t, 2> triggers {};
	std::array<Touch, 2>    touches {};
	std::optional<Motion>   motion;
	bool                    taken = false; // a menu of its player's own system has the pad: for Kyty it is at rest, whatever stands above (VirtualPad)
};

// A pad that is not plugged into this machine: one of an app's (graphics/presentation/link/appPad.h), or a headset's two controllers as one
// (graphics/presentation/headsetGamepad.h). For SDL, and so for all of Kyty, it is a pad like others with an id of its own (libs/virtualPad.h). What SDL has no
// way for is asked for here, by that id.
class FarPad {
public:
	virtual ~FarPad() = default;

	// ---- For SDL. Under its joystick lock, by the thread that reads pads or sends them something: these may not wait, nor call SDL's pads.

	virtual FarPadState Look() = 0;                               // about each millisecond
	virtual void        Motors(uint16_t low, uint16_t high) = 0; // until the next
	virtual void        Light(uint8_t /*red*/, uint8_t /*green*/, uint8_t /*blue*/) {}
	virtual void        Effect(std::span<const uint8_t> /*bytes*/) {} // as SDL_SendGamepadEffect was given them

	// ---- For Kyty. Any thread, and none of it waits.

	// The title has read what the last Look gave: for how long a press takes to it. Often, and only while the performance overlay is on.
	virtual void WasRead() {}
	// The same number for the pad that comes back after a lost connection, which SDL gives another id; 0: not known.
	[[nodiscard]] virtual int Seat() const { return 0; }
	struct Facts {
		bool headset       = false; // they are a headset's controllers
		bool steam_buttons = false; // whose buttons are drawn as on Valve's
		bool speaker       = false; // Play takes what is for a pad's speaker
		int  battery       = -1;    // percent, -1: not known
	};
	[[nodiscard]] virtual Facts Now() const { return {}; }
	// Of a headset's controllers which ones they are, as OpenXR calls them ("touch_controller"); empty: not known.
	[[nodiscard]] virtual std::string HandsKind() const { return {}; }
	// Whether it may end or restart the title in Kyty's menu, and say there which devices get in. Its player may be one who was only let in to play. Window thread.
	[[nodiscard]] virtual bool MayLeave() const { return true; }
	// Which player it is to be, as whoever plays with it has chosen where he is: 1 or 2, and his first pad has that place from the moment it comes. 0: none was chosen, and it joins like
	// any other. WATCHES: he only looks on, so his pads are nobody's and take no place by a press; they can still join. `number`: another one with each choice; the same again is a pad that is back, after a lost connection too.
	static constexpr int WATCHES = -1;
	struct Choice {
		int      player = 0;
		uint32_t number = 0;
	};
	[[nodiscard]] virtual Choice Chosen() const { return {}; }
	// The title is to be told that the system has taken it, as it is told of every pad while Kyty's Home menu is open (PAD_BUTTON_INTERCEPTED).
	[[nodiscard]] virtual bool Intercepted() const { return false; }
	// Somebody else is player 2 by now, so it has no place.
	virtual void NoPlace() {}
	enum class Port { Vibration, Speaker };
	// A piece of what a title plays on it: left and right by turns, with all strengths in it. False: it cannot. `source`: which of the title's ports it is
	// from, only to tell them apart (libs/padMix.h).
	virtual bool Play(Port /*port*/, const void* /*source*/, std::span<const float> /*stereo*/, uint32_t /*rate*/) { return false; }
	// Its microphone, where the player lets it be heard. Hear gives what has come, one channel at 48000 a second, and is to be asked every few milliseconds.
	[[nodiscard]] virtual bool   HasMicrophone() const { return false; }
	virtual void                 Listen(bool /*on*/) {}
	[[nodiscard]] virtual size_t Hear(std::span<int16_t> /*room*/) { return 0; }
};

// Those that are plugged in, by SDL's id. In the header, so that the tests of a part of Kyty need no more of it.
namespace FarPads {
inline std::mutex                             g_mutex;
inline std::map<int, std::shared_ptr<FarPad>> g_pads;
inline std::atomic<size_t>                    g_count {0};

inline void Add(int id, std::shared_ptr<FarPad> pad) {
	std::lock_guard lock(g_mutex);
	g_pads[id] = std::move(pad);
	g_count    = g_pads.size();
}
inline void Remove(int id) {
	std::shared_ptr<FarPad> gone; // (it may end with this function: after the lock)
	std::lock_guard         lock(g_mutex);
	if (const auto it = g_pads.find(id); it != g_pads.end()) {
		gone = std::move(it->second);
		g_pads.erase(it);
	}
	g_count = g_pads.size();
}
// Null: a pad of this machine, or none.
[[nodiscard]] inline std::shared_ptr<FarPad> Find(int id) {
	if (g_count.load(std::memory_order_relaxed) == 0) {
		return nullptr;
	}
	std::lock_guard lock(g_mutex);
	const auto      it = g_pads.find(id);
	return it != g_pads.end() ? it->second : nullptr;
}
} // namespace FarPads

} // namespace Libs::Controller

#endif // EMULATOR_SRC_LIBS_FARPAD_H_
