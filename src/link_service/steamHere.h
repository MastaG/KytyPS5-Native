#ifndef EMULATOR_SRC_LINK_SERVICE_STEAMHERE_H_
#define EMULATOR_SRC_LINK_SERVICE_STEAMHERE_H_

#include "link_service/titleRun.h"
#include "session/linkService.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>

namespace Libs::LinkService {

// The entry "Steam" of the library as the service knows it: whether it is offered, its start and its end. What it shows is another program's (link_steam/steamEntry.h), which this begins.
//
// It is offered when the machine's switch is on (link_steam/entrySwitch.h), off by default.
class SteamHere {
public:
	struct Settings {
		std::filesystem::path choice;  // the switch
		std::filesystem::path program; // Kyty
		std::filesystem::path busy;    // the machine's sign (link_steam/busySign.h)
		std::function<bool()> in_front {}; // Steam shows its page (link_steam/steamProgram.h). Without it only Steam's age says that it is there
	};
	SteamHere(Settings settings, const TitleRun& run): m_settings(std::move(settings)), m_run(run) {}

	[[nodiscard]] static bool Is(const KytyLink::TitleId& title);
	// Another number when Facts are others. Some calls of the system.
	[[nodiscard]] uint64_t Mark() const;
	// Nothing: it is switched off, or not in this build.
	[[nodiscard]] std::optional<KytyLink::TitleFacts> Facts() const;

	// TitlesHere's
	KytyLink::RunAnswer                        Start(KytyLink::LibraryText& text) const;
	std::optional<KytyLink::TitlesHere::Ended> HasEnded() const;
	void                                       EndFromOutside() const; // asks it to: it leaves gamescope in the right order, however long that takes

private:
	[[nodiscard]] bool IsOn() const;
	[[nodiscard]] bool IsInGamingMode() const;

	const Settings  m_settings;
	const TitleRun& m_run;
};

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_STEAMHERE_H_
