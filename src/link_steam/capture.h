#ifndef EMULATOR_SRC_LINK_STEAM_CAPTURE_H_
#define EMULATOR_SRC_LINK_STEAM_CAPTURE_H_

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Libs::LinkSteam {

// The whole screen of Gaming Mode as gamescope has finished it, with Steam's menu, by gamescope's PipeWire node: pictures on the graphics card (DMA-BUF), in the size of the screen.
//
// **How it goes.** gamescope up to 3.17.4 can crash, and take the running game with it, when a consumer goes or agrees on another size while pictures flow: its thread that draws and
// PipeWire's then free the same buffer (its issue 2641). So this never asks for a size of its own, and End pauses first, and goes only when gamescope has come to rest. That is
// said by PipeWire: it calls gamescope's node idle when gamescope itself has answered the pause. No time takes its place: with a gamescope that hangs, End waits until it goes on or is gone,
// and so does the whole program. While somebody else takes its pictures as well (a recording) there is no rest, and none is needed: PipeWire leaves gamescope's buffers alone until the last consumer
// goes, and gamescope hears nothing of this one. (Not quite closed: he goes in the very milliseconds in which this one does; capture.cpp, Goes.) Whoever ends the program has to come by End, too. Against being killed there is no help here.
//
// Two threads: PipeWire's, and whoever calls. Of the calls only Leave may come from another one.
class Capture {
public:
	static constexpr uint64_t CLOSES_US = 6000000; // a session program (WirePlumber) puts a node to sleep after 5 seconds at rest: then the buffers go. So long are they waited for, from the rest on
	static constexpr uint64_t RESTS_US  = 250000;  // at least so long after gamescope has come to rest: its thread that draws may still be at the last picture when PipeWire's has answered. PipeWire does not say when it is done

	struct Picture {
		uint32_t buffer = 0;  // whose number it is until GiveBack, and in Gone. Never used twice
		int      fd     = -1; // DMA-BUF, linear. This object's: to be duplicated by who keeps it
		uint32_t width = 0, height = 0, stride = 0, offset = 0;
		uint32_t bytes  = 0;     // of the whole buffer
		bool     hdr    = false; // red, green, blue with 10 bits each, the lowest first, in PQ and BT.2020; else blue, green, red, nothing with 8, as an SDR screen has them
		uint64_t at_us  = 0;     // when it came, by CLOCK_MONOTONIC
	};
	enum class State : uint8_t {
		Off,    // before Begin and after End
		There,  // pictures come when they are wanted and something on the screen changes
		Changed, // gamescope offers other pictures than those agreed on (HDR was switched): End, and Begin anew
		Lost    // gamescope is gone, or PipeWire
	};

	Capture();
	~Capture(); // as End
	Capture(const Capture&)            = delete;
	Capture& operator=(const Capture&) = delete;

	struct Screen {
		uint32_t width = 0, height = 0;
		bool     hdr = false;
	};
	// What gamescope offers, and nothing of it is taken. False: as Begin.
	[[nodiscard]] static bool Ask(Screen& screen, std::string& why);

	// Finds gamescope and agrees on nothing yet: no picture comes before Want(true). False: `why` in a word or two, for the player.
	bool Begin(std::string& why);
	void End();
	// The same for whoever ends the program while the thread that calls all the others does not get on; from any thread. No picture is wanted any more after it, whoever asks.
	void Leave();
	// Pauses, and waits for so long at most. True: End would go now, but for a last question to PipeWire.
	[[nodiscard]] bool Rest(uint64_t wait_us);

	void Want(bool pictures);
	// The newest one that nobody has seen; older ones go back by themselves. Waits for one for so long. At most two may be out at once.
	bool Take(Picture& picture, int wait_ms);
	void GiveBack(uint32_t buffer);
	// Buffers that gamescope has taken back since the last call: what was made of them can go.
	std::vector<uint32_t> Gone();

	[[nodiscard]] State Now() const;
	// What gamescope offers, from Begin on.
	[[nodiscard]] bool     IsHdr() const;
	[[nodiscard]] uint32_t Width() const;
	[[nodiscard]] uint32_t Height() const;

private:
	struct Inside;
	std::mutex              m_mutex;  // for these against Leave: that m_inside is another one or closed, and what is wanted
	std::shared_ptr<Inside> m_inside;
	bool                    m_leaves = false;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_CAPTURE_H_
