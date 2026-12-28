#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ASKINGTIME_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_ASKINGTIME_H_

#include "session/hostPairing.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace Libs::Link {

// When new devices may ask for a code: always, or for so long after the player has said so. A code that is on the TV when that time ends stays as long as it is good,
// and the one that typed it wrong gets its next one. It ends with the first that is paired, with one that is turned away, for a stranger may ask again by another
// address, and with so many wrong codes that nobody gets one for a while. Then the player opens it anew. No clock and no lock: Pairing has both.
class AskingTime {
public:
	static constexpr uint64_t NEXT_CODE_US = 10000000; // an app asks for it at once

	AskingTime(bool always, uint64_t open_us): m_always(always), m_open_us(open_us) {}

	void Open(uint64_t now_us) { m_until = now_us + m_open_us; }
	void Close() {
		m_until = 0;
		m_shown = false;
	}
	// A code comes. False: it was closed in this moment, stays so, and the code is not to be seen.
	bool Shown(uint64_t now_us) { return m_shown = May(now_us); }
	// `locked`: by too many wrong ones.
	void Gone(KytyLink::CodeGone why, uint64_t now_us, bool locked) {
		const bool shown = std::exchange(m_shown, false); // else it was closed meanwhile, and stays so
		if (why == KytyLink::CodeGone::Paired || why == KytyLink::CodeGone::TurnedAway || locked) {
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
