#ifndef EMULATOR_SRC_LIBS_AUDIOTAP_H_
#define EMULATOR_SRC_LIBS_AUDIOTAP_H_

#include "libs/audioBeside.h"
#include "libs/audioMix.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

// What the machine's speakers are about to play, for someone who plays it elsewhere (the headset link). Each stream on
// the output says when it opens and closes; nothing is touched while nobody listens. Header only, as audioHeadphones.h.
namespace Libs::Audio::Tap {

// Gets every period of the mix, on the audio thread: stereo, or in 8 channels in SDL's order while Surround::App() has loudspeakers for them. True: it is played there, so this
// machine is silent.
using Listener = std::function<bool(std::span<const float> mix, int rate, int channels)>;

struct State {
	std::mutex                    list; // streams, listening. Taken before SDL's device lock, never inside a callback
	std::vector<SDL_AudioStream*> streams;
	bool                          listening = false;
	std::mutex                    mix; // the callback's side
	StreamMixer                   mixer;
	Listener                      listener;
	std::vector<std::pair<const void*, Surround::Beside*>> beside; // with the stream each is the second one of
	std::atomic_bool              elsewhere {false}; // the listener's last answer
	std::atomic_bool              both {false};      // the player's choice: here as well
};
inline State g_state;

inline void SDLCALL OnMix(void* stream, const SDL_AudioSpec* spec, float* buffer, int bytes) {
	auto& s = g_state;
	{
		std::lock_guard lock(s.mix);
		if (!s.listener) {
			return;
		}
		const size_t frames   = static_cast<size_t>(bytes) / sizeof(float) / static_cast<size_t>(std::max(spec->channels, 1));
		const int    out      = Surround::App() != 0 ? Surround::CHANNELS : 2;
		const float* in       = buffer;
		int          channels = spec->channels;
		if (out != 2) {
			for (const auto& [first, beside]: s.beside) {
				if (first == stream) {
					in       = beside->Take(static_cast<SDL_AudioStream*>(stream), frames, spec->freq);
					channels = Surround::CHANNELS;
				}
			}
		}
		s.mixer.Add(stream, in, frames, channels, spec->freq, SDL_GetTicksNS() / 1000u, [&](std::span<const float> mix, int rate) { s.elsewhere = s.listener(mix, rate, s.mixer.Channels()); }, out);
	}
	if (s.elsewhere && !s.both) {
		std::fill_n(buffer, static_cast<size_t>(bytes) / sizeof(float), 0.0f);
	}
}

inline void Opened(SDL_AudioStream* stream) {
	std::lock_guard lock(g_state.list);
	g_state.streams.push_back(stream);
	{
		std::lock_guard mix(g_state.mix);
		g_state.mixer.Forget(stream);
	}
	if (g_state.listening) {
		(void)SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(stream), OnMix, stream);
	}
}

// Before the stream is destroyed.
inline void Closing(SDL_AudioStream* stream) {
	std::lock_guard lock(g_state.list);
	std::erase(g_state.streams, stream);
}

// The stream's second one, or none any more: then nobody uses the one before when this returns.
inline void SetBeside(SDL_AudioStream* stream, Surround::Beside* beside) {
	std::lock_guard mix(g_state.mix);
	std::erase_if(g_state.beside, [stream](const auto& one) { return one.first == stream; });
	if (beside != nullptr) {
		g_state.beside.emplace_back(stream, beside);
	}
}

inline void Listen(Listener listener) {
	std::lock_guard lock(g_state.list);
	{
		std::lock_guard mix(g_state.mix);
		g_state.listener = std::move(listener);
		g_state.mixer.Clear();
	}
	g_state.elsewhere = false;
	g_state.listening = true;
	for (auto* stream: g_state.streams) {
		(void)SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(stream), OnMix, stream);
	}
}

// The listener is not called any more when this returns.
inline void Stop() {
	std::lock_guard lock(g_state.list);
	g_state.listening = false;
	for (auto* stream: g_state.streams) {
		(void)SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(stream), nullptr, nullptr);
	}
	std::lock_guard mix(g_state.mix);
	g_state.listener  = nullptr;
	g_state.elsewhere = false;
}

inline void               PlayHereToo(bool on) { g_state.both = on; }
[[nodiscard]] inline bool PlaysHereToo() { return g_state.both; }

} // namespace Libs::Audio::Tap

#endif // EMULATOR_SRC_LIBS_AUDIOTAP_H_
