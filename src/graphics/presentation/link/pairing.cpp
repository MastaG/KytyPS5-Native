#include "graphics/presentation/link/pairing.h"

#include "common/logging/log.h"
#include "graphics/presentation/link/control.h"
#include "graphics/presentation/link/devices.h"
#include "graphics/presentation/linkStatus.h"
#include "session/calendar.h"
#include "transport/sleeper.h"

#include <array>
#include <cerrno>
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
		case CodeGone::Closed: return "new devices may not ask any more";
	}
	return "";
}

} // namespace

Pairing::Pairing(const Settings& settings): m_settings(settings), m_asking(settings.always_ask, uint64_t {settings.ask_s} * 1000000), m_wake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
	m_library.Allow(settings.always_ask);
}

Pairing::~Pairing() {
	End();
	close(m_wake);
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
	m_thread = std::thread([this] { Main(); });
	std::lock_guard lock(m_mutex);
	Changed();
	return true;
}

void Pairing::End() {
	{
		std::lock_guard lock(m_mutex);
		m_over = true;
	}
	Wake();
	if (m_thread.joinable()) {
		m_thread.join();
	}
	std::lock_guard use(m_use);
	if (m_folder < 0) {
		return;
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
		{
			std::lock_guard lock(m_mutex);
			if (m_over) {
				return;
			}
			const uint64_t now = NowUs();
			if (m_asking.May(now) != m_may) { // the time has run out
				Changed();
			}
			if (const uint64_t until = m_asking.Until(now); until != 0) {
				wait_ms = static_cast<int>((until - now) / 1000 + 1);
			}
		}
		std::array<pollfd, 2> on {pollfd {m_wake, POLLIN, 0}, pollfd {m_control, POLLIN, 0}}; // (one that is -1 is left out)
		(void)poll(on.data(), on.size(), wait_ms);
		eventfd_t ignored = 0;
		(void)eventfd_read(m_wake, &ignored);
		if (on[1].revents != 0) {
			Control::Serve(m_control, *this);
		}
	}
}

bool Pairing::IsFull() const {
	return m_library.Devices().size() >= KytyLink::KnownDevices::MAX;
}

void Pairing::Changed() {
	const uint64_t now = NowUs();
	m_may              = m_asking.May(now);
	m_library.Allow(m_may && !IsFull());
	const uint64_t until = m_asking.Until(now);
	m_until_s            = until == 0 ? 0 : static_cast<int64_t>(KytyLink::WallSeconds() + (until - now) / 1000000);
	g_code_shown         = !m_code.empty();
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
	return ListOf(devices, m_by_secret, KytyLink::WallSeconds());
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
	const bool ok = m_library.Remove(key, error);
	if (!ok) {
		why = error.Any() ? error.Text() : "it is not on the list";
	}
	std::lock_guard lock(m_mutex);
	Changed();
	return ok;
}

NewDevices Pairing::New() const {
	const bool      full = IsFull();
	std::lock_guard lock(m_mutex);
	using May = NewDevices::May;
	return {.may     = full ? May::Full : m_asking.Always() ? May::Always : m_asking.May(NowUs()) ? May::Now : May::No,
	        .until_s = m_until_s,
	        .code    = m_code,
	        .device  = m_device};
}

void Pairing::LetAsk(bool on) {
	{
		std::lock_guard lock(m_mutex);
		on ? m_asking.Open(NowUs()) : m_asking.Close();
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
	m_code   = code;
	m_device = device;
	m_asking.Shown();
	Changed();
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' wants to be paired: there is a code on the screen\n", m_device));
}

void Pairing::TakeAway(CodeGone why) {
	{
		std::lock_guard lock(m_mutex);
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the code for '{}' is gone: {}\n", m_device, Why(why)));
		m_code.clear();
		m_device.clear();
		m_asking.Gone(why, NowUs());
		Changed();
	}
	Wake();
}

void Pairing::Paired(const KytyLink::KnownDevice& device) {
	std::lock_guard lock(m_mutex);
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' is paired\n", device.name.data()));
	Changed();
}

void Pairing::Unpaired(const KytyLink::KnownDevice& device) {
	std::lock_guard lock(m_mutex);
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: '{}' has unpaired this machine\n", device.name.data()));
	Changed();
}

} // namespace Libs::Link
