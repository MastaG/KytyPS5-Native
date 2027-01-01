#include "graphics/presentation/link/host.h"

#include "common/liveFlags.h"
#include "common/logging/log.h"
#include "common/emulatorConfig.h"
#include "graphics/presentation/gameMenu.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/link/homeAddress.h"
#include "graphics/presentation/link/overlayEnd.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/sound.h"
#include "graphics/presentation/menuPause.h"
#include "graphics/presentation/vrr.h"
#include "libs/audioHeadphones.h"
#include "libs/controller.h"
#include "libs/hdrCalibrationStore.h"
#include "loader/systemContent.h"
#include "protocol/text.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <pthread.h>
#include <string_view>
#include <unistd.h>
#include <utility>

namespace Libs::Link {

namespace HdrCal = Libs::SystemService::HdrCalibration;

namespace {

constexpr int LISTEN_AGAIN_MS = 3000; // the network may come up later than the title, or the title before may still be ending. Or an address is gone for a moment
constexpr uint64_t LOOK_US    = 1000000; // at why it is not in full colour
constexpr int SEND_AWAY_MS    = 5000; // an app that comes back at once although there can be no pictures for it

// Why an app that wants full colour gets 4:2:0, for the log; null: nothing to be said, or PictureSource says it.
const char* WhyHalf(KytyLink::HalfColour why) {
	switch (why) {
		case KytyLink::HalfColour::Bitrate: return "the bitrate that is set there is too low for it";
		case KytyLink::HalfColour::Network: return "the network is too slow for it. It is tried again from time to time";
		case KytyLink::HalfColour::Room: return "the app has no memory for such large pictures";
		case KytyLink::HalfColour::Size: return "the picture is too large for it";
		case KytyLink::HalfColour::Eyes: return "both eyes always go out so";
		default: return nullptr;
	}
}

KytyLink::Attach TitleHere(bool goes_on) {
	KytyLink::Attach title {.goes_on = goes_on};
	std::string      id, name;
	Loader::SystemContentParamSfoGetString("TITLE_ID", &id);
	Loader::SystemContentParamSfoGetString("TITLE", &name);
	id.copy(title.title.data(), title.title.size() - 1);
	if (!KytyLink::IsTitleId(title.title)) { // (a program that somebody has made himself)
		title.title = {};
		std::string_view("UNKNOWN").copy(title.title.data(), title.title.size() - 1);
	}
	(void)KytyLink::PlainText({reinterpret_cast<const uint8_t*>(name.data()), name.size()}, title.name);
	return title;
}

std::string AddressName(const KytyLink::Address& address) {
	return KytyLink::AddressText(address).data();
}

// For the service.
KytyLink::Ending EndingOf(Ends how) {
	using KytyLink::RunEnd;
	switch (how) {
		case Ends::NotKnown: break;
		case Ends::GoesOn: return {.goes_on = true};
		case Ends::Quit: return {.why = RunEnd::Quit};
		case Ends::Outside: return {.why = RunEnd::Stopped};
		case Ends::Failed: return {.why = RunEnd::Crashed};
	}
	return {.why = RunEnd::Unknown};
}

} // namespace

Host::Host(Graphics::GraphicContext& graphics, Settings settings)
    : m_graphics(graphics), m_settings(std::move(settings)),
      m_at(m_settings, TitleHere(m_settings.goes_on), {.settle = [this](AtService::State) { return Settle(); }, .now = [this] { return GoesOn(); }, .leave = [] { Graphics::ExitGame(); }}),
      m_pictures(graphics, m_session, m_settings), m_watch(m_settings.at.empty() ? WatchHome() : -1) {
	if (m_watch < 0 && m_settings.at.empty()) {
		Log::WriteToConsoleAndLog("KytyLink: another address of this machine is not noticed before the next title: the system does not say it\n");
	}
	m_at.Begin();
	if (IsAtService()) { // (its thread does the rest: Settle)
		return;
	}
	Lack            lack;
	std::lock_guard doors(m_door_mutex);
	if (Listen(lack)) {
		Say({});
		return;
	}
	Say(lack);
	if (lack.lasts) {
		return;
	}
	std::lock_guard lock(m_mutex);
	BeginWork();
}

Host::~Host() {
	End();
	if (m_watch >= 0) {
		close(m_watch);
	}
}

void Host::End(Ends how) {
	VideoOut::Vrr::g_app_hz = 0;
	{
		std::lock_guard lock(m_mutex);
		if (std::exchange(m_over, true)) {
			return;
		}
	}
	m_wake.notify_all();
	m_pictures.Wake();
	if (std::lock_guard doors(m_door_mutex); std::exchange(m_begun, false)) { // first of all, for the worker may have to wait for the GPU
		KytyLink::Close word {.reason = KytyLink::CloseReason::TitleEnded};
		if (how == Ends::GoesOn) { // (the protocol has no word for it. After this one an app tries again, as after a lost connection, but at once)
			word.reason = KytyLink::CloseReason::Broken;
			std::string_view("The title goes on").copy(word.text.data(), word.text.size() - 1);
		}
		m_session.End(word);
	}
	if (m_worker.joinable()) { // (nobody begins another one now)
		m_worker.join();
	}
	m_announcer.End();
	{
		std::lock_guard doors(m_door_mutex);
		DropPairing();
	}
	m_at.End(EndingOf(how));
	m_pictures.End();
}

bool Host::Listen(Lack& lack) {
	if (!Coder::IsThere(lack.log)) {
		lack.menu  = "No PyroWave";
		lack.lasts = true;
		return false;
	}
	if (!m_settings.wrong.empty()) {
		lack = {"Wrong " + m_settings.wrong.substr(0, m_settings.wrong.find('=')), m_settings.wrong, true};
		return false;
	}
	KytyLink::HostSettings settings;
	(void)gethostname(settings.name.data(), settings.name.size() - 1);
	settings.players      = {.last = m_settings.pads ? uint8_t {2} : uint8_t {1}, .watch = m_settings.pads};
	settings.service      = &m_at.Library();
	settings.tell         = Told;
	settings.tell_context = this;
	const bool at_service = IsAtService();
	if (std::string none; !ReadSecret(m_settings, settings.secret, at_service ? none : lack.log) && !at_service) {
		lack.menu = "Secret file unusable";
		return false;
	}
	std::shared_ptr<Pairing> pairing;
	if (!at_service) {
		settings.doors = m_settings.at.empty() ? HomeAddresses(m_settings.port) : OnlyAt(m_settings.at, m_settings.port);
		if (!m_settings.at.empty() && settings.doors == decltype(settings.doors) {}) {
			lack = {"Wrong KYTY_KYTYLINK_AT", "KYTY_KYTYLINK_AT=" + m_settings.at + ": no address", true};
			return false;
		}
		if (settings.doors[0].family == KytyLink::Family::None && settings.doors[1].family == KytyLink::Family::None) {
			lack = {"No home network", "this machine has no address in a home network"};
			return false;
		}
		if (pairing = Own(); pairing == nullptr) {
			pairing = std::make_shared<Pairing>(m_settings);
			if (m_watch >= 0) {
				pairing->AlsoWaitFor(m_watch, [this] { HomeNews(); });
			}
			if (!pairing->Begin(settings.name.data(), lack.log)) {
				lack.menu = "Files unusable";
				return false;
			}
			{
				std::lock_guard lock(m_mutex);
				pairing->BySecret(m_by_secret);
			}
			std::lock_guard lock(m_pairing_mutex);
			m_pairing = pairing;
		}
		settings.pairing = &pairing->Library();
	}
	KytyLink::Error error;
	if (!(m_begun ? m_session.Listen(settings.doors, settings.pairing, error) : m_session.Begin(settings, m_pictures.Offer(), error))) {
		lack = {fmt::format("Port {}", m_settings.port), error.Text()};
		return false;
	}
	m_begun = true;
	if (at_service) {
		m_announcer.End();
		DropPairing();
	} else {
		SayWhere(settings.name.data());
	}
	std::lock_guard lock(m_mutex);
	m_listening = true;
	m_doors     = settings.doors;
	m_secret    = settings.secret.Is();
	return true;
}

// The app that is there stays: only the doors are others.
bool Host::Settle() {
	std::lock_guard doors(m_door_mutex);
	{
		std::lock_guard lock(m_mutex);
		if (m_over) {
			return true;
		}
	}
	if (IsAtService() && Own() == nullptr && m_begun) {
		return true; // (it has none already. It was gone for a moment)
	}
	m_announcer.End();
	Lack       lack;
	const bool listens = Listen(lack);
	if (!listens) {
		std::lock_guard lock(m_mutex);
		m_listening = false;
	}
	Say(lack);
	return listens || lack.lasts;
}

void Host::DropPairing() {
	std::shared_ptr<Pairing> gone;
	{
		std::lock_guard lock(m_pairing_mutex);
		gone.swap(m_pairing);
	}
	if (gone != nullptr) {
		gone->End();
	}
}

std::shared_ptr<Pairing> Host::Own() const {
	std::lock_guard lock(m_pairing_mutex);
	return m_pairing;
}

KytyLink::TitleNow Host::GoesOn() {
	static const bool asked = [] { // (the run script's: this start is for a headset)
		const char* on = std::getenv("KYTYPS5_PLAY_ON");
		return on != nullptr && std::string_view(on) == "headset";
	}();
	const bool      headset = Config::VrEnabled() && (asked || !Vr::HeadsetName().empty());
	const auto      second  = !m_settings.pads ? KytyLink::PlaceTwo::NotOffered : Config::VrEnabled() ? KytyLink::PlaceTwo::InVr : Controller::IsPlayerConnected(1) ? KytyLink::PlaceTwo::Taken : KytyLink::PlaceTwo::Free;
	std::lock_guard lock(m_mutex);
	return {.step = Vr::g_title_draws ? KytyLink::RunStep::Running : KytyLink::RunStep::Loading, .takes_app = m_listening && !m_over, .headset = headset, .second = second, .watch = m_settings.pads};
}

void Host::HomeNews() {
	TakeHomeNews(m_watch);
	std::unique_lock lock(m_mutex);
	const auto       doors = m_doors;
	if (!m_listening || IsAtService()) { // (then the worker looks anyway, or it is not ours to know)
		return;
	}
	lock.unlock();
	if (StillRight(doors, HomeCards())) {
		return;
	}
	lock.lock();
	m_moved = true;
	if (!m_over) {
		BeginWork();
	}
}

void Host::ListenAnew() {
	std::lock_guard door(m_door_mutex);
	{
		std::unique_lock lock(m_mutex);
		if (m_listening && IsAtService()) {
			m_moved = false;
			return;
		}
		if (m_over || m_connection != 0) { // (whoever is connected stays: his address may be the one that is still there, and else he is lost soon)
			return;
		}
		if (m_listening) {
			m_moved          = false;
			const auto doors = m_doors;
			lock.unlock();
			if (StillRight(doors, HomeCards())) { // it was for a moment
				return;
			}
			lock.lock();
			if (m_over || m_connection != 0) {
				m_moved = true;
				return;
			}
			m_listening = false;
			lock.unlock();
			Log::WriteToConsoleAndLog("KytyLink: this machine has other addresses in the home network now\n");
			KytyLink::Close word {.reason = KytyLink::CloseReason::Broken}; // for one that has come just now: it tries again
			std::string_view("Another address").copy(word.text.data(), word.text.size() - 1);
			m_session.End(word);
			m_begun = false;
			m_announcer.End();
		}
	}
	Lack lack;
	(void)Listen(lack);
	Say(lack);
}

void Host::SayWhere(const char* name) {
	KytyLink::AnnouncerSettings settings {.key = Own()->Library().Shown(), .doors = {m_session.Door(0), m_session.Door(1)}};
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
	Log::WriteToConsoleAndLog(at.empty() ? std::string("KytyLink: ready at the service\n") : fmt::format("KytyLink: ready at {}\n", at));
}

Vr::LinkStatus Host::Status() {
	using Kind = Vr::LinkStatus::Kind;
	std::lock_guard lock(m_mutex);
	if (!m_lack.log.empty()) {
		return {Kind::NotRunning, m_lack.menu};
	}
	if (m_connection != 0) {
		return {Kind::Connected, m_app};
	}
	switch (m_at.Now()) {
		case AtService::State::Alone: break;
		case AtService::State::Attached:
			if (!m_at.HasDoor()) {
				return {Kind::NotRunning, "Service not ready"};
			}
			break;
		case AtService::State::Waits: return {Kind::NotRunning, "Service is gone"};
		case AtService::State::Off: return {Kind::NotRunning, "Switched off"};
	}
	return {Kind::Ready, {}};
}

std::optional<Figures> Host::Seen() {
	const auto status = m_session.Status();
	if (status.connection == 0) {
		return std::nullopt;
	}
	using Reason     = KytyLink::RateControl::Reason;
	const auto times = [](const std::optional<KytyLink::Times>& t) { return t ? std::optional(Times {t->middle_us, t->worst_us}) : std::nullopt; };
	const auto coded = m_pictures.Uncoded();
	Figures    f;
	f.input          = times(status.input);
	f.encode         = times(status.encode);
	f.network        = times(status.network);
	f.kbit           = status.kbit;
	f.quality        = status.quality;
	f.short_of       = status.why == Reason::AsAsked ? Figures::Short::No : status.why == Reason::AppRoom ? Figures::Short::Device : status.why == Reason::HostRoom ? Figures::Short::Game : Figures::Short::Network;
	f.reason         = status.rate;
	f.dropped        = {.uncoded = coded.last_second, .left_out = status.left_out, .crowded = status.crowded};
	f.dropped_in_all = {.uncoded = coded.in_all, .left_out = status.in_all.left_out, .crowded = status.in_all.crowded, .lost = status.in_all.lost, .late = status.in_all.late};
	f.spare          = status.spare;
	f.spare_in_all   = status.in_all.spare;
	f.width          = status.agreed.width;
	f.height         = status.agreed.height;
	f.slow_for_full  = status.half_colour == KytyLink::HalfColour::Network;
	if (const auto& says = status.app_says) {
		f.app_says       = true;
		f.display        = times(says->display);
		f.total          = times(says->total);
		f.dropped.lost   = says->lost;
		f.dropped.late   = says->late;
		f.spare += says->spare;
		f.damaged        = says->damaged;
		f.longest_gap_us = says->longest_gap_us;
		f.sound_gaps     = says->sound_gaps;
		f.shown          = says->shown;
		if (status.agreed.eyes && says->headset) {
			f.headset = {.per_second = static_cast<uint32_t>((uint64_t {says->headset->frames} * 1000000 + says->period_us / 2) / says->period_us), .pose = times(says->headset->pose)};
		}
	}
	return f;
}

// ---- The session's threads

void Host::Told(void* self, KytyLink::HostNews what) {
	auto& host = *static_cast<Host*>(self);
	switch (what) {
		case KytyLink::HostNews::App: host.AppNews(); break;
		case KytyLink::HostNews::Covered: host.CoverNews(host.m_session.Status()); break;
		case KytyLink::HostNews::Input: host.News(); break;
	}
}

// Of an app that is gone or only watches the library never says it, so the title cannot stay paused for one. (The connection's thread, here and in AppNews.)
void Host::CoverNews(const KytyLink::HostStatus& status) {
	if (status.covered != Graphics::MenuPause::g_covered_there.exchange(status.covered)) {
		const char* const told = Graphics::MenuPause::On() ? "" : ". The title is not told: that is switched off";
		Common::Live::Stat(fmt::format("[menu] pause with a menu at the app: {}{}", status.covered ? "a menu of its system lies over the title and has its controllers" : "nothing lies over the title any more", told).c_str());
	}
}

void Host::AppNews() {
	const auto status = m_session.Status();
	CoverNews(status);
	{
		std::lock_guard lock(m_mutex);
		if (!HasNoPlace(status)) {
			Choose(status);
		}
		m_connection = status.connection;
		m_app        = Vr::LinkAppName(status.app.name.data());
		m_by_secret  = m_connection == 0 || status.device ? "" : m_app.empty() ? "No name" : m_app;
		if (const auto pairing = Own()) {
			pairing->BySecret(m_by_secret);
		}
		if (m_connection != 0 && !m_over) {
			BeginWork();
		}
	}
	if (HasNoPlace(status)) { // (it ends, whatever it was before)
		SendAway("VR game");
	}
	TellTitle();
	const uint32_t hz = status.connection != 0 && !status.app.head && m_settings.rate && !Watches() ? (status.app.rate + 500) / 1000 : 0; // (59.94 is 60)
	if (hz != VideoOut::Vrr::g_app_hz.exchange(hz) && hz != 0) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the app wants {} pictures a second at most\n", hz));
	}
	m_wake.notify_all();
	m_pictures.Refresh();
	Vr::g_link_revision++;
}

// In VR there is one player, and nothing for others to watch. The app is not offered either, but its player may have chosen before the title was in VR.
bool Host::HasNoPlace(const KytyLink::HostStatus& status) {
	return status.connection != 0 && status.app.player != 1 && Config::VrEnabled();
}

// An app that comes back after a lost connection has not chosen again, and its pads have what they had (libs/controller.cpp). One that had left has.
void Host::Choose(const KytyLink::HostStatus& status) {
	using Reason = KytyLink::CloseReason;
	if (status.connection == 0) {
		const auto& last = status.last; // (after Broken it tries again by itself, as after no word at all)
		m_left           = last.reason != Reason::Broken && (last.reason != Reason::Other || last.text[0] != '\0');
		return;
	}
	const auto& app     = status.app;
	const bool  another = status.connection != m_connection && (std::exchange(m_left, false) || app.instance == KytyLink::AppInstance {} || app.instance != m_instance);
	const bool  again   = std::exchange(m_choice, app.choice) != app.choice; // the same one, perhaps, though a pad has joined or was made to leave since
	m_instance          = app.instance;
	m_chosen.Is(app.player != 0 ? app.player : Controller::FarPad::WATCHES, another || again, status.connection);
}

void Host::SendAway(const char* why) {
	KytyLink::Close word {.reason = KytyLink::CloseReason::Busy};
	std::string_view(why).copy(word.text.data(), word.text.size() - 1);
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: the app is sent away: {}\n", why));
	m_session.SendAway(word);
}

// The title is to keep to the app's screen while that shows it in HDR, in place of what was adjusted for the TV. Before the title's first picture nobody knows what it will
// be: then the app's screen counts as well, for that is when most titles ask, and only once.
void Host::TellTitle() {
	std::lock_guard lock(m_title_mutex);
	const auto      status = m_session.Status();
	const auto&     light  = status.app.light;
	const bool      counts = status.connection != 0 && !Watches() && status.app.hdr && m_settings.hdr && light && !m_pictures.TitleIsSdr();
	HdrCal::Store::SetApp(counts ? std::optional(HdrCal::Luminance {.peak = light->Peak(), .frame = light->Frame(), .min = light->Least(), .set = true}) : std::nullopt);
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

void Host::BeginWork() {
	if (m_working) {
		return;
	}
	if (m_worker.joinable()) {
		m_worker.join(); // (it has let go of the lock for the last time: this does not wait)
	}
	m_working = true;
	m_worker  = std::thread([this] { Work(); });
}

void Host::Work() {
	(void)pthread_setname_np(pthread_self(), "KytyLink");
	while (true) {
		const auto status = m_session.Status(); // (before the lock: a change after it is told, and then m_connection is another)
		bool       serve  = false;
		{
			std::lock_guard lock(m_mutex);
			if (m_over || (m_connection == 0 && (m_listening ? !m_moved : m_lack.lasts))) {
				m_working = false;
				return;
			}
			serve = m_connection != 0;
			if (serve && status.connection != m_connection) {
				continue;
			}
		}
		if (serve) {
			Serve(status);
		} else if (Pause(LISTEN_AGAIN_MS)) {
			ListenAnew();
		}
	}
}

static void SetHeadsetApp(Vr::HeadsetApp now) {
	if (Vr::g_headset_app.exchange(now) != now) {
		Vr::g_link_revision++; // (the menu's row is another)
		Vr::HeadsetAppChanged(Vr::HeadsetSwitchedOn());
	}
}

void Host::Serve(const KytyLink::HostStatus& status) {
	const auto& app  = status.app;
	const auto  gone = [&, number = status.connection] {
		std::lock_guard lock(m_mutex);
		return m_over || m_connection != number;
	};
	const std::string name = Vr::LinkAppName(app.name.data());
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' connected: {}x{}{}, {} pictures a second{}{}{}\n", name, status.agreed.width, status.agreed.height,
	                                      status.agreed.eyes ? " for both eyes" : "", status.agreed.rate / 1000, status.agreed.sound ? ", sound" : "", app.head ? ", a headset" : "", app.player == 0 ? ", to watch" : ""));
	Vr::g_link_revision++;
	if (HasNoPlace(status)) { // it has been sent away (AppNews): no pictures and pads for it, only its end
		std::unique_lock lock(m_mutex);
		m_wake.wait(lock, [&] { return m_over || m_connection != status.connection; });
		return;
	}
	m_pictures.Open(status.connection, app, status.agreed);
	{
		std::shared_ptr<Vr::HeadsetOverlay> overlay = m_settings.menu && (!app.head || Vr::HeadsetHasMenu()) ? std::make_shared<Vr::HeadsetOverlay>(m_graphics, std::make_unique<OverlayEnd>(m_session, app.head, app.apart)) : nullptr;
		std::unique_ptr<Pads>               pads = std::make_unique<Pads>(m_session.Pads(), app.head ? &m_headsets : nullptr, name, m_settings.pads, status.connection, m_chosen, [this] { SendAway(TAKEN); },
		                                                                             [this](int player) { m_session.AppIs(static_cast<uint8_t>(player)); });
		SetHeadsetApp(!app.head || overlay == nullptr ? Vr::HeadsetApp::None : app.apart ? Vr::HeadsetApp::ForArm : Vr::HeadsetApp::InView);
		std::lock_guard                     lock(m_parts_mutex);
		m_overlay = std::move(overlay);
		m_pads    = std::move(pads);
	}
	std::optional<Sound> sound;
	const auto           heard = [this, head = app.head] { return !head || Vr::HeadsetWorn(m_headsets); };
	if (status.agreed.sound) {
		sound.emplace(heard, [this] { return Watches(); }, [this](std::span<const uint8_t> samples, int channels) { m_session.SendSound(samples, static_cast<uint8_t>(channels)); },
		              [this] { return m_session.SoundChannels(); });
	}
	SoundIsFor is_for;
	std::string why;
	auto        served = PictureSource::Served::Nothing;
	bool        sdr    = m_pictures.TitleIsSdr();
	uint32_t    given  = 0;
	uint64_t    look   = 0;
	auto        half   = KytyLink::HalfColour::No; // the last reason that was said
	TellTitle();
	while (!gone()) {
		if (const bool now = m_pictures.TitleIsSdr(); now != std::exchange(sdr, now)) {
			TellTitle();
		}
		uint32_t count = 0;
		(void)HdrCal::Store::Given(&count);
		if (count != std::exchange(given, count)) { // the title has asked, and got other values than before
			m_pictures.Say();
		}
		if (sound) {
			const auto now = WhomTheSoundIsFor(m_settings.surround, m_session.SoundChannels(), heard(), Watches(), app.head);
			if (app.head && now.headphones != Audio::Headphones::g_headset) {
				Audio::Headphones::SetHeadset(now.headphones);
			}
			if (now != is_for) {
				Audio::Surround::Set(now.app, now.told);
				if (now.app != is_for.app) {
					Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' gets the sound in {}\n", name, now.app == 8 ? "7.1" : now.app == 6 ? "5.1" : "stereo"));
				}
				is_for = now;
			}
		}
		if (const auto now = KytyLink::NowUs(); now >= look) {
			look                = now + LOOK_US;
			const auto reason   = m_session.Status().half_colour;
			const char* const w = WhyHalf(reason);
			if (w != nullptr && reason != half) {
				Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' gets 4:2:0: {}\n", name, w));
			}
			half = w != nullptr || reason == KytyLink::HalfColour::No ? reason : half; // (once, and not again after each try)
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
	SetHeadsetApp(Vr::HeadsetApp::None);
	sound.reset();
	Audio::Headphones::SetHeadset(false);
	Audio::Surround::Set(0, 0);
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
	Controller::AppPlayer(0, 0);
	m_pictures.Close();
	TellTitle();
	Vr::g_link_revision++;
	const auto after = m_session.Status();
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' is gone{}\n", name, after.connection == 0 && after.last.text[0] != '\0' ? fmt::format(": {}", after.last.text.data()) : ""));
	if (!why.empty()) { // it would come back at once
		(void)Pause(SEND_AWAY_MS);
	}
}

// ---- The menu's

std::vector<LinkedDevice> Host::Linked() const {
	if (const auto pairing = Own()) {
		return pairing->List();
	}
	auto            list = m_at.List();
	std::lock_guard lock(m_mutex);
	if (!m_by_secret.empty()) {
		list.insert(list.begin(), {.id = {}, .name = m_by_secret, .connected = true, .days = 0});
	}
	return list;
}

void Host::Unpair(const std::string& id) {
	if (const auto pairing = Own()) {
		pairing->UnpairSoon(id);
	} else {
		m_at.UnpairSoon(id);
	}
}

void Host::LetAsk(bool on) {
	if (const auto pairing = Own()) {
		pairing->LetAskSoon(on);
	} else {
		m_at.LetAskSoon(on);
	}
}

void Host::TurnAway() {
	if (const auto pairing = Own()) {
		pairing->TurnAway();
	} else {
		m_at.TurnAway();
	}
}

bool Host::AppMayLeave() {
	const auto device = m_session.Status().device;
	if (!device) { // it knows the secret, or is just gone
		return true;
	}
	if (const auto pairing = Own()) {
		return pairing->MayStart(*device);
	}
	return m_at.MayStart(KytyLink::TextOf(*device).data());
}

NewDevices Host::New() const {
	const auto      pairing = Own();
	auto            now     = pairing != nullptr ? pairing->New() : m_at.New();
	std::lock_guard lock(m_mutex);
	now.secret = m_secret;
	return now;
}

std::shared_ptr<Vr::HeadsetOverlay> Host::Overlay() {
	std::lock_guard lock(m_parts_mutex);
	return m_overlay;
}

} // namespace Libs::Link
