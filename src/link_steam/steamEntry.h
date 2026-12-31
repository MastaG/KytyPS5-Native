#ifndef EMULATOR_SRC_LINK_STEAM_STEAMENTRY_H_
#define EMULATOR_SRC_LINK_STEAM_STEAMENTRY_H_

#include "graphics/presentation/link/sizes.h"
#include "link_steam/appPads.h"
#include "link_steam/capture.h"
#include "link_steam/screenCoder.h"
#include "link_steam/screenSound.h"
#include "link_steam/seenSign.h"
#include "link_steam/stillScreen.h"
#include "link_steam/steamProgram.h"
#include "session/hostSession.h"
#include "session/titleAtService.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>

namespace Libs::LinkSteam {

// The entry "Steam" of KytyLink's library while it runs: Gaming Mode's screen for one app at a time, with the machine's sound and the app's pads. To the service it is a title that yields
// (docs/SERVICE.md of the library, "The system's own screen").
//
// Four rules:
//   - Nothing of the screen is taken while nobody looks. Whatever ends the looking - the player leaves, the app vanishes, the network goes, the service ends, a title comes, somebody ends this
//     program - goes the same way: the pads are unplugged at once, the capture pauses, and closes only when gamescope has its pictures back (capture.h).
//   - It is there only while the machine's switch is on (entrySwitch.h), also for an app that is there already.
//   - Only a paired device that may start titles gets in: here it can start anything. Whoever came to the service by a secret (docs/KYTYLINK.md, "Without pairing") does not.
//   - It does not run beside a measurement: while the machine gives the sign that it is busy (busySign.h) it takes nothing, and ends.
class SteamEntry {
public:
	static constexpr uint64_t RESTS_US = 5500000;  // the capture closes so long after the last look. An app that is back before goes on at once
	static constexpr uint64_t WAITS_US = 30000000; // for an app, the first one or the one that was lost: then it ends

	struct Settings {
		std::filesystem::path   socket;      // where titles attach at the service
		std::filesystem::path   busy;        // the machine's sign
		std::filesystem::path   choice;      // the machine's switch (entrySwitch.h)
		std::function<bool(const KytyLink::PublicKey&)> may_start; // whether a device may start titles: only such a one may see this
		bool                    without_key = false; // for tests, and by no switch: an app that came to the service by a secret gets in as well
		std::string             name;        // this machine's
		AppPads::Maker          pads;
		std::filesystem::path   seen;        // seenSign.h
		std::string             gamescope;   // what "gamescope --version" says (stillScreen.h)
		std::function<void()>   redraw;      // for tests (stillScreen.h)
		bool                    sound = true, hdr = true, colour = true;
	};
	explicit SteamEntry(Settings settings);
	~SteamEntry();
	SteamEntry(const SteamEntry&)            = delete;
	SteamEntry& operator=(const SteamEntry&) = delete;

	// Until it has ended; `end`: a descriptor that is readable when it is to. False: there is no service to be shown by.
	bool Run(int end);

private:
	struct Over {
		KytyLink::RunEnd why = KytyLink::RunEnd::Quit;
		std::string      text; // for the player: a word or two
	};
	static void Told(void* self, KytyLink::HostNews what);

	[[nodiscard]] std::optional<Over> MustEnd(int end) const; // somebody at the machine wants it to. Any thread
	[[nodiscard]] bool  IsOver(int end, uint64_t now_us);
	void                Look(uint64_t now_us);      // somebody looks: all of it is there afterwards, or it is over
	void                LookAway(uint64_t now_us);  // nobody does
	void                Close();                    // the capture and what is made of it
	bool                Open();
	void                EndsBeside(const std::stop_token& stop, int end); // on a thread of its own: for a loop that does not get on
	void                Serve(uint64_t now_us);
	bool                LetsGo(int wait_ms); // of the picture that it has, once the card is done with it
	void                SendAway(KytyLink::CloseReason reason, const std::string& why); // the app, for good
	void                Offer(const Capture::Screen& screen);
	void                Anew(); // gamescope offers other pictures
	void                Finish();
	void                Say(const char* what) const;

	const Settings           m_settings;
	KytyLink::TitleAtService m_service;
	KytyLink::HostSession    m_session;

	std::mutex              m_mutex; // for these
	std::condition_variable m_news;
	bool                    m_app_news = true;
	std::unique_ptr<AppPads> m_pads;
	bool                     m_no_pads = false; // from now on
	bool                     m_begun   = false; // m_session has, so that another thread may call it
	std::optional<Over>      m_finishes;        // the loop is on its way out, by this

	std::optional<Over>             m_over;
	Capture                         m_capture;
	ScreenCoder                     m_coder;
	ScreenSound                     m_sound;
	StillScreen                     m_still;
	SeenSign                        m_seen;
	bool                            m_open = false, m_looks = false;
	uint32_t                        m_connection = 0;
	uint32_t                        m_refused    = 0; // the connection that is being sent away
	uint64_t                        m_away_at = 0, m_checked_at = 0;
	std::optional<Capture::Picture> m_last;         // the newest one, kept until the next: a screen that stands still goes out again
	bool                            m_owed = false; // it has not gone out yet
	struct InHand { // m_last is being drawn and coded
		KytyLink::PictureWanted wanted;
		uint64_t                from_us = 0, began_us = 0;
	};
	std::optional<InHand>           m_in_hand; // longer than one turn when the card is late with it
	uint64_t                        m_sent_at = 0, m_number = 0;
	uint32_t                        m_failed = 0;
	std::array<uint64_t, 3>         m_anew {}; // when the last times were, the oldest first
	Link::PictureRate               m_rate;
	Link::MostSize                  m_most;
	KytyLink::HostOffer             m_offer;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_STEAMENTRY_H_
