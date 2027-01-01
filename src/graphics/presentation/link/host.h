#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOST_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOST_H_

#include "common/emulatorConfig.h"
#include "graphics/presentation/link/atService.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/pads.h"
#include "graphics/presentation/link/pairing.h"
#include "graphics/presentation/link/pictureSource.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/linkFigures.h"
#include "session/announcer.h"
#include "session/hostSession.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace Libs::Link {

// The emulator's end of KytyLink, from the start of the title to its end. While nobody is there it has no memory of the GPU's and four threads that sleep: the
// session's listens and says when an app has come, the announcer's answers apps that look for this machine, that of the devices waits for the plugin (Pairing)
// and for another address of this machine, and one looks for the service. Then one more serves that app (Work) until it is gone, or listens at the new address.
//
// With the service (AtService) the doors, the announcer and the devices are that one's, and here is none of them. It may come and go while an app is there, which notices nothing of it.
class Host {
public:
	Host(Graphics::GraphicContext& graphics, Settings settings);
	~Host();
	KYTY_CLASS_NO_COPY(Host);

	// Tells the app that the title has ended, and gives back all there is: before the device goes. The other calls do nothing any more, whoever still makes them.
	// GoesOn: the app is to come again.
	void End(Ends how = Ends::NotKnown);

	[[nodiscard]] Vr::LinkStatus                      Status();
	[[nodiscard]] std::optional<Figures>              Seen(); // GetFigures
	[[nodiscard]] PictureSource&                      Pictures() { return m_pictures; }
	[[nodiscard]] std::shared_ptr<Vr::HeadsetOverlay> Overlay();

	[[nodiscard]] std::vector<LinkedDevice>           Linked() const;
	void                                              Unpair(const std::string& id);
	[[nodiscard]] NewDevices                          New() const;
	void                                              LetAsk(bool on);
	void                                              TurnAway();
	[[nodiscard]] bool                                AppMayLeave(); // FarPad::MayLeave, for the app that is there
	[[nodiscard]] KytyLink::Address                   Door(size_t i) const { return m_session.Door(i); } // (a test)

private:
	// The app's headset, for a title in VR.
	class Headsets final: public Vr::HeadsetSource {
	public:
		explicit Headsets(Host& host): m_host(host) {}
		void Picture(Graphics::CommandBuffer& command, Graphics::Presenter::Frame* frame, bool flat, const Vr::DrawnFor& drawn) override { m_host.m_pictures.Eyes(command, frame, flat, drawn); }
		void NoPictures() override { m_host.m_pictures.NoEyes(); }
		void Shaken() override { m_host.News(); }
		bool Recentre() override { return m_host.m_session.Pads().Recentre(); }
		[[nodiscard]] bool MayLeave() override { return m_host.AppMayLeave(); }
		// In a title in VR who wears the headset is player 1, with its controllers or the pad beside them.
		[[nodiscard]] Controller::FarPad::Choice Chosen() override { return Config::VrEnabled() ? Controller::FarPad::Choice {} : m_host.m_chosen.Now(); }
		void                                     NoPlace() override { m_host.SendAway(TAKEN); }

	private:
		Host& m_host;
	};
	void News(); // from the app's pads or its headset, or for them

	static void Told(void* self, KytyLink::HostNews what);
	void        AppNews();
	void        CoverNews(const KytyLink::HostStatus& status); // MenuPause::g_covered_there

	// Why there is no link: a word or two for the menu, and all of it for the log.
	struct Lack {
		std::string menu, log;
		bool        lasts = false; // as long as the title runs, so it is not tried again
	};
	bool Listen(Lack& lack);         // with m_door_mutex. At the service that is without doors
	bool Settle();                   // AtService's thread: the service has come or is gone. False: it does not listen yet
	[[nodiscard]] bool IsAtService() const { return m_at.Now() != AtService::State::Alone; }
	[[nodiscard]] std::shared_ptr<Pairing> Own() const; // null: the service has the devices
	void DropPairing();              // with m_door_mutex, and the session does not use it any more
	[[nodiscard]] KytyLink::TitleNow GoesOn();
	void ListenAnew();               // m_worker: when that did not work, or its addresses are gone
	void SayWhere(const char* name); // for apps that look for it
	void HomeNews();                 // the devices' thread: a card or an address of this machine has come, gone or changed
	void BeginWork();                // with m_mutex: m_worker, if it does not run
	void Work();                     // m_worker: listens when that is to be done, and serves an app
	void Serve(const KytyLink::HostStatus& status);
	static constexpr const char* TAKEN = "Player 2 taken";
	void SendAway(const char* why); // for the player there. It may come again
	// The app's player only looks on: then all is for whoever plays here, the sound, the TV's HDR, as many pictures as the TV shows.
	[[nodiscard]] bool Watches() const { return m_chosen.Now().player == Controller::FarPad::WATCHES; }
	static bool HasNoPlace(const KytyLink::HostStatus& status);
	void Choose(const KytyLink::HostStatus& status); // with m_mutex: which player the app's is
	void Say(const Lack& lack); // empty: there is one
	void TellTitle(); // whether it is to keep to the app's screen
	bool Pause(int ms);               // false: it is over

	Graphics::GraphicContext& m_graphics;
	const Settings            m_settings;
	AtService                 m_at;      // this and m_pairing longer than the session
	mutable std::mutex        m_pairing_mutex; // for this
	std::shared_ptr<Pairing>  m_pairing;
	KytyLink::HostSession     m_session;
	std::mutex                m_door_mutex; // before m_mutex: for whoever begins the session, ends it or gives it other doors
	bool                      m_begun = false; // with m_door_mutex: the session has
	KytyLink::Announcer       m_announcer;
	PictureSource             m_pictures;
	Headsets                  m_headsets {*this};

	mutable std::mutex      m_mutex; // for these
	std::condition_variable m_wake;
	std::thread             m_worker;
	bool                    m_working    = false; // it looks at m_connection once more before it ends
	bool                    m_over       = false;
	bool                    m_listening  = false;
	bool                    m_moved      = false; // its addresses may not be this machine's any more. Looked at when nobody is there
	std::array<KytyLink::Address, 2> m_doors = {}; // where it listens
	bool                    m_secret     = false; // one who has it gets in
	uint32_t                m_connection = 0; // HostStatus::connection
	KytyLink::AppInstance   m_instance   = {}; // of the last app
	uint32_t                m_choice     = 0;  // and which of its player's choices the last one was (AppCan::choice)
	bool                    m_left       = false; // it went because it or this end wanted that; else its connection was lost, and it is back soon
	PlayerChoice            m_chosen;             // (any thread reads it)
	std::string             m_app;            // its name
	std::string             m_by_secret;      // the same when it has come by the secret
	Lack                    m_lack;
	const int               m_watch; // WatchHome; -1: none

	std::mutex m_title_mutex; // while it is worked out and said

	std::mutex                          m_parts_mutex; // for these two: they are there while an app is
	std::shared_ptr<Vr::HeadsetOverlay> m_overlay;
	std::unique_ptr<Pads>               m_pads;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOST_H_
