#include "graphics/presentation/link/host.h"

#include "common/logging/log.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/link/homeAddress.h"
#include "graphics/presentation/link/overlayEnd.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/sound.h"
#include "libs/audioHeadphones.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <pthread.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace Libs::Link {

namespace {

constexpr int LISTEN_AGAIN_MS = 3000; // the network may come up later than the title, or the title before may still be ending
constexpr int SEND_AWAY_MS    = 5000; // an app that comes back at once although there can be no pictures for it

std::string AddressName(const KytyLink::Address& address) {
	return KytyLink::AddressText(address).data();
}

} // namespace

Host::Host(Graphics::GraphicContext& graphics, Settings settings)
    : m_graphics(graphics), m_settings(std::move(settings)), m_pairing(m_settings), m_pictures(graphics, m_session, m_settings) {
	Lack lack;
	if (Listen(lack)) {
		Say({});
		return;
	}
	Say(lack);
	std::lock_guard lock(m_mutex);
	m_working = true;
	m_worker  = std::thread([this] { Work(); });
}

void Host::End(bool goes_on) {
	bool listening = false;
	{
		std::lock_guard lock(m_mutex);
		if (std::exchange(m_over, true)) {
			return;
		}
		listening = m_listening;
	}
	m_wake.notify_all();
	m_pictures.Wake();
	if (listening) { // first of all, for the worker may have to wait for the GPU
		KytyLink::Close word {.reason = KytyLink::CloseReason::TitleEnded};
		if (goes_on) { // (the protocol has no word for it. After this one an app tries again, as after a lost connection, but at once)
			word.reason = KytyLink::CloseReason::Broken;
			std::string_view("The title goes on").copy(word.text.data(), word.text.size() - 1);
		}
		m_session.End(word);
	}
	if (m_worker.joinable()) { // (nobody begins another one now)
		m_worker.join();
	}
	m_session.End(); // it may just have begun to listen
	m_announcer.End();
	m_pairing.End();
	m_pictures.End();
}

bool Host::Listen(Lack& lack) {
	if (!Coder::IsThere(lack.log)) {
		lack.menu = "No PyroWave";
		return false;
	}
	KytyLink::HostSettings settings;
	if (m_settings.at.empty()) {
		settings.doors = HomeAddresses(m_settings.port);
	} else if (KytyLink::Address at; KytyLink::ReadAddress((m_settings.at + ":" + std::to_string(m_settings.port)).c_str(), at)) {
		settings.doors[at.family == KytyLink::Family::V6 ? 1 : 0] = at;
	}
	if (settings.doors[0].family == KytyLink::Family::None && settings.doors[1].family == KytyLink::Family::None) {
		lack = {"No home network", "this machine has no address in a home network"};
		return false;
	}
	(void)gethostname(settings.name.data(), settings.name.size() - 1);
	if (!m_pairing.Begin(settings.name.data(), lack.log)) {
		lack.menu = "Files unusable";
		return false;
	}
	if (!ReadSecret(m_settings, settings.secret, lack.log)) {
		lack.menu = "Secret file unusable";
		return false;
	}
	settings.pairing      = &m_pairing.Library();
	settings.tell         = Told;
	settings.tell_context = this;
	KytyLink::Error error;
	if (!m_session.Begin(settings, m_pictures.Offer(), error)) {
		lack = {fmt::format("Port {}", m_settings.port), error.Text()};
		return false;
	}
	SayWhere(settings.name.data());
	std::lock_guard lock(m_mutex);
	m_listening = true;
	m_secret    = settings.secret.Is();
	return true;
}

void Host::SayWhere(const char* name) {
	KytyLink::AnnouncerSettings settings {.key = m_pairing.Library().Shown(), .doors = {m_session.Door(0), m_session.Door(1)}};
	KytyLink::Error             error;
	std::string_view(name).copy(settings.name.data(), settings.name.size() - 1);
	settings.port = settings.doors[settings.doors[0].family != KytyLink::Family::None ? 0 : 1].port; // (it is the same)
	if (!m_settings.tells_at.empty()) {
		if (!KytyLink::ReadAddress(m_settings.tells_at.c_str(), settings.only)) {
			error.Set("KYTY_KYTYLINK_TELLS_AT is no address with a port");
		}
	} else if (!m_settings.at.empty()) {
		return; // nobody in the home network could come there
	}
	if (error.Any() || !m_announcer.Begin(settings, error)) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: apps do not find this machine by themselves, only by its address: {}\n", error.Text()));
	}
}

void Host::Say(const Lack& lack) {
	bool other = false;
	{
		std::lock_guard lock(m_mutex);
		other  = m_lack.log != lack.log || lack.log.empty();
		m_lack = lack;
	}
	if (!other) {
		return;
	}
	Vr::g_link_revision++;
	if (!lack.log.empty()) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: not running: {}\n", lack.log));
		return;
	}
	std::string at;
	for (size_t i = 0; i < 2; i++) {
		if (const auto door = m_session.Door(i); door.family != KytyLink::Family::None) {
			at += (at.empty() ? "" : " and ") + AddressName(door);
		}
	}
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: ready at {}\n", at));
}

Vr::LinkStatus Host::Status() {
	using Kind = Vr::LinkStatus::Kind;
	std::lock_guard lock(m_mutex);
	if (!m_lack.log.empty()) {
		return {Kind::NotRunning, m_lack.menu};
	}
	return m_connection != 0 ? Vr::LinkStatus {Kind::Connected, m_app} : Vr::LinkStatus {Kind::Ready, {}};
}

// ---- The session's threads

void Host::Told(void* self, KytyLink::HostNews what) {
	auto& host = *static_cast<Host*>(self);
	if (what == KytyLink::HostNews::App) {
		host.AppNews();
	} else {
		host.News();
	}
}

void Host::AppNews() {
	const auto status = m_session.Status();
	{
		std::lock_guard lock(m_mutex);
		m_connection = status.connection;
		m_app        = Vr::LinkAppName(status.app.name.data());
		m_pairing.BySecret(m_connection == 0 || status.device ? "" : m_app.empty() ? "No name" : m_app);
		if (m_connection != 0 && !m_working && !m_over) {
			if (m_worker.joinable()) {
				m_worker.join(); // (it has let go of the lock for the last time: this does not wait)
			}
			m_working = true;
			m_worker  = std::thread([this] { Work(); });
		}
	}
	m_wake.notify_all();
	m_pictures.Wake();
	Vr::g_link_revision++;
}

void Host::News() {
	std::lock_guard lock(m_parts_mutex);
	if (m_pads != nullptr) {
		m_pads->News();
	}
}

// ---- The app's thread

bool Host::Pause(int ms) {
	std::unique_lock lock(m_mutex);
	return !m_wake.wait_for(lock, std::chrono::milliseconds(ms), [this] { return m_over; });
}

void Host::Work() {
	(void)pthread_setname_np(pthread_self(), "KytyLink");
	for (bool listening = [this] {
		     std::lock_guard lock(m_mutex);
		     return m_listening;
	     }();
	     !listening;) {
		Lack lack;
		if (!Pause(LISTEN_AGAIN_MS)) {
			break;
		}
		listening = Listen(lack);
		Say(lack);
	}
	while (true) {
		const auto status = m_session.Status(); // (before the lock: a change after it is told, and then m_connection is another)
		{
			std::lock_guard lock(m_mutex);
			if (m_over || m_connection == 0) {
				m_working = false;
				return;
			}
			if (status.connection != m_connection) {
				continue;
			}
		}
		Serve(status);
	}
}

void Host::Serve(const KytyLink::HostStatus& status) {
	const auto& app  = status.app;
	const auto  gone = [&, number = status.connection] {
		std::lock_guard lock(m_mutex);
		return m_over || m_connection != number;
	};
	const std::string name = Vr::LinkAppName(app.name.data());
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' connected: {}x{}{}, {} pictures a second{}{}\n", name, status.agreed.width, status.agreed.height,
	                                      status.agreed.eyes ? " for both eyes" : "", status.agreed.rate / 1000, status.agreed.sound ? ", sound" : "", app.head ? ", a headset" : ""));
	Vr::g_link_revision++;
	m_pictures.Open(status.connection, app, status.agreed);
	{
		std::shared_ptr<Vr::HeadsetOverlay> overlay = m_settings.menu && (!app.head || Vr::HeadsetHasMenu()) ? std::make_shared<Vr::HeadsetOverlay>(m_graphics, std::make_unique<OverlayEnd>(m_session, app.head)) : nullptr;
		std::unique_ptr<Pads>               pads = std::make_unique<Pads>(m_session.Pads(), app.head ? &m_headsets : nullptr, name, m_settings.pads);
		std::lock_guard                     lock(m_parts_mutex);
		m_overlay = std::move(overlay);
		m_pads    = std::move(pads);
	}
	std::optional<Sound> sound;
	const auto           heard = [this, head = app.head] { return !head || Vr::HeadsetWorn(m_headsets); };
	if (status.agreed.sound) {
		sound.emplace(heard, [this](std::span<const uint8_t> samples) { m_session.SendSound(samples); });
	}
	std::string why;
	auto        served = PictureSource::Served::Nothing;
	while (!gone()) {
		if (sound && app.head) { // (a title that asks is told headphones)
			if (const bool on = heard(); on != Audio::Headphones::g_headset) {
				Audio::Headphones::SetHeadset(on);
			}
		}
		served = m_pictures.Serve(why);
		if (served == PictureSource::Served::CannotCode || served == PictureSource::Served::NoRoom) {
			break;
		}
	}
	if (!why.empty() && !gone()) {
		KytyLink::Close word {.reason = served == PictureSource::Served::NoRoom ? KytyLink::CloseReason::NoRoom : KytyLink::CloseReason::Other};
		why.copy(word.text.data(), word.text.size() - 1);
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' is sent away: {}\n", name, why));
		m_session.SendAway(word);
	}
	// First what the threads that draw and play may still use, then its memory.
	sound.reset();
	Audio::Headphones::SetHeadset(false);
	std::shared_ptr<Vr::HeadsetOverlay> overlay;
	std::unique_ptr<Pads>               pads;
	{
		std::lock_guard lock(m_parts_mutex);
		overlay.swap(m_overlay);
		pads.swap(m_pads);
	}
	if (overlay != nullptr) {
		overlay->Stop();
	}
	pads.reset();
	m_pictures.Close();
	Vr::g_link_revision++;
	const auto after = m_session.Status();
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' is gone{}\n", name, after.connection == 0 && after.last.text[0] != '\0' ? fmt::format(": {}", after.last.text.data()) : ""));
	if (!why.empty()) { // it would come back at once
		(void)Pause(SEND_AWAY_MS);
	}
}

bool Host::Unpair(const std::string& id) {
	std::string why;
	const bool  ok = m_pairing.Unpair(id, why); // (the session sends it away when it is here)
	if (!ok) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: a device could not be unpaired: {}\n", why));
	}
	return ok;
}

NewDevices Host::New() const {
	auto            now = m_pairing.New();
	std::lock_guard lock(m_mutex);
	now.secret = m_secret;
	return now;
}

std::shared_ptr<Vr::HeadsetOverlay> Host::Overlay() {
	std::lock_guard lock(m_parts_mutex);
	return m_overlay;
}

} // namespace Libs::Link
