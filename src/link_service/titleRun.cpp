#include "link_service/titleRun.h"

#include "link_service/program.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <poll.h>
#include <string_view>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace Libs::LinkService {

namespace fs = std::filesystem;
using KytyLink::RunAnswer;
using KytyLink::RunEnd;

namespace {

constexpr uint64_t UNIT_US  = 2000000; // between two questions to systemd
constexpr uint64_t QUIET_US = 3000000; // nobody has asked for so long how a title has ended: now it is about its next run

constexpr int COMMAND_MS   = 10000; // systemd answers at once, but for a machine that is short of memory
constexpr int LISTENS_MS   = 3000;  // a title that is to end may still put things in order
constexpr int GONE_MS      = 2000;
constexpr int ENDS_MS      = LISTENS_MS + GONE_MS;
constexpr int LOOK_MS      = 20;    // between two looks at what a shell has started
constexpr int STEAM_BACK_S = 360;   // as long as the script gives it at most. A mark that is older is of one that was cut short

std::map<std::string, std::string> ReadWords(const fs::path& file) {
	std::map<std::string, std::string> all;
	std::ifstream                      in(file);
	for (std::string line; all.size() < 32 && std::getline(in, line);) {
		if (const auto cut = line.find('='); cut != std::string::npos) {
			all.emplace(line.substr(0, cut), line.substr(cut + 1));
		}
	}
	return all;
}

template <typename T>
T Number(const std::string& text) {
	T number = 0;
	(void)std::from_chars(text.data(), text.data() + text.size(), number);
	return number;
}

void Say(KytyLink::LibraryText& to, std::string_view text) {
	to = {};
	text.copy(to.data(), to.size() - 1);
}

// Seconds since it was written; nothing: it is not there.
std::optional<int64_t> AgeOf(const fs::path& file) {
	struct stat about {};
	if (lstat(file.c_str(), &about) != 0) {
		return std::nullopt;
	}
	return std::max<int64_t>(time(nullptr) - about.st_mtim.tv_sec, 0);
}

int64_t RunsFor(uint64_t began) {
	timespec up {};
	(void)clock_gettime(CLOCK_BOOTTIME, &up);
	return up.tv_sec - static_cast<int64_t>(began / static_cast<uint64_t>(sysconf(_SC_CLK_TCK)));
}

// A process by a descriptor, which cannot become another one's as a number can. Looked at once more behind it.
int Hold(int process, uint64_t began) {
	const int fd = static_cast<int>(syscall(SYS_pidfd_open, process, 0));
	if (fd >= 0 && (began == 0 || BeganAt(process) != began)) {
		close(fd);
		return -1;
	}
	return fd;
}

bool IsGone(int process, int within_ms) {
	pollfd wait {process, POLLIN, 0};
	return poll(&wait, 1, within_ms) == 1;
}

int LeftMs(uint64_t until_us) {
	const uint64_t now = KytyLink::NowUs();
	return now < until_us ? static_cast<int>((until_us - now) / 1000) : 0;
}

// First so that they can hear it, all at once, then for good. It takes no longer than until then, also when one does not go: the last GONE_MS of that are for those who did not listen.
void EndProcesses(const std::vector<int>& processes, uint64_t until_us) {
	for (const int process: processes) {
		(void)syscall(SYS_pidfd_send_signal, process, SIGTERM, nullptr, 0);
	}
	for (const int process: processes) {
		if (!IsGone(process, std::max(LeftMs(until_us) - GONE_MS, 0))) {
			(void)syscall(SYS_pidfd_send_signal, process, SIGKILL, nullptr, 0);
		}
	}
	for (const int process: processes) {
		(void)IsGone(process, LeftMs(until_us));
	}
}

// Those that this one has started, and itself when `began` says which it is.
void EndChildren(int process, uint64_t until_us, uint64_t began = 0) {
	std::vector<int> held;
	for (const int child: ChildrenOf(process)) {
		held.push_back(Hold(child, BeganAt(child)));
	}
	if (began != 0) {
		held.push_back(Hold(process, began));
	}
	std::erase(held, -1);
	EndProcesses(held, until_us);
	for (const int fd: held) {
		close(fd);
	}
}

// Whatever this shell has for a child, until it goes itself: it may be about to start the emulator.
enum class Shell : uint8_t { None, Gone, Stays };
Shell EndShell(int shell, uint64_t until_us) {
	const int held = Hold(shell, BeganAt(shell));
	if (held < 0) {
		return Shell::None;
	}
	bool gone = false;
	do {
		EndChildren(shell, until_us);
		gone = IsGone(held, LOOK_MS);
	} while (!gone && LeftMs(until_us) != 0);
	close(held);
	return gone ? Shell::Gone : Shell::Stays;
}

// systemd puts the environment's values in place of $NAME in a program's words, and $$ is a $.
std::string Plain(std::string word) {
	for (size_t at = 0; (at = word.find('$', at)) != std::string::npos; at += 2) {
		word.insert(at, 1, '$');
	}
	return word;
}

} // namespace

std::optional<TitleRun::Running> TitleRun::Now() const {
	auto    words = ReadWords(m_places.share / ".running-title");
	Running now {.title   = words["title"],
	             .unit    = words["unit"],
	             .process = Number<int>(words["pid"]),
	             .began   = Number<uint64_t>(words["began"]),
	             .shell   = Number<int>(words["shell"]),
	             .ended   = words["state"] == "ended",
	             .alone   = words["link"] == "0"};
	if (now.title.empty() || now.began == 0 || BeganAt(now.process) != now.began) {
		return std::nullopt;
	}
	return now;
}

std::optional<TitleRun::Seen> TitleRun::Runs() const {
	const auto now = Now();
	if (!now) {
		return std::nullopt;
	}
	std::error_code ignored; // (the script says how it has ended a moment before it says that it has, and has put the last one's word away long before it knows `alone`)
	return Seen {.title = now->title, .ended = now->ended, .alone = now->alone && !fs::exists(m_places.share / "data" / (".ended-" + now->title), ignored)};
}

TitleRun::Steam TitleRun::SteamIs() const {
	if (const auto age = AgeOf(m_places.runtime / "kytyps5-steam-back"); age && *age < STEAM_BACK_S) {
		return Steam::Coming;
	}
	std::string text;
	std::ifstream(m_places.home / ".steam" / "steam.pid") >> text;
	const int  process = Number<int>(text);
	const auto began   = BeganAt(process);
	std::string name;
	std::ifstream("/proc/" + std::to_string(process) + "/comm") >> name;
	if (began != 0 && name.starts_with("steam")) {
		return RunsFor(began) >= m_places.steam_settles_s ? Steam::Up : Steam::Coming;
	}
	// It is not there. When the session is one that starts it, it is on its way: from the start of the machine, or out of a title.
	std::string state, sessions;
	(void)RunProgram({"systemctl", "--user", "show", "-p", "ActiveState", "--value", "steam-launcher.service"}, COMMAND_MS, &state);
	(void)RunProgram({"systemctl", "--user", "list-units", "--state=active", "--no-legend", "--plain", "gamescope-session-plus@*.service"}, COMMAND_MS, &sessions);
	const bool launches = state.starts_with("active") || state.starts_with("activating") || state.starts_with("deactivating") || state.starts_with("reloading");
	return launches || sessions.find("gamescope-session-plus@") != std::string::npos ? Steam::Coming : Steam::Down;
}

bool TitleRun::HasScreen() const {
	std::error_code error;
	for (fs::directory_iterator it(m_places.screens, error), end; !error && it != end; it.increment(error)) {
		struct stat about {};
		if (lstat(it->path().c_str(), &about) == 0 && about.st_uid == geteuid()) {
			return true;
		}
	}
	return false;
}

void TitleRun::SayNext(const std::string& title, const char* word) const {
	const auto file = m_places.runtime / "kytyps5-next-start", made = m_places.runtime / "kytyps5-next-start.new";
	{
		std::ofstream out(made, std::ios::trunc);
		out << title << ' ' << word << ' ' << time(nullptr) << '\n';
	}
	std::error_code ignored;
	fs::rename(made, file, ignored);
}

void TitleRun::NoNext(const std::string& title) const {
	const auto  file = m_places.runtime / "kytyps5-next-start";
	std::string next;
	std::ifstream(file) >> next;
	if (std::error_code ignored; next == title) {
		fs::remove(file, ignored);
	}
}

RunAnswer TitleRun::Start(const ListedTitle& title, KytyLink::PlayOn on, const KytyLink::TitleId& before, KytyLink::LibraryText& text) {
	const std::string id = title.id.data();
	std::error_code   error;
	if (!fs::exists(title.path, error)) {
		return RunAnswer::NoFiles;
	}
	if (const auto now = Now()) {
		if (!now->ended && now->title != before.data()) { // (else it has said its last word to the service, and the script does not know it yet)
			Say(text, "Another game runs");
			return RunAnswer::Failed;
		}
		SayNext(id, "waits");
		return RunAnswer::NotYet;
	}
	const auto steam = SteamIs();
	if (steam == Steam::Coming) {
		return RunAnswer::NotYet;
	}
	if (steam == Steam::Down && !HasScreen()) {
		return RunAnswer::NoScreen;
	}
	fs::remove(m_places.share / "data" / (".ended-" + id), error);
	fs::remove(m_places.runtime / "kytyps5-stopped", error);
	SayNext(id, on == KytyLink::PlayOn::OnScreen ? "screen" : on == KytyLink::PlayOn::InHeadset ? "headset" : "set");
	std::vector<std::string> words {"systemd-run", "--user", "--collect", "--quiet"};
	m_unit.clear();
	if (steam == Steam::Up && !title.steam.empty()) {
		words.insert(words.end(), {"--", "steam", "steam://rungameid/" + title.steam});
	} else {
		if (steam == Steam::Down) { // As the script makes it for itself when it has unloaded Steam, and leaves Steam alone
			const char* swap = std::getenv("KYTYPS5_SWAP");
			m_unit           = "kytyps5-" + id;
			(void)RunProgram({"systemctl", "--user", "reset-failed", m_unit}, COMMAND_MS);
			words.insert(words.end(), {"--unit=" + m_unit, "-p", swap != nullptr && std::string_view(swap) == "1" ? "MemorySwapMax=infinity" : "MemorySwapMax=0", "-p", "OOMPolicy=continue", "-E",
			                           "KYTYPS5_DETACHED=1", "-E", "KYTYPS5_SERIES_STEAM_DOWN=1", "-E", "KYTYPS5_END_SCREEN=1"}); // (no test run: a crash is shown)
		}
		words.insert(words.end(), {"--", Plain(m_places.script), Plain(title.path)});
		for (const auto& option: title.options) {
			words.push_back(Plain(option));
		}
	}
	if (RunProgram(words, COMMAND_MS) != 0) {
		NoNext(id);
		Say(text, "Cannot be started");
		return RunAnswer::Failed;
	}
	m_started    = id;
	m_started_us = KytyLink::NowUs();
	m_ended.clear();
	m_asked = {};
	return RunAnswer::Accepted;
}

std::optional<KytyLink::TitlesHere::Ended> TitleRun::HasEnded(const KytyLink::TitleId& title, uint64_t now_us) {
	const std::string id      = title.data();
	const bool        ours    = m_started == id;
	const auto        file    = m_places.share / "data" / (".ended-" + id);
	const auto        is_over = [&](RunEnd why, const std::string& text = {}) {
		KytyLink::TitlesHere::Ended how {.why = why};
		Say(how.text, text);
		if (ours) {
			m_started.clear();
			NoNext(id); // (its script has it, or never came)
		}
		m_ended.clear();
		m_asked = {};
		return how;
	};
	if (m_asked.title != id || now_us > m_asked.last_us + QUIET_US) {
		m_asked = {.title = id, .since_us = now_us};
	}
	m_asked.last_us = now_us;
	// (one that is older is of a run before this one, which had no script)
	if (const auto age = AgeOf(file); age && (ours || *age < 60)) {
		auto words = ReadWords(file);
		if (m_ended == id) {
			return is_over(RunEnd::Stopped);
		}
		const auto& why = words["why"];
		return is_over(why == "quit"          ? RunEnd::Quit
		               : why == "crashed"     ? RunEnd::Crashed
		               : why == "memory"      ? RunEnd::OutOfMemory
		               : why == "not-started" ? RunEnd::NotStarted
		               : why == "stopped"     ? RunEnd::Stopped
		                                      : RunEnd::Unknown,
		               why == "quit" ? "" : words["text"]); // (what went wrong after that is for the log: AfterQuit)
	}
	const auto now = Now();
	if (m_ended == id && (!now || now->title != id || now_us >= m_ended_us + KILL_US)) {
		return is_over(RunEnd::Stopped);
	}
	if (now && now->title == id) {
		return std::nullopt;
	}
	if (!ours) {
		return now_us >= m_asked.since_us + UNSAID_US ? std::optional(is_over(RunEnd::Unknown)) : std::nullopt;
	}
	if (now) { // somebody was quicker with another one
		return is_over(RunEnd::NotStarted, "Another game runs");
	}
	bool gone = now_us >= m_started_us + KytyLink::LinkService::STARTS_US;
	if (!gone && !m_unit.empty() && now_us >= m_started_us + GOES_US && now_us >= m_unit_us) {
		m_unit_us = now_us + UNIT_US;
		gone = RunProgram({"systemctl", "--user", "is-active", "--quiet", m_unit}, COMMAND_MS) > 0;
	}
	return gone ? std::optional(is_over(RunEnd::NotStarted)) : std::nullopt;
}

std::optional<std::string> TitleRun::AfterQuit(const std::string& id) const {
	auto words = ReadWords(m_places.share / "data" / (".ended-" + id));
	return words["why"].empty() ? std::nullopt : std::optional(words["why"] == "quit" ? words["text"] : std::string());
}

void TitleRun::EndFromOutside(const KytyLink::TitleId& title, int process, uint64_t now_us) {
	const std::string id = title.data();
	m_ended              = id;
	m_ended_us           = now_us;
	NoNext(id);
	auto       now = Now();
	const bool its = now && now->title == id;
	if (its) { // Its script takes it away, and starts no emulator behind it. Looked at once more after that: either the script sees this, or here is seen what the script does
		std::ofstream(m_places.runtime / "kytyps5-stopped", std::ios::trunc) << id << '\n';
		now = Now();
	}
	const uint64_t until = KytyLink::NowUs() + ENDS_MS * 1000;
	if (process >= 0) {
		EndProcesses({process}, until);
	}
	if (its && now && !now->ended) {
		// (the emulator. It may have replaced itself by the title's next program, and is the same process then)
		const auto shell = EndShell(now->shell, until);
		if (shell == Shell::Gone || (shell == Shell::None && process >= 0)) { // The script puts things in order: it brings Steam back.
			return;
		}
		// It has not come to the emulator yet, or that does not go. All of a unit hears it at once, and the script can still bring Steam back.
		if (!now->unit.empty()) {
			(void)RunProgram({"systemctl", "--user", "stop", "--no-block", now->unit}, COMMAND_MS);
		} else { // (its children, too: one of them is the shell that is about to start the emulator, and would do so without it)
			EndChildren(now->process, KytyLink::NowUs() + ENDS_MS * 1000, now->began);
		}
	} else if (!its && m_started == id && !m_unit.empty()) {
		(void)RunProgram({"systemctl", "--user", "stop", "--no-block", m_unit}, COMMAND_MS);
	}
}

} // namespace Libs::LinkService
