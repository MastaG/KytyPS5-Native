#pragma once

// The render size of a title with Unreal Engine's dynamic resolution, held to steps of 128x72 in every frame (KYTY_RENDER_DRS_GRID=0: any size, as the engine has
// it; also in play, by common/liveFlags.h, unless the title was started with 0).
//
// The engine works out a fraction of the output once a frame and rounds width and height up from it, each by itself. So most sizes are not quite 16:9, many are odd,
// and passes of half and quarter size do not cover them exactly. On a step both sides divide by 8.
//
// Generated code rounds the fraction where the engine has clamped it and before it keeps it. All that goes by the fraction reads it later, and the engine's own record
// of what a size has cost has the size that was drawn. Rounded later, the engine would count with sizes that it never drew.
//
// It rounds down: up would go over the time that the engine allows. On the way down a size is kept until the wish is a quarter of a step below it, or the size would
// change back and forth where a wish lies on a step. Not after the frames that took too long, for which the engine wants a smaller size at once.
//
// The limits count as sizes too, also where they are no steps: a title's lowest size stays what it is on the console. The steps and the limits come from the thread
// that watches the title's limits (loader/renderDrsBounds.cpp). For a frame or two after a change of the output the engine can still have the old one of the two.
//
// The code and what it works with lie in the room behind the title's code (codeRoom.h). When one byte at the place differs nothing is changed, and a line says why.

#include "common/sha256.h"
#include "loader/bytePatch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>

namespace Loader {
struct Program;
}

namespace Loader::DrsGrid {

// Where a title's code has the clamped fraction in xmm0. Registers go by their number: rbx 3, rbp 5, rsi 6, rdi 7, r8 to r15.
struct Place {
	enum class Kind : uint8_t {
		StoreIndexed, // `at` writes it into an array with one fraction for each thing the engine scales; one of them is the picture
		AfterClamp,   // `at` is the last step of the clamping
	};
	// Those that the generated code uses itself, and rsp.
	static constexpr bool Usable(uint32_t reg) { return reg == 3 || (reg >= 5 && reg <= 15); }

	// The function that `at` is in. Which registers hold what, and which size the engine counts with, was read in all of it, so all of it has to be the same.
	struct Function {
		uint32_t          rva = 0, bytes = 0;
		Common::Sha256Sum sha256 {};
	};

	Function  function;
	Kind      kind = Kind::AfterClamp;
	BytePatch at;          // `from`: whole instructions that run at any place
	BytePatch next;        // `from`: what follows. It is only compared
	uint8_t   panic   = 0; // the register whose lowest bit says that frames took too long
	uint8_t   object  = 0; // the register with the address of the engine's object
	uint32_t  current = 0; // in it: the fraction in use; StoreIndexed: the array of them
	// StoreIndexed alone:
	uint32_t heap    = 0; // in the object: the address of that array where it is not in the object itself, else 0
	uint8_t  budget  = 0; // the register with the number of the thing that is scaled ...
	uint8_t  picture = 0; // ... and the one with the picture's number
};

inline constexpr int    kStepLines = 72, kStepWidth = 128;
inline constexpr int    kMostSteps = 30;             // of 3840x2160
inline constexpr double kTolerance = 1.0 / 64;       // of a step: what a limit written in percent can be off
inline constexpr double kKeep      = 0.25;           // of a step: so far below a size the wish has to be
inline constexpr double kMargin    = 1.0 / (1 << 20); // the engine rounds up: a fraction that is too large by its last bit gives a pixel more

// The limits as the engine has them, in percent of the height that its TAA writes at.
struct Limits {
	double min = 0, max = 0;
	int    output_h = 0;
	bool   operator==(const Limits&) const = default;
};

// The sizes between two limits. Step k is 128k x 72k.
struct Steps {
	float    count = 0;          // of the whole output
	float    top   = 0;          // from this fraction on it is `last`
	int32_t  first = 0, last = 0; // the lowest and the highest; at a limit that is no step the step's fraction is the limit's
	uint32_t seen  = 0;          // a bit for each that the title has used
	float    fraction[kMostSteps + 1] {};

	[[nodiscard]] int Lines(int step) const { return static_cast<int>(std::ceil(count * kStepLines * fraction[step])); }
	[[nodiscard]] int Width(int step) const { return static_cast<int>(std::ceil(count * kStepWidth * fraction[step])); }
};
// Nothing: the limits are not known, or are none that Kyty has steps for.
inline std::optional<Steps> StepsFor(const Limits& limits) {
	const int count = limits.output_h / kStepLines;
	if (limits.output_h % kStepLines != 0 || count < 1 || count > kMostSteps) return std::nullopt;
	const double max = limits.max / 100 * count, min = std::min(limits.min / 100 * count, max); // (the engine never draws above the upper one)
	if (!(min >= 1 - kTolerance && max <= count)) return std::nullopt;
	const auto fraction = [count](double steps) { return static_cast<float>(steps == count ? 1.0 : steps / count - kMargin); };
	const auto is_step  = [](double at) { return std::abs(at - std::round(at)) < kTolerance; };
	Steps      s;
	s.count = static_cast<float>(count);
	for (int k = 1; k <= count; k++) s.fraction[k] = fraction(k);
	s.last  = static_cast<int>(std::ceil(max - kTolerance));
	s.first = std::min(static_cast<int>(std::floor(min + kTolerance)), s.last);
	if (!is_step(min)) s.fraction[s.first] = fraction(min);
	if (!is_step(max)) s.fraction[s.last] = fraction(max);
	s.top = s.fraction[s.last];
	// (The title's thread can have the last step of the set before beside these fractions, if it stands still in between: it gets the highest one, not nothing.)
	std::fill(s.fraction + s.last + 1, std::end(s.fraction), s.top);
	return s;
}

// What the generated code works with.
struct Work {
	uint32_t set       = 0; // which of `sets` counts, from 1; 0: none, and the engine's fraction stays
	float    tolerance = static_cast<float>(kTolerance), keep_from = static_cast<float>(1 - kKeep);
	alignas(64) std::array<Steps, 2> sets {};
	// Counted by the title's thread, for the log.
	alignas(64) uint32_t frames = 0;
	float    wish    = 0; // the engine's fraction, as it was
	uint32_t step    = 0; // what became of it
	uint32_t used    = 0; // the step of the size in use
	uint32_t changes = 0; // of that
	uint32_t other   = 0; // frames whose size was none of the set's
};

// Which steps count, and what the log says of them. One thread at a time.
class Follower {
public:
	Follower() = default;
	explicit Follower(Work* work): work_(work) {}

	// `wanted`: the switch. `seconds`: the time, from any start. What there is to say, or "".
	std::string Follow(const Limits& limits, bool wanted, double seconds);
	[[nodiscard]] bool Follows() const { return work_ != nullptr; }

private:
	static constexpr double kEvery     = 30;  // seconds between two lines about the sizes
	static constexpr int    kMostLines = 240; // of each kind

	std::string Publish(const Limits& limits, bool wanted);
	std::string Count(double seconds);

	Work*    work_ = nullptr;
	Limits   limits_;
	bool     wanted_ = false;
	double   next_   = 0;
	uint32_t frames_ = 0, changes_ = 0, other_ = 0; // at the last line
	int      published_ = 0, counted_ = 0;
};

enum class Outcome {
	Nothing, // there is no such place known
	Written,
	Own,    // the title's code stays as it is: `line` says why
	Failed, // written, and the instruction cache not flushed
};
struct Result {
	Outcome     outcome = Outcome::Nothing;
	std::string line;
	Follower    follower; // (Written)
};
// `wanted`: the switch is not 0.
Result Apply(const std::optional<Place>& place, bool wanted, const LoadedCode& code);

// For the title of this process, before its code runs. False: the title must not run (Failed).
bool Setup(Program* program);
// The limits now. Any thread, also before Setup and without one: nothing happens then.
void Follow(const Limits& limits);
// Whether somebody has to call that twice a second.
bool Follows();

} // namespace Loader::DrsGrid
