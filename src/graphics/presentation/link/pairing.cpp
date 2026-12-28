#include "graphics/presentation/link/pairing.h"

#include "common/logging/log.h"
#include "graphics/presentation/link/control.h"
#include "graphics/presentation/link/devices.h"
#include "graphics/presentation/clockText.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/systemOverlay.h"
#include "session/calendar.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace Libs::Link {

using KytyLink::CodeGone;
using KytyLink::NowUs;

namespace {

constexpr int SAVE_AGAIN_MS = 1000;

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
		case CodeGone::Closed: return "new devices may not ask any more";
	}
	return "";
}

// A time of NowUs() by the clock on the wall as it is now: that may have been set meanwhile.
int64_t WallAt(uint64_t at_us, uint64_t now_us) {
	const auto wall = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	return (wall + static_cast<int64_t>(at_us) - static_cast<int64_t>(now_us)) / 1000000;
}

// The minute that is shown for the end of the lock is one in which it is over.
int64_t LockedUntil(uint64_t until_us, uint64_t now_us) {
	return (WallAt(until_us, now_us) + 59) / 60 * 60;
}

} // namespace

Pairing::Pairing(const Settings& settings): m_settings(settings), m_asking(settings.always_ask, uint64_t {settings.ask_s} * 1000000), m_wake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
	m_library.Allow(settings.always_ask);
}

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
	m_runs   = true;
	m_thread = std::thread([this] { Main(); });
	Changed();
	return true;
}

void Pairing::End() {
	{
		std::lock_guard lock(m_mutex);
		m_over = true; // (whom it is still to unpair it does first)
	}
	Wake();
	if (m_thread.joinable()) {
		m_thread.join();
	}
	std::lock_guard use(m_use);
	if (m_folder < 0) {
		return;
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
		if (!m_library.IsRemovalSaved()) { // (the door's thread tries it, too, but there may be no session)
			(void)m_library.Save();
			wait_ms = m_library.IsRemovalSaved() ? -1 : SAVE_AGAIN_MS;
		}
		{
			std::lock_guard lock(m_mutex);
			if (m_over) {
				return;
			}
			const uint64_t now = NowUs();
			const uint64_t locked = m_library.ShutUntil();
			if (m_asking.May(now) != m_may || (locked > now) != m_locked || m_library.IsRemovalSaved() != m_saved) { // the time has run out, or the disk has room
				Changed();
			}
			for (const uint64_t until: {m_asking.Until(now), locked}) {
				if (until > now) {
					const int ms = static_cast<int>((until - now) / 1000 + 1);
					wait_ms      = wait_ms < 0 ? ms : std::min(wait_ms, ms);
				}
			}
		}
		std::array<pollfd, 3> on {pollfd {m_wake, POLLIN, 0}, pollfd {m_control, POLLIN, 0}, pollfd {m_also, POLLIN, 0}}; // (one that is -1 is left out)
		(void)poll(on.data(), on.size(), wait_ms);
		eventfd_t ignored = 0;
		(void)eventfd_read(m_wake, &ignored);
		if (on[1].revents != 0) {
			Control::Serve(m_control, *this);
		}
		if (on[2].revents != 0) {
			m_then();
		}
	}
}

bool Pairing::IsFull() const {
	return m_library.Devices().size() >= KytyLink::KnownDevices::MAX;
}

void Pairing::Changed() {
	const uint64_t now = NowUs();
	m_may              = m_asking.May(now);
	m_locked           = m_library.ShutUntil() > now;
	m_saved            = m_library.IsRemovalSaved();
	m_library.Allow(m_may && !IsFull());
	g_code_shown = !m_code.empty();
	Vr::g_link_revision++;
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
	const uint64_t  now = NowUs(), locked = m_library.ShutUntil(), until = m_asking.Until(now);
	using May = NewDevices::May;
	return {.may     = full ? May::Full : locked > now ? May::Locked : m_asking.Always() ? May::Always : m_asking.May(now) ? May::Now : May::No,
	        .until_s = full ? 0 : locked > now ? LockedUntil(locked, now) : until != 0 ? WallAt(until, now) : 0,
	        .code    = m_code,
	        .device  = m_device,
	        .unsaved = !m_library.IsRemovalSaved()};
}

void Pairing::LetAsk(bool on) {
	{
		std::lock_guard lock(m_mutex);
		const uint64_t  now = NowUs();
		if (!on) {
			m_asking.Close();
		} else if (m_library.ShutUntil() <= now) { // (else the menu and the plugin have it greyed)
			m_asking.Open(now);
		}
		Changed();
	}
	Wake(); // it waits for another time now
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
	const bool      may = m_asking.Shown(NowUs());
	m_device            = device;
	m_code              = may ? code : "";
	Changed(); // (when it may not, the library hears it by this, and takes the code back)
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' wants to be paired: {}\n", m_device, may ? "there is a code on the screen" : "but new devices may not ask any more"));
}

void Pairing::TakeAway(CodeGone why) {
	std::string locked_until;
	{
		std::lock_guard lock(m_mutex);
		const uint64_t  now = NowUs(), locked = m_library.ShutUntil();
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the code for '{}' is gone: {}\n", m_device, Why(why)));
		m_code.clear();
		m_device.clear();
		m_asking.Gone(why, now, locked > now);
		Changed();
		if (locked > now) {
			locked_until = "Locked until " + ClockText(LockedUntil(locked, now));
		}
	}
	Wake();
	if (why == CodeGone::NotSaved) {
		Graphics::NotifySystemMessage("Not paired", "Cannot be saved");
	}
	if (!locked_until.empty()) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: too many wrong codes, no new device gets one: {}\n", locked_until));
		Graphics::NotifySystemMessage("Pair device", locked_until);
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

} // namespace Libs::Link
