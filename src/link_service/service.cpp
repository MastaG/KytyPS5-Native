#include "link_service/service.h"

#include "common/logging/log.h"
#include "graphics/presentation/link/homeAddress.h"
#include "graphics/presentation/link/pairing.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/settings.h"
#include "link_service/machineTitles.h"
#include "link_steam/busySign.h"
#include "link_steam/entrySwitch.h"
#include "link_steam/steamProgram.h"
#include "session/announcer.h"
#include "session/linkService.h"
#include "transport/sleeper.h"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace Libs::LinkService {

namespace fs = std::filesystem;
using KytyLink::Family;

namespace {

constexpr int AGAIN_MS = 1000; // what is lacking is tried again
constexpr int LOOK_MS  = 2000; // whether KytyLink is still switched on, and this program still the one that is installed

std::string Env(const char* name) {
	const char* v = std::getenv(name);
	return v != nullptr ? v : "";
}

// The service from its start to its end. One thread of its own, the program's first; the library's and that of the devices come with it.
class Service {
public:
	explicit Service(uint64_t closes_us)
	    : m_settings(Link::Asked()), m_program(fs::read_symlink("/proc/self/exe", m_ignored)), m_built(MarkOfFile("/proc/self/exe")),
	      m_pairing(m_settings, Link::Pairing::For::Service, [this] { m_service.RightsChanged(); }), m_titles(Machine()) {
		m_times.closes_us = closes_us != 0 ? closes_us : m_times.closes_us;
	}

	int Run();

private:
	[[nodiscard]] MachineTitles::Settings Machine();
	[[nodiscard]] bool                    IsSwitchedOn() const;
	[[nodiscard]] bool                    IsReplaced();
	bool                                  Step(); // false: something is still lacking
	bool                                  OpenDoors(std::string& lack);
	void                                  SayWhere();
	void                                  End(bool off);
	void                                  Lacks(const std::string& what);
	void                                  LookAfterQuit();

	std::error_code                  m_ignored;
	const Link::Settings             m_settings;
	KytyLink::ServiceTimes           m_times;
	const fs::path                   m_program;
	const uint64_t                   m_built;
	Link::Pairing                    m_pairing; // these two longer than the service
	MachineTitles                    m_titles;
	KytyLink::LinkService            m_service;
	KytyLink::Announcer              m_announcer;
	std::array<char, 64>             m_name {};
	bool                             m_begun = false, m_listens = false;
	std::array<KytyLink::Address, 2> m_doors {};
	std::string                      m_lack; // as the log has it
	std::string                      m_follows; // the title whose script is to say how it ended
};

MachineTitles::Settings Service::Machine() {
	const fs::path home = Env("HOME");
	const auto     in   = [&home](const char* name, const char* usual) { return Env(name).empty() ? home / usual : fs::path(Env(name)); };
	const auto     runtime = Env("XDG_RUNTIME_DIR"), script = Env("KYTY_KYTYLINK_RUN");
	return {.list      = fs::path(m_settings.folder) / "titles.json",
	        .art       = in("XDG_CACHE_HOME", ".cache") / "KytyPS5-Native" / "link-art",
	        .places    = {.script  = script.empty() ? m_program.parent_path() / "kytyps5-run.sh" : fs::path(script),
	                      .share   = in("XDG_DATA_HOME", ".local/share") / "KytyPS5-Native",
	                      .runtime = runtime.empty() ? "/run/user/" + std::to_string(getuid()) : runtime,
	                      .home    = home},
	        .may_start = [this](const KytyLink::PublicKey& device) { return m_pairing.MayStart(device); },
	        .steam     = {.choice   = LinkSteam::SwitchIn(fs::path(m_settings.folder).parent_path()),
	                      .program  = m_program,
	                      .busy     = Env("KYTY_KYTYLINK_BUSY").empty() ? LinkSteam::BusyFile(runtime.empty() ? "/run/user/" + std::to_string(getuid()) : runtime) : fs::path(Env("KYTY_KYTYLINK_BUSY")),
	                      .in_front = LinkSteam::IsSteamInFront}};
}

void Service::Lacks(const std::string& what) {
	if (what != std::exchange(m_lack, what) && !what.empty()) {
		Log::WriteToConsoleAndLog(fmt::format("KytyLink: the service waits: {}\n", what));
	}
}

// A title that crashes after its player has left it: nobody is told, here or on the screen, for he is done with it. But the log knows.
void Service::LookAfterQuit() {
	if (const auto how = m_follows.empty() ? std::nullopt : m_titles.AfterQuit(m_follows)) {
		if (!how->empty()) {
			Log::WriteToConsoleAndLog(fmt::format("KytyLink: {} went wrong while it was quitting: {}\n", m_follows, *how));
		}
		m_follows.clear();
	}
	// Also when nothing was heard of the one before: that never comes any more. (What is still there of the run before goes when the script begins.)
	if (const auto now = m_service.Status().now; now.step != KytyLink::RunStep::Nothing && m_follows != now.title.data() && !m_titles.AfterQuit(now.title.data())) {
		m_follows = now.title.data();
	}
}

// The system's switch, which is the Decky plugin's or the run script's. It takes the file away before it ends the unit.
bool Service::IsSwitchedOn() const {
	std::string word;
	std::ifstream(fs::path(m_settings.folder).parent_path() / "kytylink") >> word;
	return word == "network";
}

// Another one lies in its place: the system starts that one when this has ended. (While there is none it is just being put there.)
bool Service::IsReplaced() {
	std::error_code error;
	return fs::exists(m_program, error) && MarkOfFile(m_program) != m_built;
}

void Service::SayWhere() {
	KytyLink::AnnouncerSettings settings {.key = m_pairing.Library().Shown(), .name = m_name, .doors = m_doors};
	KytyLink::Error             error;
	settings.port = m_settings.port;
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

bool Service::OpenDoors(std::string& lack) {
	KytyLink::Error error;
	const auto      doors = m_settings.at.empty() ? Link::HomeAddresses(m_settings.port) : Link::OnlyAt(m_settings.at, m_settings.port);
	if (doors[0].family == Family::None && doors[1].family == Family::None) {
		lack = m_settings.at.empty() ? "this machine has no address in a home network" : "KYTY_KYTYLINK_AT=" + m_settings.at + ": no address";
		return false;
	}
	if (!m_service.Listen(doors, &m_pairing.Library(), error)) {
		lack = error.Text();
		return false;
	}
	m_doors = doors;
	SayWhere();
	std::string at;
	for (const auto& door: doors) {
		if (door.family != Family::None) {
			at += (at.empty() ? "" : " and ") + std::string(KytyLink::AddressText(door).data());
		}
	}
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: the service is ready at {}\n", at));
	return true;
}

// In the order of docs/SERVICE.md: its own lock and the socket for titles, by which one that has the door lets go of it; the files; the door.
bool Service::Step() {
	std::string     lack;
	KytyLink::Error error;
	if (!m_begun) {
		KytyLink::ServiceSettings settings {.titles = &m_titles, .socket = fs::path(m_settings.folder) / "title", .times = m_times};
		std::error_code           ignored;
		fs::create_directories(fs::path(m_settings.folder).parent_path(), ignored);
		(void)mkdir(m_settings.folder.c_str(), 0700);
		if (!Link::ReadSecret(m_settings, settings.secret, lack)) {
			Lacks(lack);
			return false;
		}
		if (!m_service.Begin(settings, error)) {
			Lacks(error.Text());
			return false;
		}
		m_begun = true;
	}
	if (!m_listens) {
		m_listens = m_pairing.Begin(m_name.data(), lack) && OpenDoors(lack);
	}
	Lacks(lack);
	return m_listens;
}

void Service::End(bool off) {
	m_announcer.End();
	if (std::exchange(m_begun, false)) {
		m_service.End(off);
	}
	m_pairing.End();
	m_listens = false;
}

int Service::Run() {
	sigset_t ends;
	sigemptyset(&ends);
	sigaddset(&ends, SIGTERM);
	sigaddset(&ends, SIGINT);
	(void)signal(SIGPIPE, SIG_IGN);
	const int end  = signalfd(-1, &ends, SFD_CLOEXEC | SFD_NONBLOCK);
	const int home = m_settings.at.empty() ? Link::WatchHome() : -1;
	(void)gethostname(m_name.data(), m_name.size() - 1);
	bool on = true;
	while (true) {
		const bool is_on = IsSwitchedOn();
		if (is_on != std::exchange(on, is_on)) { // Whoever has switched it off ends this program next. It does not end by itself: the system would start it again and again
			Log::WriteToConsoleAndLog(is_on ? "KytyLink: switched on again\n" : "KytyLink: switched off\n");
			if (is_on) { // (with all of it new)
				return 0;
			}
			End(true);
		}
		const bool complete = !on || Step();
		LookAfterQuit();
		if (m_begun && IsReplaced()) {
			using KytyLink::RunStep;
			if (const auto step = m_service.Status().now.step; step != RunStep::Starting && step != RunStep::Closing && step != RunStep::NoAnswer) {
				Log::WriteToConsoleAndLog("KytyLink: the service was updated, and starts again\n");
				End(false);
				return 0;
			}
		}
		std::array<pollfd, 2> wait {pollfd {end, POLLIN, 0}, pollfd {home, POLLIN, 0}}; // (one that is -1 is left out)
		(void)poll(wait.data(), wait.size(), complete ? LOOK_MS : AGAIN_MS);
		if (wait[0].revents != 0) {
			End(!IsSwitchedOn());
			return 0;
		}
		if (wait[1].revents != 0) {
			Link::TakeHomeNews(home);
			if (m_listens && !Link::StillRight(m_doors, Link::HomeCards())) { // (those who are connected stay)
				Log::WriteToConsoleAndLog("KytyLink: this machine has other addresses in the home network now\n");
				m_announcer.End();
				m_listens = false;
			}
		}
	}
}

} // namespace

int Main(uint64_t closes_us) {
	(void)pthread_setname_np(pthread_self(), "KytyLink"); // no game: whoever looks for one by the program's name does not find this
	// For signalfd, and before there is a thread.
	sigset_t ends;
	sigemptyset(&ends);
	sigaddset(&ends, SIGTERM);
	sigaddset(&ends, SIGINT);
	(void)pthread_sigmask(SIG_BLOCK, &ends, nullptr);
	if (const auto& settings = Link::Asked(); !settings.wrong.empty()) {
		std::fprintf(stderr, "KytyLink: %s\n", settings.wrong.c_str());
		return 1;
	}
	const auto service = std::make_unique<Service>(closes_us);
	return service->Run();
}

} // namespace Libs::LinkService
