#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINKFIGURES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINKFIGURES_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

// How the title is seen on KytyLink's app, for the performance overlay. No graphics types and nothing of the library's: tested alone. docs/KYTYLINK.md says to the
// player what each of them is; here is what it is made of.
namespace Libs::Link {

// Of what happened in the last second: the one in the middle, and the worst.
struct Times {
	uint32_t middle_us = 0, worst_us = 0;
};

// All of it is of the last second, unless something else is said. What nobody knows is not there: an app that does not tell its part, or a second without a picture.
struct Figures {
	std::optional<Times> input;   // from the app hearing of a press or a stick's move to the title reading its pad. The last ones, for five seconds
	std::optional<Times> encode;  // from Kyty drawing the title's finished picture to its being coded: one pass more, the GPU's turn, the coder
	std::optional<Times> network; // from its first piece being due to the last needed one being there. Pieces go out spread over about two thirds of a picture's time
	std::optional<Times> display; // from its being whole in the app to its being handed to the screen: unpacking it, and the wait for a refresh
	std::optional<Times> total;   // all of that from the beginning of `encode`, measured as one by the app

	uint32_t kbit    = 0;
	uint32_t quality = 0; // per cent of what the picture's size asks for, one bit a pixel, that the pictures were allowed on average; 0: there was none
	enum class Short : uint8_t { No, Network, Device, Game };
	Short                 short_of = Short::No; // who keeps the quality down: the network, or the memory there or here
	std::array<char, 128> reason {};            // that in the library's words

	// Pictures of the title's that were not shown, by what kept them.
	struct Dropped {
		uint64_t uncoded  = 0; // the coder had not got to it when the next one came, or could not code it: this machine is busy
		uint64_t left_out = 0; // the network was still busy with those before, or there was no memory for it
		uint64_t crowded  = 0; // it still waited for its turn when the next one came: the title is uneven
		uint64_t lost     = 0; // on the way, or not enough of it came in time
		uint64_t late     = 0; // it was whole in the app, but the next one took its place before a refresh came for it
		[[nodiscard]] uint64_t All() const { return uncoded + left_out + crowded + lost + late; }
	};
	Dropped  dropped;
	Dropped  dropped_in_all; // since the app came
	uint32_t spare = 0;      // left out because the app's screen shows fewer than the title makes: nothing is wrong
	uint64_t spare_in_all = 0;
	uint32_t damaged      = 0; // shown with holes

	uint32_t longest_gap_us = 0; // between two pictures that were shown; 0: not known
	uint32_t sound_gaps     = 0;
	bool     slow_for_full  = false; // the app wants full colour, and the library calls the network too slow for it
	uint32_t width = 0, height = 0; // of a picture, both eyes side by side
	uint32_t shown = 0;             // pictures handed to the screen
	bool     app_says = false;      // else `display`, `total`, `lost`, `late`, `damaged`, the gaps and the headset's are not known

	struct Headset {
		uint32_t             per_second = 0; // pictures that it showed; what the title does not make of them the headset fills in
		std::optional<Times> pose;           // from the app asking it where the head is to handing it the picture that was drawn for that
	};
	std::optional<Headset> headset; // the title is in VR in it
};

// One word for what keeps it from being smooth, or none.
//
// Each second it is counted how many pictures each of three has cost:
//   Game      what the title makes less than its own rate, and what this machine did not get coded
//   Network   what was left out for its sake or lost on the way; and one, when it keeps the quality under 95 %
//   Device    what came too late to its screen; and one, when its memory keeps the quality under 95 %
// The title's own rate is the display's refresh rate or a half, a third or a quarter of it, the next one above what it makes. (So a title that makes 60 by nature and
// steadily 30 now is taken for one of 30.) Less than 2 % under it is none.
// The one that has cost the most in the last five seconds is the word, from three pictures on; another one has to cost half as much again to take its place, and it
// goes when none of the three has cost anything for five seconds. So it stands for five seconds at least.
enum class Limit : uint8_t { None, Game, Network, Device };

class LimitRule {
public:
	static constexpr size_t   SECONDS = 5;
	static constexpr uint32_t LEAST   = 3;
	static constexpr uint32_t FULL    = 95; // per cent

	// The rate that a title is taken to be meant for.
	[[nodiscard]] static double OwnRate(double fps, double refresh) {
		double own = refresh;
		for (int part = 2; part <= 4 && refresh / part >= fps * 0.98; part++) {
			own = refresh / part;
		}
		return own;
	}

	// Once a second. `fps`: the title's, 0: it stands still, and that is no fault of anybody's.
	Limit Step(const Figures& f, double fps, double refresh) {
		const double   own     = OwnRate(fps, refresh);
		const uint32_t missing = fps > 0.0 && fps < own * 0.98 ? static_cast<uint32_t>(own - fps + 0.5) : 0;
		const bool     weak    = f.quality != 0 && f.quality < FULL;
		const auto     one     = [&](Figures::Short who) { return weak && f.short_of == who ? 1u : 0u; };
		m_cost[m_next++ % SECONDS] = {0, missing + static_cast<uint32_t>(f.dropped.uncoded + f.dropped.crowded) + one(Figures::Short::Game),
		                              static_cast<uint32_t>(f.dropped.left_out + f.dropped.lost) + one(Figures::Short::Network), static_cast<uint32_t>(f.dropped.late) + one(Figures::Short::Device)};
		Costs sum {};
		for (const auto& second: m_cost) {
			for (size_t i = 0; i < sum.size(); i++) {
				sum[i] += second[i];
			}
		}
		const auto at   = [&sum](Limit who) { return sum[static_cast<size_t>(who)]; };
		Limit      most = Limit::Network;
		for (const auto who: {Limit::Device, Limit::Game}) {
			most = at(who) > at(most) ? who : most;
		}
		if (at(most) == 0) {
			m_now = Limit::None;
		} else if (at(most) >= LEAST && (m_now == Limit::None || at(most) * 2 > at(m_now) * 3)) {
			m_now = most;
		}
		return m_now;
	}

private:
	using Costs = std::array<uint32_t, 4>; // by Limit
	std::array<Costs, SECONDS> m_cost {};
	size_t                     m_next = 0;
	Limit                      m_now  = Limit::None;
};

[[nodiscard]] constexpr const char* LimitName(Limit limit) {
	switch (limit) {
		case Limit::Game: return "Game";
		case Limit::Network: return "Network";
		case Limit::Device: return "Device";
		case Limit::None: break;
	}
	return "";
}

// None: no app is connected. Any thread; it takes two locks that are held for a moment only, and asks for no memory. (link/link.cpp, linkOff.cpp)
[[nodiscard]] std::optional<Figures> GetFigures();

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINKFIGURES_H_
