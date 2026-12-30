#ifndef EMULATOR_SRC_LINK_STEAM_MENUOVERSTILL_H_
#define EMULATOR_SRC_LINK_STEAM_MENUOVERSTILL_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace Libs::LinkSteam {

// **A stopgap** for gamescope before 3.17.2, to be deleted when nobody has such a one any more. There a change of Steam's overlay alone makes no picture for PipeWire (mended by its commit "steamcompmgr: track
// Steam overlay changes in PipeWire capture"): over a game that stands still Steam's menu does not appear at the app.
//
// What does make one is a change of a window that belongs to the game. So while the overlay is open and the game stands still there is such a window: two pixels (gamescope leaves out one of a single
// pixel) in the upper left corner, of an opacity that nobody can see, which gamescope takes for a decoration of the game's, neither for one of its menus nor for something that wants a press. It is
// redrawn 60 times a second, and is gone when the overlay is.
class MenuOverStill {
public:
	static constexpr uint64_t STILL_US = 100000; // so long without a picture is still

	MenuOverStill() = default;
	~MenuOverStill() { End(); }
	MenuOverStill(const MenuOverStill&)            = delete;
	MenuOverStill& operator=(const MenuOverStill&) = delete;

	// `gamescope`: what "gamescope --version" says. Nothing is begun where it is not needed, or not known to be.
	void Begin(const std::string& gamescope);
	void End();
	void Picture(uint64_t at_us) { m_picture_at = at_us; } // one has come

	[[nodiscard]] static bool IsNeeded(std::string_view gamescope);
	[[nodiscard]] bool        IsThere() const { return m_there; } // the window

private:
	void Main();

	std::atomic_bool      m_over {false}, m_there {false};
	std::atomic<uint64_t> m_picture_at {0};
	std::thread           m_thread;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_MENUOVERSTILL_H_
