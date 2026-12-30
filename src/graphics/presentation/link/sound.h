#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SOUND_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SOUND_H_

#include "libs/audioTap.h"

#include <SDL3/SDL_audio.h>

#include <cmath>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace Libs::Link {

// What this machine would play, on its way to the app as it was offered: 48000 samples a second, two channels, 16 bits. From construction to destruction it
// listens; the audio thread converts, and `send` must not wait.
class Sound {
public:
	static constexpr int RATE = 48000;

	// `heard`: whether it is played there now. While it is not, this machine plays it, and with `beside` it does in any case.
	Sound(std::function<bool()> heard, std::function<bool()> beside, std::function<void(std::span<const uint8_t>)> send): m_heard(std::move(heard)), m_beside(std::move(beside)), m_send(std::move(send)) {
		Audio::Tap::Listen([this](std::span<const float> stereo, int rate) { return Take(stereo, rate); });
	}
	~Sound() {
		Audio::Tap::Stop();
		SDL_DestroyAudioStream(m_other);
	}
	Sound(const Sound&)            = delete;
	Sound& operator=(const Sound&) = delete;

private:
	bool Take(std::span<const float> stereo, int rate) {
		if (!m_heard()) {
			return false;
		}
		if (rate == RATE) {
			m_samples.resize(stereo.size());
			for (size_t i = 0; i < stereo.size(); i++) {
				m_samples[i] = static_cast<int16_t>(std::lround(std::fmin(std::fmax(stereo[i], -1.0f), 1.0f) * 32767.0f));
			}
		} else if (!Convert(stereo, rate)) {
			return false;
		}
		m_send({reinterpret_cast<const uint8_t*>(m_samples.data()), m_samples.size() * sizeof(int16_t)});
		return !m_beside();
	}
	bool Convert(std::span<const float> stereo, int rate) {
		if (m_other == nullptr || m_rate != rate) {
			const SDL_AudioSpec from {SDL_AUDIO_F32, 2, rate}, to {SDL_AUDIO_S16, 2, RATE};
			SDL_DestroyAudioStream(m_other);
			m_other = SDL_CreateAudioStream(&from, &to);
			m_rate  = rate;
		}
		if (m_other == nullptr || !SDL_PutAudioStreamData(m_other, stereo.data(), static_cast<int>(stereo.size_bytes()))) {
			return false;
		}
		m_samples.resize(static_cast<size_t>(std::max(SDL_GetAudioStreamAvailable(m_other), 0)) / sizeof(int16_t));
		const int got = SDL_GetAudioStreamData(m_other, m_samples.data(), static_cast<int>(m_samples.size() * sizeof(int16_t)));
		m_samples.resize(static_cast<size_t>(std::max(got, 0)) / sizeof(int16_t));
		return true;
	}

	std::function<bool()>                         m_heard, m_beside;
	std::function<void(std::span<const uint8_t>)> m_send;
	std::vector<int16_t>                          m_samples;
	SDL_AudioStream*                              m_other = nullptr; // for a device of another rate
	int                                           m_rate  = 0;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SOUND_H_
