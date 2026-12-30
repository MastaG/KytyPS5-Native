#include "link_service/steamHere.h"

#include "link_service/program.h"
#include "link_steam/busySign.h"
#include "link_steam/steamProgram.h"
#include "session/line.h"

#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace Libs::LinkService {

using KytyLink::RunAnswer;

namespace {

constexpr const char* UNIT       = "kytylink-steam.service";
constexpr int         COMMAND_MS = 10000;

void Say(KytyLink::LibraryText& to, std::string_view text) {
	to = {};
	text.copy(to.data(), to.size() - 1);
}

} // namespace

bool SteamHere::Is(const KytyLink::TitleId& title) {
	return std::strcmp(title.data(), LinkSteam::ENTRY_ID) == 0;
}

bool SteamHere::IsOn() const {
	std::string word;
	std::ifstream(m_settings.choice) >> word;
	return word == "on" && LinkSteam::IsInThisBuild();
}

// Its socket for programs beside the ones that it shows. That there are pictures only the entry's program can find out.
bool SteamHere::IsInGamingMode() const {
	std::error_code error;
	return std::filesystem::is_socket(m_run.Runtime() / "gamescope-0", error);
}

uint64_t SteamHere::Mark() const {
	return Mixed(MarkOfFile(m_settings.choice), IsInGamingMode() ? 1 : 0);
}

std::optional<KytyLink::TitleFacts> SteamHere::Facts() const {
	if (!IsOn()) {
		return std::nullopt;
	}
	KytyLink::TitleFacts facts {.files = IsInGamingMode() ? KytyLink::TitleFiles::Here : KytyLink::TitleFiles::Away, .screen = true};
	KytyLink::SetText(facts.id, LinkSteam::ENTRY_ID);
	KytyLink::SetText(facts.name, "Steam");
	return facts;
}

RunAnswer SteamHere::Start(KytyLink::LibraryText& text) const {
	const auto no = [&text](std::string_view why) {
		Say(text, why);
		return RunAnswer::Failed;
	};
	if (!IsOn()) {
		return RunAnswer::NotListed;
	}
	if (LinkSteam::IsBusy(m_settings.busy)) {
		return no("System is busy");
	}
	if (const auto now = m_run.Runs()) { // a title without KytyLink, or one that has ended and is being put away
		return now->ended ? RunAnswer::NotYet : no("Another game runs");
	}
	switch (m_run.SteamIs()) {
		case TitleRun::Steam::Coming: return RunAnswer::NotYet;
		case TitleRun::Steam::Down: return no("Steam is not running");
		case TitleRun::Steam::Up: break;
	}
	if (!IsInGamingMode()) {
		return no("Not in Gaming Mode");
	}
	if (RunProgram({"systemctl", "--user", "--quiet", "is-active", UNIT}, COMMAND_MS) == 0) { // the one before leaves gamescope just now: that takes some seconds
		return RunAnswer::NotYet;
	}
	// A unit of its own. It is told to end long before it is killed, and nobody else in it is hit (link_steam/capture.h says what a killed one can do).
	std::vector<std::string> words {"systemd-run", "--user",         "--collect", "--quiet",          std::string("--unit=") + UNIT, "-p", "KillMode=mixed",
	                                "-p",          "TimeoutStopSec=20", "-p",        "MemoryMax=1G", "-p",                          "TasksMax=64"};
	for (char** one = environ; *one != nullptr; one++) { // its switches (docs/KYTYLINK.md), and where the folder with the socket is
		if (const std::string_view entry(*one); entry.starts_with("KYTY_KYTYLINK_") || entry.starts_with("XDG_CONFIG_HOME=")) {
			words.insert(words.end(), {"-E", std::string(entry)});
		}
	}
	words.insert(words.end(), {"--", m_settings.program.string(), "--link-steam"});
	return RunProgram(words, COMMAND_MS) == 0 ? RunAnswer::Accepted : no("Cannot be started");
}

std::optional<KytyLink::TitlesHere::Ended> SteamHere::HasEnded() const {
	if (RunProgram({"systemctl", "--user", "--quiet", "is-active", UNIT}, COMMAND_MS) == 0) {
		return std::nullopt;
	}
	KytyLink::TitlesHere::Ended how {.why = KytyLink::RunEnd::Crashed};
	return how;
}

void SteamHere::EndFromOutside() const {
	(void)RunProgram({"systemctl", "--user", "--no-block", "stop", UNIT}, COMMAND_MS);
}

} // namespace Libs::LinkService
