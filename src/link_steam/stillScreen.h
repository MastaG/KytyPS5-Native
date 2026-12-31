#ifndef EMULATOR_SRC_LINK_STEAM_STILLSCREEN_H_
#define EMULATOR_SRC_LINK_STEAM_STILLSCREEN_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>

namespace Libs::LinkSteam {

// gamescope draws for PipeWire only when a window has changed since the last picture that went out there, to whomever that was and however long ago (steamcompmgr.cpp, paint_pipewire). So over a screen that
// stands still two things are missing at the app:
//   - **The first picture** of every look but the first one since gamescope began: also when a player is back after a minute, or another one comes.
//   - **Steam's menu**, in gamescope before 3.17.2: a change of the overlay alone does not count there (mended by its commit "steamcompmgr: track Steam overlay changes in PipeWire capture"). A stopgap, to be
//     deleted when nobody has such a one any more.
//
// What does count is a change of a window that belongs to the one in front. So while something is missing there is such a window: two pixels (gamescope leaves out one of a single pixel) in the upper left corner, of
// an opacity that nobody can see, which gamescope takes for a decoration, neither for a menu nor for something that wants a press. It is redrawn 60 times a second, and is gone when the picture
// has come, or when the menu is closed.
class StillScreen {
public:
	static constexpr uint64_t OWED_US  = 200000; // so long after Owe a picture has mostly come by itself
	static constexpr uint64_t STILL_US = 100000; // so long without a picture is still

	// `redraw`: for tests, in the window's place.
	explicit StillScreen(std::function<void()> redraw = {}): m_redraw(std::move(redraw)) {}
	~StillScreen() { End(); }
	StillScreen(const StillScreen&)            = delete;
	StillScreen& operator=(const StillScreen&) = delete;

	// Pictures are wanted from now on. `gamescope`: what "gamescope --version" says.
	void Begin(const std::string& gamescope);
	void End();
	void Owe();                 // there is none to show, and one has to come
	void Picture(uint64_t at_us); // one has come

	[[nodiscard]] static bool NeedsMenu(std::string_view gamescope); // false also when it is not known
	[[nodiscard]] bool        IsThere() const { return m_there; } // the window

private:
	void Main(bool menu);

	const std::function<void()> m_redraw;
	std::atomic_bool            m_over {false}, m_there {false};
	std::atomic<uint64_t>       m_picture_at {0}, m_owed_at {0}; // 0: it is not owed
	std::thread                 m_thread;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_STILLSCREEN_H_
