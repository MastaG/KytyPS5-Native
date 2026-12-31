#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ATSERVICE_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ATSERVICE_H_

#include "common/common.h"
#include "graphics/presentation/link/control.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "graphics/presentation/link/settings.h"
#include "session/titleAtService.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Libs::Link {

// This title at KytyLink's service (link_service/service.h), when there is one: then the door, the pairing and its files are the service's, and apps come from there. The library does
// that (session/titleAtService.h). Here is what the emulator adds: the devices as the service has them, for the menu and the code on the TV; what goes on in the title; and a title that is
// closed from afar.
//
// While there is no service only the library's own thread is there, which looks for one every two seconds. The other one comes with it.
class AtService {
public:
	using State = KytyLink::TitleAtService::State;

	// All of them are called by the second thread.
	struct Calls {
		std::function<bool(State)>           settle; // the doors are to be as this state asks for (titleAtService.h). False: not yet, and it is asked again
		std::function<KytyLink::TitleNow()>  now;    // what goes on, but for Closing
		std::function<void()>                leave;  // the title ends, as by the menu's Exit game
	};
	AtService(const Settings& settings, const KytyLink::Attach& title, Calls calls);
	~AtService();
	KYTY_CLASS_NO_COPY(AtService);

	// Looks once before it returns. Without it there is no service for this title: Alone.
	void Begin();
	// After the session, and before what Calls uses goes. Says how the title ends.
	void End(const KytyLink::Ending& how);

	[[nodiscard]] KytyLink::TitleAtService& Library() { return m_library; }
	[[nodiscard]] State                     Now() const { return m_library.Now(); }
	[[nodiscard]] bool                      HasDoor() const { return m_library.HasDoor(); }

	// Any thread, as Pairing's.
	[[nodiscard]] std::vector<LinkedDevice> List() const;
	[[nodiscard]] NewDevices                New() const;
	void                                    UnpairSoon(const std::string& id);
	void                                    LetAskSoon(bool on);
	void                                    TurnAway();
	[[nodiscard]] bool                      MayStart(const std::string& id) const; // false also when that is not known (yet)

private:
	static void Told(void* self); // the library's thread
	void        Main();
	void        BeginMain();
	void        Ask(std::string question);
	void        AskAll();
	void        Watch(uint64_t now_us);
	void        Heard();
	void        StopWatching();
	void        Wake() const;

	const Settings                 m_settings;
	const KytyLink::Attach         m_title;
	const Calls                    m_calls;
	KytyLink::TitleAtService       m_library;
	const int                      m_wake;

	mutable std::mutex       m_mutex; // for these
	Control::State           m_state; // as the service said it last
	std::vector<std::string> m_questions;
	bool                     m_over = false;
	std::thread              m_thread;

	// The thread's.
	int      m_watch    = -1;
	uint64_t m_watch_at = 0; // not before that
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ATSERVICE_H_
