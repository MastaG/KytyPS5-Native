#ifndef EMULATOR_SRC_LIBS_AUDIOBESIDE_H_
#define EMULATOR_SRC_LIBS_AUDIOBESIDE_H_

#include "libs/audioSurround.h"

#include <SDL3/SDL_audio.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

// A port's sound a second time, with all its channels (audioSurround.h).
namespace Libs::Audio::Surround {

// A port's second stream: what its first one gets, in 8 channels, and taken at the same moment. The first one's lock guards what goes into the two (Together), so that they always hold equally much
// and what is heard there is never later or earlier than here.
class Beside {
public:
	// `format`, `rate`: of what is put in. `frame_bytes`: of one frame of the first stream.
	static std::unique_ptr<Beside> Open(SDL_AudioFormat format, int rate, int frame_bytes) {
		const SDL_AudioSpec from {format, CHANNELS, rate}, to {SDL_AUDIO_F32, CHANNELS, rate};
		SDL_AudioStream*    stream = SDL_CreateAudioStream(&from, &to);
		return stream != nullptr ? std::unique_ptr<Beside>(new Beside(stream, from, frame_bytes)) : nullptr;
	}
	~Beside() { SDL_DestroyAudioStream(m_stream); }
	Beside(const Beside&)            = delete;
	Beside& operator=(const Beside&) = delete;

	// The port's thread, inside Together:
	void Put(const void* data, uint32_t frames) { (void)SDL_PutAudioStreamData(m_stream, data, static_cast<int>(frames * SDL_AUDIO_FRAMESIZE(m_from))); }
	// Empty but for as much silence as the first one holds, in its bytes.
	void StartOver(int first_queued) {
		(void)SDL_ClearAudioStream(m_stream);
		const std::vector<uint8_t> silence(static_cast<size_t>(first_queued > 0 ? first_queued / m_first_frame : 0) * SDL_AUDIO_FRAMESIZE(m_from), 0);
		if (!silence.empty()) {
			(void)SDL_PutAudioStreamData(m_stream, silence.data(), static_cast<int>(silence.size()));
		}
	}
	void Ratio(float ratio) { (void)SDL_SetAudioStreamFrequencyRatio(m_stream, ratio); }

	// The device's thread, which has just taken as many frames of `first`: the same in 8 channels, silence where there is none.
	const float* Take(SDL_AudioStream* first, size_t frames, int rate) {
		if (rate != m_to) {
			const SDL_AudioSpec to {SDL_AUDIO_F32, CHANNELS, rate};
			(void)SDL_SetAudioStreamFormat(m_stream, nullptr, &to);
			m_to = rate;
		}
		m_taken.assign(frames * CHANNELS, 0.0f);
		const size_t waits = std::min(m_waits, frames);
		(void)SDL_GetAudioStreamData(m_stream, m_taken.data() + waits * CHANNELS, static_cast<int>((frames - waits) * CHANNELS * sizeof(float)));
		// The two hold equally much now, but when something was put in between the first one's turn and this one's: the first stream had run dry then and has it for the next period, so this one waits so long.
		// Or the first one was asked before this one was known to the device: then this one has too much.
		(void)SDL_LockAudioStream(first);
		int64_t more = SDL_GetAudioStreamQueued(m_stream) / static_cast<int>(SDL_AUDIO_FRAMESIZE(m_from)) - SDL_GetAudioStreamQueued(first) / m_first_frame;
		(void)SDL_UnlockAudioStream(first);
		if (std::abs(more) <= NEAR) { // (at another clock each of them stands between two frames in a place of its own, so one of them has often taken one more: to put that right again and again would be heard)
			more = 0;
		}
		m_put_right += more != 0 ? 1 : 0;
		m_waits = more < 0 ? static_cast<size_t>(-more * m_to / m_from.freq) : 0;
		if (more > 0) {
			m_thrown.resize(static_cast<size_t>(more * m_to / m_from.freq) * CHANNELS);
			(void)SDL_GetAudioStreamData(m_stream, m_thrown.data(), static_cast<int>(m_thrown.size() * sizeof(float)));
		}
		return m_taken.data();
	}
	// Periods after which it was not where the first one is. Each of them can be heard, so they are to be rare.
	[[nodiscard]] uint32_t PutRight() const { return m_put_right; }

private:
	static constexpr int64_t NEAR = 4; // frames, less than a tenth of a millisecond

	Beside(SDL_AudioStream* stream, const SDL_AudioSpec& from, int frame_bytes): m_stream(stream), m_from(from), m_first_frame(frame_bytes), m_to(from.freq) {}

	SDL_AudioStream*    m_stream;
	const SDL_AudioSpec m_from;
	const int           m_first_frame;
	int                 m_to; // the rate that comes out
	uint32_t            m_put_right = 0;
	size_t              m_waits = 0; // frames that it is ahead, which the next period begins without
	std::vector<float>  m_taken, m_thrown;
};

// While something goes into the two streams of a port, or out of them on purpose. Without a second one it does nothing.
class Together {
public:
	Together(SDL_AudioStream* first, const Beside* beside): m_first(beside != nullptr ? first : nullptr) {
		if (m_first != nullptr) {
			(void)SDL_LockAudioStream(m_first);
		}
	}
	~Together() {
		if (m_first != nullptr) {
			(void)SDL_UnlockAudioStream(m_first);
		}
	}
	Together(const Together&)            = delete;
	Together& operator=(const Together&) = delete;

private:
	SDL_AudioStream* m_first;
};

} // namespace Libs::Audio::Surround

#endif // EMULATOR_SRC_LIBS_AUDIOBESIDE_H_
