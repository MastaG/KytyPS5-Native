#ifndef EMULATOR_SRC_LINK_SERVICE_TITLERUN_H_
#define EMULATOR_SRC_LINK_SERVICE_TITLERUN_H_

#include "link_service/titleList.h"
#include "session/linkService.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

// Starts and ends a title on this machine as its player would: by Steam when that is up, else by the run script (tools/kytyps5-native/kytyps5-run.sh). What goes on it reads from small
// files of the script's; both ends of each are named here.
//
//   <share>/.running-title     beside the script's lock: title=, pid= and began= (of the script), unit=, shell= (the parent of the emulator; empty until just before there is one), link= (1: the emulator was told to
//                              take part in KytyLink, 0: it was not; empty like shell, and with a script from before there was this word), state= runs or ended. It counts for as long as that
//                              process is there. `ended`: the title has ended, and the script still shows how, plays a video or brings Steam back
//   <share>/data/.ended-<id>   how the last run ended: status=, why=, text= (with quit: how it crashed after that). Gone while the title runs. The script says it after it has taken
//                              kytyps5-next-start away, so that this is never the next start's
//   <runtime>/kytyps5-next-start   from here: "<id> <word> <seconds since 1970>". `screen`, `headset`, `set` (as the player has set it): how this title is to be started, once and for
//                                  three minutes. `waits`: a title waits, and the end screen gives way; said again each second, and good for ten. The script of that title
//                                  takes it away, also when another one runs already
//   <runtime>/kytyps5-steam-back   Steam is being brought back
//   <runtime>/kytyps5-stopped      from here: the id of the title that is being ended from outside, about which the script says nothing on the screen. It starts no emulator for
//                                  it any more, also in the midst of a restart
namespace Libs::LinkService {

struct Places {
	std::filesystem::path script;
	std::filesystem::path share;   // ~/.local/share/KytyPS5-Native
	std::filesystem::path runtime; // /run/user/<id>
	std::filesystem::path home;    // where .steam is
	std::filesystem::path screens = "/tmp/.X11-unix";
	int                   steam_settles_s = 20; // it takes no word for so long after it was started
};

class TitleRun {
public:
	static constexpr uint64_t GOES_US = 5000000;  // so long after the service has asked for it the script may take to say how a title ended
	static constexpr uint64_t KILL_US = 15000000; // and so long one that was ended from outside to be gone
	// So long one is looked for that this has not started and whose script says nothing. Longer than the service asks about one that is gone without a word, which is a crash.
	static constexpr uint64_t UNSAID_US = 6000000;
	static_assert(UNSAID_US > KytyLink::LinkService::ENDS_US);

	explicit TitleRun(Places places): m_places(std::move(places)) {}

	// TitlesHere's
	KytyLink::RunAnswer                                Start(const ListedTitle& title, KytyLink::PlayOn on, const KytyLink::TitleId& before, KytyLink::LibraryText& text);
	std::optional<KytyLink::TitlesHere::Ended>         HasEnded(const KytyLink::TitleId& title, uint64_t now_us);
	void                                               EndFromOutside(const KytyLink::TitleId& title, int process, uint64_t now_us);

	// Any thread. The script's last word on a title that its player had left: how it crashed after that; empty: it did not. None: it has not said it yet.
	[[nodiscard]] std::optional<std::string>           AfterQuit(const std::string& id) const;

	// For the entry "Steam" (steamHere.h).
	struct Seen {
		std::string title;
		bool        ended = false; // it is still being put away
		bool        alone = false; // without KytyLink: it never comes to the service
	};
	[[nodiscard]] std::optional<Seen> Runs() const; // a title of Kyty's, from the first moment of its script on, whoever has started it
	enum class Steam : uint8_t { Up, Coming, Down };
	[[nodiscard]] Steam                        SteamIs() const;
	[[nodiscard]] const std::filesystem::path& Runtime() const { return m_places.runtime; }

private:
	struct Running {
		std::string title, unit;
		int         process = 0; // the script
		uint64_t    began   = 0;
		int         shell   = 0;
		bool        ended   = false;
		bool        alone   = false; // as Seen's
	};
	[[nodiscard]] std::optional<Running> Now() const; // the script that runs a title
	[[nodiscard]] bool  HasScreen() const;
	void                SayNext(const std::string& title, const char* word) const;
	void                NoNext(const std::string& title) const; // when it was about this one

	const Places                    m_places;
	std::string                     m_started; // by this, the last one
	uint64_t                        m_started_us = 0;
	std::string                     m_unit;     // of it, without Steam
	uint64_t                        m_unit_us = 0; // systemd is not asked about it before that
	std::string                     m_ended;    // from outside
	uint64_t                        m_ended_us = 0;
	struct Asked {
		std::string title;
		uint64_t    since_us = 0, last_us = 0;
	};
	Asked                           m_asked; // HasEnded: about one run after the other, some times in a second
};

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_TITLERUN_H_
