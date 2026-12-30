#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PADS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PADS_H_

#include "common/common.h"
#include "graphics/presentation/link/appPad.h"
#include "graphics/presentation/link/headset.h"
#include "libs/virtualPad.h"
#include "session/hostPads.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace Libs::Link {

// An app's pads, each plugged into Kyty for as long as it is there, and its headset. A thread of its own, which looks ten times a second and at each word of the
// headset: it plugs in and pulls out, and serves the headset. What is pressed is read by SDL itself, on the window's thread (AppPad::Look).
class Pads {
public:
	// `headset`: the source of its headset, null for an app without one; `name`: the app's. `controllers`: false: only where the headset is. `connection`: of the app, whose choices count (PlayerChoice::Connection). `chosen` stays longer; `no_place`: any thread. `plays`: told
	// at each look which player the app is now (Controller::AppPlays), by the thread of this.
	Pads(KytyLink::HostPads& pads, Vr::HeadsetSource* headset, const std::string& name, bool controllers, uint32_t connection, const PlayerChoice& chosen, std::function<void()> no_place,
	     std::function<void(int player)> plays);
	~Pads(); // afterwards the title has none of them
	KYTY_CLASS_NO_COPY(Pads);

	// Something came, or a title's haptics changed. Any thread; does not wait.
	void News();

private:
	struct Seat {
		uint32_t                   plugged = 0, described = 0; // as HostPad
		uint32_t                   met = 0;                    // the `plugged` that was here last, whether SDL took it or not
		Controller::VirtualPadKind kind;
		std::shared_ptr<AppPad>    pad; // null: free
		Controller::VirtualPad     plug;
	};
	void Main();
	void Look();
	void Leave(Seat& seat);

	KytyLink::HostPads&                    m_pads;
	const bool                             m_controllers;
	const uint32_t                         m_connection;
	const PlayerChoice&                    m_chosen;
	const std::function<void()>            m_no_place;
	const std::function<void(int player)>  m_plays;
	uint32_t                               m_choice = 0; // the number of the last one that Kyty was told; 0: none of this connection
	std::optional<Headset>                 m_headset;
	std::array<Seat, KytyLink::MAX_PADS> m_seats;
	std::mutex                             m_mutex; // for these
	std::condition_variable                m_wake;
	bool                                   m_news = false;
	bool                                   m_run  = true;
	std::thread                            m_thread; // last: it uses what stands above
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PADS_H_
