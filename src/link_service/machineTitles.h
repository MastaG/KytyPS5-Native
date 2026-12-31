#ifndef EMULATOR_SRC_LINK_SERVICE_MACHINETITLES_H_
#define EMULATOR_SRC_LINK_SERVICE_MACHINETITLES_H_

#include "link_service/steamHere.h"
#include "link_service/steamArt.h"
#include "link_service/titleArt.h"
#include "link_service/titleList.h"
#include "link_service/titleRun.h"
#include "session/linkService.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace Libs::LinkService {

// This machine for the library's service: its titles, their pictures, and how one is started and ended.
class MachineTitles final: public KytyLink::TitlesHere {
public:
	struct Settings {
		std::filesystem::path                           list; // titles.json
		std::filesystem::path                           art;  // for the copies of the pictures
		Places                                          places;
		std::function<bool(const KytyLink::PublicKey&)> may_start; // any thread
		SteamHere::Settings                             steam;
	};
	explicit MachineTitles(Settings settings);

	uint64_t             Revision() override;
	bool                 Titles(std::vector<KytyLink::TitleFacts>& titles) override;
	KytyLink::ArtLack    Art(const KytyLink::TitleId& title, KytyLink::ArtKind kind, KytyLink::ArtSize size, bool jpeg, bool title_runs, ArtCopy& copy) override;
	KytyLink::RunAnswer  Start(const KytyLink::TitleId& title, KytyLink::PlayOn on, const KytyLink::TitleId& before, KytyLink::LibraryText& text) override;
	std::optional<Ended> HasEnded(const KytyLink::TitleId& title) override;
	std::optional<Begun> Begins() override;
	std::optional<Begun> Alone() override;
	void                 EndFromOutside(const KytyLink::TitleId& title, int process) override;
	bool                 MayStart(const KytyLink::PublicKey& device) override { return m_settings.may_start(device); }
	void                 Log(const char* line) override;

	[[nodiscard]] std::optional<std::string> AfterQuit(const std::string& id) const { return m_run.AfterQuit(id); }

private:
	[[nodiscard]] Begun              Named(const std::string& title) const;
	bool                             Look(); // reads the list when it is another one
	[[nodiscard]] const ListedTitle* Find(const KytyLink::TitleId& title) const;
	void                             SayOnce(const std::string& what);

	const Settings                     m_settings;
	TitleArt                           m_art;
	TitleRun                           m_run;
	SteamHere                          m_steam {m_settings.steam, m_run};
	const SteamArt                     m_steam_art {m_settings.places.home / ".steam/root"}; // (that is Steam's own link to where it is)
	std::vector<ListedTitle>           m_list;
	std::vector<std::filesystem::path> m_folders; // that the titles lie in: when one comes or goes, its drive has
	uint64_t                           m_mark = 0; // of the file that was read
	std::string                        m_said;     // the last lack
};

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_MACHINETITLES_H_
