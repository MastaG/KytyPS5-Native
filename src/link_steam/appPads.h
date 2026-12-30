#ifndef EMULATOR_SRC_LINK_STEAM_APPPADS_H_
#define EMULATOR_SRC_LINK_STEAM_APPPADS_H_

#include "link_steam/steamPad.h"
#include "session/hostPads.h"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace Libs::LinkSteam {

// One of them.
struct OnePad {
	uint32_t                plugged = 0;
	bool                    tried   = false; // to make `out`: once, and not before there is a place for it
	std::unique_ptr<PadOut> out;
	PadSteps                steps;
	PadRumble::Motors       motors;
};

// The app's pads as pads of this machine, while this is there: when the destructor returns the last one is gone. A headset's own controllers are none of them.
class AppPads {
public:
	static constexpr size_t MOST = 4; // Steam and most games have places for so many

	using Maker = std::function<std::unique_ptr<PadOut>()>;
	AppPads(KytyLink::HostPads& pads, Maker maker); // no maker: there are to be none
	~AppPads();
	AppPads(const AppPads&)            = delete;
	AppPads& operator=(const AppPads&) = delete;

	void               News(); // any thread: KytyLink::HostNews::Input
	[[nodiscard]] bool HasFailed() const { return m_failed; } // the app has a pad, and this machine did not let one be made

private:
	void     Main();
	uint64_t Step(uint64_t now_us); // when there is something to do again

	KytyLink::HostPads&                                   m_pads;
	const Maker                                           m_maker;
	const int                                             m_wake; // eventfd
	std::array<std::optional<OnePad>, KytyLink::MAX_PADS> m_all;
	std::atomic_bool                                      m_over {false};
	std::atomic_bool                                      m_failed {false};
	std::thread                                           m_thread;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_APPPADS_H_
