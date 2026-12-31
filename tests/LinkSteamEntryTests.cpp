// KytyLink's entry "Steam" from one end to the other (src/link_steam/steamEntry.h): the service, the entry as a program of its own, an app, and a made-up gamescope that says of each consumer that
// goes whether it went in the order that gamescope survives. In PyroWave's place LinkStandInCodec.cpp, so any Vulkan device will do, also one of software. Without PipeWire's programs, or without a
// Vulkan device that takes pictures of another program's, there is nothing to test (134).
//
// "PROGRAM 1/2" does the first, third ... of the tests.
#include "LinkStandInCodec.h"
#include "LinkSteamWorld.h"
#include "link_steam/busySign.h"
#include "link_steam/steamEntry.h"
#include "session/appSession.h"
#include "session/hostPairing.h"
#include "session/linkService.h"

#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sys/signalfd.h>

using namespace Libs::LinkSteam;
using KytyLink::RunEnd;
using KytyLink::RunStep;

namespace {

KytyLink::SessionSecret Secret() {
	KytyLink::Error         error;
	KytyLink::SessionSecret secret;
	std::array<uint8_t, 32> bytes {};
	bytes.fill(7);
	CHECK(secret.Set(bytes, error));
	return secret;
}

// ---- The entry's program: `entry SOCKET BUSY PADS`. What its pads are told goes into the file PADS, with the time.

class PadInFile final: public PadOut {
public:
	explicit PadInFile(std::FILE* to): m_to(to) { Line("made"); }
	bool IsRead(uint64_t now_us) override { return now_us >= m_read_us; }
	~PadInFile() override { Line("gone"); }
	void Send(const std::vector<PadSteps::Event>& events) override {
		for (const auto& e: events) {
			if (NowUs() < m_read_us) {
				continue; // nobody hears it
			}
			Line(("event " + std::to_string(e.type) + " " + std::to_string(e.code) + " " + std::to_string(e.value)).c_str());
		}
	}
	PadRumble::Motors Hear(uint64_t) override { return {.low = 0x1234, .high = 0x5678}; }
	[[nodiscard]] int Handle() const override { return -1; }

private:
	void Line(const char* what) const {
		std::fprintf(m_to, "%llu %s\n", static_cast<unsigned long long>(NowUs()), what);
		std::fflush(m_to);
	}
	std::FILE*     m_to;
	const uint64_t m_read_us = NowUs() + 300000; // as with Steam, which needs a moment
};

int Entry(char** words) {
	CanBeHeld();
	sigset_t ends;
	sigemptyset(&ends);
	sigaddset(&ends, SIGTERM);
	(void)pthread_sigmask(SIG_BLOCK, &ends, nullptr);
	std::FILE* const     pads = std::fopen(words[2], "a");
	const fs::path       may_not = std::string(words[1]) + ".may-not", no_pads = std::string(words[1]) + ".no-pads", keys_only = std::string(words[1]) + ".keys-only", seen = std::string(words[1]) + ".seen";
	const auto           make    = [=]() -> std::unique_ptr<PadOut> {
        if (!IsBusy(seen)) {
            std::fprintf(pads, "unannounced\n");
        }
        return fs::exists(no_pads) ? nullptr : std::make_unique<PadInFile>(pads);
	};
	int gamescope = 0;
	std::ifstream(std::string(words[1]) + ".gamescope") >> gamescope;
	SteamEntry::Settings settings {.socket = words[0], .busy = words[1], .choice = std::string(words[1]) + ".choice", .may_start = [may_not](const KytyLink::PublicKey&) { return !fs::exists(may_not); }, .without_key = !fs::exists(keys_only), .name = "Machine", .pads = make, .seen = seen, .redraw = [gamescope, stuck = fs::path(std::string(words[1]) + ".stuck")] {
		                                (void)kill(gamescope, SIGUSR2);
		                                while (fs::exists(stuck)) { // as when gamescope's X server does not answer
			                                std::this_thread::sleep_for(std::chrono::milliseconds(20));
		                                }
	                                }};
	return std::make_unique<SteamEntry>(std::move(settings))->Run(signalfd(-1, &ends, SFD_CLOEXEC)) ? 0 : 1;
}

// ---- The app: `viewer PORT` in a program of its own, where it can be killed

class Viewer {
public:
	KytyLink::AppSession                 session {"App"};
	std::array<std::array<float, 3>, 4>  fields {}; // as they came last: upper left and right, lower left and right
	KytyLink::PictureFacts               facts;
	int                                  pictures = 0, wrong = 0; // wrong: something that came with it is not the screen (as it is without HDR, in its own shape). What the network has lost is not
	std::array<bool, 4>                  came {};                 // of the fields, with the last one
	uint64_t                             longest_us = 0;          // between two

	explicit Viewer(uint16_t port, uint32_t width = 640, uint32_t height = 360, const KytyLink::Introduction& by = Secret(), uint8_t player = 1) {
		session.Connect(KytyLink::Address::Loopback(KytyLink::Family::V4, port), by, {.width = width, .height = height, .most_packets = 4000, .player = player});
	}
	// A pad as early as there can be one: what is said of it before there is a connection goes nowhere.
	bool Plug(uint8_t number) {
		const auto until = NowUs() + 3000000;
		while (!IsConnected() && NowUs() < until) {
			std::this_thread::sleep_for(std::chrono::microseconds(200));
		}
		session.Pads().Describe({.pad = number, .maker = 0x054c, .product = 0x0ce6, .can = KytyLink::PAD_MOTORS | KytyLink::PAD_HAPTICS});
		// It comes with a press, as an app's keyboard does; that is over before anybody has it.
		KytyLink::PadState state;
		state.Set(KytyLink::PadButton::Guide, true);
		session.Pads().State(number, state);
		state.Set(KytyLink::PadButton::Guide, false);
		session.Pads().State(number, state);
		return IsConnected();
	}
	bool Next(int ms = 5000) {
		for (const auto until = NowUs() + static_cast<uint64_t>(ms) * 1000; NowUs() < until;) {
			session.Player().Wait(NowUs() + 5000);
			if (const auto* p = session.Player().TakePicture(NowUs(), NowUs() + 16000); p != nullptr) {
				facts = p->facts;
				Unpack(*p);
				session.Player().Shown(p->number, NowUs());
				pictures++;
				if (!CameRight()) {
					wrong++;
					std::printf("  picture %u is wrong, %u of %zu packets missing:", p->number, p->missing, p->packets.size());
					for (size_t i = 0; i < fields.size(); i++) {
						std::printf(" %s(%.3f %.3f %.3f)", came[i] ? "" : "not here ", fields[i][0], fields[i][1], fields[i][2]);
					}
					std::printf("\n");
				}
				longest_us = std::max(longest_us, m_last_at != 0 ? NowUs() - m_last_at : 0);
				m_last_at  = NowUs();
				return true;
			}
		}
		return false;
	}
	[[nodiscard]] bool Is(int field, float r, float g, float b) const {
		const auto near = [](float a, float c) { return std::fabs(a - c) < 0.02f; };
		const auto& f    = fields[static_cast<size_t>(field)];
		return near(f[0], r) && near(f[1], g) && near(f[2], b);
	}
	[[nodiscard]] bool ShowsTheScreen() const { return Is(0, 1, 0, 0) && Is(1, 0, 1, 0) && Is(2, 0, 0, 1) && Is(3, 0.502f, 0.502f, 0.502f); }
	// A field that has not come keeps what it was.
	[[nodiscard]] bool CameRight() const { return (!came[0] || Is(0, 1, 0, 0)) && (!came[1] || Is(1, 0, 1, 0)) && (!came[2] || Is(2, 0, 0, 1)) && (!came[3] || Is(3, 0.502f, 0.502f, 0.502f)); }
	bool               IsConnected() { return session.Status().link == KytyLink::LinkStep::Connected; }

private:
	uint64_t m_last_at = 0;

	void Unpack(const KytyLink::PictureToShow& p) {
		came = {};
		for (const auto& packet: p.packets) {
			StandIn::Place place;
			if (packet.size() < sizeof(place)) {
				continue;
			}
			std::memcpy(&place, packet.data(), sizeof(place));
			CHECK(place.magic == StandIn::MAGIC && packet.size() == sizeof(place) + size_t {place.count} * 4);
			const uint32_t across = (facts.coded_width + place.step - 1) / place.step;
			for (uint32_t i = 0; i < place.count; i++) {
				const uint32_t at = place.first + i, x = at % across * place.step, y = at / across * place.step;
				for (int field = 0; field < 4; field++) { // in its middle
					const uint32_t fx = facts.flat_width * static_cast<uint32_t>(1 + field % 2 * 2) / 4, fy = facts.flat_height * static_cast<uint32_t>(1 + field / 2 * 2) / 4;
					if (x <= fx && fx < x + place.step && y <= fy && fy < y + place.step) {
						const auto* c = packet.data() + sizeof(place) + size_t {i} * 4;
						came[static_cast<size_t>(field)] = true;
						fields[static_cast<size_t>(field)] = {static_cast<float>(c[0]) / 255.0f, static_cast<float>(c[1]) / 255.0f, static_cast<float>(c[2]) / 255.0f};
					}
				}
			}
		}
	}
};

int LonelyViewer(uint16_t port, const char* sign) {
	Viewer viewer(port);
	while (viewer.Next(10000)) {
		if (viewer.pictures == 20) {
			std::ofstream(sign) << "sees";
		}
	}
	return 1;
}

// ---- The machine

class Machine final: public KytyLink::TitlesHere {
public:
	std::atomic<const char*> begins {nullptr};
	std::atomic_bool         may {true}; // the paired device may start titles
	std::mutex               mutex; // for this
	std::vector<std::string> log;

	uint64_t Revision() override { return 1; }
	bool     Titles(std::vector<KytyLink::TitleFacts>& titles) override {
		titles.resize(1);
		KytyLink::SetText(titles[0].id, ENTRY_ID);
		titles[0].screen = true;
		return true;
	}
	KytyLink::ArtLack    Art(const KytyLink::TitleId&, KytyLink::ArtKind, KytyLink::ArtSize, bool, bool, ArtCopy&) override { return KytyLink::ArtLack::NoArt; }
	KytyLink::RunAnswer  Start(const KytyLink::TitleId&, KytyLink::PlayOn, const KytyLink::TitleId&, KytyLink::LibraryText&) override { return KytyLink::RunAnswer::Failed; }
	std::optional<Ended> HasEnded(const KytyLink::TitleId&) override { return std::nullopt; }
	std::optional<Begun> Begins() override {
		const char* const id = begins;
		if (id == nullptr) {
			return std::nullopt;
		}
		Begun begun;
		KytyLink::SetText(begun.title, id);
		return begun;
	}
	void EndFromOutside(const KytyLink::TitleId&, int) override {}
	bool MayStart(const KytyLink::PublicKey&) override { return may; }
	void Log(const char* line) override {
		const std::lock_guard lock(mutex);
		log.emplace_back(line);
	}
};

struct NoScreen final: public KytyLink::PairingScreen {
	void ShowCode(const char*, const char*, uint32_t) override {}
	void TakeAway(KytyLink::CodeGone) override {}
	void Paired(const KytyLink::KnownDevice&) override {}
	void Unpaired(const KytyLink::KnownDevice&) override {}
};

// All of it together, new for each test: gamescope, the service, and the entry's program.
class Scene {
public:
	World&                world;
	Machine               machine;
	NoScreen              no_screen;
	KytyLink::DeviceKey   device; // one is paired; most tests come by the secret
	KytyLink::HostPairing pairing;
	KytyLink::LinkService service;
	uint16_t              port = 0;
	std::atomic<bool>     sleeps = true; // gamescope's node may be put to sleep. Until then it has not got its buffers back
	pid_t                 gamescope = -1, entry = -1;
	const fs::path        screen, pads, busy, choice, may_not;

	Scene(World& w, const std::string& name, const std::vector<std::string>& gamescope_is = {}, bool keys_only = false): world(w), screen(w.folder / (name + ".screen")), pads(w.folder / (name + ".pads")), busy(w.folder / (name + ".busy")), choice(busy.string() + ".choice"), may_not(busy.string() + ".may-not") {
		std::ofstream(choice) << "on\n";
		if (keys_only) { // as the program itself has it
			std::ofstream(busy.string() + ".keys-only") << "";
		}
		KytyLink::Error error;
		gamescope = world.Gamescope((name + ".screen").c_str(), gamescope_is);
		std::ofstream(busy.string() + ".gamescope") << gamescope;
		CHECK(service.Begin({.secret = Secret(), .titles = &machine, .socket = world.folder / "title"}, error));
		const fs::path         keys = w.folder / (name + ".keys");
		KytyLink::KnownDevices known;
		fs::create_directory(keys);
		CHECK(device.Make(error) && known.Add(device.Shown(), std::string("Device"), 1, error) && known.Store(keys / "devices", error));
		CHECK(pairing.Begin({.key = keys / "host-key", .devices = keys / "devices"}, "Machine", no_screen, error));
		CHECK(service.Listen({KytyLink::Address::Loopback(KytyLink::Family::V4, 0)}, &pairing, error));
		port = service.Status().ports[0];
		m_joins = std::thread([this] { // what a session program does (WirePlumber): it joins who asks with the node. (And puts the node to sleep when nothing has flowed for a while: Sleeper)
			for (; !m_over; std::this_thread::sleep_for(std::chrono::milliseconds(50))) {
				(void)world.JoinIfThere();
				(void)world.JoinSoundIfThere();
			}
		});
		m_sleeper.emplace(sleeps);
		Begin();
	}
	~Scene() {
		m_over = true;
		m_joins.join();
		m_sleeper.reset();
		if (entry > 0) {
			End(entry);
		}
		service.End(false);
		End(gamescope);
	}
	void Begin() {
		entry = Start({world.self, "entry", (world.folder / "title").string(), busy.string(), pads.string()}, (screen.string() + ".out").c_str());
		CHECK(Within(5000, [&] { return service.Status().now.takes_app; }));
	}
	[[nodiscard]] KytyLink::Introduction Paired() const { return {device, pairing.Shown()}; }
	[[nodiscard]] int  Times(const char* word) const { return Count(Read(screen), word); }
	[[nodiscard]] bool IsSeen() const { return IsBusy(busy.string() + ".seen") && Read(busy.string() + ".seen") == "-\n"; } // (the viewer comes by the secret)
	[[nodiscard]] bool Rests() const { return Read(screen).ends_with("rests\n") || Read(screen).ends_with("taken-at-rest\n"); }
	// It has ended by itself.
	void HasEnded(int ms = 9000) {
		int status = 0;
		CHECK(Within(ms, [&] { return waitpid(entry, &status, WNOHANG) == entry; }));
		entry = -1;
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0 && !world.IsTaken());
	}
	// And has left gamescope as it has to.
	void HasEndedWell(int ms = 9000) {
		HasEnded(ms);
		CHECK(Times("taken-while-it-flows") == 0);
		const auto pads_said = Read(pads);
		CHECK(Count(pads_said, "made") == Count(pads_said, "gone") && Count(pads_said, "unannounced") == 0);
	}
	// And it has said this of itself.
	void HasSaid(RunEnd why, const char* text) {
		CHECK(Within(2000, [&] { const auto now = service.Status().now; return now.last && now.last->why == why && std::strcmp(now.last->text.data(), text) == 0; }));
	}
	// How many threads Mesa's Vulkan for the processor has in the entry: they are there as long as what draws and codes. 0 with a graphics card.
	[[nodiscard]] int Drawers() const {
		int             count = 0;
		std::error_code error;
		for (fs::directory_iterator it("/proc/" + std::to_string(entry) + "/task", error), end; !error && it != end; it.increment(error)) {
			count += Read(it->path() / "comm").starts_with("llvmpipe") ? 1 : 0;
		}
		return count;
	}

private:
	std::atomic_bool       m_over {false};
	std::thread            m_joins;
	std::optional<Sleeper> m_sleeper;
};

KytyLink::PadDescription Pad(uint8_t number) {
	return {.pad = number, .maker = 0x054c, .product = 0x0ce6, .can = KytyLink::PAD_MOTORS | KytyLink::PAD_HAPTICS};
}

// ---- The tests

// The screen as it is, the pads both ways, and nothing of either once the player has gone; he is back, and then it is told to end while pictures flow.
void ThereAndBack(World& world) {
	Scene scene(world, "there");
	CHECK(!world.IsTaken() && scene.Times("agreed") == 0 && !scene.IsSeen()); // nobody looks yet
	{
		Viewer viewer(scene.port);
		CHECK(viewer.Next(8000) && Within(5000, [&] { return viewer.Next() && viewer.ShowsTheScreen(); }));
		CHECK(viewer.facts.flat_width == 640 && viewer.facts.flat_height == 360 && viewer.facts.colour == KytyLink::Colour::Sdr709);
		const int before = viewer.pictures;
		CHECK(scene.IsSeen());
		CHECK(Within(3000, [&] { return viewer.Next() && viewer.pictures > before + 30; }));
		CHECK(viewer.wrong == 0); // each one of them

		KytyLink::PadState state;
		viewer.session.Pads().Describe(Pad(3));
		viewer.session.Pads().State(3, state);
		CHECK(Within(3000, [&] { return Read(scene.pads).find("made") != std::string::npos; }));
		state.Set(KytyLink::PadButton::Guide, true);
		viewer.session.Pads().State(3, state);
		CHECK(Within(1000, [&] { return Read(scene.pads).find("event 1 316 1") != std::string::npos; }));
		state.Set(KytyLink::PadButton::Guide, false);
		viewer.session.Pads().State(3, state);
		CHECK(Within(1000, [&] { return Read(scene.pads).find("event 1 316 0") != std::string::npos; }));
		KytyLink::PadEffects effects;
		CHECK(Within(3000, [&] { return viewer.session.Pads().TakeEffects(3, effects) && effects.low_motor == 0x1234 && effects.high_motor == 0x5678; }));
		CHECK(Read(scene.pads).find("gone") == std::string::npos);
	}
	CHECK(Within(1500, [&] { return scene.Rests(); })); // paused at once, and closed soon after
	CHECK(Within(500, [&] { return Read(scene.pads).find("gone") != std::string::npos && !scene.IsSeen(); }));
	CHECK(Within(3000, [&] { return scene.Times("taken-at-rest") != 0; })); // gamescope is put to sleep and has its buffers back,
	CHECK(world.IsTaken());                                                 // and who is back soon still finds the capture open
	CHECK(Within(8000, [&] { return !world.IsTaken(); }));
	CHECK(scene.service.Status().now.step == RunStep::Running);
	CHECK(scene.Times("taken-while-it-flows") == 0);

	Viewer again(scene.port, 320, 180); // a smaller window, and a pad from the first moment on: the sign is there before it (HasEndedWell)
	CHECK(again.Plug(0));
	CHECK(again.Next(8000) && Within(5000, [&] { return again.Next() && again.ShowsTheScreen(); }) && again.facts.flat_width == 320 && again.facts.flat_height == 180);
	CHECK(Within(1000, [&] { return Count(Read(scene.pads), "made") == 2; }));
	CHECK(Within(1000, [&] { return Count(Read(scene.pads), "event 1 316 1") == 2 && Count(Read(scene.pads), "event 1 316 0") == 2; })); // the press that it came with
	kill(scene.entry, SIGTERM);
	scene.HasEndedWell();
	CHECK(Within(3000, [&] { return !again.IsConnected(); }));
	CHECK(Within(2000, [&] { const auto now = scene.service.Status().now; return now.step == RunStep::Nothing && now.last && now.last->why == RunEnd::Quit && now.last->text[0] == '\0'; }));
}

// The part of a tone in what was heard: 1 for a full one.
double Part(const std::vector<int16_t>& heard, size_t side, double hz) {
	double       re = 0, im = 0;
	const size_t frames = heard.size() / 2;
	for (size_t i = 0; i < frames; i++) {
		const double s = 2 * M_PI * hz * static_cast<double>(i) / 48000.0, v = heard[i * 2 + side] / 32767.0;
		re += v * std::cos(s);
		im += v * std::sin(s);
	}
	return 2 * std::sqrt(re * re + im * im) / static_cast<double>(frames);
}

// Where a tone does not go on as it was: from sample to sample it is known what comes next.
void SayJumps(const std::vector<int16_t>& heard, size_t side, double hz, const std::vector<uint32_t>& pieces) {
	const double turn = 2 * std::cos(2 * M_PI * hz / 48000.0);
	for (size_t i = 2, said = 0; i < heard.size() / 2 && said < 8; i++) {
		const double next = turn * heard[(i - 1) * 2 + side] - heard[(i - 2) * 2 + side];
		if (std::fabs(next - heard[i * 2 + side]) > 40) {
			const size_t at = i * pieces.size() / (heard.size() / 2);
			std::printf("  %.0f Hz does not go on at sample %zu, in piece %u, %d where %.0f was to come\n", hz, i, pieces[at], heard[i * 2 + side], next);
			said++;
		}
	}
}

// What the machine plays is heard at the app, each side on its own, without gaps, and only as long as somebody looks.
void Sound(World& world) {
	Scene       scene(world, "sound");
	const pid_t player = Start({world.self, "player"});
	CHECK(!world.IsHeard());
	{
		Viewer                  viewer(scene.port);
		std::vector<int16_t>    heard;
		KytyLink::SoundToPlay   piece;
		uint32_t                missing = 0;
		std::vector<uint32_t>   pieces;
		uint32_t                settles = 100; // a quarter of a second
		CHECK(viewer.Next(8000));
		CHECK(Within(8000, [&] { // a second of it, from where it is loud
			while (viewer.session.Player().TakeSound(NowUs(), piece)) {
				CHECK(piece.format.channels == 2 && piece.format.rate == 48000);
				const auto* samples = reinterpret_cast<const int16_t*>(piece.bytes.data());
				const auto  count   = piece.bytes.size() / 2;
				if (heard.empty() && std::abs(static_cast<int>(samples[0])) + std::abs(static_cast<int>(samples[count / 2])) < 1000) {
					continue;
				}
				if (settles != 0) { // the sides are linked one after the other here, and at first PipeWire may give one of them a turn of 1024 samples late
					settles--;
					continue;
				}
				missing += heard.empty() ? 0 : piece.missing;
				heard.insert(heard.end(), samples, samples + count);
				pieces.push_back(piece.number);
			}
			return heard.size() >= 48000 * 2;
		}));
		heard.resize(48000 * 2);
		const double left = Part(heard, 0, LEFT_HZ), right = Part(heard, 1, RIGHT_HZ);
		std::printf("  left %.3f, right %.3f, the other's %.4f and %.4f, %u pieces missing\n", left, right, Part(heard, 0, RIGHT_HZ), Part(heard, 1, LEFT_HZ), missing);
		pieces.resize(heard.size() / 2 / 120);
		SayJumps(heard, 0, LEFT_HZ, pieces);
		SayJumps(heard, 1, RIGHT_HZ, pieces);
		CHECK(std::fabs(left - 0.5) < 0.02 && std::fabs(right - 0.25) < 0.02 && Part(heard, 0, RIGHT_HZ) < 0.01 && Part(heard, 1, LEFT_HZ) < 0.01 && missing == 0);
	}
	CHECK(Within(1500, [&] { return !world.IsHeard(); }));
	End(player);
	kill(scene.entry, SIGTERM);
	scene.HasEndedWell();
}

// The app's program is killed: no word, no end of a connection that anybody has sent.
void AppVanishes(World& world) {
	Scene       scene(world, "vanishes");
	const auto  sign   = world.folder / "vanishes.sign";
	const pid_t viewer = Start({world.self, "viewer", std::to_string(scene.port), sign.string()});
	CHECK(Within(12000, [&] { return fs::exists(sign); }));
	kill(viewer, SIGSTOP); // as when its network goes: the connection stays, and nothing comes over it
	CHECK(!Within(2000, [&] { return scene.Rests(); }));
	CHECK(Within(6000, [&] { return scene.Rests(); }) && Within(8000, [&] { return !world.IsTaken(); }));
	CHECK(scene.Times("taken-while-it-flows") == 0 && scene.service.Status().now.step == RunStep::Running);
	End(viewer);
	kill(scene.entry, SIGTERM);
	scene.HasEndedWell();
}

void ServiceEnds(World& world) {
	Scene  scene(world, "service");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000) && Within(5000, [&] { return viewer.Next() && viewer.ShowsTheScreen(); }));
	scene.service.End(false); // as when its program is ended, or put in another one's place
	CHECK(Within(1500, [&] { return scene.Rests(); }));
	scene.HasEndedWell();
	CHECK(Within(3000, [&] { return !viewer.IsConnected(); }));
}

// gamescope is held up in the moment in which the entry is to end, longer than any time that one would wait for it: the player is out at once, and the capture is not let go before gamescope has come to
// rest. (It would find the pause and the loss of its buffers together when it goes on.)
void HeldUp(World& world) {
	Scene  scene(world, "held");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000) && Within(5000, [&] { return viewer.Next() && viewer.ShowsTheScreen(); }));
	kill(scene.gamescope, SIGSTOP);
	kill(scene.entry, SIGTERM);
	CHECK(Within(3000, [&] { return !viewer.IsConnected(); }) && Within(2000, [&] { return scene.service.Status().now.step == RunStep::Nothing; }));
	std::this_thread::sleep_for(std::chrono::microseconds(Capture::CLOSES_US + 1500000));
	CHECK(waitpid(scene.entry, nullptr, WNOHANG) == 0 && world.IsTaken());
	kill(scene.gamescope, SIGCONT);
	scene.HasEndedWell();
}

// Something else that the program waits for hangs: gamescope is told to rest all the same when the app goes, and the program ends when it is told to.
void Stuck(World& world) {
	Scene scene(world, "stuck", {"still"});
	{
		Viewer viewer(scene.port);
		CHECK(viewer.Next(8000));
	}
	CHECK(Within(3000, [&] { return scene.Rests(); }));
	std::ofstream(scene.busy.string() + ".stuck") << "";
	{
		Viewer viewer(scene.port); // nothing has changed: it has to redraw
		CHECK(viewer.Next(8000));
		std::this_thread::sleep_for(std::chrono::milliseconds(500)); // (until it redraws)
	}
	CHECK(Within(3000, [&] { return scene.Rests() && scene.Times("flows") == 2; }));
	kill(scene.entry, SIGTERM);
	int status = 0;
	CHECK(Within(15000, [&] { return waitpid(scene.entry, &status, WNOHANG) == scene.entry; }));
	scene.entry = -1;
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1 && scene.Times("taken-at-rest") > 0 && scene.Times("taken-while-it-flows") == 0);
}

// The graphics card is late with one picture: the app keeps the last whole one, and none that is half drawn comes, neither then nor later.
void SlowCard(World& world) {
	Scene  scene(world, "slow");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000) && Within(5000, [&] { return viewer.Next() && viewer.ShowsTheScreen(); }));
	if (scene.Drawers() == 0) {
		std::printf("  not forced: a graphics card draws\n");
		return;
	}
	viewer.longest_us = 0;
	const int before  = viewer.pictures;
	CHECK(Hold(scene.entry, "llvmpipe") > 0);
	CHECK(Within(10000, [&] { return viewer.Next() && viewer.pictures > before + 100; }));
	std::printf("  %d pictures, %d wrong, the longest wait %.2f s\n", viewer.pictures, viewer.wrong, static_cast<double>(viewer.longest_us) / 1e6);
	CHECK(viewer.longest_us > 1000000 && viewer.wrong == 0 && viewer.IsConnected());
	// And one is told to end while a picture is late.
	CHECK(Hold(scene.entry, "llvmpipe") > 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	kill(scene.entry, SIGTERM);
	scene.HasEndedWell();
}

// The card never gets on: the app is told after 3 s, and the program goes all the same, once gamescope is at rest.
void DeadCard(World& world) {
	Scene  scene(world, "dead");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000) && Within(5000, [&] { return viewer.Next() && viewer.ShowsTheScreen(); }));
	if (scene.Drawers() == 0) {
		std::printf("  not forced: a graphics card draws\n");
		return;
	}
	const auto from = NowUs();
	CHECK(Hold(scene.entry, "llvmpipe", 60000) > 0);
	CHECK(Within(6000, [&] { return !viewer.IsConnected(); }));
	std::printf("  sent away after %.2f s\n", static_cast<double>(NowUs() - from) / 1e6);
	CHECK(NowUs() - from > 2500000 && std::strcmp(viewer.session.Status().note.data(), "No pictures") == 0);
	scene.HasSaid(RunEnd::Stopped, "No pictures");
	int status = 0;
	CHECK(Within(30000, [&] { return waitpid(scene.entry, &status, WNOHANG) == scene.entry; }) && NowUs() - from < 55000000);
	scene.entry = -1;
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1 && scene.Times("taken-at-rest") > 0 && scene.Times("taken-while-it-flows") == 0 && viewer.wrong == 0);
}

// It is switched off while its loop hangs and gamescope as well: the app, its pads and the sound are out at once all the same. The program goes when gamescope has come to rest, and not before.
void OffWhileItHangs(World& world) {
	Scene  scene(world, "hangs");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000));
	viewer.session.Pads().Describe(Pad(0));
	viewer.session.Pads().State(0, {});
	CHECK(Within(3000, [&] { return Read(scene.pads).find("made") != std::string::npos && world.IsHeard(); }));
	kill(scene.gamescope, SIGSTOP);
	CHECK(HoldOne(scene.entry, scene.entry, 60000)); // the thread that the program began with
	fs::remove(scene.choice);
	CHECK(Within(1000, [&] { return Read(scene.pads).find("gone") != std::string::npos; }));
	CHECK(Within(1000, [&] { return !viewer.IsConnected() && !world.IsHeard(); }) && std::strcmp(viewer.session.Status().note.data(), "Switched off") == 0);
	std::this_thread::sleep_for(std::chrono::milliseconds(6000));
	CHECK(waitpid(scene.entry, nullptr, WNOHANG) == 0 && world.IsTaken());
	kill(scene.gamescope, SIGCONT);
	int status = 0;
	CHECK(Within(20000, [&] { return waitpid(scene.entry, &status, WNOHANG) == scene.entry; }));
	scene.entry = -1;
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1 && scene.Times("taken-at-rest") > 0 && scene.Times("taken-while-it-flows") == 0);
}

// Somebody else takes gamescope's pictures all the time, as Steam does for a recording: the entry can be opened again and again, and ends soon each time.
void BesideARecording(World& world) {
	Scene       scene(world, "recording");
	const pid_t other = Start({world.self, "consumer"});
	CHECK(Within(5000, [&] { return scene.Times("flows") == 1; }));
	for (int i = 0; i < 2; i++) {
		if (i != 0) {
			scene.Begin();
		}
		{
			Viewer viewer(scene.port);
			CHECK(viewer.Next(8000) && Within(5000, [&] { return viewer.Next() && viewer.ShowsTheScreen(); }));
			kill(scene.entry, SIGTERM);
		}
		int status = 0;
		CHECK(Within(4000, [&] { return waitpid(scene.entry, &status, WNOHANG) == scene.entry; }) && WIFEXITED(status) && WEXITSTATUS(status) == 0);
		scene.entry = -1;
		CHECK(scene.Times("taken") == 0 && scene.Times("rests") == 0 && scene.Times("flows") == 1);
		CHECK(Within(2000, [&] { return scene.service.Status().now.step == RunStep::Nothing; }));
	}
	End(other);
}

// A title begins at the machine: the pads are gone within a moment, long before a title's program is there, and gamescope is left as it has to be.
void TitleComes(World& world) {
	Scene  scene(world, "title");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000));
	viewer.session.Pads().Describe(Pad(0));
	viewer.session.Pads().State(0, {});
	CHECK(Within(3000, [&] { return Read(scene.pads).find("made") != std::string::npos; }));
	const bool draws     = scene.Drawers() != 0;
	scene.sleeps         = false; // or the capture may close, as it should, before a slow machine has looked at the order
	const auto began     = NowUs();
	scene.machine.begins = "MADE00001";
	CHECK(Within(400, [&] { return Read(scene.pads).find("gone") != std::string::npos; })); // (the program itself is there for more than a second yet)
	std::printf("  pads gone after %.0f ms\n", static_cast<double>(NowUs() - began) / 1000.0);
	CHECK(Within(500, [&] { return scene.Rests(); }));
	CHECK(!draws || Within(2000, [&] { return scene.Drawers() == 0; })); // the memory is the title's at once,
	CHECK(world.IsTaken());                                              // and does not wait for gamescope, which has not got its buffers back
	scene.sleeps = true;
	CHECK(Within(3000, [&] { return !viewer.IsConnected(); }));
	const auto now = scene.service.Status().now;
	CHECK(now.step == RunStep::Starting && std::strcmp(now.title.data(), "MADE00001") == 0 && !now.last);
	scene.HasEndedWell();
}

// A screen on which nothing moves: this gamescope, as the real one, makes a picture of it for the first one who looks, and never again. Everybody gets one: who is back before the capture has closed,
// with gamescope's buffers there or gone, and who comes after that.
void StandsStill(World& world) {
	Scene      scene(world, "still", {"still"});
	const auto sees = [&] {
		Viewer viewer(scene.port);
		return viewer.Next(5000) && Within(3000, [&] { return viewer.ShowsTheScreen() || (viewer.Next() && false); });
	};
	CHECK(sees());
	CHECK(Within(1500, [&] { return scene.Rests(); }));
	CHECK(world.IsTaken());
	CHECK(sees());
	CHECK(Within(4000, [&] { return scene.Times("taken-at-rest") != 0; }));
	CHECK(world.IsTaken());
	CHECK(sees());
	CHECK(Within(9000, [&] { return !world.IsTaken(); }));
	CHECK(sees());
	kill(scene.entry, SIGTERM);
	scene.HasEndedWell();
}

// Whoever sits at the machine knows of it, or there is nothing: the sign is there before the first pad (HasEndedWell), and where it cannot be written nobody gets in.
void Unannounced(World& world) {
	Scene scene(world, "unannounced");
	fs::create_directory(scene.busy.string() + ".seen");
	Viewer viewer(scene.port);
	(void)viewer.Plug(0); // (it may be sent away before that)
	CHECK(!viewer.Next(1500));
	scene.HasEndedWell();
	scene.HasSaid(RunEnd::Stopped, "Not announced");
	CHECK(scene.Times("agreed") == 0 && Read(scene.pads).empty() && std::strcmp(viewer.session.Status().note.data(), "Not announced") == 0);
}

// This machine lets nobody make a pad: said, and not a screen where no button does anything.
void NoPads(World& world) {
	Scene scene(world, "nopads");
	std::ofstream(scene.busy.string() + ".no-pads") << "";
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000) && !Within(700, [&] { return !viewer.Next(100); })); // (nobody has asked for one yet)
	viewer.session.Pads().Describe(Pad(0));
	viewer.session.Pads().State(0, {});
	CHECK(Within(1500, [&] { return !viewer.IsConnected(); }));
	scene.HasEndedWell();
	scene.HasSaid(RunEnd::Stopped, "No controllers");
}

// The app knows the screen's size before anything is taken. And a gamescope that offers something else again and again is not run after for ever.
void OtherPictures(World& world) {
	Scene  scene(world, "other", {"one"});
	Viewer viewer(scene.port, 1920, 1080);
	CHECK(Within(3000, [&] { return viewer.IsConnected(); }));
	const auto agreed = viewer.session.Status().agreed;
	CHECK(agreed.width == 640 && agreed.height == 360);
	CHECK(viewer.Next(8000));
	for (int i = 1; i <= 3; i++) {
		const int before = scene.Times("agreed");
		kill(scene.gamescope, SIGUSR1);
		CHECK(Within(6000, [&] { return scene.Times("agreed") > before && viewer.Next(); }));
	}
	CHECK(scene.Times("agreed hdr") == 2);
	kill(scene.gamescope, SIGUSR1);
	CHECK(Within(4000, [&] { return !viewer.IsConnected(); }));
	scene.HasEnded(); // (this gamescope takes its buffers back itself, whatever flows)
	scene.HasSaid(RunEnd::Stopped, "No pictures");
}

// The machine is busy: one that runs ends and says why, and one that is begun then takes nothing at all.
void Busy(World& world) {
	Scene  scene(world, "busy");
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000));
	std::ofstream(scene.busy) << "";
	const pid_t holder = Start({world.self, "holder", scene.busy.string()});
	CHECK(Within(1500, [&] { return scene.Rests(); }));
	scene.HasEndedWell();
	scene.HasSaid(RunEnd::Stopped, "System busy");

	const int agreed = scene.Times("agreed"), flows = scene.Times("flows");
	scene.entry      = Start({world.self, "entry", (world.folder / "title").string(), scene.busy.string(), scene.pads.string()});
	Viewer other(scene.port);
	CHECK(!other.Next(1500));
	scene.HasEndedWell();
	CHECK(scene.Times("agreed") == agreed && scene.Times("flows") == flows);
	End(holder);

	// The sign comes in the moment before an app does: it is looked at once more right before anything is taken.
	CHECK(Within(1000, [&] { return !IsBusy(scene.busy); }));
	scene.Begin();
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	const pid_t late = Start({world.self, "holder", scene.busy.string()});
	CHECK(Within(1000, [&] { return IsBusy(scene.busy); }));
	Viewer quick(scene.port);
	CHECK(!quick.Next(1000));
	scene.HasEndedWell();
	CHECK(scene.Times("agreed") == agreed && scene.Times("flows") == flows);
	End(late);
}

// Who is in there can start everything: a device that may not start titles is not let in, by the service nor, should that be mistaken, by the entry. And it does not stay when that right is taken from it.
// An app that is not paired and came by the service's secret is not let in by the entry (the service lets it do all).
void WhoMay(World& world) {
	Scene      scene(world, "may", {}, true);
	const auto refused = [&](KytyLink::Problem how, const KytyLink::Introduction& by) {
		Viewer     viewer(scene.port, 640, 360, by);
		const auto is = [&] { return viewer.session.Status().problem == how && std::strcmp(viewer.session.Status().note.data(), "Not allowed") == 0; };
		return Within(3000, is) && !viewer.Next(500);
	};
	scene.machine.may = false;
	CHECK(refused(KytyLink::Problem::NotStarted, scene.Paired()));
	scene.machine.may = true;
	std::ofstream(scene.may_not) << ""; // the service has not heard of it yet
	CHECK(refused(KytyLink::Problem::Ended, scene.Paired())); // (it was in there for a moment, without a picture)
	fs::remove(scene.may_not);
	CHECK(refused(KytyLink::Problem::Ended, Secret()));
	CHECK(scene.Times("agreed") == 0 && Read(scene.pads).empty() && !IsBusy(scene.busy.string() + ".seen") && scene.service.Status().now.step == RunStep::Running); // nothing was taken, and it waits for one that may

	Viewer viewer(scene.port, 640, 360, scene.Paired());
	CHECK(viewer.Next(8000) && Read(scene.busy.string() + ".seen") == std::string(KytyLink::TextOf(scene.device.Shown()).data()) + "\n");
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	CHECK(viewer.Next());
	scene.machine.may = false;
	CHECK(Within(1500, [&] { return scene.Rests(); }) && Within(1000, [&] { return !viewer.IsConnected(); }));
	scene.HasEndedWell();
	CHECK(Within(2000, [&] { const auto now = scene.service.Status().now; return now.last && now.last->why == RunEnd::Stopped && std::strcmp(now.last->text.data(), "Not allowed") == 0; }));
}

// The machine's switch is turned off while somebody looks: he is out at once, and hears why. The same when nobody looks, and who comes then sees nothing.
void SwitchedOff(World& world) {
	Scene      scene(world, "off");
	const auto ends = [&] {
		scene.HasEndedWell();
		CHECK(Within(2000, [&] { const auto now = scene.service.Status().now; return now.last && now.last->why == RunEnd::Stopped && std::strcmp(now.last->text.data(), "Switched off") == 0; }));
	};
	{
		Viewer viewer(scene.port);
		CHECK(viewer.Next(8000));
		viewer.session.Pads().Describe(Pad(0));
		viewer.session.Pads().State(0, {});
		CHECK(Within(3000, [&] { return Read(scene.pads).find("made") != std::string::npos; }));
		fs::remove(scene.choice); // as the plugin does it
		CHECK(Within(1000, [&] { return scene.Rests() && Read(scene.pads).find("gone") != std::string::npos && !scene.IsSeen(); }) && Within(1000, [&] { return !viewer.IsConnected(); }));
		ends();
	}
	std::ofstream(scene.choice) << "on\n";
	scene.Begin();
	std::this_thread::sleep_for(std::chrono::milliseconds(600));
	const int flows = scene.Times("flows");
	std::ofstream(scene.choice) << "off\n"; // any other word is off, too
	Viewer late(scene.port);
	CHECK(!late.Next(1500) && scene.Times("flows") == flows);
	ends();
}

// gamescope goes: that is said, and nobody waits for anything. Without a service, or beside a title, there is no entry.
void NothingThere(World& world) {
	Scene  scene(world, "gone");
	CHECK(Wait(Start({world.self, "entry", (world.folder / "none").string(), scene.busy.string(), scene.pads.string()})) == 1);
	CHECK(Wait(Start({world.self, "entry", (world.folder / "title").string(), scene.busy.string(), scene.pads.string()})) == 1); // one is there already
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000));
	kill(scene.gamescope, SIGKILL);
	int status = 0;
	CHECK(Within(3000, [&] { return waitpid(scene.entry, &status, WNOHANG) == scene.entry; }) && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	scene.entry = -1;
	scene.HasSaid(RunEnd::Stopped, "No screen");
	CHECK(Wait(Start({"env", "VK_DRIVER_FILES=/nowhere", "VK_ICD_FILENAMES=/nowhere", world.self, "blind"})) == 0);
}

} // namespace

// Whose pads are whose is Steam's own matter. So there is no player 2 to choose and nobody can only watch: who wants that is told, and none of his presses comes to Steam. Who has got in as a
// player and wants it then is told as well.
void NoPlayers(World& world) {
	Scene      scene(world, "players");
	const auto is = [](Viewer& viewer, const char* note) { return viewer.session.Status().problem == KytyLink::Problem::NotStarted && std::strcmp(viewer.session.Status().note.data(), note) == 0; };
	for (const uint8_t player: {uint8_t {0}, uint8_t {2}}) {
		Viewer viewer(scene.port, 640, 360, Secret(), player);
		CHECK(Within(3000, [&] { return is(viewer, player == 0 ? "No watching" : "No player 2"); }));
	}
	CHECK(scene.Times("agreed") == 0 && Read(scene.pads).empty());
	const auto now = scene.service.Status().now;
	CHECK(now.step == RunStep::Running && now.second == KytyLink::PlaceTwo::NotOffered && !now.watch); // (so an app does not offer it in the first place)
	Viewer viewer(scene.port);
	CHECK(viewer.Next(8000));
	viewer.session.Wish({.width = 640, .height = 360, .most_packets = 4000, .player = 0});
	CHECK(Within(3000, [&] { return is(viewer, "No watching"); }) && Within(1500, [&] { return scene.Rests(); }) && Read(scene.pads).empty());
}

int main(int count, char** words) {
	if (count >= 3 && std::strcmp(words[1], "gamescope") == 0) {
		return MadeUp(words[2], {words + 3, words + count}).Run();
	}
	if (count == 2 && std::strcmp(words[1], "consumer") == 0) {
		return Consumer();
	}
	if (count == 2 && std::strcmp(words[1], "player") == 0) {
		return Player();
	}
	if (count == 5 && std::strcmp(words[1], "entry") == 0) {
		return Entry(words + 2);
	}
	if (count == 4 && std::strcmp(words[1], "viewer") == 0) {
		return LonelyViewer(static_cast<uint16_t>(std::atoi(words[2])), words[3]);
	}
	if (count == 2 && std::strcmp(words[1], "blind") == 0) { // without a graphics card
		ScreenCoder coder;
		std::string why;
		return !coder.Begin(why) && why == "No graphics" ? 0 : 1;
	}
	if (count == 3 && std::strcmp(words[1], "holder") == 0) {
		return flock(open(words[2], O_RDONLY | O_CLOEXEC), LOCK_EX) == 0 ? pause() : 1;
	}
	unsigned part = 1, parts = 1;
	const char* const only = count == 2 && std::sscanf(words[1], "%u/%u", &part, &parts) != 2 ? words[1] : nullptr;
	World world;
	{
		ScreenCoder coder;
		std::string why;
		const bool  can = coder.Begin(why);
		coder.End();
		if (!world.Begin() || !can) {
			std::printf("LinkSteamEntryTests: skipped: %s: no Vulkan graphics+compute device meeting the test requirements\n", can ? "PipeWire's programs are not here" : why.c_str());
			world.End();
			return 134;
		}
	}
	unsigned   turn = 0;
	const auto run  = [&](const char* what, auto&& test) {
		if (only != nullptr ? std::strcmp(only, what) != 0 : turn++ % parts != part - 1) {
			return;
		}
		const auto began = NowUs();
		test(world);
		std::printf("%s: %.1f s\n", what, static_cast<double>(NowUs() - began) / 1e6);
		std::fflush(stdout);
	};
	run("there and back", ThereAndBack);
	run("sound", Sound);
	run("vanishes", AppVanishes);
	run("service", ServiceEnds);
	run("title", TitleComes);
	run("held up", HeldUp);
	run("slow card", SlowCard);
	run("dead card", DeadCard);
	run("off while it hangs", OffWhileItHangs);
	run("stuck", Stuck);
	run("beside a recording", BesideARecording);
	run("busy", Busy);
	run("nothing there", NothingThere);
	run("switched off", SwitchedOff);
	run("who may", WhoMay);
	run("stands still", StandsStill);
	run("unannounced", Unannounced);
	run("no pads", NoPads);
	run("no players", NoPlayers);
	run("other pictures", OtherPictures);
	world.End();
	std::printf("LinkSteamEntryTests: all passed\n");
	return 0;
}
