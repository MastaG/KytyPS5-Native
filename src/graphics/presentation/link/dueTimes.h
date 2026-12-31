#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DUETIMES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DUETIMES_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

namespace Libs::Link {

// When frames of the title's went to the display here, by the lowest 32 bits of their number and of the time in microseconds: the present thread writes it at every frame and
// waits for nobody. The last ROOM numbers are kept, of which a coder is a few behind.
class DueTimes {
public:
	static constexpr uint64_t ROOM = 32;

	// It is to go out, and may have been shown before: only what is noted from now on counts.
	void Forget(uint64_t serial) { m_entries[serial % ROOM].store(0, std::memory_order_relaxed); }
	// Drawn once more, as when the overlay changes, it is still due when it was there first. (Number 0 is no frame's.)
	void Note(uint64_t serial, uint64_t at_us) {
		auto& entry = m_entries[serial % ROOM];
		if (entry.load(std::memory_order_relaxed) >> 32u != static_cast<uint32_t>(serial)) {
			entry.store(serial << 32u | static_cast<uint32_t>(at_us), std::memory_order_relaxed);
		}
	}
	[[nodiscard]] std::optional<uint32_t> Of(uint64_t serial) const {
		const uint64_t entry = m_entries[serial % ROOM].load(std::memory_order_relaxed);
		return serial != 0 && entry >> 32u == static_cast<uint32_t>(serial) ? std::optional(static_cast<uint32_t>(entry)) : std::nullopt;
	}

private:
	std::array<std::atomic<uint64_t>, ROOM> m_entries = {};
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DUETIMES_H_
