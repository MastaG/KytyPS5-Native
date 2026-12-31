#include "link_steam/appPads.h"

#include "transport/sleeper.h"

#include <algorithm>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace Libs::LinkSteam {

using KytyLink::NowUs;

namespace {

constexpr uint64_t READ_US  = 10000;  // between two looks whether Steam reads a new one
constexpr uint64_t LOOKS_US = 100000; // also without news: a pad that says nothing any more lets go of everything, and a vibration has its end

} // namespace

AppPads::AppPads(KytyLink::HostPads& pads, Maker maker): m_pads(pads), m_maker(std::move(maker)), m_wake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)), m_thread([this] { Main(); }) {}

AppPads::~AppPads() {
	m_over = true;
	News();
	m_thread.join();
	m_all = {};
	close(m_wake);
}

void AppPads::News() {
	(void)eventfd_write(m_wake, 1);
}

void AppPads::Main() {
	(void)pthread_setname_np(pthread_self(), "KytyLinkPads");
	while (!m_over) {
		const uint64_t      due = Step(NowUs());
		std::vector<pollfd> wait {{m_wake, POLLIN, 0}};
		for (const auto& one: m_all) {
			if (one && one->out != nullptr && one->out->Handle() >= 0) {
				wait.push_back({one->out->Handle(), POLLIN, 0});
			}
		}
		const uint64_t now = NowUs();
		(void)poll(wait.data(), wait.size(), due > now ? static_cast<int>((due - now + 999) / 1000) : 0);
		eventfd_t many = 0;
		(void)eventfd_read(m_wake, &many); // before the next look, so that no news is lost
	}
}

uint64_t AppPads::Step(uint64_t now_us) {
	uint64_t due = now_us + LOOKS_US;
	for (uint8_t number = 0; number < m_all.size(); number++) {
		auto&             one = m_all[number];
		KytyLink::HostPad pad;
		const bool        is = m_pads.Look(now_us, number, pad) && pad.about.profile[0] == '\0';
		if (one && (!is || one->plugged != pad.plugged)) {
			one.reset();
		}
		if (!is) {
			continue;
		}
		if (!one) {
			one.emplace();
			one->plugged = pad.plugged;
		}
		if (m_maker && !one->tried && std::ranges::count_if(m_all, [](const auto& o) { return o && o->out != nullptr; }) < static_cast<std::ptrdiff_t>(MOST)) {
			one->tried = true;
			one->out   = m_maker();
			m_failed   = m_failed || one->out == nullptr;
		}
		if (one->out == nullptr) {
			continue;
		}
		one->steps.Take(pad.state);
		const bool read = one->out->IsRead(now_us);
		if (read) {
			one->out->Send(one->steps.Step(now_us));
			m_pads.WasRead(now_us, number, pad.heard_us);
		}
		if (const auto motors = one->out->Hear(now_us); motors != std::exchange(one->motors, motors)) {
			(void)m_pads.SetEffects(now_us, number, {.low_motor = motors.low, .high_motor = motors.high});
		}
		due = std::min(due, read ? one->steps.Due() : now_us + READ_US);
	}
	return due;
}

} // namespace Libs::LinkSteam
