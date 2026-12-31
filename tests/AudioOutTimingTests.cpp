// Exercise production output scheduling with a deterministic clock and consuming SDL queues.
#include "common/threads.h"
#include "kernel/titleClock.h"
#include "libs/dualSenseHaptics.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {
void Check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "AudioOutTimingTests: %s\n", message);
		std::abort();
	}
}

struct Stream {
	SDL_AudioSpec spec;
	uint64_t      frames = 0; // Millionths of a frame retain exact simulated consumption.
	uint64_t      updated;
	std::vector<uint8_t> pcm;
	uint64_t             opened = 0;
	double               pulled = 0; // Device frames taken so far, whole periods if it has one.
	double               step   = 1; // Queued frames that go for each of the device's (SDL's ratio, in whole Hz).
	double               part   = 0; // What the last pull left of a millionth.
};

uint64_t                             now           = 1000000;
double                               device_speed  = 1.0; // Its real rate over its nominal one.
uint32_t                             device_period = 0;   // Frames it takes at once (0: smoothly).
double                               title_rate    = 1.0; // What the kernel says of the title's clock.
int                                  ratio_calls   = 0;   // How often a stream's ratio was set.
bool                                 plain_ratio   = false; // The fake takes title_rate itself, whatever it is told.
uint32_t                             oversleep = 0, processing = 0;
std::vector<uint32_t>                sleeps;
std::vector<std::unique_ptr<Stream>> streams;
bool                                 fail_open = false, fail_put = false, stalled = false;
bool                                 pad_connected = false, pad_bluetooth = false;
uint64_t                             pad_queue_us = 0;
const float*                         queued_pad_gains = nullptr;
int                                  clears = 0;
int                                  device_channels = 2; // What the fake device reports.
int                                  held_open = 0, held_channels = 0;

Stream& GetStream(SDL_AudioStream* stream) {
	return *reinterpret_cast<Stream*>(stream);
}

void Drain(Stream& stream) {
	// Device frames since the stream opened.
	const double device =
	    static_cast<double>(now - stream.opened) * stream.spec.freq * device_speed / 1e6;
	const double due =
	    device_period != 0 ? std::floor(device / device_period) * device_period : device;
	if (!stalled && device_speed == 1.0 && device_period == 0 && stream.step == 1) {
		// Exact in millionths of a frame at the nominal rate.
		const auto consumed = (now - stream.updated) * stream.spec.freq;
		stream.frames -= std::min(stream.frames, consumed);
	} else if (!stalled && due > stream.pulled) {
		const double exact    = (due - stream.pulled) * 1e6 * stream.step + stream.part;
		const auto   consumed = static_cast<uint64_t>(exact);
		stream.part           = exact - static_cast<double>(consumed);
		stream.frames -= std::min(stream.frames, consumed);
	}
	stream.pulled  = std::max(stream.pulled, due);
	stream.updated = now;
}
} // namespace

namespace Fake {
bool InitSubSystem(SDL_InitFlags) {
	return true;
}
void QuitSubSystem(SDL_InitFlags) {}
bool ResumeAudioStreamDevice(SDL_AudioStream*) {
	return true;
}

SDL_AudioStream* OpenAudioDeviceStream(SDL_AudioDeviceID, const SDL_AudioSpec* spec,
                                       SDL_AudioStreamCallback, void*) {
	if (fail_open) {
		return nullptr;
	}

	streams.push_back(std::make_unique<Stream>(Stream {*spec, 0, now, {}, now}));
	return reinterpret_cast<SDL_AudioStream*>(streams.back().get());
}

void DestroyAudioStream(SDL_AudioStream* stream) {
	const auto it = std::find_if(streams.begin(), streams.end(), [stream](const auto& value) {
		return value.get() == &GetStream(stream);
	});
	Check(it != streams.end(), "unknown stream destroyed");
	streams.erase(it);
}

int GetAudioStreamQueued(SDL_AudioStream* stream) {
	auto& state = GetStream(stream);
	Drain(state);
	return static_cast<int>(state.frames / 1000000 * SDL_AUDIO_BYTESIZE(state.spec.format) *
	                        state.spec.channels);
}

bool PutAudioStreamData(SDL_AudioStream* stream, const void* data, int bytes) {
	now += processing;
	if (fail_put) {
		return false;
	}
	auto& state = GetStream(stream);
	const auto* pcm = static_cast<const uint8_t*>(data);
	state.pcm.assign(pcm, pcm + bytes);
	Drain(state);
	state.frames += static_cast<uint64_t>(bytes) * 1000000 /
	                (SDL_AUDIO_BYTESIZE(state.spec.format) * state.spec.channels);
	return true;
}

SDL_AudioDeviceID GetAudioStreamDevice(SDL_AudioStream*) {
	return 1;
}

bool GetAudioDeviceFormat(SDL_AudioDeviceID, SDL_AudioSpec* spec, int* sample_frames) {
	*spec          = {SDL_AUDIO_F32, device_channels, 48000};
	*sample_frames = device_period != 0 ? static_cast<int>(device_period) : 1024;
	return true;
}

SDL_AudioDeviceID OpenAudioDevice(SDL_AudioDeviceID, const SDL_AudioSpec* spec) {
	held_open++;
	held_channels = spec->channels;
	return 2;
}

void CloseAudioDevice(SDL_AudioDeviceID) {
	held_open--;
}

// As SDL's GetAudioStreamResampleRate: the ratio counts in whole Hz of the stream's own rate.
bool SetAudioStreamFrequencyRatio(SDL_AudioStream* stream, float ratio) {
	auto& state = GetStream(stream);
	Drain(state);
	ratio_calls++;
	const float set = plain_ratio ? static_cast<float>(title_rate) : ratio;
	state.step      = static_cast<double>(static_cast<int>(static_cast<float>(state.spec.freq) * set)) / state.spec.freq;
	return true;
}

bool ClearAudioStream(SDL_AudioStream* stream) {
	auto& state   = GetStream(stream);
	state.frames  = 0;
	state.updated = now;
	clears++;
	return true;
}
} // namespace Fake

namespace Common::TimingThread {
using namespace Thread;
inline void SleepMicro(uint32_t micros) {
	sleeps.push_back(micros);
	now += micros + oversleep;
}
} // namespace Common::TimingThread

#define Thread                      TimingThread
#define SDL_InitSubSystem           Fake::InitSubSystem
#define SDL_QuitSubSystem           Fake::QuitSubSystem
#define SDL_OpenAudioDeviceStream   Fake::OpenAudioDeviceStream
#define SDL_ResumeAudioStreamDevice Fake::ResumeAudioStreamDevice
#define SDL_DestroyAudioStream      Fake::DestroyAudioStream
#define SDL_GetAudioStreamQueued    Fake::GetAudioStreamQueued
#define SDL_PutAudioStreamData      Fake::PutAudioStreamData
#define SDL_ClearAudioStream        Fake::ClearAudioStream
#define SDL_SetAudioStreamFrequencyRatio Fake::SetAudioStreamFrequencyRatio
#define SDL_GetAudioStreamDevice    Fake::GetAudioStreamDevice
#define SDL_GetAudioDeviceFormat    Fake::GetAudioDeviceFormat
#define SDL_OpenAudioDevice         Fake::OpenAudioDevice
#define SDL_CloseAudioDevice        Fake::CloseAudioDevice
#include "libs/audio.cpp"

// The 12-channel stream of an output with ceiling channels, as the tests see it.
namespace {
bool                 host_heights = false;
int                  heights_open = 0;
std::vector<uint8_t> heights_pcm;
struct FakeHeights final: Libs::Audio::HeightsStream {
	int queued = 0;
	FakeHeights() { heights_open++; }
	~FakeHeights() override { heights_open--; }
	bool Put(const void* data, uint32_t bytes) override {
		const auto* p = static_cast<const uint8_t*>(data);
		heights_pcm.assign(p, p + bytes);
		queued += static_cast<int>(bytes);
		return true;
	}
	int                  Queued() override { return queued; }
	void                 Clear() override { queued = 0; }
	[[nodiscard]] double PeriodSeconds() const override { return 1024.0 / 48000.0; }
};
} // namespace
namespace Libs::Audio {
bool HeightsHost(bool) {
	return host_heights;
}
std::unique_ptr<HeightsStream> OpenHeightsStream(uint32_t) {
	return host_heights ? std::make_unique<FakeHeights>() : nullptr;
}
} // namespace Libs::Audio
#undef Thread
#undef SDL_InitSubSystem
#undef SDL_QuitSubSystem
#undef SDL_OpenAudioDeviceStream
#undef SDL_ResumeAudioStreamDevice
#undef SDL_DestroyAudioStream
#undef SDL_GetAudioStreamQueued
#undef SDL_PutAudioStreamData
#undef SDL_ClearAudioStream
#undef SDL_SetAudioStreamFrequencyRatio
#undef SDL_GetAudioStreamDevice
#undef SDL_GetAudioDeviceFormat
#undef SDL_OpenAudioDevice
#undef SDL_CloseAudioDevice

namespace Libs::Controller {
int GetActiveControllerId() {
	return 0;
}
float GetSettingScale(Setting) {
	return 1.0f;
}
// The per-pad forms audio.cpp asks for a pad port (controller profiles): one pad, full strength.
int GetActiveControllerIdForUser(int) {
	return 0;
}
float GetPadSettingScale(Setting, int) {
	return 1.0f;
}

namespace DualSenseHaptics {
Stream* Open(uint32_t, bool) {
	static int pad_stream;
	return pad_connected ? reinterpret_cast<Stream*>(&pad_stream) : nullptr;
}
void     Close(Stream*) {}
bool HasOwnSender(const Stream* stream) {
	return stream != nullptr && pad_bluetooth;
}
uint64_t Queue(Stream* stream, int, const void*, uint32_t, uint32_t, bool, const int*, float, const float* gains) {
	queued_pad_gains = gains;
	return stream != nullptr ? pad_queue_us : 0;
}
} // namespace DualSenseHaptics
} // namespace Libs::Controller

namespace Libs::LibKernel {
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() {
	return now;
}
double KernelTitleClockRate() {
	return title_rate;
}
} // namespace Libs::LibKernel

namespace Loader::Timer {
double GetTimeMs() {
	return static_cast<double>(now) / 1000;
}
} // namespace Loader::Timer

namespace {
using Audio = Libs::Audio::Audio;

struct Fixture {
	Audio                   audio;
	std::array<float, 2048> pcm {};

	Fixture() {
		Check(streams.empty(), "stream leaked between tests");
		now        = 1000000;
		processing = oversleep = 0;
		clears                 = 0;
		fail_open = fail_put = stalled = false;
		pad_connected = pad_bluetooth = false;
		pad_queue_us = 0;
		queued_pad_gains = nullptr;
		device_speed                         = 1.0;
		device_period                        = 0;
		title_rate                           = 1.0;
		ratio_calls                          = 0;
		plain_ratio                          = false;
		Libs::Audio::g_device_restart_logged = false;
		Libs::Audio::g_clock_restart_logged  = false;
		Libs::Audio::g_clock_off_logged      = false;
		Libs::Audio::Counts::g_clock         = Libs::Audio::Counts::Clock::Unknown;
		sleeps.clear();
	}

	Audio::Id Open(uint32_t frames = 256, int type = 0) {
		const auto id = audio.AudioOutOpen(type, frames, 48000, Audio::Format::FloatStereo);
		Check(id.IsValid(), "port open failed");
		return id;
	}

	void Output(Audio::Id port, bool blocking = true) {
		Audio::OutputParam param {port, pcm.data()};
		audio.AudioOutOutputs(&param, 1, blocking);
	}

	void Prime(Audio::Id port) {
		// The cushion: 40 ms of blocks, or the device's period and two blocks if that is more.
		const auto period = device_period != 0 ? device_period : 1024u;
		const int  blocks = std::max<int>(8, static_cast<int>((period + 255) / 256) + 2);
		const auto start  = now;
		for (int i = 0; i < blocks; i++) {
			Output(port);
		}
		Check(now == start, "priming was paced before the 40 ms cushion filled");
		Output(port);
		Check(now - start >= 5333 && now - start <= 5334,
		      "priming accumulated a multi-block deadline");
		Drain(*streams.front());
		// One block was due by then, or one whole pull of a device that takes them.
		const uint64_t due = device_period != 0 ? device_period : 256;
		Check(streams.front()->frames >= (uint64_t(blocks) * 256 - due) * 1000000,
		      "first paced output consumed the priming cushion");
	}
};

void TestPrimingAndSteadyCadence() {
	Fixture    f;
	const auto port = f.Open();
	f.Prime(port);
	processing = 125;
	oversleep  = 175;
	for (int i = 0; i < 10; i++) {
		f.Output(port);
	}
	const auto start = now;
	for (int i = 0; i < 3000; i++) {
		f.Output(port);
	}
	Check(now - start >= 15999999 && now - start <= 16000001,
	      "processing, sleep overshoot, or fractional periods accumulated timing drift");
}

void TestUnderrunAndStalledQueueRecovery() {
	Fixture    f;
	const auto port = f.Open();
	f.Prime(port);
	now += 1000000;
	f.Prime(port);

	// A stopped device's stale queue is cleared and starts over at its cushion, in silence; the
	// guest keeps its 48 kHz cadence throughout instead of waiting on the queue or priming ahead of
	// it.
	stalled                = true;
	const auto stall_start = now;
	for (int i = 0; i < 60 && clears == 0; i++) {
		f.Output(port);
	}
	Check(clears == 1, "stalled playback queue was not cleared");
	Check(now - stall_start >= 200000 && now - stall_start <= 211000,
	      "stalled device was not cleared after 200 ms, or the guest waited on it");
	const auto start = now;
	for (int i = 0; i < 375; i++) { // 2 s more of the stall, then 2 s of a healthy device
		f.Output(port);
	}
	stalled = false;
	for (int i = 0; i < 375; i++) {
		f.Output(port);
	}
	Check(now - start >= 3999999 && now - start <= 4000001,
	      "a stalled device changed the guest's cadence");
}

// Outputs `blocks` 256-frame blocks after `work` us of the guest's own work each; how long they
// took and the most the queue held.
struct DeviceRun {
	uint64_t elapsed = 0, queued_max = 0;
};
DeviceRun RunDevice(Fixture& f, Audio::Id port, int blocks, uint32_t work = 0) {
	DeviceRun  run;
	const auto start = now;
	for (int i = 0; i < blocks; i++) {
		now += work;
		f.Output(port);
		Drain(*streams.front());
		run.queued_max = std::max(run.queued_max, streams.front()->frames / 1000000);
	}
	run.elapsed = now - start;
	return run;
}

// A device that plays slower or faster than its nominal rate (BC-250 DisplayPort audio ran ~14%
// slow with a wrong audio clock), or takes audio in large pulls, must not set the guest's pace: the
// 48 kHz clock does. A slow one's backlog is dropped and a fast one's dry queue starts over in
// silence; a device at its rate is never restarted.
void TestDriftingDeviceDoesNotPaceGuest() {
	for (const double speed: {0.857, 0.95, 0.999, 1.0, 1.0001, 1.05}) {
		for (const uint32_t period: {0u, 1024u, 4096u}) {
			Fixture f;
			device_speed    = speed;
			device_period   = period;
			const auto port = f.Open();
			f.Prime(port);
			const auto run = RunDevice(f, port, 5625); // 30 s
			if (getenv("AUDIO_TEST_VERBOSE") != nullptr) {
				std::fprintf(stderr,
				             "speed %.4f period %u: 30 s took %llu us, clears %d, queue max %llu\n",
				             speed, period, static_cast<unsigned long long>(run.elapsed), clears,
				             static_cast<unsigned long long>(run.queued_max));
			}
			Check(run.elapsed >= 29999999 && run.elapsed <= 30000001,
			      "a drifting device changed the guest's 48 kHz cadence");
			// The cushion, the backlog margin (two pulls and 30 ms) and a pull in flight.
			const uint64_t pull = std::max(period, 1024u);
			const uint64_t most = std::max<uint64_t>(8 * 256, (pull + 255) / 256 * 256 + 512) +
			                      2 * pull + 1440 + pull + 256;
			Check(run.queued_max <= most, "a drifting device's queue grew past its backlog margin");
			if (std::abs(speed - 1.0) < 0.002) {
				Check(clears == 0, "a device near its rate had its queue restarted");
			} else {
				Check(clears > 0 && Libs::Audio::g_device_restart_logged,
				      "a drifting device's queue was never restarted, or not reported");
			}
		}
	}
}

// A device that skips pulls for 100 ms (an xrun) leaves a backlog: it is dropped once, not kept as
// latency, and the guest's cadence does not change.
void TestDeviceGapIsDropped() {
	Fixture f;
	device_period   = 1024;
	const auto port = f.Open();
	f.Prime(port);
	RunDevice(f, port, 1875);
	stalled = true;
	RunDevice(f, port, 19); // ~100 ms
	stalled        = false;
	const auto run = RunDevice(f, port, 3750);
	Check(run.elapsed >= 19999999 && run.elapsed <= 20000001,
	      "a device gap changed the guest's cadence");
	Check(clears == 1, "a device gap's backlog was not dropped, or more than once");
}

// A guest that produces audio late underruns and primes again, as before: its queue is not
// restarted and the device is not reported. Work within a block's time is not lateness: the clock
// sleeps less.
void TestLateGuestUnderruns() {
	Fixture f;
	device_period   = 1024;
	const auto port = f.Open();
	f.Prime(port);
	const auto run = RunDevice(f, port, 1875, 4000);
	Check(run.elapsed >= 9999999 && run.elapsed <= 10000001,
	      "work within a block's time changed the cadence");
	RunDevice(f, port, 3750, 5600); // longer than the 5333 us block: 95% of real time
	Check(clears == 0 && !Libs::Audio::g_device_restart_logged,
	      "a late guest's underruns were taken for a fast device");
}

void TestFallbackClockAndLongGap() {
	Fixture f;
	fail_open       = true;
	const auto port = f.Open();
	f.Output(port);
	const auto start = now;
	oversleep        = 175;
	for (int i = 0; i < 3000; i++) {
		now += 125;
		f.Output(port);
	}
	Check(now - start >= 16000174 && now - start <= 16000176,
	      "device-free output accumulated timing drift");
	now += 1000000;
	f.Output(port);
	const auto resumed = now;
	f.Output(port);
	Check(now - resumed >= 5333 && now - resumed <= 5509,
	      "long interruption caused a burst of device-free catch-up submissions");
}

void TestAsyncDoesNotAccumulateDeadlines() {
	Fixture    f;
	const auto port  = f.Open();
	const auto start = now;
	for (int i = 0; i < 8; i++) {
		f.Output(port, false);
	}
	Check(now == start, "asynchronous output slept");
	f.Output(port);
	Check(now - start <= 5334, "asynchronous submissions accumulated a blocking deadline");
	for (int i = 0; i < 3; i++) {
		f.Output(port);
	}
	now += 1000000;
	f.Output(port, false);
	const auto resumed = now;
	for (int i = 0; i < 7; i++) {
		f.Output(port);
	}
	Check(now == resumed, "async-to-blocking transition did not reset an emptied queue");
}

void TestSynchronizedBatchAndInactivePorts() {
	Fixture            f;
	const auto         vibration  = f.Open(256, 10);
	const auto         main       = f.Open();
	const auto         background = f.Open();
	Audio::OutputParam batch[] {
	    {vibration, f.pcm.data()}, {main, f.pcm.data()}, {background, f.pcm.data()}};
	const auto start = now;
	for (int i = 0; i < 8; i++) {
		f.audio.AudioOutOutputs(batch, 3);
	}
	Check(now == start, "vibration fallback slowed a device-backed batch's priming");
	for (int i = 0; i < 3; i++) {
		sleeps.clear();
		f.audio.AudioOutOutputs(batch, 3);
		Check(sleeps.size() == 1 && sleeps.front() >= 5333 && sleeps.front() <= 5334,
		      "synchronized streams accumulated separate pacing waits");
	}

	Audio::OutputParam inactive[] {{main, nullptr}, {vibration, f.pcm.data()}};
	now += 1000000;
	f.audio.AudioOutOutputs(inactive, 2);
	const auto resumed = now;
	f.audio.AudioOutOutputs(inactive, 2);
	Check(now - resumed >= 5333 && now - resumed <= 5334,
	      "a device without PCM disabled fallback pacing");
}

void TestFallbackUsesEachPortsPeriod() {
	Fixture f;
	fail_open                     = true;
	const auto         short_port = f.Open(128);
	const auto         long_port  = f.Open(256);
	Audio::OutputParam batch[] {{short_port, f.pcm.data()}, {long_port, f.pcm.data()}};
	f.audio.AudioOutOutputs(batch, 2);
	const auto start = now;
	f.audio.AudioOutOutputs(batch, 2);
	Check(now - start >= 5333 && now - start <= 5334,
	      "fallback batch used the first port's period for every port");
}

void TestFailedQueueUsesFallbackClock() {
	Fixture    f;
	const auto port = f.Open();
	fail_put        = true;
	f.Output(port);
	const auto start = now;
	for (int i = 0; i < 3; i++) {
		f.Output(port);
	}
	Check(now - start == 16000, "repeated queue failures reset fallback pacing");
}

void TestControllerSpeakerPacing() {
	Fixture f;
	fail_open     = true; // No PC audio device paces the pad speaker.
	pad_connected = true;
	pad_queue_us  = 80000;
	const auto speaker = f.Open(256, 4);

	pad_bluetooth = true;
	f.Output(speaker);
	const auto bluetooth_start = now;
	f.Output(speaker);
	Check(now - bluetooth_start >= 5333 && now - bluetooth_start <= 5334,
	      "Bluetooth speaker waited on its HID queue instead of the sample clock");

	pad_bluetooth = false;
	const auto usb_start = now;
	f.Output(speaker);
	Check(now - usb_start >= 5333 && now - usb_start <= 5334,
	      "stalled USB speaker waited longer than one audio block");
}

// sceAudioOutSetMixLevelPadSpk: taken and kept. Without a controller the port's sound stays whole on the main output at every level; with one that plays it, the
// main output gets nothing, as before.
void TestControllerSpeakerMixLevel() {
	const std::array pcm {0.5f, -0.5f};
	const auto       play = [&](Fixture& f, Audio::Id port) {
		Audio::OutputParam output {port, pcm.data()};
		f.audio.AudioOutOutputs(&output, 1, false);
	};
	{
		Fixture    f;
		const auto speaker = f.audio.AudioOutOpen(4, 1, 48000, Audio::Format::FloatStereo);
		const auto tv      = f.audio.AudioOutOpen(0, 1, 48000, Audio::Format::FloatStereo);
		const auto whole   = [&] {
			auto& all = streams[0]->pcm; // (the last block put in)
			all.clear();
			play(f, speaker);
			float       got[2] {};
			Check(all.size() == sizeof(got), "nothing was queued");
			std::memcpy(got, all.data(), sizeof(got));
			Check(got[0] == 0.5f && got[1] == -0.5f, "without a controller the sound is not whole on the main output");
		};
		whole();
		for (const int level: {8192, 0, 32768, -1, 40000}) {
			Check(f.audio.AudioOutSetMixLevelPadSpk(speaker, level) == OK, "a level was refused");
			whole();
		}
		Check(f.audio.AudioOutSetMixLevelPadSpk(tv, 8192) == Libs::Audio::AUDIO_OUT_ERROR_INVALID_PORT_TYPE, "a main port took a level");
		Check(f.audio.AudioOutSetMixLevelPadSpk(Audio::Id(33), 8192) == Libs::Audio::AUDIO_OUT_ERROR_INVALID_PORT, "a port that is none took a level");
	}
	{
		Fixture f;
		pad_connected      = true;
		pad_queue_us       = 1000;
		const auto speaker = f.audio.AudioOutOpen(4, 1, 48000, Audio::Format::FloatStereo);
		for (const int level: {32768, 0}) {
			Check(f.audio.AudioOutSetMixLevelPadSpk(speaker, level) == OK, "a level was refused");
			play(f, speaker);
			for (const auto& stream: streams) Check(stream->pcm.empty(), "the main output got a sound that the controller plays");
		}
	}
}

void TestInvalidBatchSize() {
	Libs::Audio::AudioOut::AudioOutOutputParam param {};
	for (const auto count: {0u, 33u}) {
		Check(Libs::Audio::AudioOut::AudioOutOutputs(&param, count) ==
		          Libs::Audio::AUDIO_OUT_ERROR_INVALID_SIZE,
		      "invalid batch size was not rejected before accessing ports");
	}
}

void TestZeroOutputFrequency() {
	Fixture f;
	Check(Libs::Audio::AudioOut::AudioOutOpen(0, 0, 0, 256, 0, 4) ==
	          Libs::Audio::AUDIO_OUT_ERROR_INVALID_SAMPLE_FREQ,
	      "public output open accepted zero frequency");
	Check(!f.audio.AudioOutOpen(10, 256, 0, Audio::Format::FloatStereo).IsValid(),
	      "internal output open accepted zero frequency");
	Check(f.Open().ToInt() == 1, "rejected output port occupied a handle");
}

template <typename T>
void CheckOutputSamples(std::initializer_list<T> expected, const char* message) {
	const auto& pcm = streams.back()->pcm;
	Check(pcm.size() == expected.size() * sizeof(T) &&
	          std::memcmp(pcm.data(), expected.begin(), pcm.size()) == 0, message);
}

void TestChannelGains() {
	Fixture f;
	const std::array pcm {0.25f, -0.5f, 0.75f, -1.0f};
	const auto stereo = f.audio.AudioOutOpen(0, 2, 48000, Audio::Format::FloatStereo);
	std::array gains {2.0f, 0.5f};
	Audio::OutputParam output {stereo, pcm.data(), gains.data()};
	for (int push = 0; push < 2; push++) {
		f.audio.AudioOutOutputs(&output, 1, false);
		CheckOutputSamples({0.5f, -0.25f, 1.5f, -0.5f}, "float channel gains were not applied independently");
	}
	const int volume[] {16384, 32768};
	f.audio.AudioOutSetVolume(stereo, 3, volume);
	f.audio.AudioOutOutputs(&output, 1, false);
	CheckOutputSamples({0.25f, -0.25f, 0.75f, -0.5f}, "channel gain did not combine with port volume");
	gains = {0.0f, 0.0f};
	f.audio.AudioOutOutputs(&output, 1, false);
	CheckOutputSamples({0.0f, -0.0f, 0.0f, -0.0f}, "zero channel gains did not mute");
	output.gains = nullptr;
	f.audio.AudioOutOutputs(&output, 1, false);
	CheckOutputSamples({0.125f, -0.5f, 0.375f, -1.0f}, "channel scaling changed original float PCM");

	const std::array<int16_t, 2> integer_pcm {20000, -20000};
	const auto integer = f.audio.AudioOutOpen(0, 1, 48000, Audio::Format::Signed16bitStereo);
	output = {integer, integer_pcm.data(), gains.data()};
	for (const auto gain: {2.0f, std::numeric_limits<float>::max()}) {
		gains = {gain, gain};
		f.audio.AudioOutOutputs(&output, 1, false);
		CheckOutputSamples<int16_t>({32767, -32768}, "integer gain overflowed instead of saturating");
	}
	gains = {0.5f, 0.25f};
	f.audio.AudioOutOutputs(&output, 1, false);
	CheckOutputSamples<int16_t>({10000, -5000}, "integer channel gains changed original PCM");

	// A stereo device (the fake one's default): an 8 channel port is folded down here, fronts whole, centre and
	// surrounds 3 dB down, no LFE. The 8 channel layouts are in TestSurroundGainsOnASurroundDevice.
	const std::array<float, 8> fold_pcm {0.1f, 0.2f, 0.3f, 0.9f, 0.05f, 0.06f, 0.07f, 0.08f};
	const auto                 folded = f.audio.AudioOutOpen(0, 1, 48000, Audio::Format::Float8Ch);
	output = {folded, fold_pcm.data(), nullptr};
	f.audio.AudioOutOutputs(&output, 1, false);
	{
		const double k   = 0.70710678118654752;
		const auto&  out = streams.back()->pcm;
		float        got[2] {};
		Check(out.size() == sizeof(got), "8 channel port on a stereo device was not queued as stereo");
		std::memcpy(got, out.data(), sizeof(got));
		const auto near = [](double x, double y) { return x - y < 1e-6 && y - x < 1e-6; };
		Check(near(got[0], 0.1 + k * (0.3 + 0.05 + 0.07)) && near(got[1], 0.2 + k * (0.3 + 0.06 + 0.08)),
		      "stereo fold-down is not fronts whole, centre and surrounds 3 dB down, no LFE");
	}
	pad_connected = true;
	const auto speaker = f.Open(2, 4);
	gains = {0.75f, 0.25f};
	output = {speaker, pcm.data(), gains.data()};
	f.audio.AudioOutOutputs(&output, 1, false);
	Check(queued_pad_gains != nullptr && queued_pad_gains[0] == gains[0] && queued_pad_gains[1] == gains[1],
	      "connected controller did not receive channel gains");
}
void TestSurroundGainsOnASurroundDevice() {
	// A 7.1 device takes the port's 8 channels as they are; a stereo one gets the fold-down (TestChannelGains).
	device_channels = 8;
	Check(Libs::Audio::DetectedOutputChannels(true) == 8, "7.1 device not detected");
	{
		Fixture f;
		const std::array surround_pcm {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f, 11.0f, 12.0f};
		for (const auto format: {Audio::Format::Float8Ch, Audio::Format::Float12Ch}) {
			const auto surround = f.audio.AudioOutOpen(0, 1, 48000, format);
			Audio::OutputParam output {surround, surround_pcm.data(), surround_pcm.data()};
			f.audio.AudioOutOutputs(&output, 1, false);
			if (format == Audio::Format::Float8Ch) {
				CheckOutputSamples({1.0f, 4.0f, 9.0f, 16.0f, 49.0f, 64.0f, 25.0f, 36.0f},
				                   "channel reordering used destination channel gains");
			} else {
				CheckOutputSamples({82.0f, 104.0f, 9.0f, 16.0f, 170.0f, 208.0f, 25.0f, 36.0f},
				                   "height downmix lost per-channel gains");
			}
		}
	}
	device_channels = 2;
	Check(Libs::Audio::DetectedOutputChannels(true) == 2, "stereo device not detected once the ports closed");
}
void TestTwelveChannelsOnAnOutputWithACeiling() {
	device_channels = 12; // SDL plays 8 of them at most.
	host_heights    = true;
	Check(Libs::Audio::DetectedOutputChannels(true) == 8, "an output with 12 channels is not taken as 7.1 by SDL");
	{
		Fixture f;
		const std::array in {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f, 11.0f, 12.0f};
		const auto       got = [] {
			std::array<float, 12> out {};
			Check(heights_pcm.size() == sizeof(out), "a 12-channel port did not queue 12 channels");
			std::memcpy(out.data(), heights_pcm.data(), sizeof(out));
			return out;
		};
		const auto guest = f.audio.AudioOutOpen(0, 1, 48000, Audio::Format::Float12Ch);
		Audio::OutputParam output {guest, in.data(), nullptr};
		f.audio.AudioOutOutputs(&output, 1, false);
		Check(got() == std::array {1.0f, 2.0f, 3.0f, 4.0f, 7.0f, 8.0f, 5.0f, 6.0f, 9.0f, 10.0f, 11.0f, 12.0f},
		      "a title's 12 channels are in the wrong order");
		const auto mix = f.audio.AudioOutOpen(0, 1, 48000, Audio::Format::Float12ChStd);
		output         = {mix, in.data(), nullptr};
		f.audio.AudioOutOutputs(&output, 1, false);
		Check(got() == in, "the 12-channel object mix was reordered");
		Check(f.audio.AudioOutHasDevice(mix), "a 12-channel port has no device");
		const auto seven = f.audio.AudioOutOpen(0, 1, 48000, Audio::Format::Float8ChStd);
		output           = {seven, in.data(), nullptr};
		f.audio.AudioOutOutputs(&output, 1, false);
		Check(streams.back()->spec.channels == 8, "an 8-channel port left SDL");
		Check(heights_open == 2, "wrong number of 12-channel streams");
	}
	Check(heights_open == 0, "a 12-channel stream leaked");
	host_heights    = false;
	device_channels = 2;
	Check(Libs::Audio::DetectedOutputChannels(true) == 2, "stereo device not detected once the ports closed");
}
void TestHostChannelsAreHeldFromBeforeTheFirstStream() {
	device_channels = 6;
	Check(Libs::Audio::DetectedOutputChannels(true) == 6, "5.1 device not detected");
	Check(held_open == 1 && held_channels == 6, "output not held at the host's channels before any stream");
	{
		Fixture f;
		f.Open(256, 0);
		device_channels = 2; // An open stream makes SDL report its own format.
		Check(Libs::Audio::DetectedOutputChannels(true) == 6, "host channels read again from an open stream");
		Check(Libs::Audio::ReportedOutputChannels() == 8, "5.1 device not reported as 8 channels");
	}
	Check(Libs::Audio::DetectedOutputChannels(true) == 2, "stereo device not detected once the ports closed");
	Check(held_open == 0, "output still held at the old host channels");
}

// ---- The title's clock against the host's ----

// The title's clock on a BC-250 with KYTY_TSC_GPU_LOCK: told 3.2 GHz, the TSC makes 3194.03 MHz. A device at its nominal rate by the host's clock then
// takes 48000 / kTitleRate frames in a second of the title.
constexpr double kTitleRate = 3194.03 / 3200.0;

struct Drift {
	uint64_t restarts = 0, underruns = 0;
	int64_t  first = 0, last = 0; // the lowest level of the first and of the last minute, frames
};

uint64_t Restarts() {
	namespace Counts = Libs::Audio::Counts;
	return Counts::g_dry + Counts::g_stalled + Counts::g_backlog;
}

// `minutes` of the title's time in 256 frame blocks.
Drift RunMinutes(Fixture& f, Audio::Id port, int minutes) {
	namespace Counts = Libs::Audio::Counts;
	Drift      drift;
	const auto restarts = Restarts(), underruns = Counts::g_underruns.load();
	for (int minute = 0; minute < minutes; minute++) {
		Counts::NoLevel(0);
		for (int i = 0; i < 11250; i++) {
			f.Output(port);
		}
		drift.last = static_cast<int64_t>(Counts::g_lowest[0].load()) - 1;
		if (minute == 0) {
			drift.first = drift.last;
		}
	}
	drift.restarts  = Restarts() - restarts;
	drift.underruns = Counts::g_underruns - underruns;
	return drift;
}

struct ClockCase {
	double   rate, host_speed; // the title's clock and the device's, both against the host's
	uint32_t period;
	int      minutes;
};
Drift RunClock(const ClockCase& c, bool plain = false) {
	Fixture f;
	title_rate      = c.rate;
	device_speed    = c.host_speed / c.rate;
	device_period   = c.period;
	plain_ratio     = plain;
	const auto port = f.Open();
	for (int i = 0; i < 20; i++) { // (the cushion, and a few blocks at the pace)
		f.Output(port);
	}
	const auto drift = RunMinutes(f, port, c.minutes);
	std::printf("  title %.6f, device %.6f, pulls of %4u, %2d min%s: %llu restarts, %llu underruns, lowest level %lld then %lld, ratio set %d times\n", c.rate, c.host_speed, c.period,
	            c.minutes, plain ? ", plain ratio" : "", static_cast<unsigned long long>(drift.restarts), static_cast<unsigned long long>(drift.underruns),
	            static_cast<long long>(drift.first), static_cast<long long>(drift.last), ratio_calls);
	return drift;
}

// Sets KYTY_AUDIO_CLOCK_RATIO=0 for a while; the caller's own setting comes back after it.
struct RatioOff {
	std::string before;
	bool        had = false;
	RatioOff() {
		if (const char* v = std::getenv("KYTY_AUDIO_CLOCK_RATIO"); v != nullptr) {
			before = v;
			had    = true;
		}
		setenv("KYTY_AUDIO_CLOCK_RATIO", "0", 1);
	}
	~RatioOff() { had ? setenv("KYTY_AUDIO_CLOCK_RATIO", before.c_str(), 1) : unsetenv("KYTY_AUDIO_CLOCK_RATIO"); }
};

void TestSoundFollowsTheTitlesClock() {
	for (const uint32_t period: {0u, 256u, 1024u}) {
		const auto drift = RunClock({kTitleRate, 1.0, period, 60});
		Check(drift.restarts == 0 && drift.underruns == 0, "sound at the title's pace ran the device's queue dry");
		Check(std::abs(drift.last - drift.first) <= 2, "the queue's level moved although the clocks' difference is known");
	}
}

// The other way round: a title's clock ahead of the host's leaves a backlog.
void TestSoundFollowsAFastTitleClock() {
	const auto drift = RunClock({1.0 / kTitleRate, 1.0, 1024, 30});
	Check(drift.restarts == 0 && drift.underruns == 0 && std::abs(drift.last - drift.first) <= 2, "a title's clock ahead of the host's left a backlog");
}

// SDL counts a ratio in whole Hz: the plain ratio still drifts, and this test's fake device shows it.
void TestPlainRatioDrifts() {
	const auto drift = RunClock({kTitleRate, 1.0, 0, 10}, true);
	Check(drift.restarts != 0 || std::abs(drift.last - drift.first) >= 90, "a ratio cut to whole Hz did not drift: the test cannot see a missing alternation");
}

void TestEqualClocksAreLeftAlone() {
	// (the last one: a BC-250 without the GPU's rate that is told 3194.0 MHz)
	for (const double rate: {1.0, 1.0000005, 0.9999995, 1.0000094}) {
		const auto drift = RunClock({rate, 1.0, 1024, 10});
		Check(drift.restarts == 0 && drift.underruns == 0, "equal clocks restarted a queue");
		Check(ratio_calls == 0 && Libs::Audio::Counts::g_clock == Libs::Audio::Counts::Clock::LeftAlone, "equal clocks had their sound converted");
	}
}

// Without the GPU's rate the title is told one rounded to 0.1 MHz, on a BC-250 22 ppm off at worst. Its sound is left as it is, the queue runs dry once in
// half an hour as before, and the log says that this is the clock and not the device.
void TestRoundedRateIsLeftAlone() {
	const auto drift = RunClock({0.999978, 1.0, 1024, 60});
	Check(ratio_calls == 0, "the rounding of the title's rate had its sound converted");
	Check(drift.restarts >= 1 && drift.restarts <= 4, "22 ppm are one restart in half an hour");
	Check(Libs::Audio::g_clock_restart_logged && !Libs::Audio::g_device_restart_logged && !Libs::Audio::g_clock_off_logged, "the device was blamed for the clock");
}

// Just past what counts as equal.
void TestSmallDifferenceOverAnHour() {
	for (const uint32_t period: {0u, 1024u}) {
		const auto drift = RunClock({0.99996, 1.0, period, 60});
		Check(drift.restarts == 0 && drift.underruns == 0, "40 ppm ran the queue dry within an hour");
		// (pulls of 1024 move against the blocks once in minutes here, so a minute's lowest level swings by a block)
		Check(std::abs(drift.last - drift.first) <= (period != 0 ? 258 : 2), "40 ppm moved the queue's level");
	}
}

// What is left is the device's own crystal, 7 ppm here: two hours, and the log names the device.
void TestTheDevicesOwnCrystal() {
	const auto drift = RunClock({kTitleRate, 1.000007, 1024, 120});
	Check(drift.restarts >= 1 && drift.restarts <= 3 && drift.underruns == 0, "7 ppm are one restart in an hour or so");
	Check(Libs::Audio::g_device_restart_logged && !Libs::Audio::g_clock_restart_logged, "the clock was blamed for the device");
}

// A title that does not come evenly, half an hour with small blocks and with large ones.
void TestUnevenBlocks() {
	namespace Counts = Libs::Audio::Counts;
	for (const uint32_t block: {256u, 1024u}) {
		Fixture f;
		title_rate      = kTitleRate;
		device_speed    = 1.0 / kTitleRate;
		device_period   = 1024;
		const auto port = f.Open(block);
		for (int i = 0; i < 20; i++) {
			f.Output(port);
		}
		const auto     restarts = Restarts(), underruns = Counts::g_underruns.load();
		const uint32_t work     = block * 1000000 / 48000 * 3 / 4;
		uint32_t       seed     = 1;
		int64_t        first = 0, last = 0;
		for (int minute = 0; minute < 30; minute++) {
			Counts::NoLevel(0);
			for (uint32_t i = 0; i < 2880000 / block; i++) {
				seed = seed * 1103515245 + 12345;
				now += (seed >> 16) % work; // the title's own work, less than a block
				f.Output(port);
			}
			last = static_cast<int64_t>(Counts::g_lowest[0].load()) - 1;
			if (minute == 0) {
				first = last;
			}
		}
		std::printf("  blocks of %u: lowest level %lld, then %lld\n", block, static_cast<long long>(first), static_cast<long long>(last));
		Check(Restarts() == restarts && Counts::g_underruns == underruns, "uneven blocks ran the queue dry");
		Check(first > 0 && std::abs(last - first) <= 8, "uneven blocks moved the queue's level");
	}
}

// A push that does not wait (AudioOut2) follows the clock as well, and its level is seen.
void TestPushesThatDoNotWait() {
	namespace Counts = Libs::Audio::Counts;
	Fixture f;
	title_rate      = kTitleRate;
	device_speed    = 1.0 / kTitleRate;
	const auto port = f.Open();
	for (int i = 0; i < 6; i++) {
		f.Output(port, false);
	}
	const auto start = now;
	uint32_t   low[2] {};
	for (int minute = 0; minute < 10; minute++) {
		Counts::NoLevel(0);
		for (uint64_t i = 1; i <= 11250; i++) {
			now = start + (uint64_t(minute) * 11250 + i) * 256 * 1000000 / 48000;
			f.Output(port, false);
		}
		low[minute != 0] = Counts::g_lowest[0];
	}
	std::printf("  lowest level %u, then %u\n", low[0] - 1, low[1] - 1);
	Check(low[0] > 1 && std::abs(static_cast<int>(low[0]) - static_cast<int>(low[1])) <= 2, "a push that does not wait lost its level");
}

// The rule for a device that is really off stays, and is not explained by the clock.
void TestBrokenDeviceStillRestarts() {
	for (const double speed: {0.86, 1.05}) {
		const auto drift = RunClock({kTitleRate, speed, 1024, 1});
		Check(drift.restarts > 0 && Libs::Audio::g_device_restart_logged, "a device far off its rate was not restarted");
	}
}

void TestWithoutTheRatio() {
	const RatioOff off;
	const auto     drift = RunClock({kTitleRate, 1.0, 1024, 5});
	Check(drift.restarts + drift.underruns >= 5 && ratio_calls == 0, "KYTY_AUDIO_CLOCK_RATIO=0 is not what Kyty did before");
	Check(Libs::Audio::g_clock_off_logged && Libs::Audio::Counts::g_clock == Libs::Audio::Counts::Clock::SwitchedOff, "a port that opens does not say that its sound will break off");
	Check(Libs::Audio::g_clock_restart_logged && !Libs::Audio::g_device_restart_logged, "the device was blamed for the clock");
	// The clock is named for what it does, the device for the rest.
	title_rate         = kTitleRate;
	const auto  reason = [](bool dry, bool follows, uint64_t lasted_us) {
		return Libs::Audio::RestartReason(Libs::Audio::ClockDidIt(dry, 48000, follows, 512, lasted_us), dry, 48000, 512);
	};
	const auto  clock  = reason(true, false, 6000000);
	Check(clock.find("0.1866 % slower") != std::string::npos && clock.find("KYTY_AUDIO_CLOCK_RATIO=0") != std::string::npos && clock.find("about every 6 s") != std::string::npos,
	      "the log does not name the title's clock");
	Check(reason(true, false, 500000).find("output device ran ahead") != std::string::npos, "a queue that lasted half a second is not the clock's doing");
	Check(reason(false, false, 6000000).find("output device fell behind") != std::string::npos, "a backlog under a slow clock is not the clock's doing");
	Check(reason(true, true, 6000000).find("output device ran ahead") != std::string::npos, "with the clocks' difference taken out what is left is the device");
	title_rate = 1.0 / kTitleRate;
	Check(reason(false, false, 6000000).find("faster than the host's") != std::string::npos, "a fast title's clock is not named");
}

// The same without the ratio: the device takes 0.19 % more than comes, and the gaps are counted. With it there are none, and a pause is none either.
void TestGapsOfPushesThatDoNotWait() {
	namespace Counts = Libs::Audio::Counts;
	const auto gaps = [](double rate) {
		Fixture f;
		title_rate      = rate;
		device_speed    = 1.0 / kTitleRate;
		const auto port = f.Open();
		for (int i = 0; i < 6; i++) {
			f.Output(port, false);
		}
		const auto start = now;
		const auto empty = Counts::g_empty.load();
		for (uint64_t i = 1; i <= 33750; i++) { // three minutes
			now = start + i * 256 * 1000000 / 48000;
			f.Output(port, false);
		}
		const auto counted = Counts::g_empty - empty;
		now += 5000000;
		f.Output(port, false);
		Check(Counts::g_empty - empty == counted, "a pause was counted as a gap");
		return counted;
	};
	const auto without = gaps(1.0), with = gaps(kTitleRate);
	std::printf("  gaps in three minutes: %llu without the ratio, %llu with it\n", static_cast<unsigned long long>(without), static_cast<unsigned long long>(with));
	Check(without > 0 && with == 0, "the gaps of a push that does not wait");
}

void TestTheReportSaysWhy() {
	namespace Counts = Libs::Audio::Counts;
	Counts::NoLevel(3);
	Counts::Level(3, 900);
	Counts::Level(3, 700);
	Counts::Level(3, 800);
	Check(Counts::g_lowest[3] == 701, "not the lowest level");
	Counts::Level(3, 0);
	Check(Counts::g_lowest[3] == 1, "an empty queue is a level too");
	Counts::g_next_report = 1;
	Check(Counts::Report(1) && Counts::g_lowest[3] == 0, "the report did not start the next minute's level");
}

void TestTitleClockRate() {
	using namespace Libs::LibKernel;
	Check(std::fabs(TitleClockRate(3194030000.0, 3200000000ull) - 0.998134375) < 1e-9, "the title clock's rate");
	Check(TitleClockRate(0.0, 3200000000ull) == 1.0 && TitleClockRate(3194030000.0, 0) == 1.0, "no reading: no correction");
	// 200 ms of 3194.03 MHz, each reading 100 ticks long.
	const ClockReading a {1000000, 5000000, 100}, b {1000000 + 638806000, 205000000, 100};
	const auto         measured = MeasureTsc(a, b);
	Check(std::fabs(measured.hz - 3194030000.0) < 1 && measured.error > 1e-7 && measured.error < 2e-7, "the measured rate, or how good it is");
	Check(MeasureTsc(b, a).hz == 0 && MeasureTsc(a, a).hz == 0, "readings that make no sense");
	Check(TitleClockRate(measured, 3200000000ull) < 0.9982, "a clear difference was dropped");
	Check(TitleClockRate(TscRate {3194030000.0, 0.01}, 3200000000ull) == 1.0, "a difference within the error counts as one");
	Check(TitleClockRate(TscRate {3100000000.0, 1e-7}, 3200000000ull) == 1.0 && TitleClockRate(TscRate {0, 0}, 3200000000ull) == 1.0 &&
	          !MakesSense(TscRate {3100000000.0, 1e-7}, 3200000000ull) && MakesSense(TscRate {3168000000.0, 1e-7}, 3200000000ull),
	      "a reading that cannot be was used");
	// A thread that loses its CPU in the middle of a read: that one is not taken.
	uint64_t   tsc = 0, ns = 0;
	int        read = 0;
	const auto reading = ReadClocks([&] { return tsc += 50; }, [&] { tsc += read++ == 3 ? 40 : 30000000; return ++ns; });
	Check(reading.window == 90 && reading.ns == 4, "not the tightest read");
}

void TestAlternation() {
	for (const uint32_t freq: {48000u, 44100u, 96000u}) {
		for (const uint32_t block: {128u, 256u, 1024u, 2048u, 65536u}) {
			for (const double rate: {kTitleRate, 1.0 / kTitleRate, 0.99996, 0.99}) {
				Libs::Audio::ClockRatio ratio(freq, block, rate);
				Check(ratio.On(), "a difference was left alone");
				const uint32_t window = std::max(1u, freq / block);
				double         sum = 0, worst = 0;
				int            changes = 0;
				uint32_t       last    = 0;
				const int      windows = 10000;
				for (uint64_t i = 0; i < uint64_t(windows) * window; i++) {
					const uint32_t hz = ratio.Next();
					sum += hz - freq * rate;
					worst = std::max(worst, std::fabs(sum) * block / freq); // frames the stream is off
					changes += hz != last;
					last = hz;
					// What SDL makes of it (SDL_audiocvt.c, GetAudioStreamResampleRate).
					if (i < 200 && static_cast<uint32_t>(static_cast<int>(static_cast<float>(freq) * Libs::Audio::ClockRatio::ForSdl(hz, freq))) != hz) {
						Check(false, "SDL makes another rate of the ratio");
					}
				}
				Check(std::fabs(sum / windows / window) < 1e-4, "the mean is not the rate asked for");
				Check(worst <= (block > freq ? 2.0 : 1.0), "the stream is more than a frame off");
				Check(changes <= 2 * windows, "more than two changes a second");
			}
		}
	}
	Check(!Libs::Audio::ClockRatio(48000, 256, 1.0).On() && !Libs::Audio::ClockRatio(48000, 256, 1.000029).On() && !Libs::Audio::ClockRatio(48000, 256, 0.0).On() &&
	          !Libs::Audio::ClockRatio(48000, 256, std::numeric_limits<double>::quiet_NaN()).On() && Libs::Audio::ClockRatio(48000, 256, 1.000031).On(),
	      "what counts as equal");
}

// SDL itself, no fake: ten seconds of a sine through a stream at the title's pace, in blocks of 256 and pulls of 1024.
void TestRealStream() {
	const auto play = [](double tone, SDL_AudioFormat format = SDL_AUDIO_F32, int channels = 1, int device_channels = 1) {
		constexpr int           kFrames = 480000;
		const SDL_AudioSpec     spec {format, channels, 48000}, device {SDL_AUDIO_F32, device_channels, 48000};
		SDL_AudioStream*        stream = SDL_CreateAudioStream(&spec, &device);
		Libs::Audio::ClockRatio ratio(48000, 256, kTitleRate);
		std::vector<float>      out;
		std::vector<float>      pull(size_t(1024) * device_channels);
		std::vector<float>      block(size_t(256) * channels);
		std::vector<int16_t>    block16(block.size());
		const int               pull_size = static_cast<int>(pull.size() * sizeof(float)), frame_size = SDL_AUDIO_FRAMESIZE(spec);
		uint32_t                set = 0;
		Check(stream != nullptr, "no SDL stream");
		for (int at = 0; at < kFrames; at += 256) {
			for (int i = 0; i < 256; i++) {
				for (int c = 0; c < channels; c++) {
					block[i * channels + c]   = static_cast<float>(0.5 * std::sin(2 * 3.14159265358979323846 * tone * (at + i) / 48000));
					block16[i * channels + c] = static_cast<int16_t>(std::lrint(block[i * channels + c] * 32767));
				}
			}
			if (const uint32_t hz = ratio.Next(); hz != set) {
				Check(SDL_SetAudioStreamFrequencyRatio(stream, Libs::Audio::ClockRatio::ForSdl(hz, 48000)), "SDL refused the ratio");
				set = hz;
			}
			Check(SDL_PutAudioStreamData(stream, format == SDL_AUDIO_F32 ? static_cast<const void*>(block.data()) : block16.data(), 256 * frame_size), "SDL took no block");
			while (SDL_GetAudioStreamAvailable(stream) >= pull_size) {
				Check(SDL_GetAudioStreamData(stream, pull.data(), pull_size) == pull_size, "SDL gave less than it had");
				for (size_t i = 0; i < pull.size(); i += device_channels) { // (the first channel)
					out.push_back(pull[i]);
				}
			}
		}
		// What went in and is not waiting any more, against what came out.
		const double taken = kFrames - static_cast<double>(SDL_GetAudioStreamQueued(stream)) / frame_size;
		std::printf("  SDL, %5.0f Hz, %d to %d channels%s: %.0f frames in, %zu out, %.2f expected", tone, channels, device_channels, format == SDL_AUDIO_F32 ? "" : ", 16 bit", taken, out.size(), taken / kTitleRate);
		Check(std::fabs(static_cast<double>(out.size()) - taken / kTitleRate) <= 2, "SDL's frames do not follow the title's clock");
		SDL_DestroyAudioStream(stream);
		double power = 0, step = 0;
		for (size_t i = 1000; i < out.size(); i++) {
			power += out[i] * out[i];
			step = std::max(step, std::fabs(static_cast<double>(out[i]) - out[i - 1]));
		}
		const double level = 10 * std::log10(power / static_cast<double>(out.size() - 1000) / 0.125);
		const double top   = std::max(0.5, std::sqrt(2 * power / static_cast<double>(out.size() - 1000))); // (the fold makes it louder)
		const double most  = 2 * top * std::sin(3.14159265358979323846 * tone * kTitleRate / 48000);
		std::printf(", level %+.2f dB, largest step %.4f of %.4f\n", level, step, most);
		Check(step <= most * 1.02, "a hole or a jump in the sound");
		return level;
	};
	Check(std::fabs(play(1000)) < 0.1, "1 kHz changed its level");
	Check(std::fabs(play(16000)) < 1, "16 kHz is more than 1 dB off");
	(void)play(20000); // (for the record)
	Check(std::fabs(play(1000, SDL_AUDIO_S16, 2, 2)) < 0.1, "1 kHz of a 16 bit port changed its level");
	(void)play(1000, SDL_AUDIO_F32, 8, 2); // (the fold has its own level)
}

// The new cases; an argument picks those whose name has it. They print what they measured.
void ClockTests(const char* only) {
	struct {
		const char* name;
		void (*run)();
	} const cases[] {
	    {"title_clock_rate", TestTitleClockRate},
	    {"alternation", TestAlternation},
	    {"real_stream", TestRealStream},
	    {"follows_slow_clock", TestSoundFollowsTheTitlesClock},
	    {"follows_fast_clock", TestSoundFollowsAFastTitleClock},
	    {"plain_ratio_drifts", TestPlainRatioDrifts},
	    {"equal_clocks", TestEqualClocksAreLeftAlone},
	    {"rounded_rate", TestRoundedRateIsLeftAlone},
	    {"small_difference", TestSmallDifferenceOverAnHour},
	    {"devices_crystal", TestTheDevicesOwnCrystal},
	    {"uneven_blocks", TestUnevenBlocks},
	    {"pushes_that_do_not_wait", TestPushesThatDoNotWait},
	    {"gaps_of_pushes_that_do_not_wait", TestGapsOfPushesThatDoNotWait},
	    {"broken_device", TestBrokenDeviceStillRestarts},
	    {"switch_off", TestWithoutTheRatio},
	    {"report", TestTheReportSaysWhy},
	};
	for (const auto& c: cases) {
		if (only == nullptr || std::strstr(c.name, only) != nullptr) {
			std::printf("%s\n", c.name);
			std::fflush(stdout);
			c.run();
		}
	}
}
} // namespace

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IOLBF, 0); // (what a case measured is in the log of one that fails)
	if (argc > 1) {
		ClockTests(argv[1]);
		std::puts("AudioOutTimingTests: the cases asked for passed");
		return 0;
	}
	ClockTests(nullptr);
	TestPrimingAndSteadyCadence();
	TestUnderrunAndStalledQueueRecovery();
	TestDriftingDeviceDoesNotPaceGuest();
	TestDeviceGapIsDropped();
	TestLateGuestUnderruns();
	TestFallbackClockAndLongGap();
	TestAsyncDoesNotAccumulateDeadlines();
	TestSynchronizedBatchAndInactivePorts();
	TestFallbackUsesEachPortsPeriod();
	TestFailedQueueUsesFallbackClock();
	TestControllerSpeakerPacing();
	TestControllerSpeakerMixLevel();
	TestInvalidBatchSize();
	TestZeroOutputFrequency();
	TestChannelGains();
	TestSurroundGainsOnASurroundDevice();
	TestTwelveChannelsOnAnOutputWithACeiling();
	TestHostChannelsAreHeldFromBeforeTheFirstStream();
	Check(streams.empty(), "output stream leaked");
	std::puts("AudioOutTimingTests: all cases passed");
}
