#include "graphics/presentation/link/pads.h"

#include "common/logging/log.h"
#include "graphics/presentation/linkStatus.h"
#include "libs/controller.h"
#include "transport/sleeper.h"

#include <chrono>
#include <pthread.h>
#include <utility>

namespace Libs::Link {

Pads::Pads(KytyLink::HostPads& pads, Vr::HeadsetSource* headset, const std::string& name, bool controllers, uint32_t connection, const PlayerChoice& chosen, std::function<void()> no_place,
           std::function<void(int player)> plays)
    : m_pads(pads), m_controllers(controllers), m_connection(connection), m_chosen(chosen), m_no_place(std::move(no_place)), m_plays(std::move(plays)) {
	if (headset != nullptr) {
		m_headset.emplace(*headset, pads, name, controllers);
	}
	m_thread = std::thread([this] { Main(); });
}

Pads::~Pads() {
	{
		std::lock_guard lock(m_mutex);
		m_run = false;
	}
	m_wake.notify_all();
	m_thread.join();
	for (auto& seat: m_seats) {
		Leave(seat);
	}
}

void Pads::News() {
	if (!m_headset) {
		return; // (what is pressed does not go this way, and a pad that comes or goes is seen soon enough)
	}
	{
		std::lock_guard lock(m_mutex);
		m_news = true;
	}
	m_wake.notify_one();
}

void Pads::Main() {
	(void)pthread_setname_np(pthread_self(), "KytyLink pads");
	std::unique_lock lock(m_mutex);
	while (m_run) {
		// (without news, too: what was held on a headset's controllers ends when an app is silent for a second, and a motor runs out)
		m_wake.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_news || !m_run; });
		m_news = false;
		lock.unlock();
		Look();
		if (m_headset) {
			m_headset->Look();
		}
		lock.lock();
	}
}

void Pads::Look() {
	const auto        now = KytyLink::NowUs();
	KytyLink::HostPad pad;
	const auto        choice = m_chosen.Now();
	const bool        ours   = m_chosen.Connection() == m_connection; // (else the next app is there, and this one ends in a moment)
	if (ours && choice.number != std::exchange(m_choice, choice.number)) {
		Controller::AppPlayer(choice.player, choice.number);
		Controller::PadChosen(); // (those that come from now on ask by themselves)
	}
	for (uint8_t number = 0; m_controllers && number < KytyLink::MAX_PADS; number++) {
		auto& seat = m_seats[number];
		// (a headset's controllers are the headset's business)
		if (!m_pads.Look(now, number, pad) || (m_headset && pad.about.profile[0] != '\0')) {
			Leave(seat);
			continue;
		}
		if (seat.pad != nullptr && seat.plugged == pad.plugged && seat.described == pad.described) {
			continue;
		}
		const auto kind = KindOf(pad.about);
		if (seat.pad != nullptr && seat.plugged == pad.plugged && seat.kind == kind) {
			seat.described = pad.described;
			seat.pad->Is(pad.about);
			Controller::PadPartsChanged();
			continue;
		}
		Leave(seat);
		auto made = std::make_shared<AppPad>(m_pads, number, pad, &m_chosen, m_no_place);
		if (!seat.plug.Plug(kind, made, std::exchange(seat.met, pad.plugged) != pad.plugged)) {
			continue; // (SDL has no pads: asked again)
		}
		seat.pad       = std::move(made);
		seat.kind      = kind;
		seat.plugged   = pad.plugged;
		seat.described = pad.described;
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: controller {} is the app's: {} ({:04x}:{:04x})\n", seat.plug.Id(), Vr::LinkAppName(kind.name.c_str()), kind.vendor, kind.product));
	}
	if (ours) {
		m_plays(Controller::AppPlays(choice.player, choice.number));
	}
}

void Pads::Leave(Seat& seat) {
	if (seat.pad != nullptr) {
		seat.pad->Over();
		seat.plug.Unplug();
		seat.pad.reset();
	}
}

} // namespace Libs::Link
