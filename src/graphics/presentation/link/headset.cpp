#include "graphics/presentation/link/headset.h"

#include "common/logging/log.h"
#include "graphics/presentation/headsetGamepad.h"
#include "graphics/presentation/headsetShared.h"
#include "libs/controller.h"
#include "libs/padPorts.h"
#include "libs/padProfiles.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace Libs::Link {

using KytyLink::NowUs;

// KYTY_VR_UNSEEN=0: a controller that no camera sees for 5 seconds is switched off for the title, as with an app that does not say more.
static bool KeepsUnseen() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_UNSEEN");
		return e == nullptr || std::strcmp(e, "0") != 0;
	}();
	return on;
}

Headset::Headset(Vr::HeadsetSource& source, KytyLink::HostPads& pads, const std::string& name, bool controllers)
    : m_source(source), m_pads(pads), m_facts {.name = name, .eye = {}, .says_worn = true, .vibrates = true, .spreads_out = true}, m_with_controllers(controllers) {
	(void)Vr::HeadsetCame(m_source, m_facts);
}

Headset::~Headset() {
	Vr::HeadsetGone(m_source);
}

void Headset::Look() {
	if (!Vr::HeadsetCame(m_source, m_facts)) {
		return; // the title has another one
	}
	const auto            now = NowUs();
	KytyLink::HostHeadset headset;
	const bool            said = m_pads.Look(now, headset);
	if (!KeepsUnseen()) {
		headset.state.hands_are.reset();
	}
	// Its controllers: the first pad that is described by a profile.
	KytyLink::HostPad     pad;
	Vr::VrControllerInput hands[2];
	const int             up     = Controller::PadProfiles::HandAngle(Controller::HeadsetPadId());
	uint8_t               number = m_with_controllers ? 0 : KytyLink::MAX_PADS;
	for (; number < KytyLink::MAX_PADS; number++) {
		if (m_pads.Look(now, number, pad) && m_hands.Step(now / 1000, pad, headset.state, hands, Vr::TheHandPoseRule(), static_cast<float>(up))) {
			break;
		}
	}
	const bool controllers = number < KytyLink::MAX_PADS;
	if (!controllers) {
		m_hands.Gone();
	} else if (pad.described != m_described) {
		m_described = pad.described;
		const auto& about = pad.about;
		const auto  grips = [&about](size_t hand) {
			using enum KytyLink::GripKind;
			return about.hand_grips[hand] == TwoStages ? "two stages" : about.hand_grips[hand] == Value ? "a pull" : about.hand_grips[hand] == Click ? "a press" : "not said";
		};
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the headset's controllers: {} ({}), buttons {:#x} and {:#x}, feel fingers at {:#x} and {:#x}, grips: {}, {}\n", about.name.data(), ProfileName(pad),
		                                      about.hand_buttons[0], about.hand_buttons[1], about.hand_feels[0], about.hand_feels[1], grips(0), grips(1)));
	}
	auto&             g       = Vr::Shared();
	const std::string kind    = controllers ? ProfileName(pad) : std::string {};
	bool              others  = false;
	uint32_t          read    = 0;
	uint64_t          read_us = 0;
	{
		const auto&     s = headset.state;
		std::lock_guard lock(g.input_mutex);
		if (said) {
			g.state_ms        = std::max(g.state_ms, Vr::HeadsetNowMs() - std::min<uint64_t>(headset.age_us / 1000, 60000));
			g.head            = PoseOf(s.head);
			g.origin_in_stage = PoseOf(s.seat_in_room);
			g.gaze            = s.gaze ? Vr::VrGaze {true, {(*s.gaze)[0], (*s.gaze)[1], (*s.gaze)[2]}} : Vr::VrGaze {};
			g.state           = s.number;
			g.worn            = s.worn;
			if (s.lenses) {
				const auto& l        = *s.lenses;
				const float left[4]  = {l.out, l.in, l.top, l.bottom};
				const float right[4] = {l.in, l.out, l.top, l.bottom};
				(void)Vr::CombineEyes(left, right, l.eye_offset_m * 2.0f, g.optics);
			}
		}
		g.recentred += m_first ? 0 : headset.recentred - m_recentred; // (the session counts on from one app to the next)
		m_recentred = headset.recentred;
		m_first     = false;
		g.input[0]  = hands[0];
		g.input[1]  = hands[1];
		others      = controllers && kind != g.hands_kind;
		g.hands_kind = kind;
		read        = g.read;
		read_us     = g.read_us;
		g.heard     = controllers ? pad.heard_us : 0;
		g.come_back.Step(g.input); // (it is not new after a gap: a throttle held through it is still held)
		Vr::SenseButtons(g.input);
		g.input[0].at_ms = g.input[1].at_ms = g.clock.Step(g.state_ms);
		if (said) {
			g.motion.Step(g.state, g.state_ms, g.head, g.input, g.origin_in_stage);
		}
		Controller::g_headset_vibration_port.store(hands[0].connected || hands[1].connected, std::memory_order_relaxed);
	}
	if (others) { // (the pad may be there already, with the settings of those before)
		Controller::HeadsetHandsChanged();
	}
	if (controllers && read != m_read) { // (it changes here alone what there is to read: none is missed)
		m_read = read;
		m_pads.WasRead(read_us, number, read);
	}
	Vr::StepHeadsetGamepad();
	if (said && headset.state.lenses) {
		Vr::KeepLenses();
	}
	if (controllers) {
		const auto            shake = Vr::ControllersShake(m_source);
		KytyLink::PadEffects effects;
		effects.haptics[0] = {.strength = shake.left, .hz = shake.left_hz};
		effects.haptics[1] = {.strength = shake.right, .hz = shake.right_hz};
		(void)m_pads.SetEffects(NowUs(), number, effects); // (the session says it again and again, and only what is new counts)
	}
}

} // namespace Libs::Link
