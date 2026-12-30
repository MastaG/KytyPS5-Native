#ifndef EMULATOR_SRC_LIBS_AUDIOCLOCKRATIO_H_
#define EMULATOR_SRC_LIBS_AUDIOCLOCKRATIO_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

// A title makes its sound by its own clock and the output device takes it by the host's. Where a second of the one is not a second of the other
// (LibKernel::KernelTitleClockRate), a port's samples come at freq * rate a second of the host, and that is the rate its stream has to be taken at: else
// the queue runs dry or over, again and again, by nothing but the difference. SDL converts a stream by a ratio that it cuts to whole Hz, 21 ppm a step at
// 48 kHz, so a ratio alone would still drift; the stream therefore changes between the two whole rates around the right one, whose mean is exact. The
// step is 0.04 cents and the sound is never more than a quarter of a sample off. Pure: no SDL, no allocation, a few additions a block.
namespace Libs::Audio {

class ClockRatio {
public:
	// Clocks this close count as one: a port is left alone, and SDL hands its samples on as they are. Without the GPU's rate a title is told the TSC's
	// rounded to 0.1 MHz, up to 16 ppm off at 3.2 GHz: that is less than a sound device's own crystal may be off, and converting costs the top of the
	// range (1 dB at 20 kHz).
	static constexpr double kEqual = 30e-6;

	static bool Differs(double rate) { return std::isfinite(rate) && rate > 0 && std::fabs(rate - 1.0) >= kEqual; }

	ClockRatio() = default; // leaves the stream alone
	ClockRatio(uint32_t freq, uint32_t block_frames, double rate) {
		if (freq == 0 || !Differs(rate)) {
			return;
		}
		m_want   = freq * rate;
		m_low    = static_cast<uint32_t>(m_want);
		m_part   = m_want - m_low;
		m_window = std::max(1u, freq / std::max(1u, block_frames));
	}

	[[nodiscard]] bool   On() const { return m_window != 0; }
	[[nodiscard]] double Want() const { return m_want; }

	// The whole rate for the next block. In each second of blocks the first ones have the higher of the two, as many as the mean asks for; what is left
	// of a block goes over to the next second.
	uint32_t Next() {
		if (m_block == 0) {
			m_carry += m_part * m_window;
			m_higher = static_cast<uint32_t>(m_carry);
			m_carry -= m_higher;
		}
		const uint32_t hz = m_low + (m_block < m_higher ? 1 : 0);
		m_block           = m_block + 1 == m_window ? 0 : m_block + 1;
		return hz;
	}

	// The ratio that SDL makes `hz` of: it cuts freq * ratio, so the middle of the step, clear of a float's rounding.
	static float ForSdl(uint32_t hz, uint32_t freq) { return static_cast<float>((hz + 0.5) / freq); }

private:
	double   m_want   = 0;
	double   m_part   = 0; // of a Hz, above m_low
	double   m_carry  = 0;
	uint32_t m_low    = 0;
	uint32_t m_window = 0; // blocks; 0: off
	uint32_t m_higher = 0;
	uint32_t m_block  = 0;
};

} // namespace Libs::Audio

#endif /* EMULATOR_SRC_LIBS_AUDIOCLOCKRATIO_H_ */
