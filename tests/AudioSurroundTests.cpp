// A title's ports in 5.1 and 7.1 on their way to an app of KytyLink (libs/audioSurround.h): audio.cpp as it is, SDL's driver that writes what the TV would get into a file, and what the link hands on.
// Nothing is heard.
#include "graphics/presentation/link/sound.h"
#include "kernel/titleClock.h"
#include "libs/audio.cpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>

namespace Libs::Controller {
int   GetActiveControllerId() { return 0; }
float GetSettingScale(Setting) { return 1.0f; }
int   GetActiveControllerIdForUser(int) { return 0; }
float GetPadSettingScale(Setting, int) { return 1.0f; }
namespace DualSenseHaptics {
Stream*  Open(uint32_t, bool) { return nullptr; }
void     Close(Stream*) {}
bool     HasOwnSender(const Stream*) { return false; }
uint64_t Queue(Stream*, int, const void*, uint32_t, uint32_t, bool, const int*, float, const float*) { return 0; }
} // namespace DualSenseHaptics
} // namespace Libs::Controller

namespace {
double g_title_rate = 1.0;
double g_hurry      = 1.0; // the title's time goes so much faster than the device's, and nobody says so
int    g_failed     = 0;
} // namespace

namespace Libs::LibKernel {
uint64_t KYTY_SYSV_ABI KernelGetProcessTime() { // from the title's thread alone
	static uint64_t last = SDL_GetTicksNS();
	static double   at   = static_cast<double>(last);
	const uint64_t  now  = SDL_GetTicksNS();
	at += static_cast<double>(now - last) * g_hurry;
	last = now;
	return static_cast<uint64_t>(at / 1000);
}
double                 KernelTitleClockRate() { return g_title_rate; }
} // namespace Libs::LibKernel
namespace Loader::Timer {
double GetTimeMs() { return static_cast<double>(SDL_GetTicksNS()) / 1e6; }
} // namespace Loader::Timer

namespace {

namespace Surround = Libs::Audio::Surround;
using Audio        = Libs::Audio::Audio;
using Format       = Audio::Format;

void Check(bool is, const char* what, int line) {
	if (!is) {
		std::printf("FAILED line %d: %s\n", line, what);
		g_failed++;
	}
}
#define CHECK(x) Check((x), #x, __LINE__)

constexpr double   PI     = 3.14159265358979;
constexpr double   LOUD   = 0.1;
constexpr uint32_t FRAMES = 256;
// A tone for each of a port's channels: left, right, centre, LFE, sides, backs, and the four above.
constexpr std::array<double, 12> TONES = {500, 700, 1100, 100, 1300, 1700, 1900, 2300, 2700, 2900, 3100, 3500};

const std::string& File() {
	static const std::string file = (std::filesystem::temp_directory_path() / ("kyty-surround-" + std::to_string(SDL_GetTicksNS()) + ".raw")).string();
	return file;
}

struct App { // what the link would send, with the number of channels that it had
	std::mutex           mutex;
	int                  channels = 0;
	std::vector<int16_t> samples; // since the number changed last
	std::atomic<int>     takes {2};
	int                  changes = 0;
	size_t               whole_from = 0;   // in `samples`: since then the device has not stood still
	uint64_t             came_at    = 0;   // (ns)
	std::atomic<int>     stands_still {0}; // ms, once: this is called on the device's thread

	Libs::Link::Sound sound {[] { return true; }, [] { return true; }, // (the TV goes on, so that the file has it)
	                         [this](std::span<const uint8_t> bytes, int with) {
		                         SDL_Delay(static_cast<uint32_t>(stands_still.exchange(0)));
		                         std::lock_guard lock(mutex);
		                         if (with != channels) {
			                         samples.clear();
			                         whole_from = 0;
			                         changes += channels != 0 ? 1 : 0;
			                         channels = with;
		                         }
		                         if (const uint64_t now = SDL_GetTicksNS(); now > std::exchange(came_at, now) + 250000000) { // (the mix begins anew then, and has let go of a period: StreamMixer::Add)
			                         whole_from = samples.size();
		                         }
		                         const auto* first = reinterpret_cast<const int16_t*>(bytes.data());
		                         samples.insert(samples.end(), first, first + bytes.size() / 2);
	                         },
	                         [this] { return takes.load(); }};

	~App() { Surround::Set(0, 0); }
	void Has(int loudspeakers) { // as Host::Serve does it
		takes = loudspeakers;
		Surround::Set(loudspeakers > 2 ? loudspeakers : 0, loudspeakers > 2 ? loudspeakers : 0);
	}
	// How many frames there are since the loudspeakers changed or the device stood still.
	size_t Whole(int with) {
		std::lock_guard lock(mutex);
		return channels == with ? (samples.size() - whole_from) / static_cast<size_t>(with) : 0;
	}
	// The last so many frames.
	std::vector<float> Last(int with, size_t frames) {
		std::lock_guard    lock(mutex);
		std::vector<float> out;
		const size_t       count = frames * static_cast<size_t>(with);
		if (channels == with && samples.size() >= count) {
			std::transform(samples.end() - static_cast<ptrdiff_t>(count), samples.end(), std::back_inserter(out), [](int16_t v) { return static_cast<float>(v) / 32767.0f; });
		}
		return out;
	}
};

struct Port {
	Audio::Id id;
	Format    format;
	int       channels;
};

// A title's sound thread with one port or several.
struct Title {
	Audio             audio;
	std::vector<Port> ports;
	uint64_t          at = 0;

	void Open(Format format, int channels) { ports.push_back({audio.AudioOutOpen(0, FRAMES, 48000, format), format, channels}); }
	// `value(port, channel, frame)`: between -1 and 1.
	template <typename Value>
	void Play(double seconds, Value value) {
		std::vector<std::vector<float>>   floats(ports.size());
		std::vector<std::vector<int16_t>> shorts(ports.size());
		for (const uint64_t until = at + static_cast<uint64_t>(seconds * 48000); at < until; at += FRAMES) {
			std::vector<Audio::OutputParam> params;
			for (size_t p = 0; p < ports.size(); p++) {
				floats[p].clear();
				for (uint32_t i = 0; i < FRAMES; i++) {
					for (int c = 0; c < ports[p].channels; c++) {
						floats[p].push_back(static_cast<float>(value(p, c, at + i)));
					}
				}
				const void* data = floats[p].data();
				if (ports[p].format == Format::Signed16bit8Ch) {
					shorts[p].resize(floats[p].size());
					std::transform(floats[p].begin(), floats[p].end(), shorts[p].begin(), [](float v) { return static_cast<int16_t>(std::lround(v * 32767)); });
					data = shorts[p].data();
				}
				params.push_back({ports[p].id, data});
			}
			(void)audio.AudioOutOutputs(params.data(), static_cast<uint32_t>(params.size()));
		}
	}
	void Tones(double seconds) {
		Play(seconds, [](size_t, int c, uint64_t i) { return LOUD * std::sin(2 * PI * TONES[static_cast<size_t>(c)] * static_cast<double>(i) / 48000); });
	}
};

// How often a queue has started over or run dry.
uint64_t Broken() {
	using namespace Libs::Audio::Counts;
	return g_underruns.load() + g_dry.load() + g_stalled.load() + g_backlog.load();
}

// Plays on until the app has so many frames in a row in which no queue started over or ran dry and the device did not stand still: a machine that is busy with other things brings that about, and it is not
// what is measured here. (0.2 s more: what is put in now is heard so much later at most, and the second stream of a port begins with silence.)
bool PlayWhole(App& app, int with, size_t frames, const std::function<void(double)>& play) {
	size_t from = app.Whole(with); // (what came before this does not count)
	for (int i = 0; i < 100; i++) {
		const auto before = Broken();
		play(0.1);
		const size_t whole = app.Whole(with);
		if (Broken() != before || whole < from) {
			from = whole;
		} else if (whole >= from + frames + 9600) {
			return true;
		}
	}
	std::printf("in 10 s there were no %zu frames in a row in which the machine kept up\n", frames);
	return false;
}

double Loud(const std::vector<float>& said, int channels, int channel, double hz) {
	const size_t frames = said.size() / static_cast<size_t>(channels);
	double       s = 0, c = 0;
	for (size_t i = 0; i < frames; i++) {
		const double v = static_cast<double>(said[i * static_cast<size_t>(channels) + static_cast<size_t>(channel)]) * (1 - std::cos(2 * PI * static_cast<double>(i) / static_cast<double>(frames)));
		s += v * std::sin(2 * PI * hz * static_cast<double>(i) / 48000);
		c += v * std::cos(2 * PI * hz * static_cast<double>(i) / 48000);
	}
	return 2 * std::sqrt(s * s + c * c) / static_cast<double>(std::max<size_t>(frames, 1));
}

// `where`: for each of the title's channels those of the app's that say it, whole; all others are silent of it.
bool Arrives(App& app, Title& title, int channels, const std::vector<std::vector<int>>& where, const char* what) {
	const bool whole = PlayWhole(app, channels, 12000, [&title](double seconds) { title.Tones(seconds); });
	const auto said  = whole ? app.Last(channels, 12000) : std::vector<float> {};
	if (said.empty()) {
		std::printf("%s: nothing came in %d channels\n", what, channels);
		return false;
	}
	double least = 1e9, most = 0, other = 0;
	for (size_t t = 0; t < TONES.size(); t++) {
		for (int c = 0; c < channels; c++) {
			const double loud = Loud(said, channels, c, TONES[t]) * (channels == 6 && c >= 4 ? std::sqrt(2.0) : 1.0); // (the pair behind has two pairs in it, each 3 dB quieter)
			if (t < where.size() && std::find(where[t].begin(), where[t].end(), c) != where[t].end()) {
				least = std::min(least, loud);
				most  = std::max(most, loud);
			} else {
				other = std::max(other, loud);
			}
		}
	}
	std::printf("%s: a tone at its loudspeaker from %.2f to %.2f dB, at any other %.0f dB\n", what, 20 * std::log10(least / LOUD), 20 * std::log10(most / LOUD), 20 * std::log10(std::max(other, 1e-9) / LOUD));
	return least > LOUD * 0.97 && most < LOUD * 1.03 && other < LOUD * 0.01;
}

// SDL's order in 7.1: left, right, centre, LFE, backs, sides. A title's: left, right, centre, LFE, sides, backs.
const std::vector<std::vector<int>> EIGHT = {{0}, {1}, {2}, {3}, {6}, {7}, {4}, {5}};
const std::vector<std::vector<int>> STD   = {{0}, {1}, {2}, {3}, {4}, {5}, {6}, {7}};
const std::vector<std::vector<int>> SIX   = {{0}, {1}, {2}, {3}, {4}, {5}, {4}, {5}};
const std::vector<std::vector<int>> ABOVE = {{0}, {1}, {2}, {3}, {6}, {7}, {4}, {5}, {0}, {1}, {4}, {5}};
const std::vector<std::vector<int>> PLAIN = {{0}, {1}};

void EachItsOwn() {
	struct Case {
		Format                               format;
		int                                  channels;
		const std::vector<std::vector<int>>* in_eight;
		const char*                          name;
	};
	for (const auto& one: {Case {Format::Float8Ch, 8, &EIGHT, "8 channels"}, Case {Format::Signed16bit8Ch, 8, &EIGHT, "8 channels of 16 bits"}, Case {Format::Float8ChStd, 8, &STD, "8 channels, standard order"},
	                       Case {Format::Float12Ch, 12, &ABOVE, "12 channels"}, Case {Format::FloatStereo, 2, &PLAIN, "stereo"}}) {
		App   app;
		Title title;
		app.Has(8);
		title.Open(one.format, one.channels);
		CHECK(Arrives(app, title, 8, *one.in_eight, one.name));
		if (one.format == Format::Float8Ch) {
			app.Has(6);
			CHECK(Arrives(app, title, 6, SIX, "the same for 5.1"));
		}
	}
}

// What the TV has got until now, as SDL wrote it.
std::vector<float> OnTv() {
	std::ifstream      in(File(), std::ios::binary);
	std::vector<char>  bytes((std::istreambuf_iterator<char>(in)), {});
	std::vector<float> all(bytes.size() / sizeof(float) / 2 * 2);
	std::memcpy(all.data(), bytes.data(), all.size() * sizeof(float));
	return all;
}

// What the TV gets is what it got without the app, and the app with two channels gets that too.
void StereoStays() {
	std::array<std::vector<float>, 3> tv, there;
	const std::array<int, 3>          apps = {2, 8, 6};
	for (size_t n = 0; n < apps.size(); n++) {
		App app;
		{
			Title title;
			app.Has(apps[n]);
			title.Open(Format::Float8Ch, 8);
			CHECK(PlayWhole(app, apps[n], 36000, [&title](double seconds) { title.Tones(seconds); }));
			CHECK(Libs::Audio::DetectedOutputChannels() == 2 && Libs::Audio::TitleOutputChannels() == apps[n] && Libs::Audio::ReportedOutputChannels() == (apps[n] == 2 ? 2 : 8));
			there[n] = app.Last(apps[n], 12000);
		}
		const auto all = OnTv();
		if (all.size() >= 24000 * 2) { // (at the end is what the port held when it closed, or silence)
			tv[n].assign(all.end() - 2 * 24000, all.end() - 2 * 12000);
		}
		CHECK(!tv[n].empty() && !there[n].empty());
	}
	double worst = 0;
	for (size_t t = 0; t < 8; t++) {
		for (int side = 0; side < 2; side++) {
			const double alone = Loud(tv[0], 2, side, TONES[t]);
			worst              = std::max({worst, std::abs(alone - Loud(there[0], 2, side, TONES[t])), std::abs(alone - Loud(tv[1], 2, side, TONES[t])), std::abs(alone - Loud(tv[2], 2, side, TONES[t]))});
		}
	}
	std::printf("the TV's sound with an app in 7.1 or 5.1, and a stereo app's, differ from the TV's alone by %.5f of a tone's %.2f\n", worst, LOUD);
	CHECK(worst < LOUD * 0.01 && Loud(tv[0], 2, 0, TONES[0]) > LOUD * 0.98 && Loud(tv[0], 2, 0, TONES[2]) > LOUD * 0.68 && Loud(tv[0], 2, 0, TONES[3]) < LOUD * 0.01);
}

// The clicks of one side, each with its number, by which the same one is found at the app and on the TV. -1: one that is not whole, for a queue started over in it.
constexpr int CLICKS = 12, CLICK_FRAMES = 48;
double        Click(uint64_t frame) { return frame % 4800 < CLICK_FRAMES ? 0.3 + 0.05 * static_cast<double>(frame / 4800 % CLICKS) : 0.0; }
struct Heard {
	int at, number;
};
std::vector<Heard> Clicks(const std::vector<float>& said, size_t channels, size_t side) {
	std::vector<Heard> clicks;
	const size_t       frames = said.size() / channels;
	for (size_t i = 1; i + CLICK_FRAMES / 2 < frames; i++) {
		if (said[i * channels + side] > 0.15f && said[(i - 1) * channels + side] <= 0.15f) {
			const double high   = (static_cast<double>(said[(i + CLICK_FRAMES / 2) * channels + side]) - 0.3) / 0.05;
			const int    number = static_cast<int>(std::lround(high));
			clicks.push_back({static_cast<int>(i), number >= 0 && number < CLICKS && std::abs(high - number) < 0.4 ? number : -1});
		}
	}
	return clicks;
}

// The app has heard the same clicks as the TV, none more and none less, and the right ones as far from the left ones.
bool SameClicks(const std::vector<float>& app, const std::vector<float>& tv) {
	std::array<std::vector<Heard>, 2> there, here; // `here`: those of the TV's that are the same as `there`
	bool                              same = true;
	for (const size_t side: {0, 1}) {
		there[side]     = Clicks(app, 8, side);
		const auto all  = Clicks(tv, 2, side);
		const auto last = std::find_end(all.begin(), all.end(), there[side].begin(), there[side].end(), [](const Heard& x, const Heard& y) { return x.number == y.number; });
		if (there[side].size() < 3 || last == all.end()) {
			same = false;
		} else {
			here[side].assign(last, last + static_cast<ptrdiff_t>(there[side].size()));
		}
	}
	int pairs = 0, apart = 0, differ = 0;
	for (size_t l = 0; same && l < there[0].size(); l++) {
		for (size_t r = 0; r < there[1].size(); r++) {
			if (there[0][l].number >= 0 && there[0][l].number == there[1][r].number) {
				const int d = there[1][r].at - there[0][l].at;
				pairs++;
				apart  = std::abs(d) > std::abs(apart) ? d : apart;
				differ = std::max(differ, std::abs(d - (here[1][r].at - here[0][l].at)));
			}
		}
	}
	std::printf("%zu frames at the app, clicks left %zu and right %zu, %d of them the same; at most %d frames apart, and %d otherwise than on the TV\n", app.size() / 8, there[0].size(), there[1].size(), pairs, apart, differ);
	same = same && pairs >= 3 && std::abs(apart) < 4800 && differ <= 1;
	if (!same) {
		const std::vector<float> end(tv.end() - static_cast<ptrdiff_t>(std::min<size_t>(tv.size(), 2 * 48000)), tv.end());
		for (const size_t side: {0, 1}) {
			for (const auto& [who, clicks]: {std::pair {"app", there[side]}, {"TV's last second", Clicks(end, 2, side)}}) {
				std::printf("  %s, %s:", side == 0 ? "left" : "right", who);
				for (const auto& c: clicks) {
					std::printf(" %d at %d", c.number, c.at);
				}
				std::printf("\n");
			}
		}
	}
	return same;
}

// Two ports with the same clicks, one in 7.1 and one in stereo: the one has a second stream and the other has none. The app hears them as far apart as the TV does, whatever has happened to the queues.
void InStep() {
	const auto clicks = [](size_t port, int c, uint64_t i) { return c == static_cast<int>(port) ? Click(i) : 0.0; }; // left from the first, right from the second
	for (const auto [rate, app_first]: {std::pair {1.0, false}, {0.9995, false}, {0.9995, true}}) {
		g_title_rate = rate;
		App   app;
		Title title;
		if (app_first) {
			app.Has(8);
		}
		title.Open(Format::Float8Ch, 8);
		title.Open(Format::FloatStereo, 2);
		const auto put_right = [] {
			std::lock_guard lock(Libs::Audio::Tap::g_state.mix);
			return Libs::Audio::Tap::g_state.beside.size() == 1 ? Libs::Audio::Tap::g_state.beside[0].second->PutRight() : 99999;
		};
		const auto same = [&](const char* when) {
			const bool whole = PlayWhole(app, 8, 24000, [&](double seconds) { title.Play(seconds, clicks); });
			const auto there = app.Last(8, 24000); // first: what the app has heard is on the TV by now
			std::printf("the title's clock at %.4f of ours, %s: put right %u times, ", rate, when, put_right());
			return whole && SameClicks(there, OnTv()) && put_right() <= 2;
		};
		title.Play(0.5, clicks); // the app comes while they play
		app.Has(8);
		CHECK(same("the app has come"));
		for (int i = 0; i < 6; i++) { // the title stops for a moment, and both queues run dry
			std::this_thread::sleep_for(std::chrono::milliseconds(120 + 7 * i));
			title.Play(0.2, clicks);
		}
		CHECK(same("after gaps"));
		app.Has(6);
		title.Play(0.3, clicks);
		app.Has(2);
		title.Play(0.3, clicks);
		app.Has(8);
		CHECK(same("after other loudspeakers"));
		const auto backlogs = Libs::Audio::Counts::g_backlog.load();
		g_hurry = 1.5; // the queue becomes too long, and starts over several times
		title.Play(1.5, clicks);
		g_hurry = 1.0;
		CHECK(Libs::Audio::Counts::g_backlog.load() > backlogs + 2 && same("after queues that were too long"));
		if (app_first) {
			app.stands_still = 550;
			title.Play(0.7, clicks);
			CHECK(same("after a device that stood still"));
		}
	}
	g_title_rate = 1.0;
}

// What rarely happens between two threads, one after the other: the two streams of a port are a period apart, and with the next one in step again.
void OutOfStep() {
	constexpr size_t PERIOD = 100;
	const SDL_AudioSpec stereo {SDL_AUDIO_F32, 2, 48000};
	for (const bool too_much: {false, true}) {
		auto* const first  = SDL_CreateAudioStream(&stereo, &stereo);
		const auto  beside = Surround::Beside::Open(SDL_AUDIO_F32, 48000, sizeof(float) * 2);
		CHECK(first != nullptr && beside != nullptr);
		int        n   = 0; // each frame has its number, from 1
		const auto put = [&](uint32_t frames) {
			std::vector<float> two, eight;
			for (uint32_t i = 0; i < frames; i++) {
				n++;
				two.insert(two.end(), 2, static_cast<float>(n));
				eight.insert(eight.end(), 8, static_cast<float>(n));
			}
			(void)SDL_PutAudioStreamData(first, two.data(), static_cast<int>(two.size() * sizeof(float)));
			beside->Put(eight.data(), frames);
		};
		const auto from_first = [&] {
			std::array<float, PERIOD * 2> out {};
			(void)SDL_GetAudioStreamData(first, out.data(), sizeof(out));
			return out[0];
		};
		if (too_much) { // the first one was asked before the device knew of the other
			put(5 * PERIOD);
			CHECK(from_first() == 1.0f && from_first() == PERIOD + 1.0f);
			(void)beside->Take(first, PERIOD, 48000);
		} else { // the first one had run dry, and then something came
			CHECK(from_first() == 0.0f);
			put(5 * PERIOD);
			(void)beside->Take(first, PERIOD, 48000);
			CHECK(from_first() == 1.0f && beside->Take(first, PERIOD, 48000)[0] == 0.0f); // (it has said that)
		}
		for (int i = 0; i < 2; i++) {
			const float there = from_first(), here = beside->Take(first, PERIOD, 48000)[0];
			std::printf("%s: %.0f and %.0f\n", too_much ? "too much" : "ran dry", static_cast<double>(there), static_cast<double>(here));
			CHECK(there > 1.0f && there == here);
		}
		SDL_DestroyAudioStream(first);
	}
}

// Noise in whole steps of 16 bits: each place in it is like no other, and nothing on the way rounds it.
float Noise(size_t port, uint64_t frame) {
	uint64_t v = (frame * 2 + port + 1) * 0x9e3779b97f4a7c15u;
	v          = (v ^ (v >> 29)) * 0xbf58476d1ce4e5b9u;
	return static_cast<float>(static_cast<int>((v ^ (v >> 32)) % 8001) - 4000) / 32768.0f;
}
// Where in the port's noise `said` begins on that side, and how many frames from there on are the noise without a break.
std::pair<uint64_t, size_t> InNoise(const std::vector<float>& said, int channels, size_t side, uint64_t until) {
	const size_t frames = said.size() / static_cast<size_t>(channels);
	const auto   run    = [&](uint64_t from, size_t most) {
		size_t n = 0;
		while (n < most && std::abs(said[n * static_cast<size_t>(channels) + side] - Noise(side, from + n)) == 0.0f) {
			n++;
		}
		return n;
	};
	for (uint64_t from = until > 480000 ? until - 480000 : 0; frames >= 64 && from < until; from++) {
		if (run(from, 64) == 64) {
			return {from, run(from, frames)};
		}
	}
	return {0, 0};
}

// How many frames of the app's from its first one on are the TV's front left and right, one after the other, wherever that begins in `tv`. (The app has them in 16 bits.)
size_t AsOnTv(const std::vector<float>& app, int channels, const std::vector<float>& tv) {
	const size_t frames = app.size() / static_cast<size_t>(channels), there = tv.size() / 2;
	const auto   same   = [&](size_t n, size_t at) {
		const float* const a = &app[n * static_cast<size_t>(channels)];
		return std::abs(a[0] - tv[at * 2]) <= 1.5f / 32768 && std::abs(a[1] - tv[at * 2 + 1]) <= 1.5f / 32768;
	};
	size_t sound = 0; // (the first one that is not silent, for silence is like any other)
	while (sound < frames && app[sound * static_cast<size_t>(channels)] == 0.0f) {
		sound++;
	}
	size_t most = 0;
	for (size_t from = 0; from + sound + 64 < there && sound + 64 < frames; from++) {
		size_t n = sound;
		while (n < sound + 64 && same(n, from + n)) {
			n++;
		}
		if (n == sound + 64) {
			for (n = 0; n < frames && from + n < there && same(n, from + n);) {
				n++;
			}
			most = std::max(most, n);
		}
	}
	return most;
}

// The device's thread is held up between two ports for more than half a period, twice. The app has what the TV has, frame by frame, and the TV has the title's samples to the bit.
void HeldUp() {
	const auto noise = [](size_t port, int c, uint64_t i) { return c == static_cast<int>(port) ? Noise(port, i) : 0.0f; }; // left from the first, right from the second
	for (const int with: {2, 6, 8}) {
		App   app;
		Title title;
		app.Has(with);
		title.Open(Format::Float8Ch, 8);
		title.Open(Format::FloatStereo, 2);
		bool again = true;
		for (int i = 0; i < 20 && again; i++) {
			title.Play(0.3, noise); // (what was put in before is through)
			const auto   before = Broken();
			const size_t on_tv  = OnTv().size() / 2;
			const size_t from   = app.Whole(with);
			for (int n = 0; n < 2; n++) {
				app.stands_still = 14; // ms. (A period is 21.3. The mix is handed on in the first port's turn, so this is before the second one's)
				title.Play(0.1, noise);
			}
			title.Play(0.1, noise);
			const size_t now    = app.Whole(with);
			const size_t frames = now > from ? now - from : 0; // (0: it stood still for so long that the mix has let go of a period)
			const bool   whole  = frames != 0 && Broken() == before;
			const auto   there  = app.Last(with, frames);
			auto         tv     = OnTv();
			tv.erase(tv.begin(), tv.begin() + static_cast<ptrdiff_t>(std::min((on_tv > 9600 ? on_tv - 9600 : 0) * 2, tv.size()))); // (the app gets a period after the TV)
			const size_t same = AsOnTv(there, with, tv);
			const bool   good = same >= 9600 && same + 1024 >= frames; // (the file's last ones may not be written yet)
			// Where a queue starts over or runs dry, a second stream may be a moment behind its first one (Beside::Take). In stereo there is none.
			again = !good && (frames == 0 || (with != 2 && !whole));
			std::printf("held up twice for 14 ms, an app with %d channels: %zu frames, of which %zu as on the TV one after the other%s\n", with, frames, same, again ? "; once more, for the machine did not keep up" : "");
			if (whole) {
				tv.erase(tv.begin(), tv.begin() + static_cast<ptrdiff_t>(std::min<size_t>(9600 * 2, tv.size())));
				const auto [left, left_whole]   = InNoise(tv, 2, 0, title.at);
				const auto [right, right_whole] = InNoise(tv, 2, 1, title.at);
				std::printf("the TV: %zu frames, %zu left and %zu right to the bit as the title said them\n", tv.size() / 2, left_whole, right_whole);
				CHECK(left_whole >= 9600 && left_whole == tv.size() / 2 && right_whole == left_whole);
			}
			CHECK(good || again);
		}
		CHECK(!again);
	}
}

// The app's loudspeakers change while a title plays, and back; then the app goes.
void Changes() {
	Title title;
	title.Open(Format::Float8Ch, 8);
	const auto before = Surround::Changes();
	{
		App app;
		title.Tones(0.5);
		CHECK(app.Last(2, 4800).size() == 9600 && Surround::Changes() == before);
		app.Has(8);
		CHECK(Arrives(app, title, 8, EIGHT, "7.1 after stereo"));
		app.Has(2);
		title.Tones(0.5);
		CHECK(app.Last(2, 4800).size() == 9600);
		app.Has(6);
		CHECK(Arrives(app, title, 6, SIX, "5.1 after stereo"));
		CHECK(app.changes == 3 && Surround::Changes() == before + 3 && Libs::Audio::Tap::g_state.beside.size() == 1);
	}
	title.Tones(0.1);
	CHECK(Libs::Audio::Tap::g_state.beside.empty()); // nothing is left that costs anything
}

} // namespace

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IOLBF, 0);
	SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "disk");
	SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, File().c_str());
	SDL_SetLogPriorities(SDL_LOG_PRIORITY_INVALID);
	SDL_SetHint(SDL_HINT_AUDIO_CHANNELS, "2");
	const std::string only = argc > 1 ? argv[1] : "";
	if (only.empty() || only == "own") EachItsOwn();
	if (only.empty() || only == "stereo") StereoStays();
	if (only.empty() || only == "step") InStep();
	if (only.empty() || only == "race") OutOfStep();
	if (only.empty() || only == "held") HeldUp();
	if (only.empty() || only == "changes") Changes();
	std::error_code ignored;
	std::filesystem::remove(File(), ignored);
	std::puts(g_failed == 0 ? "AudioSurroundTests: all cases passed" : "AudioSurroundTests: FAILED");
	return g_failed == 0 ? 0 : 1;
}
