#include "libs/audio.h"
#include "libs/audioClockRatio.h"
#include "libs/audioCounts.h"
#include "libs/audioHeadphones.h"
#include "libs/audioHeights.h"
#include "libs/audioTap.h"

#include "common/liveFlags.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/threads.h"
#include "kernel/pthread.h"
#include "libs/audio_internal.h"
#include "libs/controller.h"
#include "libs/dualSenseHaptics.h"
#include "libs/errno.h"
#include "libs/farPad.h"
#include "libs/libs.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <magic_enum.hpp>
#include <memory>
#include <mutex>
#include <vector>

#include <dirent.h>
#include <sched.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace Libs::Audio {

namespace {

constexpr int AUDIO_OUT_PORT_TYPE_MAIN      = 0;
constexpr int AUDIO_OUT_PORT_TYPE_BGM       = 1;
constexpr int AUDIO_OUT_PORT_TYPE_VOICE     = 2;
constexpr int AUDIO_OUT_PORT_TYPE_PERSONAL  = 3;
constexpr int AUDIO_OUT_PORT_TYPE_PADSPK    = 4;
constexpr int AUDIO_OUT_PORT_TYPE_VIBRATION = 10;
constexpr int AUDIO_OUT_PORT_TYPE_AUDIO3D   = 126;
constexpr int AUDIO_OUT_PORT_TYPE_AUX       = 127;

constexpr uint32_t AUDIO_OUT_PARAM_FORMAT_MASK = 0x000000ffu;
constexpr uint64_t AUDIO_OUT_TARGET_LATENCY_US = 40000;

constexpr int      AUDIO_IN_SILENT_STATE_DEVICE_NONE = 0x1;
constexpr uint32_t AUDIO_IN_GRAIN_MAX_ASYNC          = 384;

struct OutputClock {
	uint64_t next_time = 0;
	uint64_t remainder = 0;

	uint64_t Advance(uint64_t now, uint32_t frames, uint32_t rate) {
		// Preserve small scheduling errors; discard timing debt after a discontinuity.
		if (next_time == 0 || (now > next_time && now - next_time > 100000)) {
			next_time = now;
			remainder = 0;
		}
		const auto deadline = next_time;
		const auto duration = 1000000ULL * frames + remainder;
		next_time += duration / rate;
		remainder = duration % rate;
		return deadline;
	}
};

// Said once each: the output device fell behind the game's audio or ran ahead of it; the title's clock did it; it will, for its sound does not follow it.
static std::atomic_bool g_device_restart_logged {false};
static std::atomic_bool g_clock_restart_logged {false};
static std::atomic_bool g_clock_off_logged {false};

// KYTY_AUDIO_CLOCK_RATIO (on; 0: off): an output port's stream is taken at the pace the title makes it, where the title's clock is not the host's
// (audioClockRatio.h). Off, the queue runs dry again and again on such a machine. Read when a port opens.
static bool ClockRatioOn() {
	const char* value = std::getenv("KYTY_AUDIO_CLOCK_RATIO");
	return value == nullptr || value[0] != '0';
}

// How long `frames` last where nothing but the clocks' difference uses them up, seconds.
static double ClockSeconds(uint32_t freq, double frames) {
	return frames / (freq * std::fabs(LibKernel::KernelTitleClockRate() - 1.0));
}

// Whether a port's queue had to start over by the title's clock: nothing corrects for that one, it goes the way of what happened, and the queue lasted about
// as long as the difference takes to use up `frames`. Else it is the device.
static bool ClockDidIt(bool dry, uint32_t freq, bool follows_clock, double frames, uint64_t lasted_us) {
	const double rate = LibKernel::KernelTitleClockRate();
	return !follows_clock && rate != 1.0 && dry == (rate < 1.0) && static_cast<double>(lasted_us) * 2 >= ClockSeconds(freq, frames) * 1e6;
}

static std::string RestartReason(bool clock, bool dry, uint32_t freq, double frames) {
	if (!clock) {
		return fmt::sprintf("the output device %s the game's %u Hz audio", dry ? "ran ahead of" : "fell behind", freq);
	}
	const double rate = LibKernel::KernelTitleClockRate();
	return fmt::sprintf("the title's clock runs %.4f %% %s than the host's and %s: the queue of its %u Hz audio %s about every %.0f s", std::fabs(rate - 1.0) * 100,
	                    rate < 1.0 ? "slower" : "faster",
	                    !ClockRatioOn()                ? "KYTY_AUDIO_CLOCK_RATIO=0"
	                    : ClockRatio::Differs(rate) ? "its sound could not be set to that"
	                                                : "its sound is left as it is for so little",
	                    freq, dry ? "runs dry" : "runs over", ClockSeconds(freq, frames));
}

// When a port opens: what live.log says each minute, and, where the sound is kept from following a clock that differs, once that it is.
static void NoteClock(bool follows) {
	const double rate    = LibKernel::KernelTitleClockRate();
	const bool   differs = ClockRatio::Differs(rate);
	Counts::g_clock_ppm.store((rate - 1.0) * 1e6, std::memory_order_relaxed);
	Counts::g_clock.store(follows ? Counts::Clock::Followed : differs ? Counts::Clock::SwitchedOff : Counts::Clock::LeftAlone, std::memory_order_relaxed);
	if (differs && !follows && !g_clock_off_logged.exchange(true)) {
		Log::WriteToConsoleAndLog(fmt::sprintf("AudioOut: the title's clock runs %.4f %% %s than the host's and KYTY_AUDIO_CLOCK_RATIO=0: its sound comes too %s for the "
		                                       "device and breaks off again and again\n",
		                                       std::fabs(rate - 1.0) * 100, rate < 1.0 ? "slower" : "faster", rate < 1.0 ? "slowly" : "fast"));
	}
}

static bool audio_out_port_type_is_valid(int type) {
	return (type >= AUDIO_OUT_PORT_TYPE_MAIN && type <= AUDIO_OUT_PORT_TYPE_PADSPK) ||
	       type == AUDIO_OUT_PORT_TYPE_VIBRATION || type == AUDIO_OUT_PORT_TYPE_AUDIO3D ||
	       type == AUDIO_OUT_PORT_TYPE_AUX;
}

} // namespace

static std::atomic_int g_device_channels {0};
static std::atomic_int g_open_streams {0};

// SDL opens the physical device with the format of the first stream on it (stereo, for the game's
// first port): this device, opened first at the host's channels, keeps later streams from being mixed to 2.
static std::mutex         g_holder_mutex;
static SDL_AudioDeviceID  g_holder = 0;

static void ReleaseHolder() {
	std::lock_guard lock(g_holder_mutex);
	if (g_holder != 0) {
		SDL_CloseAudioDevice(g_holder);
		g_holder = 0;
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
}

// KYTY_AUDIO_LINK_RT=<1-98> (off by default): SDL's threads between the title's mixer and the sound server (SDLAudioP*,
// SDLAudio*, PulseMainloop) run SCHED_FIFO at that priority. Both ends are real-time already (the title's audio threads,
// the server's data loops); these two ran at normal priority on the title's CPUs, where its real-time workers pass first:
// under load the device was fed late and played 256-frame blocks of silence (PPSA38500 bench, 21/12). They use well
// under 1 % of a core. Raised a second and five seconds after a stream opens (SDL names its threads as they start).
static void RaiseAudioLink() {
	static const int prio = [] {
		const char* v = std::getenv("KYTY_AUDIO_LINK_RT");
		return v != nullptr ? std::clamp(std::atoi(v), 0, 98) : 0;
	}();
	if (prio == 0) {
		return;
	}
	std::thread([] {
		for (const int wait_ms: {1000, 4000}) {
			std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
			DIR* dir = opendir("/proc/self/task");
			if (dir == nullptr) {
				return;
			}
			int raised = 0, refused = 0;
			while (const dirent* e = readdir(dir)) {
				const int tid = std::atoi(e->d_name);
				if (tid <= 0) {
					continue;
				}
				char  path[64];
				char  name[32] = {};
				std::snprintf(path, sizeof(path), "/proc/self/task/%d/comm", tid);
				if (FILE* f = std::fopen(path, "r"); f != nullptr) {
					if (std::fgets(name, sizeof(name), f) == nullptr) {
						name[0] = '\0';
					}
					std::fclose(f);
				}
				if (std::strncmp(name, "SDLAudio", 8) != 0 && std::strncmp(name, "PulseMainloop", 13) != 0) {
					continue;
				}
				if (sched_getscheduler(tid) == SCHED_FIFO) {
					continue;
				}
				sched_param sp {};
				sp.sched_priority = prio;
				(sched_setscheduler(tid, SCHED_FIFO, &sp) == 0 ? raised : refused)++;
			}
			closedir(dir);
			if (raised + refused != 0) {
				std::fprintf(stderr, "AudioOut: audio link threads real-time (KYTY_AUDIO_LINK_RT=%d): %d raised, %d refused\n", prio, raised, refused);
			}
		}
	}).detach();
}

static void EnsureHolder(int freq) {
	std::lock_guard lock(g_holder_mutex);
	const int       host = g_device_channels.load(std::memory_order_relaxed);
	if (g_holder != 0 || host <= 2 || !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		return;
	}
	SDL_AudioSpec hold {};
	hold.freq     = freq;
	hold.format   = SDL_AUDIO_F32;
	hold.channels = host;
	g_holder      = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &hold);
	LOGF("AudioOut: output held open at %d ch: %s\n", host, g_holder != 0 ? "ok" : SDL_GetError());
	if (g_holder == 0) {
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
}

static int ForcedOutputChannels() {
	static const int forced = [] {
		const char* value = std::getenv("KYTY_AUDIO_CHANNELS");
		const int   n     = value != nullptr ? std::atoi(value) : 0;
		if (n == 2 || n == 6 || n == 8) {
			LOGF("AudioOut: output channels forced to %d (KYTY_AUDIO_CHANNELS)\n", n);
			return n;
		}
		return 0;
	}();
	return forced;
}

int DetectedOutputChannels(bool refresh) {
	if (const int forced = ForcedOutputChannels(); forced > 0) {
		g_device_channels.store(forced, std::memory_order_relaxed);
		EnsureHolder(48000);
		return forced;
	}

	const int cached = g_device_channels.load(std::memory_order_relaxed);
	if (cached > 0 && (!refresh || g_open_streams.load(std::memory_order_relaxed) > 0)) {
		return cached;
	}
	if (refresh) {
		ReleaseHolder();
	}

	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		return g_device_channels.load(std::memory_order_relaxed);
	}
	SDL_AudioSpec spec {};
	int           frames = 0;
	int           found  = 0;
	if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &frames)) {
		found = std::min(spec.channels, 8); // SDL plays no more, whatever the device has
	}
	(void)HeightsHost(refresh);
	SDL_QuitSubSystem(SDL_INIT_AUDIO);

	if (found > 0) {
		g_device_channels.store(found, std::memory_order_relaxed);
		EnsureHolder(48000);
	}
	return found;
}

int TitleOutputChannels() {
	const int app = Surround::Told();
	return app != 0 ? app : DetectedOutputChannels();
}

int ReportedOutputChannels() {
	const int device = TitleOutputChannels();
	if (device <= 0) {
		return 2;
	}
	return device >= 6 ? 8 : device;
}

class Audio {
public:
	using Format = AudioInternal::Format;

	class Id {
	public:
		explicit Id(int id): m_id(id - 1) {}
		[[nodiscard]] int  ToInt() const { return m_id + 1; }
		[[nodiscard]] bool IsValid() const { return m_id >= 0; }

		friend class Audio;

	private:
		Id() = default;
		static Id Invalid() { return {}; }
		static Id Create(int audio_id) {
			Id r;
			r.m_id = audio_id;
			return r;
		}
		[[nodiscard]] int GetId() const { return m_id; }

		int m_id = -1;
	};

	struct OutputParam {
		Id           handle;
		const void*  data  = nullptr;
		const float* gains = nullptr;
	};

	Audio() = default;
	virtual ~Audio();

	KYTY_CLASS_NO_COPY(Audio);

	Id       AudioOutOpen(int type, uint32_t samples_num, uint32_t freq, Format format, int user_id = -1);
	bool     AudioOutClose(Id handle);
	bool     AudioOutValid(Id handle);
	bool     AudioOutHasDevice(Id handle);
	bool     AudioOutSetVolume(Id handle, uint32_t bitflag, const int* volume);
	int      AudioOutSetMixLevelPadSpk(Id handle, int level);
	uint32_t AudioOutOutputs(OutputParam* params, uint32_t num, bool blocking = true);
	bool     AudioOutGetStatus(Id handle, int* type, int* channels_num);

	Id       AudioInOpen(int user_id, uint32_t samples_num, uint32_t freq, Format format, bool asynchronous);
	int      AudioInClose(Id handle);
	int      AudioInGetSilentState(Id handle);
	int      AudioInInput(Id handle, void* dest);

	static constexpr int OUT_PORTS_MAX = 32;
	static constexpr int IN_PORTS_MAX  = 8;
	static_assert(OUT_PORTS_MAX == Counts::kPorts);

private:
	struct PortOut {
		bool        used        = false;
		int         type        = 0;
		int         user_id     = -1; // the PS5 user a pad port belongs to (-1: player 1's pad)
		uint32_t    samples_num = 0;
		uint32_t    freq        = 0;
		Format      format      = Format::Unknown;
		OutputClock clock;
		bool        queue_primed    = false;
		int         channels_num    = 0;
		int         volume[12]      = {};
		int         pad_mix_level   = -1; // sceAudioOutSetMixLevelPadSpk, of 32768; -1: the title has set none. Kept only
		double      device_period_s = 1024.0 / 48000.0; // the frames the device takes at once
		int         after_put       = 0; // queued bytes before the last put, plus what it put
		uint64_t    taken_time      = 0; // when the device was last seen taking audio
		uint64_t    cushion_time    = 0; // when the queue last started at its cushion
		uint64_t    put_time        = 0; // when the last block went in
		uint32_t    index           = 0; // its place in m_out_ports
		ClockRatio  clock_ratio;         // off: the stream plays as it comes
		uint32_t    clock_hz        = 0; // the rate the stream is taken at now; 0: never set

		SDL_AudioStream*                      stream  = nullptr;
		std::unique_ptr<HeightsStream>        heights; // instead of stream: 12 channels
		std::unique_ptr<Surround::Beside>     beside; // with more than two channels, while an app plays them (audioSurround.h)
		Controller::DualSenseHaptics::Stream* haptics = nullptr;
	};

	struct PortIn {
		bool              used            = false;
		bool              busy            = false;
		bool              asynchronous    = false;
		uint32_t          samples_num     = 0;
		uint32_t          freq            = 0;
		uint32_t          bytes_per_frame = 0;
		uint64_t          last_input_time = 0;
		SDL_AudioStream*  stream          = nullptr;
		SDL_AudioDeviceID device          = 0;
		int               user_id         = 0;
		Format            format          = Format::Unknown;
		SDL_AudioStream*  from_pad        = nullptr; // no device's: what the player's pad hears, made into the title's format. From the first time it may on
	};
	// The microphone of the player's pad, when that is one of an app's and it may be heard. A device that was chosen (--mic) comes first.
	static std::shared_ptr<Controller::FarPad> PadThatHears(const PortIn& port);
	static void HearPad(Controller::FarPad& pad, SDL_AudioStream* into);

	PortIn* GetAudioInPort(Id handle); // Caller holds m_mutex.

	Common::Mutex m_mutex;
	PortOut       m_out_ports[OUT_PORTS_MAX];
	PortIn        m_in_ports[IN_PORTS_MAX];

	static bool            FormatIsFloat(Format format);
	static bool            FormatIsStd(Format format);
	static uint32_t        BytesPerSample(Format format);
	static uint32_t        OutputChannels(const PortOut& port);
	static SDL_AudioFormat SdlFormat(Format format);
	static bool            OpenSdlDevice(PortOut* port);
	static void            CloseSdlDevice(PortOut* port);
	static void            OpenSdlDevice(PortIn* port, Format format);
	static void            CloseSdlDevice(PortIn* port);
	static const void*     PrepareOutputBuffer(const PortOut& port, const void* data,
	                                           std::vector<uint8_t>* buffer, float gain,
	                                           const float* gains, uint32_t output_channels);
	static bool QueueSdlAudio(PortOut* port, const void* data, bool blocking, float gain,
	                          const float* gains);
	static void FollowTitleClock(PortOut* port);
	static void FollowSurround(PortOut* port, uint32_t frame_bytes);
};

static Audio* g_audio = nullptr;

namespace AudioInternal {

bool HeightsAvailable() {
	return HeightsHost();
}

int AudioOutOpen(int type, uint32_t samples_num, uint32_t freq, Format format) {
	if (g_audio == nullptr) {
		return 0;
	}

	auto id = g_audio->AudioOutOpen(type, samples_num, freq, format);
	return id.IsValid() ? id.ToInt() : 0;
}

void AudioOutClose(int handle) {
	if (g_audio != nullptr && handle > 0) {
		(void)g_audio->AudioOutClose(Audio::Id(handle));
	}
}

bool AudioOutHasDevice(int handle) {
	return g_audio != nullptr && handle > 0 && g_audio->AudioOutHasDevice(Audio::Id(handle));
}

uint32_t AudioOutOutputs(const OutputParam* params, uint32_t num, bool blocking) {
	if (g_audio == nullptr || params == nullptr || num == 0) {
		return 0;
	}

	std::vector<Audio::OutputParam> output_params;
	output_params.reserve(num);
	for (uint32_t i = 0; i < num; i++) {
		if (params[i].handle > 0 && params[i].data != nullptr) {
			output_params.push_back(
			    Audio::OutputParam {Audio::Id(params[i].handle), params[i].data, params[i].gains});
		}
	}

	if (output_params.empty()) {
		return 0;
	}

	return g_audio->AudioOutOutputs(output_params.data(),
	                                static_cast<uint32_t>(output_params.size()), blocking);
}

} // namespace AudioInternal

void Initialize() {
	EXIT_IF(g_audio != nullptr);

	g_audio = new Audio;
	(void)DetectedOutputChannels();
}

void Shutdown() {
	delete g_audio;
	g_audio = nullptr;
}

Audio::~Audio() {
	for (auto& port: m_out_ports) {
		CloseSdlDevice(&port);
	}
	for (auto& port: m_in_ports) {
		CloseSdlDevice(&port);
	}
}

bool Audio::FormatIsFloat(Format format) {
	switch (format) {
		case Format::FloatMono:
		case Format::FloatStereo:
		case Format::Float8Ch:
		case Format::Float8ChStd:
		case Format::Float12Ch:
		case Format::Float12ChStd: return true;
		default: return false;
	}
}

bool Audio::FormatIsStd(Format format) {
	return (format == Format::Signed16bit8ChStd || format == Format::Float8ChStd ||
	        format == Format::Float12ChStd);
}

uint32_t Audio::BytesPerSample(Format format) {
	return FormatIsFloat(format) ? sizeof(float) : sizeof(int16_t);
}

uint32_t Audio::OutputChannels(const PortOut& port) {
	if (port.heights != nullptr) {
		return HeightsStream::CHANNELS;
	}
	// A stereo device takes the port as stereo, folded down here (see PrepareOutputBuffer). The device's channel count
	// does not change while a stream is open.
	if (port.channels_num > 2 && DetectedOutputChannels() == 2) {
		return 2;
	}
	// SDL only takes up to 8 channels. Keep the guest buffer's channel count separate.
	return std::min(port.channels_num, 8);
}

SDL_AudioFormat Audio::SdlFormat(Format format) {
	return FormatIsFloat(format) ? SDL_AUDIO_F32 : SDL_AUDIO_S16;
}

bool Audio::OpenSdlDevice(PortOut* port) {
	EXIT_IF(port == nullptr);

	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		LOGF("AudioOut: SDL audio init failed: %s\n", SDL_GetError());
		return false;
	}

	(void)DetectedOutputChannels();

	EnsureHolder(static_cast<int>(port->freq));

	if (port->channels_num == static_cast<int>(HeightsStream::CHANNELS)) {
		port->heights = OpenHeightsStream(port->freq);
		if (port->heights != nullptr) {
			g_open_streams.fetch_add(1, std::memory_order_relaxed);
			port->device_period_s = port->heights->PeriodSeconds();
			port->clock_ratio     = ClockRatio {}; // (this stream has one rate: a title clock of another pace is left to the queue's limits)
			RaiseAudioLink();
			LOGF("AudioOut: opened 7.1.4 stream (%u Hz)\n", port->freq);
			SDL_QuitSubSystem(SDL_INIT_AUDIO);
			return true;
		}
	}

	SDL_AudioSpec desired {};
	desired.freq     = static_cast<int>(port->freq);
	desired.format   = SdlFormat(port->format);
	desired.channels = static_cast<int>(OutputChannels(*port));

	port->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired, nullptr,
	                                         nullptr);
	if (port->stream == nullptr) {
		LOGF("AudioOut: SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		return false;
	}
	g_open_streams.fetch_add(1, std::memory_order_relaxed);
	port->clock_hz    = 0;
	port->clock_ratio = ClockRatioOn() ? ClockRatio(port->freq, port->samples_num, LibKernel::KernelTitleClockRate()) : ClockRatio {};
	NoteClock(port->clock_ratio.On());
	FollowTitleClock(port);
	Tap::Opened(port->stream);
	if (!SDL_ResumeAudioStreamDevice(port->stream)) {
		LOGF("AudioOut: SDL_ResumeAudioStreamDevice failed: %s\n", SDL_GetError());
		CloseSdlDevice(port);
		return false;
	}
	RaiseAudioLink();

	int           device_frames = 0;
	SDL_AudioSpec device_spec {};
	if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(port->stream), &device_spec,
	                             &device_frames) &&
	    device_frames > 0 && device_spec.freq > 0) {
		port->device_period_s = static_cast<double>(device_frames) / device_spec.freq;
	}

	LOGF("AudioOut: opened SDL stream (%d Hz, %d ch, format 0x%04x)\n", desired.freq,
	     desired.channels, static_cast<unsigned>(desired.format));
	if (port->clock_ratio.On()) {
		LOGF("AudioOut: the stream is taken at %.2f Hz, the pace of the title's clock (KYTY_AUDIO_CLOCK_RATIO)\n", port->clock_ratio.Want());
	}
	return true;
}

// Before a block goes in. SDL is told when the whole rate changes only, at most twice a second: that takes the stream's lock, as each block does.
void Audio::FollowTitleClock(PortOut* port) {
	if (!port->clock_ratio.On()) {
		return;
	}
	const uint32_t hz = port->clock_ratio.Next();
	if (hz == port->clock_hz) {
		return;
	}
	if (!SDL_SetAudioStreamFrequencyRatio(port->stream, ClockRatio::ForSdl(hz, port->freq))) {
		LOGF("AudioOut: SDL_SetAudioStreamFrequencyRatio(%u of %u Hz) failed: %s\n", hz, port->freq, SDL_GetError());
		port->clock_ratio = {};
		return;
	}
	if (port->beside != nullptr) {
		port->beside->Ratio(ClockRatio::ForSdl(hz, port->freq));
	}
	port->clock_hz = hz;
}

// Before a block goes in: a second stream for an app with 5.1 or 7.1, as long as one plays the title's sound. `frame_bytes`: of the first one.
void Audio::FollowSurround(PortOut* port, uint32_t frame_bytes) {
	if (port->stream == nullptr) { // a 7.1.4 stream (heights): there is none beside it
		return;
	}
	const bool wanted = port->channels_num > 2 && Surround::App() != 0;
	if (wanted == (port->beside != nullptr)) {
		return;
	}
	Tap::SetBeside(port->stream, nullptr);
	port->beside = wanted ? Surround::Beside::Open(SdlFormat(port->format), static_cast<int>(port->freq), static_cast<int>(frame_bytes)) : nullptr;
	if (port->beside == nullptr) {
		return;
	}
	if (port->clock_hz != 0) {
		port->beside->Ratio(ClockRatio::ForSdl(port->clock_hz, port->freq));
	}
	{
		const Surround::Together together(port->stream, port->beside.get());
		port->beside->StartOver(SDL_GetAudioStreamQueued(port->stream));
	}
	Tap::SetBeside(port->stream, port->beside.get());
	LOGF("AudioOut: a port with %d channels goes to KytyLink's app in %d (KYTY_KYTYLINK_SURROUND)\n", port->channels_num, Surround::App());
}

void Audio::CloseSdlDevice(PortOut* port) {
	EXIT_IF(port == nullptr);
	Controller::DualSenseHaptics::Close(port->haptics);
	port->haptics = nullptr;

	if (port->heights != nullptr) {
		port->heights.reset();
		g_open_streams.fetch_sub(1, std::memory_order_relaxed);
		Counts::NoLevel(port->index);
	}
	if (port->stream != nullptr) {
		if (port->beside != nullptr) {
			Tap::SetBeside(port->stream, nullptr);
			port->beside.reset();
		}
		Tap::Closing(port->stream);
		SDL_DestroyAudioStream(port->stream);
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		g_open_streams.fetch_sub(1, std::memory_order_relaxed);
		Counts::NoLevel(port->index);
	}
	port->stream = nullptr;
}

const void* Audio::PrepareOutputBuffer(const PortOut& port, const void* data,
                                       std::vector<uint8_t>* buffer, float gain,
                                       const float* gains, const uint32_t output_channels) {
	EXIT_IF(data == nullptr);
	EXIT_IF(buffer == nullptr);

	const auto frames           = port.samples_num;
	const auto channels         = static_cast<uint32_t>(port.channels_num);
	const auto bytes_per_sample = BytesPerSample(port.format);
	const bool reorder          = channels >= 8 && !FormatIsStd(port.format);

	std::array<double, 12> scales {};
	bool                   volume_changed = false;
	for (uint32_t ch = 0; ch < channels; ch++) {
		scales[ch] = (static_cast<double>(port.volume[ch]) / 32768.0) * gain *
		             (gains != nullptr ? gains[ch] : 1.0f);
		volume_changed |= scales[ch] != 1.0;
	}

	if (!volume_changed && !reorder && output_channels == channels) {
		return data;
	}

	buffer->resize(frames * output_channels * bytes_per_sample);

	// A 6, 8 or 12 channel port on a stereo device. SDL's own fold-down divides by the sum of its coefficients so that
	// eight full-scale channels cannot clip: the fronts come out at 0.21, 13 dB down, and a title that was told the
	// output is stereo and plays through the fronts alone is that much too quiet. The fronts are kept whole here, the
	// centre, the surrounds and the heights added 3 dB down, the LFE left out (ITU-R BS.775), and the sum is clamped.
	if (output_channels == 2 && channels > 2) {
		constexpr double k    = 0.70710678118654752;
		auto             fold = [&](auto sample, uint32_t frame, int side) {
			double v = sample(frame, side) + k * sample(frame, 2);
			for (uint32_t ch = 4 + side; ch < channels; ch += 2) {
				v += k * sample(frame, ch);
			}
			return v;
		};
		if (FormatIsFloat(port.format)) {
			auto*       dst    = reinterpret_cast<float*>(buffer->data());
			const auto* src    = static_cast<const float*>(data);
			auto        sample = [&](uint32_t frame, uint32_t ch) { return src[frame * channels + ch] * scales[ch]; };
			for (uint32_t frame = 0; frame < frames; frame++) {
				dst[frame * 2]     = static_cast<float>(std::clamp(fold(sample, frame, 0), -1.0, 1.0));
				dst[frame * 2 + 1] = static_cast<float>(std::clamp(fold(sample, frame, 1), -1.0, 1.0));
			}
		} else {
			auto*       dst    = reinterpret_cast<int16_t*>(buffer->data());
			const auto* src    = static_cast<const int16_t*>(data);
			auto        sample = [&](uint32_t frame, uint32_t ch) { return src[frame * channels + ch] * scales[ch]; };
			for (uint32_t frame = 0; frame < frames; frame++) {
				dst[frame * 2]     = static_cast<int16_t>(std::clamp(fold(sample, frame, 0), -32768.0, 32767.0));
				dst[frame * 2 + 1] = static_cast<int16_t>(std::clamp(fold(sample, frame, 1), -32768.0, 32767.0));
			}
		}
		return buffer->data();
	}

	// SDL wants back speakers before side speakers; non-STD PCM has them reversed.
	static constexpr uint32_t SDL_8CH_MAP[8] = {0, 1, 2, 3, 6, 7, 4, 5};

	if (FormatIsFloat(port.format)) {
		auto*       dst = reinterpret_cast<float*>(buffer->data());
		const auto* src = static_cast<const float*>(data);

		for (uint32_t frame = 0; frame < frames; frame++) {
			for (uint32_t ch = 0; ch < output_channels; ch++) {
				const auto src_ch = reorder && ch < 8 ? SDL_8CH_MAP[ch] : ch;
				dst[frame * output_channels + ch] =
				    static_cast<float>(src[frame * channels + src_ch] * scales[src_ch]);
			}
			if (channels == 12 && output_channels == 8) {
				// Add the four top channels to their front/back channels, turning 12 into 8.
				// SDL handles the rest if the output device has fewer channels.
				static constexpr uint32_t HEIGHT_DST[4] = {0, 1, 4, 5};
				for (uint32_t ch = 0; ch < 4; ch++) {
					dst[frame * output_channels + HEIGHT_DST[ch]] +=
					    static_cast<float>(src[frame * channels + 8 + ch] * scales[8 + ch]);
				}
			}
		}
	} else {
		auto*       dst = reinterpret_cast<int16_t*>(buffer->data());
		const auto* src = static_cast<const int16_t*>(data);

		for (uint32_t frame = 0; frame < frames; frame++) {
			for (uint32_t ch = 0; ch < output_channels; ch++) {
				const auto src_ch = reorder ? SDL_8CH_MAP[ch] : ch;
				const double sample = src[frame * channels + src_ch] * scales[src_ch];
				dst[frame * output_channels + ch] = static_cast<int16_t>(
				    std::clamp(sample, -32768.0, 32767.0));
			}
		}
	}

	return buffer->data();
}

bool Audio::QueueSdlAudio(PortOut* port, const void* data, bool blocking, float gain,
                          const float* gains) {
	EXIT_IF(port == nullptr);

	if ((port->stream == nullptr && port->heights == nullptr) || data == nullptr) {
		return false;
	}
	const auto stream_queued = [port] {
		return port->heights != nullptr ? port->heights->Queued()
		                                : SDL_GetAudioStreamQueued(port->stream);
	};
	const auto stream_clear = [port] {
		if (port->heights != nullptr) {
			port->heights->Clear();
		} else {
			SDL_ClearAudioStream(port->stream);
		}
	};
	const auto stream_put = [port](const void* bytes, int size) {
		return port->heights != nullptr
		           ? port->heights->Put(bytes, static_cast<uint32_t>(size))
		           : SDL_PutAudioStreamData(port->stream, bytes, size);
	};

	std::vector<uint8_t> prepared_buffer;
	const auto           output_channels = OutputChannels(*port);
	const void*          prepared_data = PrepareOutputBuffer(*port, data, &prepared_buffer, gain, gains, output_channels);
	const auto           prepared_size =
	    BytesPerSample(port->format) * output_channels * port->samples_num;

	FollowSurround(port, BytesPerSample(port->format) * output_channels);
	std::vector<uint8_t> beside_buffer;
	const void*          beside_data = port->beside != nullptr ? PrepareOutputBuffer(*port, data, &beside_buffer, gain, gains, Surround::CHANNELS) : nullptr;

	uint32_t min_queued_size = 0;
	int      queued          = -1;
	if (port->samples_num != 0 && port->freq != 0) {
		const auto buffer_us = (1000000ULL * port->samples_num) / port->freq;
		const auto buffers =
		    buffer_us != 0
		        ? static_cast<uint32_t>((AUDIO_OUT_TARGET_LATENCY_US + buffer_us - 1) / buffer_us)
		        : 2u;
		// The cushion also holds a whole pull of the device and the blocks around it, or its pulls
		// would empty the queue.
		const auto period_frames = static_cast<uint32_t>(port->device_period_s * port->freq);
		const auto period_blocks = (period_frames + port->samples_num - 1) / port->samples_num + 2;
		min_queued_size = prepared_size * std::max(std::clamp(buffers, 2u, 16u), period_blocks);

		// The guest is paced by OutputClock alone (AudioOutOutputs), as the PS5's audio hardware
		// runs on its own 48 kHz clock whatever plays it: the queue never makes the guest wait, so
		// a device that runs slow (BC-250 DisplayPort audio did, ~14%, on kernels with a wrong
		// audio clock) or takes audio in large pulls does not set the game's pace.
		const auto now       = LibKernel::KernelGetProcessTime();
		const auto period_us = static_cast<uint64_t>(port->device_period_s * 1e6);
		const auto margin =
		    static_cast<int>(static_cast<double>(prepared_size) * port->freq / port->samples_num *
		                     (2 * port->device_period_s + 0.03));
		queued = stream_queued();
		const auto frame_size = static_cast<double>(prepared_size) / port->samples_num;
		if ((port->queue_primed || !blocking) && queued >= 0) {
			Counts::Level(port->index, static_cast<uint32_t>(queued / frame_size));
		}
		// A push that does not wait has no cushion and starts nothing over: an empty queue is a gap in the sound, and is only counted. After a second
		// without a push the title has paused.
		if (!blocking && queued == 0 && port->put_time != 0 && now - port->put_time < 1000000) {
			Counts::Add(Counts::g_empty);
		}
		if (port->taken_time == 0 || queued < port->after_put) {
			port->taken_time = now;
		}
		const auto idle = now - port->taken_time;
		const bool late = port->clock.next_time != 0 && now > port->clock.next_time + 1000;
		// A device that took nothing for a while has stopped. One slower than its rate leaves a
		// backlog (dropped once it takes audio again, not while it pauses), and one faster runs the
		// queue dry under a guest that is on time. Either way the queue starts over at its cushion,
		// in silence, and the guest keeps its clock; a late guest's own underrun primes as before.
		const bool stalled = queued > 0 && idle > std::max<uint64_t>(200000, 2 * period_us);
		const bool backlog =
		    idle <= period_us * 27 / 10 && queued > static_cast<int>(min_queued_size) + margin;
		const bool dry =
		    blocking && port->queue_primed && !late && queued < static_cast<int>(prepared_size);
		if (((port->queue_primed || !blocking) && (stalled || backlog)) || dry) {
			const Surround::Together together(port->stream, port->beside.get());
			stream_clear();
			queued = 0;
			if (blocking) {
				const std::vector<uint8_t> silence(min_queued_size - prepared_size, 0);
				if (stream_put(silence.data(), static_cast<int>(silence.size()))) {
					queued = static_cast<int>(silence.size());
				}
			}
			if (port->beside != nullptr) {
				port->beside->StartOver(queued);
			}
			port->taken_time = now;
			Counts::Add(stalled ? Counts::g_stalled : backlog ? Counts::g_backlog : Counts::g_dry);
			if (!stalled) {
				// What the title's clock alone would have to use up, or add, for this: from the cushion to a queue without a block, or to the
				// backlog's limit.
				const double frames = backlog ? port->samples_num + margin / frame_size : min_queued_size / frame_size - port->samples_num;
				const bool   clock  = ClockDidIt(!backlog, port->freq, port->clock_ratio.On(), frames, now - port->cushion_time);
				if (!(clock ? g_clock_restart_logged : g_device_restart_logged).exchange(true)) {
					Log::WriteToConsoleAndLog("AudioOut: " + RestartReason(clock, !backlog, port->freq, frames) +
					                          "; that queue starts over in silence then, and the game keeps its pace\n");
				}
			}
			port->cushion_time = now;
		}
		if (blocking && queued < static_cast<int>(prepared_size)) {
			if (port->queue_primed) {
				Common::DebugCounters::Add(Common::DebugCounters::Counter::AudioUnderruns);
				Counts::Add(Counts::g_underruns);
			}
			port->queue_primed = false;
		}
	}

	bool put = false;
	{
		const Surround::Together together(port->stream, port->beside.get());
		FollowTitleClock(port);
		put = stream_put(prepared_data, static_cast<int>(prepared_size));
		if (put && port->beside != nullptr) {
			port->beside->Put(beside_data, port->samples_num);
		}
	}
	if (!put) {
		LOGF("AudioOut: queueing audio failed: %s\n",
		     port->heights != nullptr ? "the sound server is gone" : SDL_GetError());
		port->queue_primed = false;
		port->after_put    = queued;
		return false;
	}
	// Unpaced priming must not advance the playback deadline into the future.
	if (!port->queue_primed) {
		port->clock = {};
	}
	// What the device takes while the block goes in counts too: the queue it would hold without it.
	port->after_put = queued + static_cast<int>(prepared_size);
	port->put_time  = LibKernel::KernelGetProcessTime();
	if (blocking && !port->queue_primed &&
	    stream_queued() >= static_cast<int>(min_queued_size)) {
		port->queue_primed = true;
		port->cushion_time = LibKernel::KernelGetProcessTime();
	}

	return true;
}

Audio::Id Audio::AudioOutOpen(int type, uint32_t samples_num, uint32_t freq, Format format, int user_id) {
	if (freq == 0) {
		return Id::Invalid();
	}

	Common::LockGuard lock(m_mutex);

	for (int id = 0; id < OUT_PORTS_MAX; id++) {
		if (!m_out_ports[id].used) {
			auto& port = m_out_ports[id];

			port.used        = true;
			port.index       = static_cast<uint32_t>(id);
			port.type        = type;
			port.user_id     = user_id;
			port.samples_num = samples_num;
			port.freq        = freq;
			port.format      = format;

			switch (format) {
				case Format::Signed16bitMono:
				case Format::FloatMono: port.channels_num = 1; break;
				case Format::Signed16bitStereo:
				case Format::FloatStereo: port.channels_num = 2; break;
				case Format::Signed16bit8Ch:
				case Format::Float8Ch:
				case Format::Signed16bit8ChStd:
				case Format::Float8ChStd: port.channels_num = 8; break;
				case Format::Float12Ch:
				case Format::Float12ChStd: port.channels_num = 12; break;
				default: EXIT("unknown format");
			}

			for (int i = 0; i < port.channels_num; i++) {
				port.volume[i] = 32768;
			}
			{
				char key[48], line[128];
				std::snprintf(key, sizeof(key), "open:%d:%d", type, static_cast<int>(format));
				std::snprintf(line, sizeof(line), "[audio-api] port opened: type %d, format %d (%d channels), %u Hz, %u samples", type,
				              static_cast<int>(format), port.channels_num, freq, samples_num);
				Common::Live::StatOnce(key, line);
			}

			// Pad speaker ports keep the main output too; it plays them whenever no DualSense does.
			if (type != AUDIO_OUT_PORT_TYPE_VIBRATION) {
				OpenSdlDevice(&port);
			}
			if (type == AUDIO_OUT_PORT_TYPE_VIBRATION || type == AUDIO_OUT_PORT_TYPE_PADSPK) {
				port.haptics =
				    Controller::DualSenseHaptics::Open(freq, type == AUDIO_OUT_PORT_TYPE_PADSPK);
			}

			return Id::Create(id);
		}
	}

	return Id::Invalid();
}

bool Audio::AudioOutClose(Id handle) {
	Common::LockGuard lock(m_mutex);

	if (AudioOutValid(handle)) {
		auto& port = m_out_ports[handle.GetId()];

		CloseSdlDevice(&port);
		port = {};

		return true;
	}

	return false;
}

bool Audio::AudioOutValid(Id handle) {
	Common::LockGuard lock(m_mutex);

	return (handle.GetId() >= 0 && handle.GetId() < OUT_PORTS_MAX &&
	        m_out_ports[handle.GetId()].used);
}

bool Audio::AudioOutHasDevice(Id handle) {
	Common::LockGuard lock(m_mutex);

	return (handle.GetId() >= 0 && handle.GetId() < OUT_PORTS_MAX &&
	        m_out_ports[handle.GetId()].used &&
	        (m_out_ports[handle.GetId()].stream != nullptr ||
	         m_out_ports[handle.GetId()].heights != nullptr));
}

bool Audio::AudioOutGetStatus(Id handle, int* type, int* channels_num) {
	Common::LockGuard lock(m_mutex);

	if (AudioOutValid(handle)) {
		auto& port = m_out_ports[handle.GetId()];

		*type         = port.type;
		*channels_num = port.channels_num;

		return true;
	}

	return false;
}

// How much of a controller speaker port's sound the main output gets as well, while a controller plays it. Kyty plays no such copy: a controller that plays the
// sound has it alone. So the level is taken and kept, and changes nothing that is heard yet. It must not be put on the sound that AudioOutOutputs plays on the main
// output when no controller can: that is all the player hears of it, and a title that wants it on the controller only (level 0) would lose it.
int Audio::AudioOutSetMixLevelPadSpk(Id handle, int level) {
	Common::LockGuard lock(m_mutex);
	if (!AudioOutValid(handle)) {
		return AUDIO_OUT_ERROR_INVALID_PORT;
	}
	auto& port = m_out_ports[handle.GetId()];
	if (port.type != AUDIO_OUT_PORT_TYPE_PADSPK) {
		return AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
	}
	if (port.pad_mix_level < 0) { // (the first of a port only: a title can fade it, on its sound thread)
		char key[48], line[160];
		std::snprintf(key, sizeof(key), "padmix:%d", handle.GetId());
		std::snprintf(line, sizeof(line), "[audio-api] port %d: controller speaker's level on the main output, first set to %d of 32768 (kept, not applied)", handle.GetId(), level);
		Common::Live::StatOnce(key, line);
	}
	port.pad_mix_level = std::clamp(level, 0, 32768); // (32768 is whole; what a console does with more or less than there is, is not known)
	return OK;
}

bool Audio::AudioOutSetVolume(Id handle, uint32_t bitflag, const int* volume) {
	Common::LockGuard lock(m_mutex);

	if (AudioOutValid(handle)) {
		auto& port = m_out_ports[handle.GetId()];

		for (int i = 0; i < port.channels_num; i++, bitflag >>= 1u) {
			auto bit = bitflag & 0x1u;

			if (bit == 1) {
				port.volume[i] = volume[i];

				LOGF("\t port.volume[%d] = volume[%d] (%d)\n", i, i, volume[i]);
			}
		}

		return true;
	}

	return false;
}

uint32_t Audio::AudioOutOutputs(OutputParam* params, uint32_t num, bool blocking) {
	EXIT_NOT_IMPLEMENTED(num == 0 || num > OUT_PORTS_MAX);
	EXIT_NOT_IMPLEMENTED(!AudioOutValid(params[0].handle));

	const auto&                     first_port = m_out_ports[params[0].handle.GetId()];
	std::array<bool, OUT_PORTS_MAX> paced {};
	bool                            any_device = false;
	uint64_t                        deadline   = 0;

	for (uint32_t i = 0; i < num; i++) {
		auto& port = m_out_ports[params[i].handle.GetId()];
		// A pad port takes its pad's controller profile strength, when it has one.
		const bool  pad_port = port.type == AUDIO_OUT_PORT_TYPE_PADSPK || port.type == AUDIO_OUT_PORT_TYPE_VIBRATION;
		const int   pad_id   = pad_port ? Controller::GetActiveControllerIdForUser(port.user_id) : -1;
		const float gain =
		    port.type == AUDIO_OUT_PORT_TYPE_PADSPK
		        ? Controller::GetPadSettingScale(Controller::Setting::SpeakerVolume, pad_id)
		    : port.type == AUDIO_OUT_PORT_TYPE_VIBRATION
		        ? Controller::GetPadSettingScale(Controller::Setting::VibrationIntensity, pad_id)
		        : 1.0f;

		uint64_t controller_queued_us = 0;
		bool controller_uses_bluetooth = false;
		if (port.haptics != nullptr) {
			// Keep the stream alive against close and volume changes.
			Common::LockGuard lock(m_mutex);
			// The pad of the player whose port this is: each Steam Controller (2026) plays its own player's haptics.
			controller_queued_us = Controller::DualSenseHaptics::Queue(
			    port.haptics, Controller::GetActiveControllerIdForUser(port.user_id), params[i].data, port.samples_num,
			    static_cast<uint32_t>(port.channels_num), FormatIsFloat(port.format), port.volume,
			    gain, params[i].gains);
			controller_uses_bluetooth =
			    Controller::DualSenseHaptics::HasOwnSender(port.haptics);
		}
		if (controller_queued_us == 0) {
			// No DualSense took it (e.g. it was unplugged); a pad speaker port plays on the main
			// output instead, whole whatever its AudioOutSetMixLevelPadSpk, and a vibration port has none.
			if (QueueSdlAudio(&port, params[i].data, blocking, gain, params[i].gains)) {
				any_device = true;
				paced[i]   = port.queue_primed;
			}
		} else {
			port.queue_primed = false;
			// Bluetooth HID has its own sender. Let the sample clock pace a batch
			// without another audio device, instead of waiting on the HID queue.
			if (port.type == AUDIO_OUT_PORT_TYPE_PADSPK && !controller_uses_bluetooth) {
				any_device = true;
				if (blocking && controller_queued_us > AUDIO_OUT_TARGET_LATENCY_US) {
					// Limit a stalled USB endpoint to one audio block of waiting.
					const uint64_t block_us = 1000000ULL * port.samples_num / port.freq;
					deadline = std::max(deadline, LibKernel::KernelGetProcessTime() +
					                                  std::min(controller_queued_us - AUDIO_OUT_TARGET_LATENCY_US,
					                                           block_us));
				}
			}
		}
	}

	// Submit the whole batch before pacing it. Audible devices own its cadence while
	// priming; silent/vibration-only batches use the same sample clock as SDL output.
	const auto now = LibKernel::KernelGetProcessTime();
	(void)Counts::Report(now);
	for (uint32_t i = 0; i < num; i++) {
		auto& port = m_out_ports[params[i].handle.GetId()];
		if (blocking && (paced[i] || !any_device)) {
			deadline = std::max(deadline, port.clock.Advance(now, port.samples_num, port.freq));
		} else {
			port.clock = {};
		}
		if (!blocking) {
			port.queue_primed = false;
		}
	}
	if (deadline > now) {
		Common::Thread::SleepMicro(deadline - now);
	}

	return first_port.samples_num;
}

static bool RecordingDevicePresent(SDL_AudioDeviceID device) {
	int                count   = 0;
	SDL_AudioDeviceID* devices = SDL_GetAudioRecordingDevices(&count);
	bool               present = false;
	for (int i = 0; i < count; i++) {
		if (devices[i] == device) {
			present = true;
			break;
		}
	}
	SDL_free(devices);
	return present;
}

void Audio::OpenSdlDevice(PortIn* port, Format format) {
	const auto& name = Config::GetAudioInputDevice();
	if (name.empty()) {
		return;
	}
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		LOGF("AudioIn: SDL init failed: %s\n", SDL_GetError());
		return;
	}
	int                device_count = 0;
	SDL_AudioDeviceID* devices      = SDL_GetAudioRecordingDevices(&device_count);
	SDL_AudioDeviceID  device       = 0;
	for (int i = 0; i < device_count; i++) {
		const char* device_name = SDL_GetAudioDeviceName(devices[i]);
		if (device_name != nullptr && name == device_name) {
			device = devices[i];
			break;
		}
	}
	SDL_free(devices);
	if (device == 0) {
		LOGF("AudioIn: cannot find '%s'; using silence\n", name.c_str());
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		return;
	}
	SDL_AudioSpec desired {};
	desired.freq     = static_cast<int>(port->freq);
	desired.format   = SdlFormat(format);
	desired.channels = static_cast<int>(port->bytes_per_frame / BytesPerSample(format));
	port->stream     = SDL_OpenAudioDeviceStream(device, &desired, nullptr, nullptr);
	if (port->stream == nullptr) {
		LOGF("AudioIn: cannot open '%s': %s; using silence\n", name.c_str(), SDL_GetError());
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		return;
	}
	port->device = device;
	LOGF("AudioIn: opened '%s' (%u Hz, %d ch)\n", name.c_str(), port->freq, desired.channels);
}

void Audio::CloseSdlDevice(PortIn* port) {
	if (port->stream != nullptr) {
		SDL_DestroyAudioStream(port->stream);
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		port->stream = nullptr;
		port->device = 0;
	}
}

std::shared_ptr<Controller::FarPad> Audio::PadThatHears(const PortIn& port) {
	auto pad = port.stream == nullptr ? Controller::FarPads::Find(Controller::GetActiveControllerIdForUser(port.user_id)) : nullptr;
	return pad != nullptr && pad->HasMicrophone() ? pad : nullptr;
}

void Audio::HearPad(Controller::FarPad& pad, SDL_AudioStream* into) {
	std::array<int16_t, 4096> heard;
	if (const size_t count = pad.Hear(heard); count != 0) {
		(void)SDL_PutAudioStreamData(into, heard.data(), static_cast<int>(count * sizeof(int16_t)));
	}
}

Audio::Id Audio::AudioInOpen(int user_id, uint32_t samples_num, uint32_t freq, Format format, bool asynchronous) {
	Common::LockGuard lock(m_mutex);

	for (int id = 0; id < IN_PORTS_MAX; id++) {
		if (!m_in_ports[id].used) {
			auto& port = m_in_ports[id];

			port                 = {};
			port.used            = true;
			port.asynchronous    = asynchronous;
			port.samples_num     = samples_num;
			port.freq            = freq;
			port.bytes_per_frame = BytesPerSample(format);
			if (format == Format::Signed16bitStereo || format == Format::FloatStereo) {
				port.bytes_per_frame *= 2;
			}
			port.user_id = user_id;
			port.format  = format;
			OpenSdlDevice(&port, format);

			return Id::Create(id);
		}
	}

	return Id::Invalid();
}

Audio::PortIn* Audio::GetAudioInPort(Id handle) {
	if (handle.GetId() < 0 || handle.GetId() >= IN_PORTS_MAX ||
	    !m_in_ports[handle.GetId()].used) {
		return nullptr;
	}
	return &m_in_ports[handle.GetId()];
}

int Audio::AudioInClose(Id handle) {
	Common::LockGuard lock(m_mutex);
	auto* port = GetAudioInPort(handle);
	if (port == nullptr) {
		return AUDIO_IN_ERROR_INVALID_HANDLE;
	}
	if (port->busy) {
		return AUDIO_IN_ERROR_BUSY;
	}
	CloseSdlDevice(port);
	SDL_DestroyAudioStream(port->from_pad);
	*port = {};
	return OK;
}

int Audio::AudioInGetSilentState(Id handle) {
	Common::LockGuard lock(m_mutex);
	auto*             port = GetAudioInPort(handle);
	if (port == nullptr) {
		return AUDIO_IN_ERROR_INVALID_HANDLE;
	}
	if (PadThatHears(*port) == nullptr && (port->stream == nullptr || !RecordingDevicePresent(port->device))) {
		return AUDIO_IN_SILENT_STATE_DEVICE_NONE;
	}
	return 0;
}

int Audio::AudioInInput(Id handle, void* dest) {
	PortIn                              snapshot;
	std::shared_ptr<Controller::FarPad> pad;
	{
		Common::LockGuard lock(m_mutex);
		auto*             port = GetAudioInPort(handle);
		if (port == nullptr) {
			return AUDIO_IN_ERROR_INVALID_HANDLE;
		}
		if (port->busy) {
			return AUDIO_IN_ERROR_BUSY;
		}
		port->busy = true;
		pad        = dest != nullptr ? PadThatHears(*port) : nullptr;
		if (pad != nullptr && port->from_pad == nullptr) {
			const SDL_AudioSpec pads {SDL_AUDIO_S16, 1, 48000};
			const SDL_AudioSpec title {SdlFormat(port->format), static_cast<int>(port->bytes_per_frame / BytesPerSample(port->format)), static_cast<int>(port->freq)};
			port->from_pad = SDL_CreateAudioStream(&pads, &title);
		}
		snapshot = *port;
	}
	bool failed = snapshot.stream != nullptr && dest != nullptr &&
	              (!RecordingDevicePresent(snapshot.device) ||
	               !SDL_ResumeAudioStreamDevice(snapshot.stream));

	const uint64_t block_time = (1000000ULL * snapshot.samples_num) / snapshot.freq;
	uint64_t       wait_time  = 0;
	if (snapshot.asynchronous) {
		if (dest != nullptr) {
			wait_time = block_time;
		}
	} else if (snapshot.last_input_time != 0 && (snapshot.stream == nullptr || dest == nullptr)) {
		const auto now  = LibKernel::KernelGetProcessTime();
		const auto next = snapshot.last_input_time + block_time;
		if (next > now) {
			wait_time = next - now;
		}
	}
	if (pad != nullptr) { // (its pieces come evenly, and one that nobody takes in time is lost)
		pad->Listen(true);
		HearPad(*pad, snapshot.from_pad);
		for (constexpr uint64_t OFTEN = 4000; wait_time > OFTEN; wait_time -= OFTEN) {
			Common::Thread::SleepMicro(OFTEN);
			HearPad(*pad, snapshot.from_pad);
		}
	}
	Common::Thread::SleepMicro(wait_time);
	uint32_t frames = snapshot.samples_num;
	bool     timed_out = false;
	if (dest != nullptr) {
		if (snapshot.stream != nullptr && !failed) {
			const int requested = static_cast<int>(frames * snapshot.bytes_per_frame);
			const auto deadline = LibKernel::KernelGetProcessTime() +
			                      std::max<uint64_t>(20000, block_time * 4);
			const auto device = SDL_GetAudioStreamDevice(snapshot.stream);
			int        available = SDL_GetAudioStreamAvailable(snapshot.stream);
			while (!snapshot.asynchronous && available >= 0 &&
			       available < requested &&
			       device != 0 && !SDL_AudioDevicePaused(device) &&
			       LibKernel::KernelGetProcessTime() < deadline) {
				Common::Thread::SleepMicro(1000);
				available = SDL_GetAudioStreamAvailable(snapshot.stream);
			}
			failed = available < 0 || device == 0 || SDL_AudioDevicePaused(device);
			timed_out = !snapshot.asynchronous && available < requested;
			if (!failed && !timed_out) {
				if (snapshot.asynchronous) {
					frames = AUDIO_IN_GRAIN_MAX_ASYNC;
				}
				const int bytes = SDL_GetAudioStreamData(
				    snapshot.stream, dest, static_cast<int>(frames * snapshot.bytes_per_frame));
				failed = bytes < 0;
				if (!failed) {
					frames = static_cast<uint32_t>(bytes) / snapshot.bytes_per_frame;
				}
			}
		}
		if (snapshot.stream == nullptr || failed || timed_out) {
			std::memset(dest, 0, frames * snapshot.bytes_per_frame);
		}
		if (pad != nullptr) { // the silence stays where nothing has come
			const int block = static_cast<int>(frames * snapshot.bytes_per_frame);
			while (SDL_GetAudioStreamAvailable(snapshot.from_pad) > block * 5 && SDL_GetAudioStreamData(snapshot.from_pad, dest, block) > 0) {} // (the title is slower)
			(void)SDL_GetAudioStreamData(snapshot.from_pad, dest, block);
		}
	} else if (snapshot.stream != nullptr) {
		SDL_PauseAudioStreamDevice(snapshot.stream);
		SDL_ClearAudioStream(snapshot.stream);
	}
	{
		Common::LockGuard lock(m_mutex);
		auto&             port = m_in_ports[handle.GetId()];
		if (failed) {
			LOGF("AudioIn: capture stopped; using silence\n");
			CloseSdlDevice(&port);
		}
		port.last_input_time = dest != nullptr ? LibKernel::KernelGetProcessTime() : 0;
		port.busy            = false;
	}
	return dest != nullptr ? static_cast<int>(frames) : 0;
}

namespace AudioOut {

LIB_NAME("AudioOut", "AudioOut");

struct AudioOutOutputParam {
	int         handle;
	const void* ptr;
};

struct AudioOutPortState {
	uint16_t output;
	uint8_t  channel;
	uint8_t  reserved1[1];
	int16_t  volume;
	uint16_t reroute_counter;
	uint64_t flag;
	uint64_t reserved2[2];
};

struct AudioOutSystemState {
	float    loudness;
	uint8_t  reserved8[4];
	uint64_t reserved64[3];
};

int KYTY_SYSV_ABI AudioOutInit() {
	PRINT_NAME();

	return OK;
}

int KYTY_SYSV_ABI AudioOutOpen(int user_id, int type, int index, uint32_t len, uint32_t freq,
                               uint32_t param) {
	PRINT_NAME();

	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n"
	     "\t len     = %u\n"
	     "\t freq    = %u\n",
	     user_id, type, index, len, freq);

	if (!audio_out_port_type_is_valid(type)) {
		return AUDIO_OUT_ERROR_INVALID_PORT_TYPE;
	}
	if (freq == 0) {
		return AUDIO_OUT_ERROR_INVALID_SAMPLE_FREQ;
	}
	EXIT_NOT_IMPLEMENTED(index != 0);

	Audio::Format format       = Audio::Format::Unknown;
	const auto    format_param = param & AUDIO_OUT_PARAM_FORMAT_MASK;

	switch (format_param) {
		case 0: format = Audio::Format::Signed16bitMono; break;
		case 1: format = Audio::Format::Signed16bitStereo; break;
		case 2: format = Audio::Format::Signed16bit8Ch; break;
		case 3: format = Audio::Format::FloatMono; break;
		case 4: format = Audio::Format::FloatStereo; break;
		case 5: format = Audio::Format::Float8Ch; break;
		case 6: format = Audio::Format::Signed16bit8ChStd; break;
		case 7: format = Audio::Format::Float8ChStd; break;
		default:;
	}

	LOGF("\t param   = %u (format=%u, %s)\n", param, format_param, magic_enum::enum_name(format));

	EXIT_NOT_IMPLEMENTED(format == Audio::Format::Unknown);

	EXIT_IF(g_audio == nullptr);

	auto id = g_audio->AudioOutOpen(type, len, freq, format, user_id);

	if (!id.IsValid()) {
		return AUDIO_OUT_ERROR_PORT_FULL;
	}

	return id.ToInt();
}

int KYTY_SYSV_ABI AudioOutClose(int handle) {
	PRINT_NAME();

	if (!g_audio->AudioOutClose(Audio::Id(handle))) {
		return AUDIO_OUT_ERROR_INVALID_PORT;
	}

	return OK;
}

int KYTY_SYSV_ABI AudioOutGetPortState(int handle, AudioOutPortState* state) {
	PRINT_NAME();

	int type         = 0;
	int channels_num = 0;

	if (!g_audio->AudioOutGetStatus(Audio::Id(handle), &type, &channels_num)) {
		return AUDIO_OUT_ERROR_INVALID_PORT;
	}

	EXIT_NOT_IMPLEMENTED(state == nullptr);

	state->reroute_counter = 0;
	state->volume          = 127;

	switch (type) {
		case AUDIO_OUT_PORT_TYPE_MAIN:
		case AUDIO_OUT_PORT_TYPE_BGM:
		case AUDIO_OUT_PORT_TYPE_AUDIO3D:
			// The headphones switch (libs/audioHeadphones.h), as in AudioOut2PortGetState.
			state->output          = Libs::Audio::Headphones::Told() ? 0x40 : 1;
			state->reroute_counter = Libs::Audio::Headphones::Changes();
			// The speakers the host really has, so a game on a 5.1/7.1 device mixes for them.
			state->channel = std::min(channels_num, ReportedOutputChannels());
			break;
		case AUDIO_OUT_PORT_TYPE_VOICE:
		case AUDIO_OUT_PORT_TYPE_PERSONAL:
			state->output  = 0x40;
			state->channel = 1;
			break;
		case AUDIO_OUT_PORT_TYPE_PADSPK:
		case AUDIO_OUT_PORT_TYPE_VIBRATION:
			state->output  = 4;
			state->channel = 1;
			break;
		case AUDIO_OUT_PORT_TYPE_AUX:
			state->output  = 0x80;
			state->channel = 0;
			break;
		default: EXIT("unknown port type: %d\n", type);
	}

	// What a title is told about each port type, once (live.log): a title decides from it where its sounds go (a pad
	// speaker port it thinks is not there gets silence, and the sound goes to the TV).
	{
		char key[32], line[128];
		std::snprintf(key, sizeof(key), "portstate:%d", type);
		std::snprintf(line, sizeof(line), "[audio-api] port state of type %d: output 0x%x, channel %u, volume %d", type,
		              static_cast<unsigned>(state->output), static_cast<unsigned>(state->channel), static_cast<int>(state->volume));
		Common::Live::StatOnce(key, line);
	}
	LOGF("\t output  = %" PRIu16 "\n"
	     "\t channel = %" PRIu8 "\n",
	     state->output, state->channel);

	return OK;
}

int KYTY_SYSV_ABI AudioOutGetSystemState(AudioOutSystemState* state) {
	PRINT_NAME();

	if (state == nullptr) {
		return AUDIO_OUT_ERROR_INVALID_POINTER;
	}

	// Loudness is undefined until measurement starts; no measurement is emulated.
	*state = {};

	return OK;
}

int KYTY_SYSV_ABI AudioOutSetVolume(int handle, uint32_t flag, int* vol) {
	PRINT_NAME();

	LOGF("\t handle = %d\n"
	     "\t flag   = %u\n",
	     handle, flag);

	EXIT_IF(g_audio == nullptr);
	EXIT_NOT_IMPLEMENTED(vol == nullptr);

	if (!g_audio->AudioOutSetVolume(Audio::Id(handle), flag, vol)) {
		return AUDIO_OUT_ERROR_INVALID_PORT;
	}

	return OK;
}

int KYTY_SYSV_ABI AudioOutSetMixLevelPadSpk(int handle, int level) {
	PRINT_NAME();

	LOGF("\t handle = %d\n"
	     "\t level  = %d\n",
	     handle, level);

	EXIT_IF(g_audio == nullptr);

	return g_audio->AudioOutSetMixLevelPadSpk(Audio::Id(handle), level);
}

int KYTY_SYSV_ABI AudioOutOutputs(AudioOutOutputParam* param, uint32_t num) {
	PRINT_NAME();

	EXIT_NOT_IMPLEMENTED(param == nullptr);
	if (num == 0 || num > Audio::OUT_PORTS_MAX) {
		return AUDIO_OUT_ERROR_INVALID_SIZE;
	}

	Audio::OutputParam params[Audio::OUT_PORTS_MAX];

	EXIT_IF(g_audio == nullptr);

	for (uint32_t i = 0; i < num; i++) {
		params[i].handle = Audio::Id(param[i].handle);
		params[i].data   = param[i].ptr;

		if (!g_audio->AudioOutValid(params[i].handle)) {
			return AUDIO_OUT_ERROR_INVALID_PORT;
		}
	}

	return static_cast<int>(g_audio->AudioOutOutputs(params, num));
}

int KYTY_SYSV_ABI AudioOutOutput(int handle, const void* ptr) {
	// EXIT_NOT_IMPLEMENTED(ptr == nullptr);

	Audio::OutputParam params[1];

	EXIT_IF(g_audio == nullptr);

	params[0].handle = Audio::Id(handle);
	params[0].data   = ptr;

	if (!g_audio->AudioOutValid(params[0].handle)) {
		return AUDIO_OUT_ERROR_INVALID_PORT;
	}

	return static_cast<int>(g_audio->AudioOutOutputs(params, 1));
}

} // namespace AudioOut

namespace AudioIn {

LIB_NAME("AudioIn", "AudioIn");

static int OpenPort(int user_id, int type, int index, uint32_t len, uint32_t freq,
                    uint32_t param, bool asynchronous) {
	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n"
	     "\t len     = %u\n"
	     "\t freq    = %u\n",
	     user_id, type, index, len, freq);

	if (type != 0 && type != 1) {
		return AUDIO_IN_ERROR_INVALID_TYPE;
	}
	if (index != 0) {
		return AUDIO_IN_ERROR_INVALID_PARAM;
	}
	if (len != 128 && (asynchronous || len != 256)) {
		return AUDIO_IN_ERROR_INVALID_SIZE;
	}
	if (freq != 48000 && (asynchronous || freq != 16000)) {
		return AUDIO_IN_ERROR_INVALID_FREQ;
	}

	Audio::Format format = Audio::Format::Unknown;

	switch (param) {
		case 1: format = Audio::Format::Signed16bitMono; break;
		case 2: format = Audio::Format::Signed16bitStereo; break;
		case 0x10:
		case 0x11: format = Audio::Format::FloatMono; break;
		case 0x12: format = Audio::Format::FloatStereo; break;
		default: return AUDIO_IN_ERROR_INVALID_PARAM;
	}

	LOGF("\t param   = %u (%s)\n", param, magic_enum::enum_name(format));

	EXIT_IF(g_audio == nullptr);

	auto id = g_audio->AudioInOpen(user_id, len, freq, format, asynchronous);

	if (!id.IsValid()) {
		return AUDIO_IN_ERROR_PORT_FULL;
	}

	return id.ToInt();
}

int KYTY_SYSV_ABI AudioInOpen(int user_id, int type, int index, uint32_t len,
                              uint32_t freq, uint32_t param) {
	PRINT_NAME();
	return OpenPort(user_id, type, index, len, freq, param, false);
}

int KYTY_SYSV_ABI AudioInHqOpen(int user_id, int type, int index, uint32_t len,
                                uint32_t freq, uint32_t param) {
	PRINT_NAME();
	return OpenPort(user_id, type, index, len, freq, param, true);
}

int KYTY_SYSV_ABI AudioInClose(int handle) {
	PRINT_NAME();
	EXIT_IF(g_audio == nullptr);
	if (handle <= 0) {
		return AUDIO_IN_ERROR_INVALID_HANDLE;
	}
	return g_audio->AudioInClose(Audio::Id(handle));
}

int KYTY_SYSV_ABI AudioInInput(int handle, void* dest) {
	PRINT_NAME();
	EXIT_IF(g_audio == nullptr);
	if (handle <= 0) {
		return AUDIO_IN_ERROR_INVALID_HANDLE;
	}

	return g_audio->AudioInInput(Audio::Id(handle), dest);
}

int KYTY_SYSV_ABI AudioInGetSilentState(int handle) {
	PRINT_NAME();

	EXIT_IF(g_audio == nullptr);

	if (handle <= 0) {
		return AUDIO_IN_ERROR_INVALID_HANDLE;
	}

	return g_audio->AudioInGetSilentState(Audio::Id(handle));
}

} // namespace AudioIn

namespace VoiceQoS {

LIB_NAME("VoiceQoS", "VoiceQoS");

int KYTY_SYSV_ABI VoiceQoSInit(void* mem_block, uint32_t mem_size, int32_t app_type) {
	PRINT_NAME();

	LOGF("\t mem_block = %016" PRIx64 "\n"
	     "\t mem_size = %" PRIu32 "\n"
	     "\t app_type = %" PRId32 "\n",
	     reinterpret_cast<uint64_t>(mem_block), mem_size, app_type);

	return OK;
}

// The next packet of voice to send to another player. There is no other player and no microphone, so there never is one: size 0, which two
// titles' code takes for "nothing now". Before the call the size holds the buffer's room; left there, it was a packet full of garbage.
int KYTY_SYSV_ABI VoiceQoSReadPacket(int32_t connection, void* data, uint32_t* size) {
	PRINT_NAME();

	LOGF("\t connection = %" PRId32 "\n"
	     "\t data       = %016" PRIx64 "\n",
	     connection, reinterpret_cast<uint64_t>(data));

	if (size != nullptr) {
		*size = 0;
	}

	return OK;
}

} // namespace VoiceQoS

} // namespace Libs::Audio
