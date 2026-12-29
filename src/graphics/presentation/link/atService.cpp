#include "graphics/presentation/link/atService.h"

#include "common/logging/log.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/systemOverlay.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <array>
#include <optional>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace Libs::Link {

namespace {

constexpr uint64_t SETTLE_AGAIN_US = 3000000;
constexpr uint64_t WATCH_AGAIN_US  = 1000000;
constexpr uint64_t NOTICE_US       = 2000000; // so long the TV shows who closes the title before it goes
constexpr int      LOOK_MS         = 200;     // until its first picture
constexpr int      LOOK_LATER_MS   = 1000;

constexpr std::string_view UNPAIR = "unpair ";
constexpr char             TELL[] = "told";

} // namespace

AtService::AtService(const Settings& settings, const KytyLink::Attach& title, Calls calls)
    : m_settings(settings), m_title(title), m_calls(std::move(calls)), m_wake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}

AtService::~AtService() {
	End({});
	close(m_wake);
}

void AtService::Begin() {
	KytyLink::Error error;
	if (!m_settings.service) {
		return;
	}
	if (!m_library.Begin({.socket = std::string(m_settings.folder) + "/title", .attach = m_title, .tell = Told, .tell_context = this}, error)) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: this title does not look for the service: {}\n", error.Text()));
		return;
	}
	if (m_library.Now() != State::Alone) {
		BeginMain();
	}
}

void AtService::End(const KytyLink::Ending& how) {
	{
		std::lock_guard lock(m_mutex);
		m_over = true;
	}
	Wake();
	if (m_thread.joinable()) { // (nobody begins another one now)
		m_thread.join();
	}
	m_library.End(how);
}

void AtService::Wake() const {
	(void)eventfd_write(m_wake, 1);
}

void AtService::Told(void* self) {
	auto& at = *static_cast<AtService*>(self);
	at.BeginMain();
	at.Wake();
}

void AtService::BeginMain() {
	std::lock_guard lock(m_mutex);
	if (!m_over && !m_thread.joinable()) {
		m_thread = std::thread([this] { Main(); });
	}
}

// ---- The thread

void AtService::Main() {
	(void)pthread_setname_np(pthread_self(), "KytyLinkTitle");
	std::optional<State> settled;
	uint64_t             settle_at = 0, leave_at = 0;
	bool                 closing = false;
	while (true) {
		{
			std::lock_guard lock(m_mutex);
			if (m_over) {
				break;
			}
		}
		const uint64_t now   = KytyLink::NowUs();
		const State    state = m_library.Now();
		if (settled != state && (now >= settle_at || !settled)) {
			settle_at = m_calls.settle(state) ? 0 : now + SETTLE_AGAIN_US;
			settled   = settle_at == 0 ? std::optional(state) : settled;
			Vr::g_link_revision++;
			if (settle_at == 0 && m_library.Now() != state) {
				continue;
			}
		}
		if (KytyLink::LibraryText who {}; m_library.Asked(who)) {
			const auto name = Vr::LinkAppName(who.data());
			Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' closes this title\n", name));
			Graphics::NotifySystemMessage("Closing", name);
			closing  = true;
			leave_at = now + NOTICE_US;
		}
		if (leave_at != 0 && now >= leave_at) {
			leave_at = 0;
			m_calls.leave();
		}
		auto goes_on = m_calls.now();
		if (closing) {
			goes_on.step      = KytyLink::RunStep::Closing;
			goes_on.takes_app = false;
		}
		m_library.Say(goes_on);
		if (state == State::Attached) {
			AskAll();
			Watch(now);
		} else {
			StopWatching();
		}
		int wait_ms = state == State::Alone && settle_at == 0 && !closing ? -1 : goes_on.step == KytyLink::RunStep::Loading || leave_at != 0 ? LOOK_MS : LOOK_LATER_MS;
		std::array<pollfd, 2> on {pollfd {m_wake, POLLIN, 0}, pollfd {m_watch, POLLIN, 0}}; // (one that is -1 is left out)
		(void)poll(on.data(), on.size(), wait_ms);
		eventfd_t ignored = 0;
		(void)eventfd_read(m_wake, &ignored);
		if (on[1].revents != 0) {
			Heard();
		}
	}
	StopWatching();
}

void AtService::Watch(uint64_t now_us) {
	if (m_watch >= 0 || now_us < m_watch_at) {
		return;
	}
	m_watch_at                      = now_us + WATCH_AGAIN_US;
	m_watch                         = Control::Call(m_settings.folder);
	constexpr std::string_view WORD = "watch";
	if (m_watch >= 0 && send(m_watch, WORD.data(), WORD.size(), MSG_NOSIGNAL) < 0) {
		StopWatching();
	}
}

void AtService::Heard() {
	std::vector<char> room(65536);
	const ssize_t     got = recv(m_watch, room.data(), room.size(), MSG_DONTWAIT);
	std::string       error;
	auto              state = got > 0 ? Control::Read({room.data(), static_cast<size_t>(got)}, error) : std::nullopt;
	if (!state) {
		StopWatching();
		return;
	}
	bool guessed = false;
	{
		std::lock_guard lock(m_mutex);
		guessed = state->now.guessed && !m_state.now.guessed;
		std::swap(m_state, *state);
		g_code_shown = !m_state.now.code.empty();
	}
	Vr::g_link_revision++;
	if (guessed) { // (the plugin may have told the player, or a title before this one)
		Ask(TELL);
	}
}

// Who was on the list stays there: the service is back in a moment. A code is not there without it.
void AtService::StopWatching() {
	if (m_watch < 0) {
		return;
	}
	close(std::exchange(m_watch, -1));
	std::lock_guard lock(m_mutex);
	m_state.now.code.clear();
	m_state.now.device.clear();
	g_code_shown = false;
	Vr::g_link_revision++;
}

void AtService::AskAll() {
	while (true) {
		std::string question, error;
		{
			std::lock_guard lock(m_mutex);
			if (m_questions.empty()) {
				return;
			}
			question = m_questions.front();
		}
		std::optional<Control::State> state;
		if (const int fd = Control::Call(m_settings.folder); fd >= 0) {
			std::vector<char> room(65536);
			(void)send(fd, question.data(), question.size(), MSG_NOSIGNAL);
			const ssize_t got = recv(fd, room.data(), room.size(), 0);
			state             = Control::Read({room.data(), static_cast<size_t>(std::max<ssize_t>(got, 0))}, error);
			close(fd);
		}
		{
			std::lock_guard lock(m_mutex);
			m_questions.erase(m_questions.begin());
			if (state) { // (a code is only said to who watches)
				state->now.code   = m_state.now.code;
				state->now.device = m_state.now.device;
				m_state           = std::move(*state);
			}
		}
		Vr::g_link_revision++;
		if (question == TELL) {
			if (state) {
				Graphics::NotifySystemMessage("New devices", "Blocked");
			}
		} else if (!state) {
			Log::WriteToConsoleAndLog(fmt::format("KytyLink: the service was asked '{}': {}\n", question.substr(0, question.find(' ')), error.empty() ? "no answer" : error));
			if (question.starts_with("new ")) {
				Graphics::NotifySystemMessage("New devices", "Cannot be saved");
			}
		}
	}
}

// ---- The menu's

std::vector<LinkedDevice> AtService::List() const {
	std::lock_guard lock(m_mutex);
	auto            list = m_state.devices;
	std::erase_if(list, [this](const LinkedDevice& d) { return std::find(m_questions.begin(), m_questions.end(), std::string(UNPAIR) + d.id) != m_questions.end(); });
	return list;
}

NewDevices AtService::New() const {
	std::lock_guard lock(m_mutex);
	return m_state.now;
}

bool AtService::MayStart(const std::string& id) const {
	std::lock_guard lock(m_mutex);
	return std::any_of(m_state.devices.begin(), m_state.devices.end(), [&id](const LinkedDevice& d) { return d.id == id && d.may_start; });
}

void AtService::Ask(std::string question) {
	{
		std::lock_guard lock(m_mutex);
		if (m_over || m_questions.size() >= 2 * KytyLink::KnownDevices::MAX) {
			return;
		}
		m_questions.push_back(std::move(question));
	}
	Vr::g_link_revision++;
	Wake();
}

void AtService::UnpairSoon(const std::string& id) {
	Ask(std::string(UNPAIR) + id);
}

void AtService::LetAskSoon(bool on) {
	Ask(on ? "new allowed" : "new blocked");
}

void AtService::TurnAway() {
	Ask("turn-away");
}

} // namespace Libs::Link
