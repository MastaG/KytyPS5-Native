// Whether the shown pictures have been without a frame for so long that the player should know why frame generation stands still. The ledger's
// answer for one flip may well be none, at a cut or while a game loads; what counts is a second or two without any.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "graphics/picture/ledger/frameLedgerShadow.h"

namespace Picture {

enum class NoGuides : uint8_t { None, NoCall, UnseenWriter, FromCpu, FromCompute, Lost, NotFinished, NoNumber }; // None: there are some
static_assert(static_cast<size_t>(NoGuides::NotFinished) == kNoFrames && static_cast<size_t>(NoFrame::NotFinished) + 1 == kNoFrames); // (NoFrame's, in its order)

class MissingGuides {
public:
	static constexpr uint32_t kFlips = 120; // in a row without a frame

	// The thread that shows pictures, at each flip of the main output.
	void Flip(const FlipFrame& ledger) {
		if (m_restart.exchange(false, std::memory_order_acq_rel) || ledger.id != 0) m_why = {}, m_flips = 0;
		if (ledger.id == 0) {
			const auto* const none = std::get_if<NoFrame>(&ledger.shown.frame);
			m_why[none != nullptr ? static_cast<size_t>(*none) + 1 : static_cast<size_t>(NoGuides::NoNumber)]++;
			m_flips++;
		}
		size_t most = 0; // (of a mixed row, the reason most flips have)
		for (size_t i = 1; m_flips >= kFlips && i < m_why.size(); i++) most = m_why[i] > m_why[most] ? i : most;
		m_lasting.store(static_cast<NoGuides>(most), std::memory_order_release);
	}
	// Any one thread. wanted: false while nothing takes guides, and the row starts over then: frames made without guides are no reason later.
	NoGuides Lasting(bool wanted) {
		if (wanted && !m_restart.load(std::memory_order_acquire)) return m_lasting.load(std::memory_order_acquire);
		if (!wanted) m_restart.store(true, std::memory_order_release);
		return NoGuides::None;
	}

private:
	std::array<uint32_t, static_cast<size_t>(NoGuides::NoNumber) + 1> m_why {}; // flips of this row, by the reason; the first stays 0
	uint32_t                                                          m_flips = 0;
	std::atomic<NoGuides>                                             m_lasting {NoGuides::None};
	std::atomic<bool>                                                 m_restart {false};
};

} // namespace Picture
