#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ASKINGTIME_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ASKINGTIME_H_

#include "session/hostPairing.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace Libs::Link {

// When new devices may ask for a code: always, or for so long after the player has said so. A code that is on the TV when that time ends stays as long as it is good,
// and the one that typed it wrong gets its next one. The first that is paired ends it. No clock and no lock: Pairing has both.
class AskingTime {
public:
	static constexpr uint64_t NEXT_CODE_US = 10000000; // an app asks for it at once

	AskingTime(bool always, uint64_t open_us): m_always(always), m_open_us(open_us) {}

	void Open(uint64_t now_us) { m_until = now_us + m_open_us; }
	void Close() {
		m_until = 0;
		m_shown = false;
	}
	void Shown() { m_shown = true; }
	void Gone(KytyLink::CodeGone why, uint64_t now_us) {
		const bool shown = std::exchange(m_shown, false); // else it was closed meanwhile, and stays so
		if (why == KytyLink::CodeGone::Paired) {
			m_until = 0;
		} else if (why == KytyLink::CodeGone::Wrong && shown) {
			m_until = std::max(m_until, now_us + NEXT_CODE_US);
		}
	}

	[[nodiscard]] bool Always() const { return m_always; }
	[[nodiscard]] bool May(uint64_t now_us) const { return m_always || m_shown || now_us < m_until; }
	// When that ends by itself; 0: it does not.
	[[nodiscard]] uint64_t Until(uint64_t now_us) const { return m_always || m_shown || now_us >= m_until ? 0 : m_until; }

private:
	const bool     m_always;
	const uint64_t m_open_us;
	uint64_t       m_until = 0;
	bool           m_shown = false;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ASKINGTIME_H_
