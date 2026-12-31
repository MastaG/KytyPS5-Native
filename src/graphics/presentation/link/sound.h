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

// Which loudspeakers a title's sound is for while an app is there.
struct SoundIsFor {
	int  app        = 0;     // the app's, 6 or 8, when they are more than two and it plays the sound: Audio::Surround::App
	int  told       = 0;     // the same, when the title is told them: Audio::Surround::Told
	bool headphones = false; // the title is told of headphones: Audio::Headphones::SetHeadset

	bool operator==(const SoundIsFor&) const = default;
};
// `takes`: what the app says it has. `heard`: it plays the sound now. `watches`: somebody else plays at this machine, hears its loudspeakers, and the title is told those. A headset is a pair of
// headphones, or the loudspeakers that it says it has: then it makes a room of them by itself.
constexpr SoundIsFor WhomTheSoundIsFor(bool surround, int takes, bool heard, bool watches, bool head) {
	const int app = surround && heard && takes > 2 ? takes : 0;
	return {.app = app, .told = watches ? 0 : app, .headphones = head && heard && !watches && app == 0};
}

// What this machine would play, on its way to the app as it was offered: 48000 samples a second, two channels, 16 bits; or 6 or 8 channels while the app
// takes so many and Audio::Surround says it (KYTY_KYTYLINK_SURROUND). From construction to destruction it
// listens; the audio thread converts, and `send` must not wait.
class Sound {
public:
	static constexpr int RATE = 48000;

	// `heard`: whether it is played there now. While it is not, this machine plays it, and with `beside` it does in any case.
	// `takes`: how many channels the app takes now.
	Sound(std::function<bool()> heard, std::function<bool()> beside, std::function<void(std::span<const uint8_t>, int channels)> send, std::function<int()> takes = nullptr)
	    : m_heard(std::move(heard)), m_beside(std::move(beside)), m_send(std::move(send)), m_takes(std::move(takes)) {
		Audio::Tap::Listen([this](std::span<const float> mix, int rate, int channels) { return Take(mix, rate, channels); });
	}
	~Sound() {
		Audio::Tap::Stop();
		SDL_DestroyAudioStream(m_other);
	}
	Sound(const Sound&)            = delete;
	Sound& operator=(const Sound&) = delete;

private:
	bool Take(std::span<const float> mix, int rate, int channels) {
		if (!m_heard()) {
			return false;
		}
		if (channels != 2) {
			const int takes = m_takes != nullptr ? m_takes() : 2;
			mix             = Fold(mix, takes);
			channels        = takes == 6 || takes == 8 ? takes : 2;
		}
		if (rate == RATE) {
			m_samples.resize(mix.size());
			for (size_t i = 0; i < mix.size(); i++) {
				m_samples[i] = static_cast<int16_t>(std::lround(std::fmin(std::fmax(mix[i], -1.0f), 1.0f) * 32767.0f));
			}
		} else if (!Convert(mix, rate, channels)) {
			return false;
		}
		m_send({reinterpret_cast<const uint8_t*>(m_samples.data()), m_samples.size() * sizeof(int16_t)}, channels);
		return !m_beside();
	}
	// From 8 channels. For 5.1 the sides and the backs come from the two loudspeakers that are there, each 3 dB quieter as in stereo: a title may play in both, for AudioOutGetPortState knows no 5.1 and says 7.1. For stereo, in the
	// moment in which the app's loudspeakers change, as everywhere else.
	std::span<const float> Fold(std::span<const float> eight, int takes) {
		if (takes == 8) {
			return eight;
		}
		const size_t frames = eight.size() / 8;
		if (takes != 6) {
			m_folded.assign(frames * 2, 0.0f);
			Audio::StreamMixer::AddStereo(m_folded.data(), eight.data(), frames, 8);
			return m_folded;
		}
		m_folded.resize(frames * 6);
		for (size_t i = 0; i < frames; i++) {
			const float* const in  = &eight[i * 8];
			float* const       out = &m_folded[i * 6];
			std::copy_n(in, 4, out);
			out[4] = (in[4] + in[6]) * 0.7071f;
			out[5] = (in[5] + in[7]) * 0.7071f;
		}
		return m_folded;
	}
	bool Convert(std::span<const float> mix, int rate, int channels) {
		if (m_other == nullptr || m_rate != rate || m_channels != channels) {
			const SDL_AudioSpec from {SDL_AUDIO_F32, channels, rate}, to {SDL_AUDIO_S16, channels, RATE};
			SDL_DestroyAudioStream(m_other);
			m_other = SDL_CreateAudioStream(&from, &to);
			m_rate     = rate;
			m_channels = channels;
		}
		if (m_other == nullptr || !SDL_PutAudioStreamData(m_other, mix.data(), static_cast<int>(mix.size_bytes()))) {
			return false;
		}
		m_samples.resize(static_cast<size_t>(std::max(SDL_GetAudioStreamAvailable(m_other), 0)) / sizeof(int16_t));
		const int got = SDL_GetAudioStreamData(m_other, m_samples.data(), static_cast<int>(m_samples.size() * sizeof(int16_t)));
		m_samples.resize(static_cast<size_t>(std::max(got, 0)) / sizeof(int16_t));
		return true;
	}

	std::function<bool()>                         m_heard, m_beside;
	std::function<void(std::span<const uint8_t>, int)> m_send;
	std::function<int()>                          m_takes;
	std::vector<float>                            m_folded;
	std::vector<int16_t>                          m_samples;
	SDL_AudioStream*                              m_other = nullptr; // for a device of another rate
	int                                           m_rate  = 0;
	int                                           m_channels = 0;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_SOUND_H_
