// What the tests of link_steam have around them: a made-up gamescope, a PipeWire of their own, and other programs. For one source file each.
#ifndef EMULATOR_TESTS_LINKSTEAMWORLD_H_
#define EMULATOR_TESTS_LINKSTEAMWORLD_H_

#include "link_steam/capture.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <utility>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("%s:%d: failed: %s\n", std::strrchr(__FILE__, '/') != nullptr ? std::strrchr(__FILE__, '/') + 1 : __FILE__, __LINE__, #x);                                          \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

uint64_t NowUs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool Within(int ms, const std::function<bool()>& is) {
	for (const auto end = NowUs() + static_cast<uint64_t>(ms) * 1000; NowUs() < end;) {
		if (is()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return is();
}

// ---- The made-up gamescope: `gamescope LOG [hdr] [one] [still] [slow]`. SIGUSR1: HDR is switched. Each picture has its number in its first four bytes.
// one: only the pictures of now, HDR or SDR, so that each switch makes those that were agreed on impossible.
// slow: its thread that draws is at the last picture for up to 4 s after it was told to rest.
// still: as the real one it draws only when a window has changed since the last picture that went out, to whomever that was (its paint_pipewire). SIGUSR2: one has.

class MadeUp {
public:
	MadeUp(const char* log, const std::vector<std::string>& is)
	    : m_log(std::fopen(log, "a")), m_hdr(std::ranges::count(is, "hdr") != 0), m_one(std::ranges::count(is, "one") != 0), m_still(std::ranges::count(is, "still") != 0), m_draws_us(std::ranges::count(is, "slow") != 0 ? 4000000 : 200000) { std::setvbuf(m_log, nullptr, _IOLBF, 0); }

	int Run() {
		pw_init(nullptr, nullptr);
		m_loop                       = pw_main_loop_new(nullptr);
		static pw_stream_events events {};
		events.version       = PW_VERSION_STREAM_EVENTS;
		events.state_changed = [](void* d, pw_stream_state, pw_stream_state now, const char*) { static_cast<MadeUp*>(d)->State(now); };
		events.param_changed = [](void* d, uint32_t id, const spa_pod* p) { static_cast<MadeUp*>(d)->Param(id, p); };
		events.add_buffer    = [](void* d, pw_buffer* b) { static_cast<MadeUp*>(d)->Add(b); };
		events.remove_buffer = [](void* d, pw_buffer* b) { static_cast<MadeUp*>(d)->Remove(b); };
		m_stream = pw_stream_new_simple(pw_main_loop_get_loop(m_loop), "gamescope", pw_properties_new(PW_KEY_MEDIA_CLASS, "Video/Source", PW_KEY_NODE_NAME, "gamescope", nullptr), &events, this);
		std::array<uint8_t, 4096> room {};
		auto                      formats = Formats(room);
		if (pw_stream_connect(m_stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_ALLOC_BUFFERS), formats.data(), static_cast<uint32_t>(formats.size())) < 0) {
			return 1;
		}
		auto*          timer = pw_loop_add_timer(pw_main_loop_get_loop(m_loop), [](void* d, uint64_t) { static_cast<MadeUp*>(d)->Draw(); }, this);
		timespec every {0, 10000000};
		pw_loop_update_timer(pw_main_loop_get_loop(m_loop), timer, &every, &every, false);
		pw_loop_add_signal(pw_main_loop_get_loop(m_loop), SIGUSR1, [](void* d, int) { static_cast<MadeUp*>(d)->SwitchHdr(); }, this);
		pw_loop_add_signal(pw_main_loop_get_loop(m_loop), SIGUSR2, [](void* d, int) { static_cast<MadeUp*>(d)->m_changes++; }, this);
		pw_main_loop_run(m_loop);
		return 0;
	}

private:
	static constexpr uint32_t WIDTH = 640, HEIGHT = 360;
	static constexpr uint32_t FIELDS[4] = {0x00ff0000, 0x0000ff00, 0x000000ff, 0x00808080}; // red and green above, blue and grey below

	std::vector<const spa_pod*> Formats(std::array<uint8_t, 4096>& room) const {
		spa_pod_builder             b = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
		std::vector<const spa_pod*> all;
		for (const auto format: {SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_NV12, SPA_VIDEO_FORMAT_xBGR_210LE}) {
			for (const bool card: {true, false}) {
				if ((format == SPA_VIDEO_FORMAT_xBGR_210LE && !m_hdr) || (format == SPA_VIDEO_FORMAT_BGRx && m_hdr && m_one)) {
					continue;
				}
				spa_pod_frame       frame {}, choice {};
				const spa_rectangle size {WIDTH, HEIGHT};
				const spa_fraction  rate {0, 1};
				spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
				spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format, SPA_POD_Id(format),
				                    SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size), SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate), 0);
				if (format == SPA_VIDEO_FORMAT_xBGR_210LE) {
					spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_colorPrimaries, SPA_POD_Id(SPA_VIDEO_COLOR_PRIMARIES_BT2020), SPA_FORMAT_VIDEO_transferFunction, SPA_POD_Id(SPA_VIDEO_TRANSFER_SMPTE2084), 0);
				}
				if (card) {
					spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
					spa_pod_builder_push_choice(&b, &choice, SPA_CHOICE_Enum, 0);
					spa_pod_builder_long(&b, 0);
					spa_pod_builder_long(&b, 0);
					spa_pod_builder_pop(&b, &choice);
				}
				all.push_back(static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame)));
			}
		}
		return all;
	}
	void State(pw_stream_state now) {
		const bool flows = now == PW_STREAM_STATE_STREAMING;
		if (m_flows && !flows) {
			m_paused_at = NowUs();
		}
		if (flows != m_flows) {
			std::fprintf(m_log, flows ? "flows\n" : "rests\n");
		}
		m_flows = flows;
	}
	void Param(uint32_t id, const spa_pod* p) {
		if (id != SPA_PARAM_Format || p == nullptr) {
			return;
		}
		spa_video_info_raw info {};
		(void)spa_format_video_raw_parse(p, &info);
		m_card = spa_pod_find_prop(p, nullptr, SPA_FORMAT_VIDEO_modifier) != nullptr;
		std::fprintf(m_log, "agreed %s %s\n", info.format == SPA_VIDEO_FORMAT_xBGR_210LE ? "hdr" : info.format == SPA_VIDEO_FORMAT_BGRx ? "sdr" : "other", m_card ? "card" : "shared");
		std::array<uint8_t, 512> room {};
		spa_pod_builder          b = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
		const auto* buffers = static_cast<const spa_pod*>(spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 1, 8),
		                                                                             SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size, SPA_POD_Int(Bytes()), SPA_PARAM_BUFFERS_stride,
		                                                                             SPA_POD_Int(WIDTH * 4), SPA_PARAM_BUFFERS_dataType,
		                                                                             SPA_POD_CHOICE_FLAGS_Int(m_card ? 1 << SPA_DATA_DmaBuf : 1 << SPA_DATA_MemFd)));
		(void)pw_stream_update_params(m_stream, &buffers, 1);
	}
	static constexpr int Bytes() { return static_cast<int>(WIDTH * HEIGHT * 4); }
	void Add(pw_buffer* buffer) const {
		auto& d     = buffer->buffer->datas[0];
		d.type      = m_card ? SPA_DATA_DmaBuf : SPA_DATA_MemFd; // (a memfd that says it is one of the card's: it can be read in the same way)
		d.fd        = memfd_create("picture", MFD_CLOEXEC);
		d.mapoffset = 0;
		d.maxsize   = static_cast<uint32_t>(Bytes());
		d.flags     = SPA_DATA_FLAG_READABLE;
		(void)!ftruncate(static_cast<int>(d.fd), Bytes());
		buffer->user_data = mmap(nullptr, static_cast<size_t>(Bytes()), PROT_READ | PROT_WRITE, MAP_SHARED, static_cast<int>(d.fd), 0);
	}
	// What gamescope can crash by: its buffers are taken away while pictures flow, or right behind them.
	void Remove(pw_buffer* buffer) {
		const bool bad = m_flows || NowUs() < m_paused_at + m_draws_us;
		std::fprintf(m_log, bad ? "taken-while-it-flows\n" : "taken-at-rest\n");
		munmap(buffer->user_data, static_cast<size_t>(Bytes()));
		close(static_cast<int>(buffer->buffer->datas[0].fd));
	}
	void Draw() {
		if (!m_flows || (m_still && m_changes == m_drawn)) {
			return;
		}
		if (pw_buffer* buffer = pw_stream_dequeue_buffer(m_stream)) {
			auto& d = buffer->buffer->datas[0];
			m_drawn = m_changes;
			m_number++;
			auto* const pixels = static_cast<uint32_t*>(buffer->user_data);
			for (uint32_t y = 0; y < HEIGHT; y++) {
				for (uint32_t x = 0; x < WIDTH; x++) {
					pixels[y * WIDTH + x] = FIELDS[y / (HEIGHT / 2) * 2 + x / (WIDTH / 2)]; // (in HDR they are some colours or other)
				}
			}
			pixels[0] = m_number;
			*d.chunk = {.offset = 0, .size = static_cast<uint32_t>(Bytes()), .stride = static_cast<int32_t>(WIDTH * 4), .flags = 0};
			(void)pw_stream_queue_buffer(m_stream, buffer);
			(void)pw_stream_trigger_process(m_stream);
		}
	}
	void SwitchHdr() {
		m_hdr = !m_hdr;
		std::array<uint8_t, 4096> room {};
		auto                      formats = Formats(room);
		(void)pw_stream_update_params(m_stream, formats.data(), static_cast<uint32_t>(formats.size()));
	}

	std::FILE*    m_log;
	bool          m_hdr;
	const bool    m_one, m_still;
	const uint64_t m_draws_us;
	uint32_t      m_changes = 1, m_drawn = 0;
	bool          m_card = false, m_flows = false;
	uint64_t      m_paused_at = 0;
	uint32_t      m_number    = 0;
	pw_main_loop* m_loop      = nullptr;
	pw_stream*    m_stream    = nullptr;
};

// ---- The part of a session program (WirePlumber) that puts gamescope's node to sleep: what is agreed on goes, and its buffers with it. It hears from PipeWire when the node is idle, and when it is not any
// more, and its order goes out in the same moment: one that comes by a program of its own arrives when pictures flow again.

class Sleeper {
public:
	static constexpr uint64_t AFTER_US = 1000000; // (WirePlumber: 5 seconds)

	explicit Sleeper(const std::atomic<bool>& may): m_may(may) {
		pw_init(nullptr, nullptr);
		static constexpr pw_registry_events registry_events {.version = PW_VERSION_REGISTRY_EVENTS, .global = OnGlobal};
		m_loop    = pw_thread_loop_new("sleeper", nullptr);
		m_context = pw_context_new(pw_thread_loop_get_loop(m_loop), nullptr, 0);
		m_core    = pw_context_connect(m_context, nullptr, 0);
		CHECK(m_core != nullptr);
		m_registry = pw_core_get_registry(m_core, PW_VERSION_REGISTRY, 0);
		pw_registry_add_listener(m_registry, &m_registry_hook, &registry_events, this);
		auto*          timer = pw_loop_add_timer(pw_thread_loop_get_loop(m_loop), [](void* d, uint64_t) { static_cast<Sleeper*>(d)->Look(); }, this);
		timespec       every {0, 20000000};
		pw_loop_update_timer(pw_thread_loop_get_loop(m_loop), timer, &every, &every, false);
		CHECK(pw_thread_loop_start(m_loop) == 0);
	}
	~Sleeper() {
		pw_thread_loop_stop(m_loop);
		if (m_node != nullptr) {
			spa_hook_remove(&m_node_hook);
			pw_proxy_destroy(m_node);
		}
		spa_hook_remove(&m_registry_hook);
		pw_proxy_destroy(reinterpret_cast<pw_proxy*>(m_registry));
		pw_core_disconnect(m_core);
		pw_context_destroy(m_context);
		pw_thread_loop_destroy(m_loop);
	}
	Sleeper(const Sleeper&)            = delete;
	Sleeper& operator=(const Sleeper&) = delete;

private:
	static void OnGlobal(void* d, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* words) {
		auto&       me   = *static_cast<Sleeper*>(d);
		const char* name = words != nullptr ? spa_dict_lookup(words, PW_KEY_NODE_NAME) : nullptr;
		if (me.m_node != nullptr || std::strcmp(type, PW_TYPE_INTERFACE_Node) != 0 || name == nullptr || std::strcmp(name, "gamescope") != 0) {
			return;
		}
		static constexpr pw_node_events node_events {.version = PW_VERSION_NODE_EVENTS, .info = OnInfo};
		me.m_node = static_cast<pw_proxy*>(pw_registry_bind(me.m_registry, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
		pw_node_add_listener(reinterpret_cast<pw_node*>(me.m_node), &me.m_node_hook, &node_events, &me);
	}
	static void OnInfo(void* d, const pw_node_info* info) {
		if ((info->change_mask & PW_NODE_CHANGE_MASK_STATE) != 0) {
			static_cast<Sleeper*>(d)->m_idle_at = info->state == PW_NODE_STATE_IDLE ? NowUs() : 0;
		}
	}
	void Look() {
		if (m_idle_at != 0 && m_may && NowUs() - m_idle_at > AFTER_US) {
			m_idle_at          = 0;
			const auto suspend = SPA_NODE_COMMAND_INIT(SPA_NODE_COMMAND_Suspend);
			pw_node_send_command(reinterpret_cast<pw_node*>(m_node), &suspend);
		}
	}

	const std::atomic<bool>& m_may;
	uint64_t                 m_idle_at = 0; // 0: it is not
	pw_thread_loop*          m_loop     = nullptr;
	pw_context*              m_context  = nullptr;
	pw_core*                 m_core     = nullptr;
	pw_registry*             m_registry = nullptr;
	pw_proxy*                m_node     = nullptr;
	spa_hook                 m_registry_hook {}, m_node_hook {};
};

// ---- Somebody who takes the pictures, until he is ended. `consumer`

[[maybe_unused]] int Consumer() {
	Libs::LinkSteam::Capture capture;
	std::string              why;
	CHECK(capture.Begin(why));
	capture.Want(true);
	for (Libs::LinkSteam::Capture::Picture p; true;) {
		if (capture.Take(p, 1000)) {
			capture.GiveBack(p.buffer);
		}
	}
}

// ---- What the machine plays: 400 Hz on the left and 1000 Hz on the right, until it is ended. `player`

constexpr double LEFT_HZ = 400, RIGHT_HZ = 1000;

[[maybe_unused]] int Player() {
	struct Tone {
		pw_stream* stream = nullptr;
		uint64_t   at     = 0;
	} tone;
	pw_init(nullptr, nullptr);
	pw_main_loop*           loop = pw_main_loop_new(nullptr);
	static pw_stream_events events {};
	events.version = PW_VERSION_STREAM_EVENTS;
	events.process = [](void* d) {
		auto&      t      = *static_cast<Tone*>(d);
		pw_buffer* buffer = pw_stream_dequeue_buffer(t.stream);
		if (buffer == nullptr) {
			return;
		}
		auto&          data   = buffer->buffer->datas[0];
		auto* const    out    = static_cast<float*>(data.data);
		const uint32_t frames = std::min<uint32_t>(data.maxsize / 8, buffer->requested != 0 ? static_cast<uint32_t>(buffer->requested) : 1024);
		for (uint32_t i = 0; i < frames; i++, t.at++) {
			const double s = 2 * M_PI * static_cast<double>(t.at) / 48000.0;
			out[i * 2]     = static_cast<float>(0.5 * std::sin(s * LEFT_HZ));
			out[i * 2 + 1] = static_cast<float>(0.25 * std::sin(s * RIGHT_HZ));
		}
		*data.chunk = {.offset = 0, .size = frames * 8, .stride = 8, .flags = 0};
		(void)pw_stream_queue_buffer(t.stream, buffer);
	};
	tone.stream = pw_stream_new_simple(pw_main_loop_get_loop(loop), "player", pw_properties_new(PW_KEY_NODE_NAME, "player", PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", nullptr), &events, &tone);
	std::array<uint8_t, 1024> room {};
	spa_pod_builder           b      = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
	const spa_audio_info_raw  stereo = {.format = SPA_AUDIO_FORMAT_F32, .flags = 0, .rate = 48000, .channels = 2, .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR}};
	const spa_pod*            format = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &stereo);
	(void)pw_stream_connect(tone.stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), &format, 1);
	return pw_main_loop_run(loop);
}

// ---- Threads that do not get on for a while: each one of this name in that program stands in a signal's handler. (SIGSYS: the only one that Mesa leaves to its threads)

constexpr int HELD_MS = 1500;

[[maybe_unused]] void CanBeHeld() {
	struct sigaction is {};
	is.sa_flags     = SA_RESTART | SA_SIGINFO;
	is.sa_sigaction = [](int, siginfo_t* info, void*) {
		const int before = errno;
		const int ms     = info->si_value.sival_int;
		timespec  left {ms / 1000, ms % 1000 * 1000000};
		while (nanosleep(&left, &left) != 0 && errno == EINTR) {
		}
		errno = before;
	};
	CHECK(sigaction(SIGSYS, &is, nullptr) == 0);
}
std::string Read(const fs::path& file);
[[maybe_unused]] bool HoldOne(pid_t program, pid_t thread, int ms) {
	siginfo_t info {};
	info.si_signo           = SIGSYS;
	info.si_code            = SI_QUEUE;
	info.si_pid             = getpid();
	info.si_uid             = getuid();
	info.si_value.sival_int = ms;
	return syscall(SYS_rt_tgsigqueueinfo, program, thread, SIGSYS, &info) == 0;
}
// How many there are.
[[maybe_unused]] int Hold(pid_t program, const char* name, int ms = HELD_MS) {
	int             count = 0;
	std::error_code error;
	for (fs::directory_iterator it("/proc/" + std::to_string(program) + "/task", error), end; !error && it != end; it.increment(error)) {
		count += Read(it->path() / "comm").starts_with(name) && HoldOne(program, std::atoi(it->path().filename().c_str()), ms) ? 1 : 0;
	}
	return count;
}

// ---- Programs around it

pid_t Start(const std::vector<std::string>& words, const char* out = "/dev/null") {
	const pid_t child = fork();
	if (child == 0) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		const int to = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		dup2(to, 1);
		dup2(open("/dev/null", O_WRONLY), 2);
		std::vector<char*> list;
		for (const auto& w: words) {
			list.push_back(const_cast<char*>(w.c_str()));
		}
		list.push_back(nullptr);
		execvp(list[0], list.data());
		_exit(127);
	}
	return child;
}
int Wait(pid_t child) {
	int status = 0;
	waitpid(child, &status, 0);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
void End(pid_t child, int with = SIGKILL) {
	kill(child, with);
	(void)Wait(child);
}
std::string Read(const fs::path& file) {
	std::ifstream     in(file);
	std::stringstream all;
	all << in.rdbuf();
	return all.str();
}
int Count(const std::string& text, const std::string& word) {
	int count = 0;
	for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
		count++;
	}
	return count;
}

class World {
public:
	fs::path folder;
	std::string self;

	// A PipeWire of its own, in a folder of its own. False: its programs are not here.
	bool Begin() {
		char name[] = "/tmp/link-steam-XXXXXX";
		CHECK(mkdtemp(name) != nullptr);
		folder = name;
		self   = fs::read_symlink("/proc/self/exe").string();
		setenv("XDG_RUNTIME_DIR", name, 1);
		unsetenv("PIPEWIRE_REMOTE");
		unsetenv("PIPEWIRE_RUNTIME_DIR");
		unsetenv("DBUS_SESSION_BUS_ADDRESS");
		m_server = Start({"pipewire"});
		return Within(5000, [&] { return fs::exists(folder / "pipewire-0"); }) && Wait(Start({"pw-link", "-o"})) == 0;
	}
	void ServerHangs(bool is) const { kill(m_server, is ? SIGSTOP : SIGCONT); }
	void ServerEnds() {
		if (m_server > 0) {
			::End(std::exchange(m_server, -1));
		}
	}
	void End() {
		ServerEnds();
		fs::remove_all(folder);
	}

	pid_t Gamescope(const char* log, const std::vector<std::string>& is = {}) {
		const auto before = Nodes();
		std::vector<std::string> words {self, "gamescope", (folder / log).string()};
		words.insert(words.end(), is.begin(), is.end());
		const pid_t child = Start(words);
		CHECK(Within(5000, [&] { return Nodes() == before + 1; }));
		return child;
	}
	// What a session program does: it joins the consumer with the node that it has asked for. `nth`: of those that are there, from 1, by age.
	void Join(int nth = 1, int consumer = 1) const {
		std::string from, to;
		CHECK(Within(5000, [&] { return Ports(from, to, nth, consumer); }));
		CHECK(Wait(Start({"pw-link", from, to})) == 0);
	}
	// The same, when there is something to be joined: for whoever does it again and again.
	bool JoinIfThere() const {
		std::string from, to;
		bool        any = false;
		for (int consumer = 1; Ports(from, to, 1, consumer); consumer++) {
			any = Wait(Start({"pw-link", from, to})) == 0 || any;
		}
		return any;
	}
	// The same for the sound: left to left, right to right.
	bool JoinSoundIfThere() const {
		for (const auto& [name, way]: {std::pair {"player", "Output"}, {"KytyLink sound", "Input"}}) { // a session program gives a sound's node its ports, too
			if (const auto id = Node(name); !id.empty() && Line(std::strcmp(way, "Input") == 0 ? "-i" : "-o", (std::string(name) + ":").c_str(), 1).empty()) {
				(void)Wait(Start({"pw-cli", "set-param", id, "PortConfig",
				                  std::string("{ \"direction\": \"") + way + "\", \"mode\": \"dsp\", \"format\": { \"mediaType\": \"audio\", \"mediaSubtype\": \"raw\", \"format\": \"F32P\", \"rate\": 48000, \"channels\": 2, \"position\": [ \"FL\", \"FR\" ] } }"}));
			}
		}
		bool both = true;
		for (const char* side: {"FL", "FR"}) {
			const auto from = Line("-o", (std::string("player:output_") + side).c_str(), 1), to = Line("-i", (std::string("KytyLink sound:input_") + side).c_str(), 1);
			both = !from.empty() && !to.empty() && Wait(Start({"pw-link", from, to})) == 0 && both;
		}
		return both;
	}
	[[nodiscard]] bool IsHeard() const { return !Line("-i", "KytyLink sound:", 1).empty(); }
	[[nodiscard]] bool IsTaken() const { return !Line("-i", "KytyLink:input", 1).empty(); } // a consumer is there

private:
	[[nodiscard]] std::string Ask(const char* what) const {
		return Said({"pw-link", "-I", what});
	}
	// What a program writes. Into a file of its own each time: a test asks while its session program does.
	[[nodiscard]] std::string Said(const std::vector<std::string>& words) const {
		static std::atomic<int> number {0};
		const auto              file = folder / ("said." + std::to_string(number++));
		(void)Wait(Start(words, file.c_str()));
		auto text = Read(file);
		fs::remove(file);
		return text;
	}
	pid_t m_server = -1;
	[[nodiscard]] int Nodes() const { return Count(Ask("-o"), "gamescope:"); }
	[[nodiscard]] std::string Node(const std::string& name) const {
		std::istringstream lines(Said({"pw-cli", "ls", "Node"}));
		std::string        id;
		for (std::string line; std::getline(lines, line);) {
			if (line.find("\tid ") != std::string::npos) {
				id = line.substr(line.find("id ") + 3, line.find(',') - line.find("id ") - 3);
			} else if (line.find("node.name = \"" + name + "\"") != std::string::npos) {
				return id;
			}
		}
		return {};
	}
	bool Ports(std::string& from, std::string& to, int nth, int consumer = 1) const {
		from = Line("-o", "gamescope:", nth);
		to   = Line("-i", "KytyLink:input", consumer);
		return !from.empty() && !to.empty();
	}
	// The number of a port, for several have the same name.
	[[nodiscard]] std::string Line(const char* what, const char* name, int nth) const {
		std::istringstream lines(Ask(what));
		for (std::string line; std::getline(lines, line);) {
			if (line.find(name) != std::string::npos && --nth == 0) {
				std::istringstream words(line);
				std::string        number;
				words >> number;
				return number;
			}
		}
		return {};
	}
};

} // namespace

#endif // EMULATOR_TESTS_LINKSTEAMWORLD_H_
