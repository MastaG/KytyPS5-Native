#include "graphics/presentation/link/headset.h"

#include "common/logging/log.h"
#include "graphics/presentation/headsetGamepad.h"
#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/linkStatus.h"
#include "libs/padPorts.h"
#include "transport/sleeper.h"

#include <chrono>
#include <pthread.h>

namespace Libs::Link {

using KytyLink::NowUs;

Headset::Headset(KytyLink::HostPads& pads): m_pads(pads) {
	Vr::Shared().running = true;
	m_thread             = std::thread([this] { Main(); });
}

Headset::~Headset() {
	{
		std::lock_guard lock(m_mutex);
		m_run = false;
	}
	m_wake.notify_all();
	m_thread.join();
	auto& g = Vr::Shared();
	{
		std::lock_guard lock(g.input_mutex);
		g.running   = false;
		g.worn      = false;
		g.come_back = {};
		g.input[0] = g.input[1] = {};
		g.head                  = {};
		g.gaze                  = {};
		g.shake                 = {}; // (an app that comes back must not shake with what the title set before)
		Controller::g_headset_vibration_port.store(false, std::memory_order_relaxed);
	}
	Vr::StepHeadsetGamepad(); // (lets go of everything)
}

void Headset::News() {
	{
		std::lock_guard lock(m_mutex);
		m_news = true;
	}
	m_wake.notify_one();
}

void Headset::Main() {
	(void)pthread_setname_np(pthread_self(), "KytyLink pads");
	std::unique_lock lock(m_mutex);
	while (m_run) {
		// (without news, too: what was held ends when an app is silent for a second, and a motor runs out)
		m_wake.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_news || !m_run; });
		m_news = false;
		lock.unlock();
		Look();
		lock.lock();
	}
}

void Headset::Look() {
	const auto            now = NowUs();
	KytyLink::HostHeadset headset;
	const bool            said = m_pads.Look(now, headset);
	// Its controllers: the first pad that is described by a profile.
	KytyLink::HostPad     pad;
	Vr::VrControllerInput hands[2];
	uint8_t               number = 0;
	for (; number < KytyLink::MAX_PADS; number++) {
		if (m_pads.Look(now, number, pad) && m_hands.Step(now / 1000, pad, headset.state, hands)) {
			break;
		}
	}
	const bool controllers = number < KytyLink::MAX_PADS;
	if (!controllers) {
		m_hands.Gone();
	} else if (pad.described != m_described) {
		m_described = pad.described;
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the headset's controllers: {} ({})\n", pad.about.name.data(), ProfileName(pad)));
	}
	auto& g = Vr::Shared();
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
		g.come_back.Step(g.input); // (it is not new after a gap: a throttle held through it is still held)
		Vr::SenseButtons(g.input);
		g.input[0].at_ms = g.input[1].at_ms = g.clock.Step(g.state_ms);
		Controller::g_headset_vibration_port.store(hands[0].connected || hands[1].connected, std::memory_order_relaxed);
	}
	Vr::StepHeadsetGamepad();
	if (said && headset.state.lenses) {
		Vr::KeepLenses();
	}
	if (controllers) {
		const auto            shake = Vr::ControllersShake();
		KytyLink::PadEffects effects;
		effects.haptics[0] = {.strength = shake.left, .hz = shake.left_hz};
		effects.haptics[1] = {.strength = shake.right, .hz = shake.right_hz};
		(void)m_pads.SetEffects(NowUs(), number, effects); // (the session says it again and again, and only what is new counts)
	}
}

} // namespace Libs::Link
