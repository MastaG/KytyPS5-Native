#ifndef EMULATOR_SRC_LIBS_AUDIOMIX_H_
#define EMULATOR_SRC_LIBS_AUDIOMIX_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Audio {

// Sums the streams of one output, each of which SDL hands over on its own, into one mix, stereo or in 8 channels. An output asks each of its streams once a round, always in the same order, and one that was
// opened since before all others. So a period is complete when the stream comes that begins a round, or the first of those that nobody has seen before: how much time has passed says nothing about it, for the output's
// thread can be held up between two streams. Time is only asked which stream begins a round, where that cannot be known: when this begins to listen, and when the output has become another one and
// has turned the order round.
// The order is SDL's, 3rdparty/SDL3/src/audio/SDL_audio.c in 3.4.16: SDL_OpenAudioDevice puts a new one at the head of the list (line 1922), a round goes through the list and leaves out who is paused (1244), and
// calls back whether there was sound or not (1280). When the default output changes, the list is put into the new one's one by one, so it comes out turned round (SDL_DefaultAudioDeviceChanged, 2477).
class StreamMixer {
public:
	// `in`: interleaved, in SDL's channel order. `done(mix, rate)` gets each complete period, which has Channels(): `out` as it was when the period began, 2, or 8 in SDL's order.
	template <class Done>
	void Add(const void* stream, const float* in, size_t frames, int channels, int rate, uint64_t now_us, Done&& done, int out = 2) {
		if (channels < 1 || rate <= 0) {
			return;
		}
		const uint64_t period_us = m_rate > 0 ? m_mix.size() / m_out * 1000000u / static_cast<uint64_t>(m_rate) : 0;
		const uint64_t gap_us    = now_us - std::exchange(m_last_us, now_us);
		const bool     other     = m_mix.size() != frames * static_cast<size_t>(out) || m_out != static_cast<size_t>(out) || m_rate != rate;
		const bool     begins    = Begins(stream, gap_us > period_us / 2);
		if (m_open && (begins || other)) {
			if (gap_us < 10 * period_us + 100000) { // (else left over from a stream that closed long ago)
				for (auto& v: m_mix) {
					v = std::clamp(v, -1.0f, 1.0f);
				}
				done(std::span<const float>(m_mix), m_rate);
			}
			m_open = false;
		}
		if (!m_open) {
			m_open = true;
			m_out  = static_cast<size_t>(out);
			m_mix.assign(frames * m_out, 0.0f);
			m_rate = rate;
		}
		if (m_out == 2) {
			AddStereo(m_mix.data(), in, frames, channels);
		} else {
			AddEight(m_mix.data(), in, frames, channels);
		}
	}
	[[nodiscard]] int Channels() const { return static_cast<int>(m_out); }
	void              Clear() { *this = {}; }
	// Another stream has this address now.
	void Forget(const void* stream) {
		std::erase_if(m_known, [stream](const Known& one) { return one.stream == stream; });
		m_first = m_first == stream ? nullptr : m_first;
	}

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
	struct Known {
		const void* stream;
		uint64_t    round; // in which it came last
	};
	static constexpr uint64_t KEPT = 8; // rounds after which a stream that does not come any more is forgotten
	static constexpr int      SURE = 8; // rounds in which another stream is the late one, before it is believed to begin them

	// Whether a round begins with this stream. `late`: it comes more than half a period after the one before, as the first one of a round does, and any other when the thread was held up.
	// Several may be new in one round, a title opens its ports one after the other: the one that was opened last begins it, and those that follow it at once belong to it.
	// Until m_first has been late once, a thread that is held up can still split a round.
	bool Begins(const void* stream, bool late) {
		late              = late && m_round != 0;
		auto       known  = std::find_if(m_known.begin(), m_known.end(), [stream](const Known& one) { return one.stream == stream; });
		const bool isnew  = known == m_known.end();
		bool       begins = stream == m_first || (isnew ? m_round != 1 && (late || !m_all_new) : known->round == m_round);
		m_all_new         = isnew && (begins || m_all_new);
		if (begins) { // (which one is the first after Clear() or beside another new one, only its being late can say)
			m_sure   = (late && !isnew) || (m_sure && stream == m_first);
			m_doubts = late ? 0 : m_doubts;
			m_late   = late;
		} else if (late && !m_late && ++m_doubts >= (m_sure ? SURE : 1)) {
			begins   = true;
			m_sure   = false;
			m_doubts = 0;
		}
		if (begins) {
			m_round++;
			m_first = stream;
			std::erase_if(m_known, [this](const Known& one) { return one.round + KEPT < m_round; });
			known = std::find_if(m_known.begin(), m_known.end(), [stream](const Known& one) { return one.stream == stream; });
		}
		if (known == m_known.end()) {
			m_known.push_back({stream, m_round});
		} else {
			known->round = m_round;
		}
		return begins;
	}

	std::vector<Known> m_known;
	const void*        m_first   = nullptr; // begins a round
	uint64_t           m_round   = 0;       // since Clear()
	uint64_t           m_last_us = 0;       // when the last stream came
	bool               m_late    = false;   // the first one of this round was
	bool               m_all_new = false;   // nobody has come in this round who was there before
	bool               m_sure    = false;   // m_first has been late, as it should be
	int                m_doubts  = 0;       // rounds since then in which another one was and m_first was not
	bool               m_open    = false;   // there is a period in m_mix
	std::vector<float> m_mix;
	size_t             m_out  = 2;
	int                m_rate = 0;
};

} // namespace Libs::Audio

#endif // EMULATOR_SRC_LIBS_AUDIOMIX_H_
