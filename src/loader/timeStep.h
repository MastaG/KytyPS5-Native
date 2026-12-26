#pragma once

// KYTY_REAL_TIME_STEP (on by default for a title with an entry; 0: off): a game that measures its time step but takes no smaller one than its own frame rate allows
// (1/30 s) runs too fast when it is let draw more often than that: a frame of 24 ms still moves it 33 ms on. While the frame rate cap
// allows more frames than the game's smallest step counts, the smallest step is lowered to kLow, and the step is the time the frame took.
// With a cap that does not, the game keeps its own.
//
// Where the game keeps the number is in its title-defaults file ("time_step", described in the README there), as bytes to look for in its
// code, so one line serves every version that has them. Nothing in the code is changed: the number is looked at every vblank, and set
// again when the game wrote its own (which is kept, and given back).

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Loader {
struct Program;
}

namespace Loader::TimeStep {

// Seconds. The game takes a step of this size only if a frame is over that soon; it still counts its time once a frame.
inline constexpr float kLow = 1.0f / 3000.0f;
// What a game's own smallest step can be. Any other number at the place found is not one, and is left alone.
inline constexpr float kOwnLeast = 1.0f / 250.0f;
inline constexpr float kOwnMost  = 1.0f / 10.0f;

// "time_step": the bytes of an instruction that uses the number, and where in them its address stands (relative, 4 bytes, at their end or
// within; the address counts from behind those 4).
struct Place {
	std::vector<int16_t> find; // -1: any byte
	size_t               address_at = 0;
};
// None without the entry; `problem` says what is wrong with one that cannot be used.
std::optional<Place> ReadPlace(const std::filesystem::path& title_defaults, std::string* problem);

// A loaded part of the executable: its address there, counted from the image's start.
struct Part {
	uint64_t at    = 0;
	uint64_t bytes = 0;
	bool     code  = false;
	bool     write = false;
};
// The number's address, counted from the image's start. The bytes have to be in the code once, and the address has to be a float's in a
// part that the game can write to.
std::optional<uint64_t> FindNumber(const uint8_t* image, const std::vector<Part>& parts, const Place& place, std::string* problem);

// The number and who holds it. Not for two threads at a time; the game itself may write to the number at any moment.
class Smallest {
public:
	enum class Change { None, Lowered, GivenBack, NotANumber };

	explicit Smallest(uint32_t* number): m_number(number) {}
	// `frame`: the shortest time a frame stays on the screen now, in seconds; 0: the game's own rate holds.
	Change Keep(double frame);
	bool   Low() const { return m_low; }
	float  Own() const { return std::bit_cast<float>(m_own); }

private:
	uint32_t* m_number;
	uint32_t  m_own = 0; // as the game wrote it last; 0: not seen
	bool      m_low = false;
	bool      m_bad = false;
};

// After the executable is loaded and before it runs; does nothing without the entry or with the switch off.
void Setup(const Program* program);
void Clear();
// Every vblank, from the thread that makes them.
void Keep(double frame);
// The number was found, and the game keeps its speed at any cap. Any thread.
bool Active();

} // namespace Loader::TimeStep
