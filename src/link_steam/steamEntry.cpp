#include "link_steam/steamEntry.h"

#include "common/logging/log.h"
#include "link_steam/busySign.h"
#include "link_steam/entrySwitch.h"
#include "session/line.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <poll.h>
#include <string_view>
#include <thread>
#include <utility>

namespace Libs::LinkSteam {

using KytyLink::NowUs;

namespace {

constexpr int      ENDS_MS     = 250;     // whether it is told to end, on the thread that sees to that
constexpr uint64_t FINISHES_US = 5000000; // from gamescope's rest on, for all else that is to be put away
constexpr uint64_t CHECKS_US   = 250000;  // whether the machine is busy, or this is to end
constexpr uint64_t QUIET_US    = 1000000; // a picture that stands still goes out again so often: the last one may not have come whole
constexpr int      PICTURE_MS  = 50;      // the longest wait for one, so that all else has its turn
constexpr int      OWED_MS     = 4;       // and while the newest one has not gone out yet
constexpr uint32_t MOST_FAILED = 3;       // pictures in a row
constexpr uint64_t LATE_US     = 3000000; // the card is at one picture for so long: then the app is told. Until then it keeps the last whole one
constexpr uint64_t SETTLES_US  = 2000000; // for gamescope to come to rest while somebody looks
constexpr uint64_t ANEW_US     = 30000000; // in that time the capture begins anew three times at most: each time gamescope is told to let go of its buffers

// What the app hears when this ends.
KytyLink::Close WordOf(const std::string& text) {
	KytyLink::Close word {.reason = KytyLink::CloseReason::TitleEnded};
	KytyLink::SetText(word.text, text.c_str());
	return word;
}

} // namespace

SteamEntry::SteamEntry(Settings settings): m_settings(std::move(settings)), m_still(m_settings.redraw), m_seen(m_settings.seen) {
	m_offer = {.full_colour = m_settings.colour};
	if (!m_settings.sound) {
		m_offer.sound.reset();
	}
}

SteamEntry::~SteamEntry() {
	Finish();
}

void SteamEntry::Say(const char* what) const {
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: Steam: {}\n", what));
}

void SteamEntry::Told(void* self, KytyLink::HostNews what) {
	auto&                 entry = *static_cast<SteamEntry*>(self);
	const std::lock_guard lock(entry.m_mutex);
	if (what == KytyLink::HostNews::Input) {
		if (entry.m_pads != nullptr) {
			entry.m_pads->News();
		}
		return;
	}
	entry.m_app_news = true;
	entry.m_news.notify_all();
}

bool SteamEntry::Run(int end) {
	KytyLink::Error             error;
	KytyLink::AtServiceSettings at {.socket = m_settings.socket};
	KytyLink::SetText(at.attach.title, ENTRY_ID);
	KytyLink::SetText(at.attach.name, "Steam");
	at.attach.yields = true;
	if (!m_service.Begin(at, error) || m_service.Now() != KytyLink::TitleAtService::State::Attached) {
		Say("there is no service, or a title is there");
		return false;
	}
	const std::jthread beside([this, end](const std::stop_token& stop) { EndsBeside(stop, end); }); // until this returns
	m_away_at = NowUs();
	std::string     why;
	Capture::Screen screen;
	if (!IsOver(end, NowUs()) && !Capture::Ask(screen, why)) {
		Say(why.c_str());
		m_over = Over {KytyLink::RunEnd::NotStarted, why};
	}
	if (m_over) {
		Finish();
		return true;
	}
	Offer(screen);
	KytyLink::HostSettings here {.service = &m_service, .tell = Told, .tell_context = this};
	KytyLink::SetText(here.name, m_settings.name.c_str());
	if (!m_session.Begin(here, m_offer, error)) {
		Say(error.Text());
		m_over = Over {KytyLink::RunEnd::NotStarted, "Not running"};
		Finish();
		return true;
	}
	{
		const std::lock_guard lock(m_mutex);
		m_begun = true;
	}
	m_service.Say({.step = KytyLink::RunStep::Running, .takes_app = true});
	while (!IsOver(end, NowUs())) {
		const uint64_t now  = NowUs();
		bool           news = false;
		{
			std::unique_lock lock(m_mutex);
			if (!m_looks) { // (else the wait is that for a picture)
				(void)m_news.wait_for(lock, std::chrono::microseconds(CHECKS_US), [this] { return m_app_news; });
			}
			news = std::exchange(m_app_news, false);
		}
		if (news) {
			const uint32_t connection = m_session.Status().connection;
			if (connection != std::exchange(m_connection, connection) || (m_looks != (connection != 0) && connection != m_refused)) {
				LookAway(now); // also when another app has come in this moment: it begins anew
				if (connection != 0) {
					Look(now);
				}
			}
			m_owed = m_last.has_value(); // it may want the pictures otherwise
		}
		if (m_looks) {
			Serve(now);
		} else {
			(void)LetsGo(0);
			if (m_open && now >= m_away_at + RESTS_US && m_capture.Rest(0)) { // (else later: who is back meanwhile finds it open)
				Close();
			}
		}
	}
	Finish();
	return true;
}

// The loop waits for others: gamescope's X server, the graphics card, the sound. When one of them hangs it does not hear that it is to end, and whoever loses patience then kills it, while gamescope draws for it.
// So all that counts at once is done here as well: the app is sent away, its pads are unplugged, the sound ends and the capture is paused. Once gamescope has come to rest the program goes, whatever the loop is
// at: what it leaves behind the system puts away. The same when the loop is on its way out by itself, for it can hang there, too.
void SteamEntry::EndsBeside(const std::stop_token& stop, int end) {
	pollfd              wait {end, POLLIN, 0};
	std::optional<Over> over;
	while (!over) {
		(void)poll(&wait, 1, ENDS_MS);
		if (stop.stop_requested()) {
			return;
		}
		{
			const std::lock_guard lock(m_mutex);
			over = m_finishes;
		}
		if (!over) {
			over = MustEnd(end);
		}
	}
	std::unique_ptr<AppPads> pads;
	bool                     begun = false;
	{
		const std::lock_guard lock(m_mutex);
		m_no_pads = true;
		pads.swap(m_pads);
		begun = m_begun;
	}
	if (begun) { // (else no app is there yet, and the loop looks at all this before it lets one in)
		m_session.SendAway(WordOf(over->text));
	}
	pads.reset();
	m_sound.EndForGood();
	m_capture.Leave(); // last: for a gamescope that hangs it waits for ever
	for (const uint64_t left_at = NowUs(); NowUs() < left_at + FINISHES_US; std::this_thread::sleep_for(std::chrono::milliseconds(20))) {
		if (stop.stop_requested()) {
			return;
		}
	}
	Say("it does not get on, and ends all the same");
	std::_Exit(1);
}

std::optional<SteamEntry::Over> SteamEntry::MustEnd(int end) const {
	pollfd wait {end, POLLIN, 0};
	if (!IsSwitchedOn(m_settings.choice)) { // first: who switches it off ends this program as well, and the player is to know which of the two it was
		return Over {KytyLink::RunEnd::Stopped, "Switched off"};
	}
	if (poll(&wait, 1, 0) > 0) {
		return Over {};
	}
	if (IsBusy(m_settings.busy)) {
		return Over {KytyLink::RunEnd::Stopped, "System busy"};
	}
	return std::nullopt;
}

bool SteamEntry::IsOver(int end, uint64_t now_us) {
	if (m_over) {
		return true;
	}
	if (KytyLink::LibraryText who; m_service.Asked(who)) { // a title comes, or a player has had enough
		m_over = Over {};
		return true;
	}
	if (now_us < m_checked_at + CHECKS_US) {
		return false;
	}
	m_checked_at = now_us;
	const auto has_failed = [this] {
		const std::lock_guard lock(m_mutex);
		return m_pads != nullptr && m_pads->HasFailed();
	};
	if (auto must = MustEnd(end)) {
		m_over = std::move(must);
	} else if (m_service.Now() != KytyLink::TitleAtService::State::Attached) { // it is gone or switched off: nobody could see who looks, or end it
		m_over = Over {KytyLink::RunEnd::Stopped, "Connection lost"};
	} else if (has_failed()) { // (the log says why)
		m_over = Over {KytyLink::RunEnd::Stopped, "No controllers"};
	} else if (!m_looks && now_us >= m_away_at + WAITS_US) {
		m_over = Over {};
	}
	return m_over.has_value();
}

bool SteamEntry::Open() {
	std::string why;
	if (!m_capture.Begin(why) || !m_coder.Begin(why)) {
		Say(why.c_str());
		m_over = Over {KytyLink::RunEnd::Stopped, why};
		m_capture.End();
		return false;
	}
	m_open = true;
	Offer({m_capture.Width(), m_capture.Height(), m_capture.IsHdr()});
	return true;
}

void SteamEntry::Close() {
	m_last.reset();
	m_in_hand.reset();
	m_coder.End(); // first: its memory is wanted by the title that comes, and the capture may take seconds, or for ever with a gamescope that hangs
	m_capture.End();
	m_open = false;
}

void SteamEntry::Anew() {
	const uint64_t now   = NowUs();
	const uint64_t third = m_anew.front();
	std::ranges::rotate(m_anew, m_anew.begin() + 1);
	m_anew.back() = now;
	if (!m_capture.Rest(Capture::CLOSES_US + SETTLES_US)) {
		Say("gamescope offers other pictures and does not come to rest");
		m_over = Over {KytyLink::RunEnd::Stopped, "No pictures"};
		return;
	}
	Close();
	if (third != 0 && now < third + ANEW_US) {
		Say("gamescope offers other pictures again and again");
		m_over = Over {KytyLink::RunEnd::Stopped, "No pictures"};
	} else if (Open()) {
		m_capture.Want(true);
		m_still.Owe();
	}
}

void SteamEntry::Look(uint64_t now_us) {
	if (!IsSwitchedOn(m_settings.choice)) { // before anything of the screen is taken, and so with all that is asked here
		m_over = Over {KytyLink::RunEnd::Stopped, "Switched off"};
		return;
	}
	if (IsBusy(m_settings.busy)) {
		m_over = Over {KytyLink::RunEnd::Stopped, "System busy"};
		return;
	}
	const auto device = m_session.Status().device;
	if (device ? !m_settings.may_start(*device) : !m_settings.without_key) { // of a paired one the service has asked that as well, before it handed the device on
		Say(device ? "a device came that may not start titles" : "an app came that is not paired");
		m_refused = m_connection;
		KytyLink::Close word {.reason = KytyLink::CloseReason::Other};
		KytyLink::SetText(word.text, "Not allowed");
		m_session.SendAway(word);
		return;
	}
	// Before the first pad, and before anything is taken: whoever sits there is to know of it.
	if (!m_seen.By(device ? KytyLink::TextOf(*device).data() : "")) {
		Say("the machine cannot be told that it is seen");
		m_over = Over {KytyLink::RunEnd::Stopped, "Not announced"};
		return;
	}
	if (!m_open && !Open()) {
		m_seen.End();
		return;
	}
	m_most    = {};
	m_failed  = 0;
	m_sent_at = now_us;
	m_looks   = true;
	m_capture.Want(true);
	m_still.Begin(m_settings.gamescope);
	const auto no_pads = [this] {
		const std::lock_guard lock(m_mutex);
		return m_no_pads;
	};
	if (!no_pads()) { // (so that none is made, not even for a moment)
		auto                  pads = std::make_unique<AppPads>(m_session.Pads(), m_settings.pads);
		const std::lock_guard lock(m_mutex);
		if (!m_no_pads) {
			m_pads.swap(pads);
		}
	}
	if (m_settings.sound && m_session.Status().agreed.sound && !m_sound.Begin([this](std::span<const uint8_t> samples) { m_session.SendSound(samples); })) {
		Say("without sound");
	}
	Say("an app sees it");
}

void SteamEntry::LookAway(uint64_t now_us) {
	if (!std::exchange(m_looks, false)) {
		return;
	}
	m_capture.Want(false); // first, for all else may wait for others
	std::unique_ptr<AppPads> pads;
	{
		const std::lock_guard lock(m_mutex);
		pads.swap(m_pads);
	}
	pads.reset(); // next: a title that comes would take them for more players
	m_still.End();
	(void)LetsGo(0); // (else as soon as it can)
	m_sound.End();
	m_owed    = false;
	m_away_at = now_us;
	m_seen.End();
	Say("nobody sees it any more");
}

void SteamEntry::Offer(const Capture::Screen& screen) {
	const Link::Size size = m_most.Of({screen.width, screen.height}, false);
	auto             now  = m_offer;
	now.width             = size.width;
	now.height            = size.height;
	now.title_hdr         = screen.hdr;
	now.colour            = now.title_hdr && m_settings.hdr ? KytyLink::Colour::Hdr10 : KytyLink::Colour::Sdr709;
	now.rate              = m_rate.Rate();
	if (now != std::exchange(m_offer, now)) {
		m_session.Offer(now);
	}
}

bool SteamEntry::LetsGo(int wait_ms) {
	if (!m_coder.IsFree(wait_ms)) {
		return false;
	}
	m_in_hand.reset();
	if (m_last) {
		m_capture.GiveBack(std::exchange(m_last, std::nullopt)->buffer);
	}
	return true;
}

void SteamEntry::SendAway(KytyLink::CloseReason reason, const std::string& why) {
	Say(why.c_str());
	KytyLink::Close word {.reason = reason};
	KytyLink::SetText(word.text, why.c_str());
	m_session.SendAway(word);
	m_over = Over {KytyLink::RunEnd::Stopped, why};
}

void SteamEntry::Serve(uint64_t now_us) {
	if (m_in_hand && m_in_hand->wanted.connection != m_connection && !LetsGo(PICTURE_MS)) { // it was for an app that has gone
		if (NowUs() > m_in_hand->began_us + LATE_US) {
			SendAway(KytyLink::CloseReason::Other, "No pictures");
		}
		return;
	}
	Capture::Picture picture;
	const bool       fresh = !m_in_hand && m_capture.Take(picture, m_owed ? OWED_MS : PICTURE_MS);
	const auto       gone  = m_capture.Gone();
	m_coder.Forget(gone);
	if (m_last && std::ranges::find(gone, m_last->buffer) != gone.end()) {
		m_last.reset();
		m_owed = false;
		m_still.Owe();
	}
	if (fresh) {
		if (m_last) {
			m_capture.GiveBack(m_last->buffer);
		}
		m_last = picture;
		m_owed = true;
		(void)m_rate.Step(picture.at_us);
		m_still.Picture(picture.at_us);
		Offer({m_capture.Width(), m_capture.Height(), m_capture.IsHdr()});
	}
	if (const auto state = m_capture.Now(); state == Capture::State::Lost) {
		m_over = Over {KytyLink::RunEnd::Stopped, "No screen"};
		return;
	} else if (state != Capture::State::There) {
		Anew();
		return;
	}
	KytyLink::PictureFacts facts;
	KytyLink::CoderOutput  coded;
	std::string            why;
	auto                   done = ScreenCoder::Done::Late;
	if (m_in_hand) {
		done = m_coder.Finish(PICTURE_MS, facts, coded, why);
	} else {
		const uint64_t now = std::max(NowUs(), now_us);
		if (!m_last || (!m_owed && now < m_sent_at + QUIET_US)) {
			return;
		}
		const auto wanted = m_session.NextPicture(now, !fresh);
		if (wanted.connection == 0) { // the app shows fewer, or the network is busy: this one goes out all the same, unless a newer one comes first
			return;
		}
		m_in_hand = InHand {.wanted = wanted, .from_us = fresh ? picture.at_us : now};
		done      = m_coder.Code(*m_last, wanted, PICTURE_MS, facts, coded, why);
		m_in_hand->began_us = NowUs(); // the card has it from now on. What comes before is not its fault: with the first picture the shaders are built, and that takes seconds on a busy machine
	}
	if (done == ScreenCoder::Done::Late) {
		if (NowUs() > m_in_hand->began_us + LATE_US) {
			SendAway(KytyLink::CloseReason::Other, "No pictures");
		}
		return;
	}
	const InHand one = *std::exchange(m_in_hand, std::nullopt);
	if (done == ScreenCoder::Done::Yes) {
		facts.frame   = ++m_number;
		facts.code_us = static_cast<uint32_t>(NowUs() - one.from_us);
		(void)m_session.SendPicture(NowUs(), one.wanted, facts, {}, coded);
		m_sent_at = NowUs();
		m_owed    = false;
		m_failed  = 0;
		m_most.Made();
		return;
	}
	const bool smaller = done == ScreenCoder::Done::NoRoom && m_most.Refused({one.wanted.width, one.wanted.height});
	if (smaller) {
		Offer({m_capture.Width(), m_capture.Height(), m_capture.IsHdr()});
	} else if (done == ScreenCoder::Done::NoRoom || ++m_failed >= MOST_FAILED) {
		SendAway(done == ScreenCoder::Done::NoRoom ? KytyLink::CloseReason::NoRoom : KytyLink::CloseReason::Other, why);
	}
}

// The order counts: pause, pads, the app, the service, and the capture last, for it may take its time.
void SteamEntry::Finish() {
	if (!m_over) {
		return;
	}
	const Over over = *m_over;
	{
		const std::lock_guard lock(m_mutex);
		m_finishes = over;
	}
	LookAway(NowUs());
	m_session.End(WordOf(over.text));
	KytyLink::Ending ending {.why = over.why};
	KytyLink::SetText(ending.text, over.text.c_str());
	m_service.End(ending);
	Close();
	m_over.reset();
	Say(over.text.empty() ? "ended" : over.text.c_str());
}

} // namespace Libs::LinkSteam
