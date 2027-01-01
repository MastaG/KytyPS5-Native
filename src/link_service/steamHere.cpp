#include "link_service/steamHere.h"

#include "link_service/program.h"
#include "link_steam/busySign.h"
#include "link_steam/entrySwitch.h"
#include "link_steam/steamProgram.h"
#include "session/line.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace Libs::LinkService {

using KytyLink::RunAnswer;

namespace {

constexpr const char* UNIT       = "kytylink-steam.service";
constexpr int         COMMAND_MS = 10000;

void Say(KytyLink::LibraryText& to, std::string_view text) {
	to = {};
	text.copy(to.data(), to.size() - 1);
}

// The entry's program: also while systemd ends it, which takes as long as gamescope does ("deactivating": not "active", and another one cannot be begun yet).
bool IsThere() {
	std::string state;
	return RunProgram({"systemctl", "--user", "show", "--property=ActiveState", "--value", UNIT}, COMMAND_MS, &state) == 0 && !state.empty() && !state.starts_with("inactive") && !state.starts_with("failed");
}

} // namespace

bool SteamHere::Is(const KytyLink::TitleId& title) {
	return std::strcmp(title.data(), LinkSteam::ENTRY_ID) == 0;
}

bool SteamHere::IsOn() const {
	return LinkSteam::IsInThisBuild() && LinkSteam::IsSwitchedOn(m_settings.choice);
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
		return no("System busy");
	}
	if (const auto now = m_run.Runs()) { // a title without KytyLink, or one that has ended and is being put away
		return now->ended ? RunAnswer::NotYet : no("Another game runs");
	}
	switch (m_run.SteamIs()) {
		case TitleRun::Steam::Coming:
			if (m_settings.in_front && m_settings.in_front()) { // that is all that this entry needs. (A title needs Steam's age: its script stops Steam, and one that is still starting hangs then)
				break;
			}
			return RunAnswer::NotYet;
		case TitleRun::Steam::Down: return no("No Steam");
		case TitleRun::Steam::Up: break;
	}
	if (!IsInGamingMode()) {
		return no("Desktop mode");
	}
	if (IsThere()) { // the one before leaves gamescope just now: that takes some seconds, or longer with a gamescope that hangs. (The service tries for two minutes, and then says this to the app)
		Say(text, "Still ending");
		return RunAnswer::NotYet;
	}
	// A unit of its own. When the session ends it is told to end long before it is killed, and it is slowed down long before it is killed for its memory: a killed one can take gamescope with it (link_steam/capture.h).
	std::vector<std::string> words {"systemd-run", "--user",         "--collect", "--quiet",          std::string("--unit=") + UNIT, "-p", "KillMode=mixed",
	                                "-p",          "TimeoutStopSec=20", "-p",        "MemoryHigh=768M", "-p", "MemoryMax=1G", "-p",                          "TasksMax=64"};
	for (const char* const name: LinkSteam::READS) {
		if (const char* const value = std::getenv(name); value != nullptr) {
			words.insert(words.end(), {"-E", std::string(name) + "=" + value});
		}
	}
	words.insert(words.end(), {"--", m_settings.program.string(), "--link-steam"});
	return RunProgram(words, COMMAND_MS) == 0 ? RunAnswer::Accepted : no("Cannot be started");
}

std::optional<KytyLink::TitlesHere::Ended> SteamHere::HasEnded() const {
	if (IsThere()) {
		return std::nullopt;
	}
	KytyLink::TitlesHere::Ended how {.why = KytyLink::RunEnd::Crashed};
	return how;
}

void SteamHere::EndFromOutside() const {
	// (not `stop`: that kills it after TimeoutStopSec, and it has to stay for as long as gamescope has not come to rest (link_steam/capture.h). So that time counts only when the session itself ends)
	(void)RunProgram({"systemctl", "--user", "kill", "--kill-whom=main", "--signal=TERM", UNIT}, COMMAND_MS);
}

} // namespace Libs::LinkService
