#include "graphics/presentation/headsetGamepad.h"

#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/headsetSource.h"
#include "libs/controller.h"
#include "libs/hapticShape.h"
#include "libs/padMix.h"
#include "libs/virtualPad.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <span>

namespace Libs::Vr {

namespace {

class HeadsetGamepad final: public Controller::FarPad {
public:
	Controller::FarPadState Look() override {
		VrControllerInput hands[2] {ReadController(0), ReadController(1)};
		const auto        state = m_hands.Step(HeadsetNowMs(), hands, Controller::HeadsetPadsHeld(), HeadsetHasMenu());
		if (!Controller::HeadsetPadsHeld() && !Controller::PadVrPortsOpen()) {
			TitleGotPresses("a pad", state.held);
		}
		return state;
	}
	void Motors(uint16_t low, uint16_t high) override {
		VibrateHand(0, static_cast<float>(low) / 65535.0f);
		VibrateHand(1, static_cast<float>(high) / 65535.0f);
	}

	void WasRead() override {
		auto&           g = Shared();
		std::lock_guard lock(g.input_mutex);
		if (g.read != g.heard) {
			g.read    = g.heard;
			g.read_us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
		}
	}
	[[nodiscard]] Facts Now() const override {
		auto&           g = Shared();
		std::lock_guard lock(g.input_mutex);
		// (of those that are known, only Valve's have View)
		return {.headset = true, .steam_buttons = ((g.input[0].has | g.input[1].has) & VR_BUTTON_VIEW) != 0};
	}
	[[nodiscard]] std::string HandsKind() const override {
		auto&           g = Shared();
		std::lock_guard lock(g.input_mutex);
		return g.hands_kind;
	}
	[[nodiscard]] bool   MayLeave() const override { return HeadsetMayLeave(); }
	[[nodiscard]] Choice Chosen() const override { return HeadsetChosen(); }
	void                 NoPlace() override { HeadsetNoPlace(); }
	// (they go whenever nobody holds them for some seconds. Where no place was chosen they take turns with another pad, and are new each time)
	[[nodiscard]] int Seat() const override { return Chosen().player != 0 ? SEAT : 0; }
	// They take vibrations of a strength and a frequency, no sound: each piece of it becomes one a hand.
	bool Play(Port port, const void* source, std::span<const float> piece, uint32_t rate) override {
		if (port != Port::Vibration) {
			return false;
		}
		// KYTY_VR_HAPTICS_DUMP=<file>: the haptic sound as it came, 32 bit float stereo (test).
		static FILE* const dump = [] {
			const char* path = std::getenv("KYTY_VR_HAPTICS_DUMP");
			return path != nullptr && path[0] != '\0' ? std::fopen(path, "wb") : nullptr;
		}();
		std::lock_guard lock(m_shape_mutex);
		const auto      stereo = m_mix.Add(HeadsetNowMs() * 1000, source, piece, rate);
		if (stereo.size() < 2) {
			return true;
		}
		if (dump != nullptr) {
			(void)std::fwrite(stereo.data(), sizeof(float), stereo.size(), dump);
			(void)std::fflush(dump);
		}
		const auto left  = m_shapers[0].Add(stereo.data(), stereo.size() / 2, 2, static_cast<float>(rate));
		const auto right = m_shapers[1].Add(stereo.data() + 1, stereo.size() / 2, 2, static_cast<float>(rate));
		VibrateSound({left.strength, left.hz}, {right.strength, right.hz});
		return true;
	}

private:
	static constexpr int SEAT = -1; // no app's pad has it

	HandsAsPad         m_hands; // the thread that reads the pads
	std::mutex         m_shape_mutex; // for these
	Controller::PadMix m_mix;
	Haptics::Shaper    m_shapers[2];
};

std::mutex             g_mutex; // two threads of a headset's come here
Controller::VirtualPad g_pad;

} // namespace

void StepHeadsetGamepad() {
	auto& g = Shared();
	bool  there;
	{
		std::lock_guard lock(g.input_mutex);
		there = g.running && (g.input[0].connected || g.input[1].connected);
	}
	std::lock_guard lock(g_mutex);
	if (there == (g_pad.Id() != 0)) {
		return;
	}
	if (!there) {
		g_pad.Unplug();
		return;
	}
	Controller::VirtualPadKind kind;
	kind.name    = "VR controllers";
	kind.buttons = (1u << SDL_GAMEPAD_BUTTON_MISC1) - 1; // those that every pad has
	(void)g_pad.Plug(kind, std::make_shared<HeadsetGamepad>());
}

} // namespace Libs::Vr
