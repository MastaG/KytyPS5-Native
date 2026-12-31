#include "graphics/presentation/link/pairing.h"

#include "common/logging/log.h"
#include "graphics/presentation/link/control.h"
#include "graphics/presentation/link/devices.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/systemOverlay.h"
#include "session/calendar.h"
#include "transport/ownFile.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <pthread.h>
#include <span>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace Libs::Link {

using KytyLink::CodeGone;

namespace {

constexpr int SAVE_AGAIN_MS = 1000;
constexpr int WATCH_MS      = 1000;

constexpr char             NEW_DEVICES[] = "new-devices"; // Asking
constexpr std::string_view ALLOWED       = "allowed\n";
constexpr std::string_view WRONG         = "wrong ";
constexpr std::string_view BLOCKED       = "blocked\n";
constexpr std::string_view GUESSED       = "blocked\nguessed\n";
constexpr std::string_view TOLD          = "blocked\nguessed\ntold\n";

// The devices that may not start and close titles: the 64 digits of its key in a line for each. Without the file all may. The Decky plugin reads and writes it as well.
constexpr char   WATCH_ONLY[]    = "watch-only";
constexpr size_t MOST_WATCH_ONLY = 2 * KytyLink::KnownDevices::MAX; // with those that are not paired any more: the oldest of these go

// Without the file they may. With one that is of no use they may not: it could have said so.
Asking AskingByFile(const std::filesystem::path& file) {
	std::array<uint8_t, 64> text {};
	size_t                  size = 0;
	KytyLink::Error         error;
	const auto              is = KytyLink::ReadOwnFile(file, text, size, error);
	if (is == KytyLink::FileIs::NotThere) {
		return {};
	}
	const auto asking = is == KytyLink::FileIs::Read ? AskingFrom({reinterpret_cast<const char*>(text.data()), size}) : std::nullopt;
	if (!asking) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: new devices are blocked: {}: {}\n", file.string(), error.Any() ? error.Text() : "neither allowed nor blocked"));
	}
	return asking.value_or(Asking {.allowed = false});
}

// Made when it is not there. With the lock; -1: `why` says it.
int TakeFolder(const std::string& folder, std::string& why) {
	std::error_code ignored; // (then it cannot be opened)
	std::filesystem::create_directories(std::filesystem::path(folder).parent_path(), ignored);
	(void)mkdir(folder.c_str(), 0700);
	const int   fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat about {};
	if (fd < 0 || fstat(fd, &about) != 0 || about.st_uid != geteuid() || (about.st_mode & 077) != 0) {
		why = folder + " has to be a folder that only you can read (chmod 700)";
	} else if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
		why = folder + " is in use by another program";
	} else {
		return fd;
	}
	if (fd >= 0) {
		close(fd);
	}
	return -1;
}

const char* Why(CodeGone why) {
	switch (why) {
		case CodeGone::Paired: return "the right code";
		case CodeGone::Wrong: return "a wrong code";
		case CodeGone::TooLate: return "no code in time";
		case CodeGone::TurnedAway: return "turned away here";
		case CodeGone::Left: return "it went";
		case CodeGone::NotSaved: return "the right code, but the list of devices could not be written: is the disk full?";
		case CodeGone::Closed: return "new devices are blocked, or the title ends";
	}
	return "";
}

} // namespace

std::string TextOf(const Asking& asking) {
	if (asking.allowed) {
		return std::string(ALLOWED) + (asking.wrong != 0 ? std::string(WRONG) + std::to_string(asking.wrong) + "\n" : "");
	}
	return std::string(!asking.guessed ? BLOCKED : asking.told ? TOLD : GUESSED);
}

std::optional<Asking> AskingFrom(std::string_view text) {
	for (const Asking& one: {Asking {}, Asking {.allowed = false}, Asking {.allowed = false, .guessed = true}, Asking {.allowed = false, .guessed = true, .told = true}}) {
		if (text == TextOf(one)) {
			return one;
		}
	}
	Asking asking;
	if (const auto number = std::string(ALLOWED) + std::string(WRONG); text.starts_with(number)) {
		(void)std::from_chars(text.data() + number.size(), text.data() + text.size(), asking.wrong);
	}
	// (that there is nothing else in it, no other spelling of the number and none that is out of place)
	return asking.wrong != 0 && asking.wrong < KytyLink::PairingLimits::TOO_MANY_WRONG && text == TextOf(asking) ? std::optional(asking) : std::nullopt;
}

Pairing::Pairing(const Settings& settings, For whom, std::function<void()> right_changed)
    : m_settings(settings), m_for(whom), m_right_changed(std::move(right_changed)), m_wake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}

Pairing::~Pairing() {
	End();
	close(m_wake);
}

void Pairing::AlsoWaitFor(int fd, std::function<void()> then) {
	m_also = fd;
	m_then = std::move(then);
}

bool Pairing::Begin(const char* name, std::string& why) {
	std::lock_guard use(m_use);
	if (m_folder >= 0) {
		return true;
	}
	const int folder = TakeFolder(m_settings.folder, why);
	if (folder < 0) {
		return false;
	}
	KytyLink::Error             error;
	const std::filesystem::path at = m_settings.folder;
	if (!m_library.Begin({.key = at / "key", .devices = at / "devices"}, name, *this, error)) {
		why = m_settings.folder + ": " + error.Text();
		close(folder);
		return false;
	}
	std::string lack;
	m_folder  = folder;
	m_control = Control::Listen(m_settings.folder, lack);
	if (m_control < 0) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the Decky plugin cannot ask while this title runs: {}\n", lack));
	}
	std::lock_guard lock(m_mutex);
	m_asking    = AskingByFile(at / NEW_DEVICES);
	m_unwritten = false;
	m_library.GoOnFrom(m_asking.guessed ? KytyLink::PairingLimits::TOO_MANY_WRONG : m_asking.wrong);
	ReadWatchOnly();
	m_runs   = true;
	m_over   = false;
	m_thread = std::thread([this] { Main(); });
	Changed();
	return true;
}

void Pairing::End() {
	{
		std::lock_guard lock(m_mutex);
		m_over = true; // (what it is still to write it does first)
	}
	Wake();
	if (m_thread.joinable()) {
		m_thread.join();
	}
	std::lock_guard use(m_use);
	{
		std::lock_guard lock(m_mutex);
		m_runs = false;
	}
	if (m_folder < 0) {
		return;
	}
	if (m_unwritten && !Keep()) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: how many wrong codes there were is lost with this program: {} cannot be written\n", m_settings.folder));
	}
	if (!m_library.IsRemovalSaved() && !m_library.Save()) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: a device that was unpaired is still on the list in {}, which cannot be written: it is back with the next title\n", m_settings.folder));
	}
	if (m_control >= 0) {
		close(m_control);
		Control::Remove(m_settings.folder);
	}
	close(m_folder); // last: the next one may take it from here on
	m_folder = m_control = -1;
}

void Pairing::Wake() const {
	(void)eventfd_write(m_wake, 1);
}

void Pairing::Main() {
	(void)pthread_setname_np(pthread_self(), "KytyLinkAsk");
	while (true) {
		int wait_ms = -1;
		while (true) {
			std::string id, ignored; // (Unpair logs it)
			{
				std::lock_guard lock(m_mutex);
				if (m_to_unpair.empty()) {
					break;
				}
				id = m_to_unpair.front();
			}
			(void)Unpair(id, ignored);
			std::lock_guard lock(m_mutex);
			m_to_unpair.erase(m_to_unpair.begin());
		}
		std::optional<bool> let;
		{
			std::lock_guard lock(m_mutex);
			let = std::exchange(m_to_let, std::nullopt);
		}
		if (std::string ignored; let && !LetAsk(*let, ignored)) {
			Notice("New devices", "Cannot be saved");
		}
		if (!m_library.IsRemovalSaved()) { // (the door's thread tries it, too, but there may be no session)
			(void)m_library.Save();
			wait_ms = m_library.IsRemovalSaved() ? -1 : SAVE_AGAIN_MS;
		}
		if (std::lock_guard use(m_use); m_unwritten && !Keep()) {
			wait_ms = SAVE_AGAIN_MS;
		}
		{
			std::lock_guard lock(m_mutex);
			if (!m_to_unpair.empty() || m_to_let) {
				continue; // it has come meanwhile
			}
			if (m_over) {
				break;
			}
			if (m_library.IsRemovalSaved() != m_saved) { // the disk has room, or has none any more
				Changed();
			}
		}
		if (!m_watchers.empty()) {
			TellWatchers();
			wait_ms = WATCH_MS; // (that a device has come or gone nobody says here)
		}
		std::array<pollfd, 3 + Control::MOST_WATCHERS> on {pollfd {m_wake, POLLIN, 0}, pollfd {m_control, POLLIN, 0}, pollfd {m_also, POLLIN, 0}}; // (one that is -1 is left out)
		const size_t                                   watched = m_watchers.size();
		for (size_t i = 0; i < watched; i++) {
			on[3 + i] = {m_watchers[i].fd, POLLIN, 0};
		}
		(void)poll(on.data(), 3 + watched, wait_ms);
		eventfd_t ignored = 0;
		(void)eventfd_read(m_wake, &ignored);
		for (size_t i = watched; i-- > 0;) {
			std::array<char, 16> none;
			if (on[3 + i].revents != 0 && recv(m_watchers[i].fd, none.data(), none.size(), MSG_DONTWAIT) <= 0) {
				close(m_watchers[i].fd);
				m_watchers.erase(m_watchers.begin() + static_cast<std::ptrdiff_t>(i));
			}
		}
		if (on[1].revents != 0) {
			if (const int fd = Control::Serve(m_control, *this); fd >= 0 && m_watchers.size() < Control::MOST_WATCHERS) {
				m_watchers.push_back({fd, {}});
			} else if (fd >= 0) {
				close(fd);
			}
		}
		if (m_watchers.size() != m_watched) {
			std::lock_guard lock(m_mutex);
			m_watched = m_watchers.size();
			Changed();
		}
		if (on[2].revents != 0) {
			m_then();
		}
	}
	for (const auto& watcher: m_watchers) {
		close(watcher.fd);
	}
	m_watchers.clear();
	m_watched = 0;
}

void Pairing::TellWatchers() {
	const auto text = Control::TextOf({List(), New()}, true);
	for (size_t i = m_watchers.size(); i-- > 0;) {
		auto& watcher = m_watchers[i];
		if (watcher.said == text) {
			continue;
		}
		watcher.said = text;
		if (send(watcher.fd, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT) < 0) { // (it has not read what was said before: it may come again)
			close(watcher.fd);
			m_watchers.erase(m_watchers.begin() + static_cast<std::ptrdiff_t>(i));
		}
	}
	if (m_watchers.size() != m_watched) {
		std::lock_guard lock(m_mutex);
		m_watched = m_watchers.size();
		Changed();
	}
}

void Pairing::Notice(const char* title, const char* text) const {
	if (m_for == For::Title) { // (else whoever has asked for it says so on the screen that it has)
		Graphics::NotifySystemMessage(title, text);
	}
}

bool Pairing::IsFull() const {
	return m_library.Devices().size() >= KytyLink::KnownDevices::MAX;
}

void Pairing::Changed() {
	m_saved = m_library.IsRemovalSaved();
	m_library.Allow(m_asking.allowed && !IsFull() && (m_for == For::Title || m_watched != 0));
	g_code_shown = !m_code.empty();
	Vr::g_link_revision++;
	if (m_watched != 0) {
		Wake();
	}
}

// ---- The menu's, the plugin's and the overlay's

void Pairing::BySecret(const std::string& name) {
	std::lock_guard lock(m_mutex);
	m_by_secret = name;
}

std::vector<LinkedDevice> Pairing::List() const {
	const auto      devices = m_library.Devices();
	std::lock_guard lock(m_mutex);
	auto            list = ListOf(devices, m_by_secret, KytyLink::WallSeconds());
	std::erase_if(list, [this](const LinkedDevice& d) { return std::find(m_to_unpair.begin(), m_to_unpair.end(), d.id) != m_to_unpair.end(); });
	for (auto& device: list) {
		device.may_start = device.id.empty() || (!m_nobody_starts && std::find(m_watch_only.begin(), m_watch_only.end(), device.id) == m_watch_only.end());
	}
	return list;
}

void Pairing::UnpairSoon(const std::string& id) {
	{
		std::lock_guard lock(m_mutex);
		if (!m_runs || m_over) {
			return;
		}
		m_to_unpair.push_back(id);
		Changed();
	}
	Wake();
}

bool Pairing::Unpair(const std::string& id, std::string& why) {
	std::lock_guard     use(m_use);
	KytyLink::PublicKey key;
	KytyLink::Error     error;
	if (m_folder < 0) {
		why = "KytyLink does not run";
		return false;
	}
	if (!KytyLink::ReadKey(id, key)) {
		why = "that is no device";
		return false;
	}
	const bool ok = m_library.Remove(key, error); // (the session sends it away when it is here)
	if (!ok) {
		why = error.Any() ? std::string("not saved: ") + error.Text() : "it is not on the list";
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: a device was to be unpaired: {}\n", why));
	}
	std::lock_guard lock(m_mutex);
	Changed();
	return ok;
}

NewDevices Pairing::New() const {
	const bool      full = IsFull();
	std::lock_guard lock(m_mutex);
	using May = NewDevices::May;
	return {.may     = full ? May::Full : m_asking.allowed ? May::Allowed : May::Blocked,
	        .code    = m_code,
	        .device  = m_device,
	        .unsaved = !m_library.IsRemovalSaved(),
	        .guessed = m_asking.guessed};
}

void Pairing::LetAskSoon(bool on) {
	{
		std::lock_guard lock(m_mutex);
		if (!m_runs || m_over) {
			return;
		}
		m_to_let = on;
	}
	Wake();
}

bool Pairing::LetAsk(bool on, std::string& why) {
	std::lock_guard use(m_use);
	if (m_folder < 0) {
		why = "KytyLink does not run";
		return false;
	}
	Asking next; // (allowed, and the count begins anew)
	if (!on) {
		std::lock_guard lock(m_mutex);
		next         = m_asking;
		next.allowed = false;
	}
	if (!Write(next)) {
		why = "Cannot be saved";
		return false;
	}
	std::lock_guard lock(m_mutex);
	m_asking    = next;
	m_unwritten = false;
	if (on) {
		m_library.AllowAgain();
	}
	Changed();
	return true;
}

bool Pairing::Write(const Asking& asking) {
	const auto      text = TextOf(asking);
	KytyLink::Error error;
	if (!KytyLink::WriteOwnFile(std::filesystem::path(m_settings.folder) / NEW_DEVICES, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}, true, error)) {
		if (!m_unwritten) { // (once, and not each second)
			Log::WriteToConsoleAndLog(fmt::format("KytyLink: whether new devices may ask was not written: {}\n", error.Text()));
		}
		return false;
	}
	return true;
}

bool Pairing::Keep() {
	Asking now;
	{
		std::lock_guard lock(m_mutex);
		now = m_asking;
	}
	m_unwritten = !Write(now);
	return !m_unwritten;
}

bool Pairing::Tell(std::string& why) {
	std::lock_guard use(m_use);
	{
		std::lock_guard lock(m_mutex);
		if (m_folder < 0 || !m_asking.guessed || m_asking.told) {
			why = m_asking.told ? "told already" : "nothing to tell";
			return false;
		}
		m_asking.told = true;
	}
	if (!Keep()) {
		Wake();
	}
	return true;
}

// ---- Who may start titles

// Those that may not. Nothing: the file is of no use, and `why` says it; then nobody may.
static std::optional<std::vector<std::string>> WatchOnlyIn(const std::string& folder, std::string& why) {
	std::vector<std::string> all;
	std::vector<uint8_t>     room(size_t {64} * 1024);
	size_t                   size = 0;
	KytyLink::Error          error;
	const auto               is = KytyLink::ReadOwnFile(std::filesystem::path(folder) / WATCH_ONLY, room, size, error);
	if (is == KytyLink::FileIs::Unusable) {
		why = error.Any() ? error.Text() : "damaged";
		return std::nullopt;
	}
	for (std::string_view text(reinterpret_cast<const char*>(room.data()), is == KytyLink::FileIs::Read ? size : 0); !text.empty();) {
		const auto          end = text.find('\n');
		KytyLink::PublicKey key;
		if (end == text.npos || !KytyLink::ReadKey(text.substr(0, end), key)) {
			why = "damaged";
			return std::nullopt;
		}
		all.emplace_back(text.substr(0, end));
		text.remove_prefix(end + 1);
	}
	return all;
}

bool MayStart(const std::string& folder, const KytyLink::PublicKey& device) {
	std::string why;
	const auto  all = WatchOnlyIn(folder, why);
	return all && std::find(all->begin(), all->end(), KytyLink::TextOf(device).data()) == all->end();
}

void Pairing::ReadWatchOnly() {
	std::string why;
	auto        all = WatchOnlyIn(m_settings.folder, why);
	m_nobody_starts = !all;
	m_watch_only    = all ? std::move(*all) : std::vector<std::string> {};
	if (m_nobody_starts) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: no device may start titles: {}/{}: {}\n", m_settings.folder, WATCH_ONLY, why));
	}
}

bool Pairing::MayStart(const KytyLink::PublicKey& device) const {
	const std::string id = KytyLink::TextOf(device).data();
	std::lock_guard   lock(m_mutex);
	return !m_nobody_starts && std::find(m_watch_only.begin(), m_watch_only.end(), id) == m_watch_only.end();
}

bool Pairing::LetStart(const std::string& id, bool on, std::string& why) {
	const auto               devices = m_library.Devices();
	const auto               known   = [&devices](const std::string& one) { return std::any_of(devices.begin(), devices.end(), [&one](const auto& d) { return one == KytyLink::TextOf(d.key).data(); }); };
	std::lock_guard          use(m_use);
	std::vector<std::string> now;
	if (m_folder < 0) {
		why = "KytyLink does not run";
		return false;
	}
	if (!known(id)) {
		why = "it is not on the list";
		return false;
	}
	{
		std::lock_guard lock(m_mutex);
		now = m_watch_only;
		if (m_nobody_starts) { // the file was of no use: so it stays for all others
			for (const auto& device: devices) {
				now.emplace_back(KytyLink::TextOf(device.key).data());
			}
		}
	}
	std::erase(now, id);
	if (!on) {
		now.push_back(id);
	}
	for (auto it = now.begin(); now.size() > MOST_WATCH_ONLY && it != now.end();) {
		it = known(*it) ? it + 1 : now.erase(it);
	}
	std::string text;
	for (const auto& one: now) {
		text += one + "\n";
	}
	KytyLink::Error error;
	if (!KytyLink::WriteOwnFile(std::filesystem::path(m_settings.folder) / WATCH_ONLY, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}, true, error)) {
		why = "Cannot be saved";
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: which devices may start titles was not written: {}\n", error.Text()));
		return false;
	}
	{
		std::lock_guard lock(m_mutex);
		m_watch_only    = std::move(now);
		m_nobody_starts = false;
		Changed();
	}
	if (m_right_changed) {
		m_right_changed();
	}
	return true;
}

void Pairing::TurnAway() {
	std::lock_guard lock(m_mutex);
	if (!m_code.empty()) {
		m_library.TurnAway();
	}
}

// ---- The door's thread

void Pairing::ShowCode(const char* code, const char* device, uint32_t /*seconds*/) {
	std::lock_guard lock(m_mutex);
	m_device = device;
	m_code   = m_asking.allowed ? code : ""; // (it was blocked in this moment)
	Changed(); // (when it may not, the library hears it by this, and takes the code back)
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' wants to be paired: {}\n", m_device, m_asking.allowed ? "there is a code on the screen" : "but new devices are blocked"));
}

void Pairing::TakeAway(CodeGone why) {
	{
		std::lock_guard lock(m_mutex);
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the code for '{}' is gone: {}\n", m_device, Why(why)));
		m_code.clear();
		m_device.clear();
		Changed();
	}
	if (why == CodeGone::NotSaved) {
		Notice("Not paired", "Cannot be saved");
	}
}

void Pairing::Paired(const KytyLink::KnownDevice& device) {
	std::lock_guard lock(m_mutex);
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' is paired\n", device.name.data()));
	Changed();
}

void Pairing::Unpaired(const KytyLink::KnownDevice& device) {
	{
		std::lock_guard lock(m_mutex);
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' has unpaired this machine\n", device.name.data()));
		Changed();
	}
	Wake(); // (it looks whether that is saved)
}

// The device that has typed it hears it after this: whoever guesses has no more tries by a program or a machine that ends in the right moment.
void Pairing::WrongCodes(uint32_t in_a_row) {
	std::lock_guard use(m_use);
	{
		std::lock_guard lock(m_mutex);
		m_asking.wrong = in_a_row;
		if (in_a_row >= KytyLink::PairingLimits::TOO_MANY_WRONG) {
			m_asking = {.allowed = false, .guessed = true, .told = m_for == For::Title}; // (Shut)
		}
	}
	if (m_folder >= 0 && !Keep()) {
		Wake();
	}
}

// Whoever guesses codes has had enough of them. It stays Blocked until the player says otherwise, also with the next title and after the machine was switched off.
void Pairing::Shut() {
	{
		std::lock_guard lock(m_mutex);
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: new devices are blocked: {} wrong codes, and no right one among them\n", KytyLink::PairingLimits::TOO_MANY_WRONG));
		Changed();
	}
	Wake();
	Notice("New devices", "Blocked");
}

} // namespace Libs::Link
