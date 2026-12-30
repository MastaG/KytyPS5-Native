// gamescope's picture for KytyLink's entry "Steam" (src/link_steam), without gamescope and without a graphics card: a made-up one, a process of its own (`link_steam_tests gamescope ...`), offers what gamescope
// offers and says of each consumer that goes whether it went in the order that gamescope survives. PipeWire is one of our own, in a folder of its own. Without PipeWire's programs there is nothing to test (134).
#include "link_steam/busySign.h"
#include "link_steam/capture.h"

#include <pipewire/pipewire.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>

#include <array>
#include <chrono>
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
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Libs::LinkSteam;
namespace fs = std::filesystem;

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("LinkSteamTests.cpp:%d: failed: %s\n", __LINE__, #x);                                          \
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

// ---- The made-up gamescope: `gamescope LOG [hdr]`. SIGUSR1: HDR is switched. Each picture has its number in its first four bytes.

class MadeUp {
public:
	MadeUp(const char* log, bool hdr): m_log(std::fopen(log, "a")), m_hdr(hdr) { std::setvbuf(m_log, nullptr, _IOLBF, 0); }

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
		pw_main_loop_run(m_loop);
		return 0;
	}

private:
	static constexpr uint32_t WIDTH = 640, HEIGHT = 360;

	std::vector<const spa_pod*> Formats(std::array<uint8_t, 4096>& room) const {
		spa_pod_builder             b = SPA_POD_BUILDER_INIT(room.data(), static_cast<uint32_t>(room.size()));
		std::vector<const spa_pod*> all;
		for (const auto format: {SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_NV12, SPA_VIDEO_FORMAT_xBGR_210LE}) {
			for (const bool card: {true, false}) {
				if (format == SPA_VIDEO_FORMAT_xBGR_210LE && !m_hdr) {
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
		const bool bad = m_flows || NowUs() < m_paused_at + 200000;
		std::fprintf(m_log, bad ? "taken-while-it-flows\n" : "taken-at-rest\n");
		munmap(buffer->user_data, static_cast<size_t>(Bytes()));
		close(static_cast<int>(buffer->buffer->datas[0].fd));
	}
	void Draw() {
		if (!m_flows) {
			return;
		}
		if (pw_buffer* buffer = pw_stream_dequeue_buffer(m_stream)) {
			auto& d = buffer->buffer->datas[0];
			m_number++;
			std::memcpy(buffer->user_data, &m_number, sizeof(m_number));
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
	bool          m_card = false, m_flows = false;
	uint64_t      m_paused_at = 0;
	uint32_t      m_number    = 0;
	pw_main_loop* m_loop      = nullptr;
	pw_stream*    m_stream    = nullptr;
};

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

	pid_t Gamescope(const char* log, bool hdr = false) {
		const auto before = Nodes();
		std::vector<std::string> words {self, "gamescope", (folder / log).string()};
		if (hdr) {
			words.emplace_back("hdr");
		}
		const pid_t child = Start(words);
		CHECK(Within(5000, [&] { return Nodes() == before + 1; }));
		return child;
	}
	// What a session program does: it joins the consumer with the node that it has asked for. `nth`: of those that are there, from 1, by age.
	void Join(int nth = 1) const {
		std::string from, to;
		CHECK(Within(5000, [&] {
			from = Line("-o", "gamescope:", nth);
			to   = Line("-i", "KytyLink:", 1);
			return !from.empty() && !to.empty();
		}));
		CHECK(Wait(Start({"pw-link", from, to})) == 0);
	}

private:
	[[nodiscard]] std::string Ask(const char* what) const {
		const auto file = folder / "ports";
		(void)Wait(Start({"pw-link", "-I", what}, file.c_str()));
		return Read(file);
	}
	[[nodiscard]] int Nodes() const { return Count(Ask("-o"), "gamescope:"); }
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

uint32_t NumberIn(const Capture::Picture& p) {
	uint32_t number = 0;
	CHECK(pread(p.fd, &number, sizeof(number), p.offset) == sizeof(number));
	return number;
}

// ---- The tests

// Pictures come in order, the newest counts, and at rest none comes; it goes in the right order while pictures flow, by itself.
void PicturesAndTheEnd(World& world) {
	const auto  log       = world.folder / "one";
	const pid_t gamescope = world.Gamescope("one");
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why) && capture.Now() == Capture::State::There && !capture.IsHdr());
	CHECK(capture.Width() == 640 && capture.Height() == 360);
	Capture::Picture p;
	CHECK(!capture.Take(p, 100)); // nothing before it is wanted
	capture.Want(true);
	world.Join();
	CHECK(capture.Take(p, 3000));
	CHECK(p.width == 640 && p.height == 360 && p.stride == 2560 && p.bytes == 640 * 360 * 4 && !p.hdr && p.fd >= 0 && p.at_us <= NowUs() && NowUs() - p.at_us < 1000000);
	uint32_t last = NumberIn(p);
	for (int i = 0; i < 30; i++) {
		Capture::Picture next;
		CHECK(capture.Take(next, 1000) && next.buffer != p.buffer);
		CHECK(NumberIn(next) > last);
		last = NumberIn(next);
		capture.GiveBack(p.buffer);
		p = next;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(200)); // some twenty pictures that nobody takes: the newest is kept, and nothing jams
	Capture::Picture late;
	CHECK(capture.Take(late, 1000) && NumberIn(late) > last + 10);
	capture.GiveBack(p.buffer);
	capture.GiveBack(late.buffer);
	capture.GiveBack(late.buffer); // twice does no harm

	capture.Want(false);
	CHECK(Within(2000, [&] { return Read(log).ends_with("rests\n"); }));
	CHECK(!capture.Take(p, 200));
	capture.Want(true);
	CHECK(capture.Take(p, 3000));

	const auto began = NowUs(); // with one still out, and pictures flowing
	capture.End();
	CHECK(NowUs() - began >= Capture::RESTS_US && NowUs() - began < Capture::CLOSES_US + 2000000 && capture.Now() == Capture::State::Off);
	CHECK(Within(2000, [&] { return Count(Read(log), "taken-at-rest") >= 3; }));
	CHECK(Count(Read(log), "taken-while-it-flows") == 0);
	CHECK(Count(Read(log), "agreed sdr card") >= 1 && Count(Read(log), "shared") == 0);

	CHECK(capture.Begin(why)); // and once more, never wanted: nothing to wait for
	const auto again = NowUs();
	capture.End();
	CHECK(NowUs() - again < 1000000);
	End(gamescope);
}

// The control for the test above: one that is killed while pictures flow does what gamescope can crash by, and the made-up one sees it.
void Killed(World& world) {
	const auto  log       = world.folder / "killed";
	const pid_t gamescope = world.Gamescope("killed");
	const pid_t consumer  = Start({world.self, "consumer"});
	world.Join();
	CHECK(Within(3000, [&] { return Read(log).find("flows") != std::string::npos; }));
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	End(consumer);
	CHECK(Within(3000, [&] { return Count(Read(log), "taken-while-it-flows") > 0; }));
	End(gamescope);
}

// HDR as soon as it is offered, and then nothing else; when it is switched off, the consumer hears of it and begins anew.
void Hdr(World& world) {
	const auto  log       = world.folder / "hdr";
	const pid_t gamescope = world.Gamescope("hdr", true);
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why) && capture.IsHdr());
	capture.Want(true);
	world.Join();
	Capture::Picture p;
	CHECK(capture.Take(p, 3000) && p.hdr);
	capture.GiveBack(p.buffer);
	kill(gamescope, SIGUSR1);
	CHECK(Within(3000, [&] { return capture.Now() == Capture::State::Changed; }));
	CHECK(Count(Read(log), "agreed sdr") == 0);
	capture.End();
	CHECK(capture.Begin(why) && !capture.IsHdr());
	capture.Want(true);
	world.Join();
	CHECK(capture.Take(p, 3000) && !p.hdr);
	capture.End();
	End(gamescope);
}

// Two of them: the session's own was there first. When it goes, that is said at once, and nothing waits.
void OldestAndLost(World& world) {
	Capture     capture;
	std::string why;
	CHECK(!capture.Begin(why) && why == "Not in Gaming Mode");
	const pid_t session = world.Gamescope("session"), nested = world.Gamescope("nested");
	CHECK(capture.Begin(why));
	capture.Want(true);
	world.Join(1);
	Capture::Picture p;
	CHECK(capture.Take(p, 3000));
	End(nested);
	CHECK(capture.Now() == Capture::State::There);
	End(session);
	CHECK(Within(3000, [&] { return capture.Now() == Capture::State::Lost; }));
	const auto began = NowUs();
	capture.End();
	CHECK(NowUs() - began < 1000000);
}

void Busy(const World& world) {
	const auto file = BusyFile(world.folder);
	CHECK(!IsBusy(file)); // none
	std::ofstream(file) << "";
	CHECK(!IsBusy(file)); // nobody holds it
	const pid_t holder = Start({world.self, "holder", file.string()});
	CHECK(Within(3000, [&] { return IsBusy(file); }));
	End(holder);
	CHECK(Within(3000, [&] { return !IsBusy(file); })); // no sign is left behind
	chmod(file.c_str(), 0);
	CHECK(geteuid() == 0 || IsBusy(file)); // it cannot be looked at
	fs::remove(file);
}

int Consumer() {
	Capture     capture;
	std::string why;
	CHECK(capture.Begin(why));
	capture.Want(true);
	for (Capture::Picture p; true;) {
		if (capture.Take(p, 1000)) {
			capture.GiveBack(p.buffer);
		}
	}
}

} // namespace

int main(int count, char** words) {
	if (count >= 3 && std::strcmp(words[1], "gamescope") == 0) {
		return MadeUp(words[2], count > 3).Run();
	}
	if (count == 2 && std::strcmp(words[1], "consumer") == 0) {
		return Consumer();
	}
	if (count == 3 && std::strcmp(words[1], "holder") == 0) {
		return flock(open(words[2], O_RDONLY | O_CLOEXEC), LOCK_EX) == 0 ? pause() : 1;
	}
	World world;
	char  name[] = "/tmp/link-steam-XXXXXX";
	CHECK(mkdtemp(name) != nullptr);
	world.folder = name;
	world.self   = fs::read_symlink("/proc/self/exe").string();
	setenv("XDG_RUNTIME_DIR", name, 1);
	unsetenv("PIPEWIRE_REMOTE");
	unsetenv("PIPEWIRE_RUNTIME_DIR");
	unsetenv("DBUS_SESSION_BUS_ADDRESS");
	const pid_t server = Start({"pipewire"});
	if (!Within(5000, [&] { return fs::exists(world.folder / "pipewire-0"); }) || Wait(Start({"pw-link", "-o"})) != 0) {
		std::printf("LinkSteamTests: skipped: PipeWire's programs are not here\n");
		End(server);
		fs::remove_all(world.folder);
		return 134;
	}
	const auto run = [](const char* what, auto&& test) {
		const auto began = NowUs();
		test();
		std::printf("%s: %.1f s\n", what, static_cast<double>(NowUs() - began) / 1e6);
		std::fflush(stdout);
	};
	run("busy", [&] { Busy(world); });
	run("oldest and lost", [&] { OldestAndLost(world); });
	run("pictures and the end", [&] { PicturesAndTheEnd(world); });
	run("killed", [&] { Killed(world); });
	run("hdr", [&] { Hdr(world); });
	End(server);
	fs::remove_all(world.folder);
	std::printf("LinkSteamTests: all passed\n");
	return 0;
}
