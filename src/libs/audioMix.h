#ifndef EMULATOR_SRC_LIBS_AUDIOMIX_H_
#define EMULATOR_SRC_LIBS_AUDIOMIX_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Libs::Audio {

// Sums the streams of one output, each of which SDL hands over on its own, into one mix, stereo or in 8 channels. An output asks each of
// its streams once a period, one right after the other: a stream that comes a second time, or one that comes late in the period, means
// that the period before is complete.
class StreamMixer {
public:
	// `in`: interleaved, in SDL's channel order. `done(mix, rate)` gets each complete period, which has Channels(): `out` as it was when the period began, 2, or 8 in SDL's order.
	template <class Done>
	void Add(const void* stream, const float* in, size_t frames, int channels, int rate, uint64_t now_us, Done&& done, int out = 2) {
		if (channels < 1 || rate <= 0) {
			return;
		}
		const uint64_t period_us = m_rate > 0 ? m_mix.size() / m_out * 1000000u / static_cast<uint64_t>(m_rate) : 0;
		const uint64_t age_us    = now_us - m_began_us;
		if (!m_seen.empty() && (std::find(m_seen.begin(), m_seen.end(), stream) != m_seen.end() || m_mix.size() != frames * static_cast<size_t>(out) || m_out != static_cast<size_t>(out) || m_rate != rate || age_us > period_us / 2)) {
			if (age_us < 10 * period_us + 100000) { // (else left over from a stream that closed long ago)
				for (auto& v: m_mix) {
					v = std::clamp(v, -1.0f, 1.0f);
				}
				done(std::span<const float>(m_mix), m_rate);
			}
			m_seen.clear();
		}
		if (m_seen.empty()) {
			m_out = static_cast<size_t>(out);
			m_mix.assign(frames * m_out, 0.0f);
			m_rate     = rate;
			m_began_us = now_us;
		}
		m_seen.push_back(stream);
		if (m_out == 2) {
			AddStereo(m_mix.data(), in, frames, channels);
		} else {
			AddEight(m_mix.data(), in, frames, channels);
		}
	}
	[[nodiscard]] int Channels() const { return static_cast<int>(m_out); }
	void              Clear() { m_seen.clear(); }

	static void AddStereo(float* mix, const float* in, size_t frames, int channels) {
		// Fold-down as in AudioOut (ITU-R BS.775): the fronts whole, centre and surrounds 3 dB down, the LFE left out.
		// SDL's orders: M | FL FR | FL FR LFE | FL FR BL BR | FL FR LFE BL BR | FL FR FC LFE BL BR | FL FR FC LFE BC SL SR | FL FR FC LFE BL BR SL SR.
		constexpr float k = 0.70710678f, h = 0.5f;
		constexpr float LEFT[8][8]  = {{1}, {1, 0}, {1, 0, 0}, {1, 0, k, 0}, {1, 0, 0, k, 0}, {1, 0, k, 0, k, 0}, {1, 0, k, 0, h, k, 0}, {1, 0, k, 0, k, 0, k, 0}};
		constexpr float RIGHT[8][8] = {{1}, {0, 1}, {0, 1, 0}, {0, 1, 0, k}, {0, 1, 0, 0, k}, {0, 1, k, 0, 0, k}, {0, 1, k, 0, h, 0, k}, {0, 1, k, 0, 0, k, 0, k}};
		const int       used = std::min(channels, 8);
		for (size_t i = 0; i < frames; i++, in += channels) {
			for (int ch = 0; ch < used; ch++) {
				mix[i * 2] += LEFT[used - 1][ch] * in[ch];
				mix[i * 2 + 1] += RIGHT[used - 1][ch] * in[ch];
			}
		}
	}
	// Each to the loudspeaker that it is for, whole. A mono one plays in front left and right, as in stereo, and the one behind of 6.1 on the two there.
	static void AddEight(float* mix, const float* in, size_t frames, int channels) {
		constexpr int   NONE = -1;
		constexpr int   TO[8][8] = {{0}, {0, 1}, {0, 1, 3}, {0, 1, 4, 5}, {0, 1, 3, 4, 5}, {0, 1, 2, 3, 4, 5}, {0, 1, 2, 3, NONE, 6, 7}, {0, 1, 2, 3, 4, 5, 6, 7}};
		constexpr float k = 0.70710678f;
		const int       used = std::min(channels, 8);
		for (size_t i = 0; i < frames; i++, in += channels, mix += 8) {
			for (int ch = 0; ch < used; ch++) {
				if (const int to = TO[used - 1][ch]; to != NONE) {
					mix[to] += in[ch];
				} else {
					mix[4] += k * in[ch];
					mix[5] += k * in[ch];
				}
			}
			if (used == 1) {
				mix[1] += in[0];
			}
		}
	}

private:
	std::vector<const void*> m_seen;
	std::vector<float>       m_mix;
	size_t                   m_out      = 2;
	int                      m_rate     = 0;
	uint64_t                 m_began_us = 0;
};

} // namespace Libs::Audio

#endif // EMULATOR_SRC_LIBS_AUDIOMIX_H_
