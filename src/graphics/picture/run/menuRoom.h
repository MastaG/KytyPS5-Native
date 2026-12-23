// How much memory there is for Kyty's additions, for the options of the Home menu (Control::MemBudget): what a start would find.
//
// A thread of its own reads it, once a second, as long as somebody asks: the menu is drawn on PRESENT, which reads no file. Nobody asks while the menu is
// closed, or while nothing on it changes over a game that stands still, and then the thread ends. The figures are atomics; nobody waits.
#pragma once

#include <atomic>
#include <cstdint>

#include "graphics/picture/control/imageOptions.h"
#include "graphics/picture/run/choices.h"
#include "graphics/picture/run/guides.h"
#include "graphics/picture/run/title.h"
#include "graphics/picture/run/upscaler.h"

namespace Picture::Run {

class MenuRoom {
public:
	struct Pace { // seconds
		double every = 1;  // it reads
		double asked = 3;  // after the last question it ends
		double old   = 10; // figures from before that are none
	};
	MenuRoom(const Title& title, const Choices& choices, Guides& guides, const Upscaler& upscaler, const Pace& pace)
	    : title_(title), choices_(choices), guides_(guides), upscaler_(upscaler), pace_(pace) {}
	MenuRoom(const MenuRoom&)            = delete;
	MenuRoom& operator=(const MenuRoom&) = delete;

	// The menu, for each picture of it. `staged`: with this Render resolution row (`render`, `render_h`) once it is applied. Without figures of the last seconds nothing is known: so says the first call, and Changes tells when there are some.
	Control::MemBudget     Now(const Control::ImageSettings* staged = nullptr);
	[[nodiscard]] uint32_t Changes() const { return changes_.load(std::memory_order_acquire); } // worth another picture of the menu

private:
	static constexpr long   kWorthMiB = 16;

	void Run();
	void Look();

	const Title&    title_;
	const Choices&  choices_;
	Guides&         guides_;
	const Upscaler& upscaler_;
	const Pace      pace_;

	std::atomic<double>   asked_ {0}, read_ {0}; // MonoSec
	std::atomic<bool>     runs_ {false}, waited_for_ {false}; // waited_for_: the last answer was that nothing is known
	std::atomic<long>     budget_ {-1}, own_ {0}; // (read one after the other: a figure of the last second beside one of this one)
	std::atomic<uint32_t> changes_ {0};
	long                  told_ = -1; // the thread's: the budget at the last change
};

} // namespace Picture::Run
