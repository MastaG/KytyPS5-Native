// What KytyLink's end decides without a GPU (graphics/presentation/link): switches, sizes, speed, where it listens, its secret, who is paired and may ask, the headset's
// controllers, and the menu on its way to an app of the library's own, over this machine's loopback.
#include "graphics/presentation/link/appPad.h"
#include "graphics/presentation/link/atService.h"
#include "graphics/presentation/link/control.h"
#include "graphics/presentation/link/devices.h"
#include "graphics/presentation/link/dueTimes.h"
#include "graphics/presentation/link/headset.h"
#include "graphics/presentation/link/homeAddress.h"
#include "graphics/presentation/link/overlayEnd.h"
#include "graphics/presentation/link/pairing.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/link/sizes.h"
#include "graphics/presentation/link/sound.h"
#include "graphics/presentation/linkFigures.h"
#include "graphics/presentation/linkStatus.h"
#include "session/appPairing.h"
#include "session/appSession.h"
#include "session/calendar.h"
#include "session/hostSession.h"
#include "session/linkService.h"
#include "sideBySide.h"
#include "transport/sleeper.h"
#include "libs/headsetPad.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <utility>

using namespace Libs::Link;

// What is said on the TV (systemOverlay.cpp).
static std::mutex  g_messages_mutex;
static std::string g_messages;
namespace Libs::Graphics {
void NotifySystemMessage(std::string_view title, std::string_view text) {
	std::lock_guard lock(g_messages_mutex);
	g_messages += std::string(title) + "|" + std::string(text) + "\n";
}
} // namespace Libs::Graphics

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("LinkTests.cpp:%d: failed: %s\n", __LINE__, #x);                                               \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

template <typename Is>
bool Within(int ms, Is is) {
	for (const auto end = KytyLink::NowUs() + static_cast<uint64_t>(ms) * 1000; KytyLink::NowUs() < end;) {
		if (is()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return is();
}

void Switches() {
	const auto with = [](std::map<std::string, std::string> env) {
		return SettingsFrom([env](const char* name) -> const char* {
			const auto it = env.find(name);
			return it != env.end() ? it->second.c_str() : nullptr;
		});
	};
	CHECK(!with({}).on && !with({{"KYTY_KYTYLINK", "0"}}).on && !with({{"KYTY_KYTYLINK", ""}}).on && !with({{"KYTY_KYTYLINK", "yes"}}).on);
	auto s = with({{"KYTY_KYTYLINK", "1"}, {"HOME", "/home/x"}});
	CHECK(s.fine && with({{"KYTY_KYTYLINK_BITS", "10"}}).fine && !with({{"KYTY_KYTYLINK_BITS", "8"}}).fine && with({{"KYTY_KYTYLINK_BITS", ""}}).fine);
	CHECK(s.on && s.due && s.sound && !s.surround && s.menu && s.eyes && s.pads && s.hdr && s.port == 47800 && s.at.empty() && s.folder == "/home/x/.config/KytyPS5-Native/kytylink.d");
	s = with({{"KYTY_KYTYLINK", "1"}, {"KYTY_KYTYLINK_SOUND", "0"}, {"KYTY_KYTYLINK_MENU", "0"}, {"KYTY_KYTYLINK_EYES", "0"}, {"KYTY_KYTYLINK_PADS", "0"}, {"KYTY_KYTYLINK_HDR", "0"}, {"KYTY_KYTYLINK_RATE", "0"}, {"KYTY_KYTYLINK_COLOUR", "0"}, {"KYTY_KYTYLINK_DUE", "0"}, {"KYTY_KYTYLINK_BITS", "8"}, {"KYTY_KYTYLINK_PASS", "1"}, {"KYTY_KYTYLINK_PORT", "50000"}, {"XDG_CONFIG_HOME", "/c"}});
	CHECK(s.on && !s.sound && !s.menu && !s.eyes && !s.pads && !s.hdr && !s.rate && !s.colour && !s.due && !s.fine && s.by_pass && s.port == 50000 && s.folder == "/c/KytyPS5-Native/kytylink.d");
	CHECK(s.secret.empty() && s.tells_at.empty() && !s.surround && !with({{"KYTY_KYTYLINK_SURROUND", "0"}}).surround && with({{"KYTY_KYTYLINK_SURROUND", "1"}}).surround);
	s = with({{"KYTY_KYTYLINK_SECRET", "/a/b"}, {"KYTY_KYTYLINK_TELLS_AT", "127.0.0.1:5"}});
	CHECK(s.secret == "/a/b" && s.tells_at == "127.0.0.1:5" && s.service && !s.goes_on);
	s = with({{"KYTY_KYTYLINK_SERVICE", "0"}, {"KYTY_KYTYLINK_GOES_ON", "1"}});
	CHECK(!s.service && s.goes_on);
	for (const char* port: {"80", "70000", "x", "50000x"}) { // none that it could have
		CHECK(with({{"KYTY_KYTYLINK_PORT", port}}).wrong == std::string("KYTY_KYTYLINK_PORT=") + port + ": no port from 1024 to 65535");
	}
	CHECK(s.wrong.empty() && with({{"KYTY_KYTYLINK_PORT", "1024"}}).wrong.empty() && with({{"KYTY_KYTYLINK_PORT", ""}}).wrong.empty());
}

// A frame's time is the first one after it was taken for the app, and that of no other frame.
void WhenDue() {
	DueTimes due;
	CHECK(!due.Of(0) && !due.Of(5) && !due.Of(DueTimes::ROOM));
	due.Note(5, 0x700000010u);
	due.Note(5, 0x700000020u); // drawn once more
	CHECK(due.Of(5) == 0x10u && !due.Of(5 + DueTimes::ROOM) && !due.Of(6));
	due.Forget(5);
	CHECK(!due.Of(5));
	due.Note(5, 0x30);
	CHECK(due.Of(5) == 0x30u);
	due.Note(5 + DueTimes::ROOM, 0x40);
	CHECK(!due.Of(5) && due.Of(5 + DueTimes::ROOM) == 0x40u);
}

void HowLarge() {
	const Size title {3840, 2160};
	CHECK((FitInside(title, title, false) == title));
	CHECK((FitInside(title, {1280, 800}, false) == Size {1280, 720})); // in its own shape
	CHECK((FitInside(title, {2000, 1000}, false) == Size {1776, 1000}));
	CHECK((FitInside({1280, 720}, title, false) == Size {1280, 720})); // never larger than it is
	CHECK((FitInside({1281, 721}, title, false) == Size {1281, 721}));
	CHECK((FitInside({}, title, false) == Size {}) && (FitInside(title, {}, false) == Size {}));
	const auto eyes = FitInside({4800, 2040}, {3000, 2000}, true);
	CHECK(eyes.width % 4 == 0 && eyes.height % 2 == 0 && eyes.width == 3000 && eyes.height == 1274);
	for (uint32_t w = 1; w < 5000; w += 37) { // whatever comes, it fits and there is something of it
		for (const Size room: {Size {16, 16}, Size {1280, 800}, Size {4096, 16}}) {
			const auto fit = FitInside({w, 5001 - w}, room, true);
			CHECK(fit.width > 0 && fit.height > 0 && fit.width <= room.width && fit.height <= room.height);
		}
	}
	CHECK((RoundedUp({4801, 2039}, true) == Size {4804, 2040}) && (RoundedUp({1921, 1081}, false) == Size {1922, 1082}));
	CHECK(Taps(1920, 1920) == 1 && Taps(1280, 1920) == 1 && Taps(1921, 1920) == 2 && Taps(3840, 1280) == 3 && Taps(3840, 1281) == 3 && Taps(8000, 100) == 8);
	// No memory for what an app wanted: less than that is offered, whatever the title has.
	MostSize most;
	CHECK((most.Of(title, false) == title) && most.Refused({320, 180}) && (most.Of(title, false) == Size {240, 134}));
	CHECK(most.Refused({240, 134}) && most.Refused({180, 100}) && !most.Refused({134, 74})); // no picture is better
	most = {};
	CHECK(most.Refused({1280, 720}));
	most.Made();
	CHECK((most.Of(title, false) == Size {960, 540}) && (most.Of({640, 360}, false) == Size {640, 360}) && most.Refused({960, 540}) && most.Refused({720, 404}) && !most.Refused({540, 303}));
}

void HowOften() {
	const auto at = [](PictureRate& r, uint32_t per_second, double seconds, uint64_t& now) {
		for (uint32_t i = 0; i < static_cast<uint32_t>(per_second * seconds); i++) {
			now += 1000000 / per_second;
			r.Step(now);
		}
		return r.Rate();
	};
	uint64_t now = 5000000;
	for (const uint32_t rate: {30u, 45u, 60u}) { // each one there soon
		PictureRate r;
		CHECK(at(r, rate, 6, now) == 60000);
	}
	{ // a little more than a rate is the next one, for no more than the rate goes out; what a steady one of 60 is counted as is still 60, also when its pictures come some ms early or late
		PictureRate little, steady;
		CHECK(at(little, 61, 5, now) == 72000);
		now += 10000000;
		for (uint32_t i = 0; i < 6000; i++) {
			now += 16667;
			CHECK(steady.Step(now + (i * 7919u) % 13u * 500u) == 60000); // up to 6 ms
		}
	}
	PictureRate r;
	CHECK(at(r, 120, 1, now) == 60000 && at(r, 120, 2, now) == 120000);
	CHECK(at(r, 60, 2.5, now) == 120000 && at(r, 60, 4, now) == 60000); // (a slow scene alone does not count)
	CHECK(at(r, 90, 5, now) == 90000);
	now += 10000000; // it loads
	CHECK(r.Step(now) == 90000 && at(r, 90, 5, now) == 90000);
}

// The last frame for an app that has not got it: at once, then ten times a second at the most until it is taken.
// Pictures that wait for the coder: each has its turn, and only when the coder is behind the older ones are passed over.
void InTurn() {
	Waiting<4>    waiting;
	std::set<int> finished;
	std::vector<int> lost;
	const auto    next = [&](int image, uint32_t passed) {
        const auto turn = waiting.Next([&](int i) { return finished.contains(i); });
        lost.assign(turn.lost.begin(), turn.lost.begin() + turn.passed);
        return turn.image == image && turn.passed == passed;
	};
	CHECK(waiting.IsEmpty() && next(-1, 0) && !waiting.Has(0));
	for (const int image: {2, 0, 3}) { // the GPU is three behind
		waiting.Add(image);
	}
	CHECK(waiting.Has(2) && waiting.Has(0) && waiting.Has(3) && !waiting.Has(1));
	CHECK(next(2, 0) && !waiting.Has(2)); // to be waited for
	finished = {0, 1, 2, 3};
	CHECK(next(0, 0) && next(3, 0) && waiting.IsEmpty()); // both are ready, and there is room: one after the other
	for (const int image: {0, 1, 2}) { // no image is left but the one that is drawn next
		waiting.Add(image);
	}
	CHECK(next(2, 2) && waiting.IsEmpty() && lost == (std::vector<int> {0, 1}));
	finished = {0, 1};
	for (const int image: {0, 1, 2}) {
		waiting.Add(image);
	}
	CHECK(next(1, 1) && waiting.Has(2) && next(2, 0) && next(-1, 0));
	waiting.Add(3);
	waiting.Clear();
	CHECK(waiting.IsEmpty() && !waiting.Has(3) && waiting.First() == -1);
	// Some are not to come any more: only those before the one that is named, and only those that are said to be gone.
	const auto fill = [&] {
		waiting.Clear();
		for (const int image: {3, 1, 0}) {
			waiting.Add(image);
		}
	};
	const auto odd = [](int i) { return i % 2 == 1; };
	fill();
	waiting.Drop(1, odd);
	CHECK(waiting.First() == 1 && waiting.Has(0) && !waiting.Has(3));
	fill();
	waiting.Drop(3, odd);
	CHECK(waiting.First() == 3 && waiting.Has(1) && waiting.Has(0));
	fill();
	waiting.Drop(-1, odd);
	CHECK(waiting.First() == 0 && !waiting.Has(1) && !waiting.Has(3));
}

void AskedAgain() {
	FrameWish wish;
	CHECK(!wish.Is(5000000));
	wish.Again();
	int asked = 0;
	for (uint64_t now = 5000000; now < 6000000; now += 16667) { // a second of refreshes, and a network that takes nothing
		if (wish.Is(now)) {
			asked++;
			wish.Refused(now);
			wish.Again();
		}
	}
	CHECK(asked >= 8 && asked <= 10);
	wish.Refused(6000000);
	CHECK(!wish.Is(6099999) && wish.Is(6100000));
	wish.Refused(6100000);
	wish.Wish(); // (there are images of another size now)
	CHECK(wish.Is(6100001));
	wish.Over();
	CHECK(!wish.Is(9000000));
}

void Where() {
	const auto card = [](const char* name, const char* address, bool leads, bool up = true, bool tunnel = false) {
		Card c {.name = name, .up = up, .leads = leads, .tunnel = tunnel};
		CHECK(KytyLink::ReadAddress(address, c.address));
		c.address.port = 0;
		return c;
	};
	const auto text = [](const KytyLink::Address& a) { return std::string(a.family != KytyLink::Family::None ? KytyLink::AddressText(a).data() : "-"); };
	for (const char* home: {"10.0.0.1:1", "172.16.0.1:1", "172.31.255.1:1", "192.168.1.5:1", "169.254.3.3:1", "[fd00::1]:1", "[fe80::1%2]:1"}) {
		CHECK(IsHome(card("", home, false).address));
	}
	for (const char* other: {"8.8.8.8:1", "172.15.0.1:1", "172.32.0.1:1", "192.169.1.5:1", "169.253.0.1:1", "100.64.0.1:1", "[2001:db8::1]:1", "[::1]:1"}) {
		CHECK(!IsHome(card("", other, false).address));
	}
	CHECK(!IsHome({}));
	std::vector<Card> cards {card("docker0", "172.17.0.1:1", false), card("eth0", "192.168.1.5:1", true), card("eth0", "[fe80::5%2]:1", true), card("eth0", "[2001:db8::5]:1", true),
	                         card("wlan0", "192.168.1.9:1", false, false), card("vpn0", "10.8.0.2:1", true, true, true)};
	auto              doors = ChooseHome(cards, 47800);
	CHECK(text(doors[0]) == "192.168.1.5:47800" && text(doors[1]) == "[fe80::5%2]:47800");
	cards.push_back(card("eth0", "[fd12::5]:1", true)); // better than one that needs the card's number
	CHECK(text(ChooseHome(cards, 47800)[1]) == "[fd12::5]:47800");
	cards = {card("eth0", "8.8.4.4:1", true), card("eth0", "[2001:db8::5]:1", true)}; // a machine in the open
	doors = ChooseHome(cards, 47800);
	CHECK(doors[0].family == KytyLink::Family::None && doors[1].family == KytyLink::Family::None);
	(void)HomeAddresses(47800); // (this machine's: whatever they are)
	// While a title runs: a door stays where it is as long as that address is there, and is missed where there could be one.
	const auto wired = card("eth0", "192.168.1.5:1", true), second = card("wlan0", "192.168.1.9:1", true), six = card("eth0", "[fd12::5]:1", true), link = card("eth0", "[fe80::5%2]:1", true);
	const auto right = [&](const std::vector<Card>& then, const std::vector<Card>& now) { return StillRight(ChooseHome(then, 47800), now); };
	CHECK(right({wired, six}, {wired, six}) && right({wired}, {second, wired}) && right({}, {}) && right({wired}, {wired, card("eth0", "[2001:db8::5]:1", true)}));
	CHECK(right({wired, link}, {wired, link, six})); // (a better one)
	CHECK(!right({wired}, {second}) && !right({wired}, {}) && !right({wired}, {card("eth0", "192.168.1.5:1", true, false)}) && !right({wired}, {wired, six}) && !right({}, {wired}));
	CHECK(!right({wired, six}, {wired}) && !right({link}, {card("eth0", "[fe80::5%3]:1", true)}));
	const int watch = WatchHome();
	CHECK(watch >= 0);
	TakeHomeNews(watch); // (does not wait for any)
	close(watch);
	// Only at one, which is written with brackets or without.
	CHECK(text(OnlyAt("127.0.0.1", 5000)[0]) == "127.0.0.1:5000" && text(OnlyAt("127.0.0.1", 5000)[1]) == "-");
	CHECK(text(OnlyAt("::1", 5000)[1]) == "[::1]:5000" && text(OnlyAt("[::1]", 5000)[1]) == "[::1]:5000" && text(OnlyAt("::1", 5000)[0]) == "-");
	for (const char* none: {"home", "127.0.0", "127.0.0.1:80", "[::1", ":"}) {
		CHECK(text(OnlyAt(none, 5000)[0]) == "-" && text(OnlyAt(none, 5000)[1]) == "-");
	}
}

// A folder of its own for each test, which is not there yet.
Settings Alone(const char* name) {
	Settings s;
	s.folder = (std::filesystem::temp_directory_path() / ("link-tests-" + std::to_string(getpid())) / name / "kytylink.d").string();
	std::filesystem::remove_all(std::filesystem::path(s.folder).parent_path());
	return s;
}

unsigned Mode(const std::filesystem::path& p) {
	return static_cast<unsigned>(std::filesystem::status(p).permissions()) & 0777u;
}

// The way in for tests: only by a file that somebody has made.
void Secret() {
	namespace fs = std::filesystem;
	auto                    settings = Alone("secret");
	const fs::path          folder = settings.folder, file = folder / "secret", other = folder / "other";
	const std::string       digits(64, 'a');
	KytyLink::SessionSecret secret;
	std::string             why;
	CHECK(ReadSecret(settings, secret, why) && !secret.Is() && why.empty() && !fs::exists(folder)); // nothing is made
	fs::create_directories(folder);
	const auto put = [&digits](const fs::path& at) {
		std::ofstream(at) << digits << "\n";
		fs::permissions(at, fs::perms::owner_read | fs::perms::owner_write);
	};
	put(file);
	CHECK(ReadSecret(settings, secret, why) && secret.Is());
	fs::permissions(file, fs::perms::group_read, fs::perm_options::add);
	CHECK(!ReadSecret(settings, secret, why) && !secret.Is() && why.starts_with(file.string() + ": ") && why.find(digits) == std::string::npos);
	settings.secret = other.string(); // the one that the environment names, and only that. It has to be there
	why.clear();
	CHECK(!ReadSecret(settings, secret, why) && !secret.Is() && why.starts_with(other.string() + ": "));
	put(other);
	CHECK(ReadSecret(settings, secret, why) && secret.Is());
	fs::remove_all(folder.parent_path());
}

// The word on the performance overlay for what keeps the title from being smooth at the app.
void WhoIsToBlame() {
	using enum Limit;
	using Short = Figures::Short;
	CHECK(LimitRule::OwnRate(59.9, 60) == 60 && LimitRule::OwnRate(45, 60) == 60 && LimitRule::OwnRate(30.2, 60) == 30 && LimitRule::OwnRate(28, 60) == 30 && LimitRule::OwnRate(40, 120) == 40 &&
	      LimitRule::OwnRate(14, 60) == 15 && LimitRule::OwnRate(200, 60) == 60);
	const auto step = [](LimitRule& rule, const Figures& f, double fps = 60, int seconds = 1) {
		Limit limit = None;
		for (int i = 0; i < seconds; i++) {
			limit = rule.Step(f, fps, 60);
		}
		return limit;
	};
	const Figures well {.quality = 100};
	Figures       weak = well, slow = well, busy = well, late = well, full = well;
	weak.dropped.left_out = 2;
	weak.dropped.lost     = 1;
	slow.quality          = 60;
	slow.short_of         = Short::Network;
	busy.dropped.uncoded  = 5;
	late.dropped.late     = 4;
	full.quality          = 50;
	full.short_of         = Short::Device;
	{ // All is well: also with a title of 30, with one that stands still, and with what the app's screen has no time for.
		LimitRule rule;
		Figures   spare = well;
		spare.spare     = 60;
		CHECK(step(rule, well, 60, 10) == None && step(rule, well, 59.2, 10) == None && step(rule, well, 30, 10) == None && step(rule, well, 0, 10) == None && step(rule, spare, 120, 10) == None);
	}
	{ // Each of the three, by all that it is known by.
		LimitRule rule;
		CHECK(step(rule, weak) == Network && step(rule, well, 60, 4) == Network && step(rule, well) == None);
		CHECK(step(rule, slow, 60, 2) == None && step(rule, slow) == Network);
	}
	for (const auto& [f, fps, limit]: {std::tuple {busy, 60.0, Game}, {well, 45.0, Game}, {late, 60.0, Device}, {weak, 60.0, Network}}) {
		LimitRule rule;
		CHECK(step(rule, f, fps) == limit);
	}
	for (const auto& [f, limit]: {std::pair {slow, Network}, {full, Device}}) {
		LimitRule rule;
		CHECK(step(rule, f, 60, 3) == limit);
	}
	{ // The one that costs the most, and no flicker between two that cost about the same.
		LimitRule rule;
		Figures   both       = weak;
		both.dropped.late    = 1;
		CHECK(step(rule, both) == Network);
		int changes = 0;
		for (int i = 0; i < 60; i++) {
			both.dropped.late = i % 2 == 0 ? 4 : 2; // three on average, as the network
			changes += step(rule, both) != Network ? 1 : 0;
		}
		CHECK(changes == 0 && step(rule, late, 60, 5) == Device);
	}
	{ // One picture now and then: no word for the first, and then none that comes and goes.
		LimitRule rule;
		Figures   one = well;
		one.dropped.lost = 1;
		CHECK(step(rule, one) == None && step(rule, well, 60, 10) == None);
		int   changes = 0;
		Limit was     = step(rule, weak);
		for (int i = 0; i < 60; i++) {
			const Limit now = step(rule, i % 3 == 0 ? one : well);
			changes += now != was ? 1 : 0;
			was = now;
		}
		CHECK(changes == 0 && was == Network);
	}
}

void Controllers() {
	using KytyLink::PadButton;
	const auto profile = [](KytyLink::HostPad& pad, const char* path) { std::strcpy(pad.about.profile.data(), path); };
	KytyLink::HostPad     pad {.plugged = 1};
	KytyLink::HeadsetState headset;
	Libs::Vr::VrControllerInput out[2];
	Hands hands;
	CHECK(!hands.Step(1000, pad, headset, out) && !out[0].connected && !out[1].connected); // a pad like others
	profile(pad, "/interaction_profiles/oculus/touch_controller");
	CHECK(hands.Step(1000, pad, headset, out) && !out[0].connected && !out[1].connected); // nobody has seen them yet
	headset.hands[1] = KytyLink::Pose {.orientation = {0, 0.606f, 0, 0.808f}, .position = {1, 2, 3}}; // (of the length 1.01)
	pad.state.Set(PadButton::South, true);
	pad.state.Set(PadButton::Start, true);
	pad.state.sticks   = {0, 0, 32767, -32768};
	pad.state.triggers = {0, 32767};
	pad.state.grips    = {0, 20000};
	CHECK(hands.Step(1010, pad, headset, out));
	CHECK(out[1].connected && out[1].pose.valid && std::abs(out[1].pose.orientation[1] - 0.6f) < 0.001f && std::abs(out[1].pose.orientation[3] - 0.8f) < 0.001f && out[1].pose.position[2] == 3);
	CHECK(out[1].buttons == (Libs::Vr::VR_BUTTON_A | Libs::Vr::VR_BUTTON_BUMPER) && out[1].squeeze == 1.0f && out[1].trigger == 1.0f && out[1].stick_x == 1.0f && out[1].stick_y == 1.0f);
	CHECK(out[0].connected && out[0].buttons == Libs::Vr::VR_BUTTON_MENU && !out[0].pose.valid); // it is used, so it is there
	CHECK(((out[0].has | out[1].has) & (Libs::Vr::VR_BUTTON_VIEW | Libs::Vr::VR_BUTTON_UP | Libs::Vr::VR_BUTTON_BUMPER)) == 0 && (out[0].has & Libs::Vr::VR_BUTTON_X) != 0);
	CHECK(!Libs::Controller::GripCan(out[1], Libs::Controller::GripUse::Off) && Libs::Controller::SenseHand {}.Shoulder(out[1], Libs::Controller::GripUse::Off)); // (no bumper: Off is Light)
	pad.state = {.presses = pad.state.presses}; // all let go
	headset.hands[1].reset();
	CHECK(hands.Step(2000, pad, headset, out) && out[0].connected && out[1].connected && !out[1].pose.valid && out[0].buttons == 0 && out[1].buttons == 0);
	CHECK(hands.Step(7100, pad, headset, out) && !out[0].connected && !out[1].connected); // switched off
	pad.state.Set(PadButton::North, true); // so short that it was over before the state came
	pad.state.Set(PadButton::North, false);
	CHECK(hands.Step(7110, pad, headset, out) && out[0].buttons == Libs::Vr::VR_BUTTON_Y);
	CHECK(hands.Step(7120, pad, headset, out) && out[0].buttons == 0);
	pad = {.plugged = 2}; // others, whose presses are counted from 0 again
	profile(pad, "/interaction_profiles/valve/frame_controller_valve");
	headset.hands = {KytyLink::Pose {}, KytyLink::Pose {}};
	pad.state.Set(PadButton::North, true);
	pad.state.Set(PadButton::Back, true);
	pad.state.Set(PadButton::Left, true);
	CHECK(hands.Step(7130, pad, headset, out) && out[1].buttons == Libs::Vr::VR_BUTTON_Y && out[0].buttons == (Libs::Vr::VR_BUTTON_VIEW | Libs::Vr::VR_BUTTON_LEFT));
	pad = {.plugged = 3}; // where they are comes before what is held on them: they are not there before that is known
	profile(pad, "/interaction_profiles/oculus/touch_controller");
	CHECK(hands.Step(8000, pad, headset, out) && !out[0].connected && hands.Step(8049, pad, headset, out) && !out[1].connected && hands.Step(8050, pad, headset, out) && out[0].connected && out[1].connected);
	CHECK((out[0].has & Libs::Vr::VR_BUTTON_VIEW) == 0);
	pad = {.plugged = 4};
	profile(pad, "/interaction_profiles/valve/frame_controller_valve");
	CHECK(hands.Step(9000, pad, headset, out) && hands.Step(9050, pad, headset, out));
	CHECK((out[0].has & Libs::Vr::VR_BUTTON_VIEW) != 0 && (out[1].has & Libs::Vr::VR_BUTTON_X) != 0 && (out[0].has & Libs::Vr::VR_BUTTON_X) == 0);
	CHECK((out[0].has & out[1].has & Libs::Vr::VR_BUTTON_BUMPER) != 0);
	CHECK(!PoseOf({}).valid && PoseOf(KytyLink::Pose {}).valid && ProfileName(pad) == "frame_controller_valve");
}

// An app that says whether they are there, also when no camera sees them.
void UnseenHands() {
	using KytyLink::HandIs;
	KytyLink::HostPad pad {.plugged = 1};
	std::strcpy(pad.about.profile.data(), "/interaction_profiles/valve/frame_controller_valve");
	const KytyLink::Pose        place {.orientation = {0, 0, 0, 1}, .position = {1, 2, 3}};
	KytyLink::HeadsetState      headset {.hands = {place, place}, .hands_are = std::array {HandIs::Seen, HandIs::Seen}};
	Libs::Vr::VrControllerInput out[2];
	Hands                       hands;
	const auto                  at = [&](uint64_t now) { return hands.Step(now, pad, headset, out); };
	CHECK(at(1000) && !out[0].connected && at(1050) && out[0].connected && out[1].connected && out[1].pose.valid && !out[1].unseen);
	headset.hands_are = std::array {HandIs::Seen, HandIs::Guessed};
	CHECK(at(1100) && out[1].pose.valid && out[1].unseen && !out[0].unseen);
	// Nobody knows where the right one is: it rests there for a while, and stays connected for as long as it takes.
	headset.hands[1].reset();
	headset.hands_are = std::array {HandIs::Seen, HandIs::Unseen};
	CHECK(at(3000) && out[1].connected && out[1].pose.valid && out[1].unseen && out[1].pose.position[2] == 3);
	CHECK(at(3100) && out[1].connected && !out[1].pose.valid && out[1].pose.position[2] == 3);
	CHECK(at(600000) && out[1].connected && !out[1].pose.valid && out[0].pose.valid);
	headset.hands[1]  = place;
	headset.hands_are = std::array {HandIs::Seen, HandIs::Seen};
	CHECK(at(600010) && out[1].pose.valid && !out[1].unseen);
	// The headset's own menu, and nobody can say: as they were.
	headset.hands = {};
	headset.hands_are.reset();
	CHECK(at(600020) && out[0].connected && out[0].pose.valid && at(700000) && out[0].connected && out[1].connected && !out[0].pose.valid);
	// One is switched off meanwhile.
	headset.hands     = {place, std::nullopt};
	headset.hands_are = std::array {HandIs::Seen, HandIs::Missing};
	CHECK(at(700010) && out[0].pose.valid && out[1].connected && out[1].unseen && out[1].pose.position[2] == 3 && at(704000) && out[1].connected && at(705010) && !out[1].connected && out[0].connected);
	headset.hands_are = std::array {HandIs::Seen, HandIs::Unseen}; // and on again, out of sight
	CHECK(at(705020) && out[1].connected && !out[1].pose.valid);
	// Others: what was known of those before does not count.
	pad.plugged   = 2;
	headset.hands = {};
	CHECK(at(705030) && !out[0].connected && !out[1].connected);
	// An older app does not say it.
	headset.hands = {place, place};
	headset.hands_are.reset();
	CHECK(at(706000) && out[1].connected);
	headset.hands = {};
	CHECK(at(706100) && out[1].connected && !out[1].pose.valid && !out[1].unseen && at(711100) && !out[1].connected);
}

// What a newer app says of each hand: its buttons, fingers, grips, and where it points.
void HandsOfANewerApp() {
	using namespace KytyLink;
	namespace Vr   = Libs::Vr;
	const auto bit = [](auto... buttons) { return ((1u << static_cast<uint32_t>(buttons)) | ...); };
	const auto near_to = [](const Vr::VrPose& a, const Vr::VrPose& b) {
		float off = 0.0f, same = 0.0f, turned = 0.0f;
		for (int i = 0; i < 3; i++) {
			off = std::max(off, std::abs(a.position[i] - b.position[i]));
		}
		for (int i = 0; i < 4; i++) {
			same   = std::max(same, std::abs(a.orientation[i] - b.orientation[i]));
			turned = std::max(turned, std::abs(a.orientation[i] + b.orientation[i]));
		}
		return a.valid && b.valid && off < 1e-5f && std::min(same, turned) < 1e-5f;
	};
	const auto pose = [](const Vr::VrPose& p) {
		return KytyLink::Pose {.orientation = {p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]}, .position = {p.position[0], p.position[1], p.position[2]}};
	};
	Vr::VrControllerInput out[2];
	HeadsetState          headset;
	// The left one of one kind, the right one of another, which has no bumper: its grip stands in for it.
	HostPad pad {.plugged = 1};
	std::strcpy(pad.about.profile.data(), "/interaction_profiles/oculus/touch_controller");
	pad.about.hand_buttons = {bit(PadButton::Up, PadButton::Back, PadButton::LeftShoulder, PadButton::LeftStick), bit(PadButton::South, PadButton::West, PadButton::Start, PadButton::RightStick)};
	pad.about.hand_feels   = {PART_GRIP | PART_UP, PART_A};
	pad.about.hand_grips   = {GripKind::TwoStages, GripKind::Value};
	headset.hands          = {Pose {}, Pose {}};
	Hands hands;
	CHECK(hands.Step(1000, pad, headset, out) && hands.Step(1050, pad, headset, out) && out[0].connected && out[1].connected);
	CHECK(out[0].has == (Vr::VR_BUTTON_UP | Vr::VR_BUTTON_VIEW | Vr::VR_BUTTON_BUMPER | Vr::VR_BUTTON_STICK) && out[1].has == (Vr::VR_BUTTON_A | Vr::VR_BUTTON_X | Vr::VR_BUTTON_MENU | Vr::VR_BUTTON_STICK));
	CHECK(out[0].stages && !out[1].stages && out[0].feels == (Vr::VR_PART_GRIP | Vr::VR_PART_UP) && out[1].feels == Vr::VR_PART_A && !out[0].points);
	pad.state.Set(PadButton::West, true);
	pad.state.Set(PadButton::LeftShoulder, true);
	pad.state.Set(PadButton::RightShoulder, true);
	pad.state.grips         = {3277, 13107};
	pad.state.second_stages = {32767, 0};
	pad.state.felt          = {PART_GRIP, PART_A};
	pad.state.nearness      = std::array<uint8_t, 4> {1, 2, 3, 4};
	CHECK(hands.Step(1060, pad, headset, out));
	CHECK(out[0].buttons == Vr::VR_BUTTON_BUMPER && out[1].buttons == (Vr::VR_BUTTON_X | Vr::VR_BUTTON_BUMPER)); // (an ordinary pad has both as its shoulders)
	CHECK(std::abs(out[0].squeeze - 0.1f) < 0.001f && std::abs(out[1].squeeze - 0.4f) < 0.001f && out[0].second == 1.0f && out[1].second == 0.0f); // the bumper is no pull
	CHECK(out[0].felt == Vr::VR_PART_GRIP && out[1].felt == Vr::VR_PART_A && out[0].near_trigger == 1 && out[1].near_trigger == 2 && out[0].near_grip == 3 && out[1].near_grip == 4);
	pad.about.hand_grips = {GripKind::TwoStages, GripKind::Click}; // one that says only that it is pressed: all of the way
	CHECK(hands.Step(1070, pad, headset, out) && out[1].squeeze == 1.0f);
	// A finger alone does not keep a controller there that nobody sees.
	pad.state     = {.presses = pad.state.presses, .felt = {PART_GRIP, 0}};
	headset.hands = {};
	CHECK(hands.Step(7000, pad, headset, out) && !out[0].connected && out[0].felt == 0 && !out[1].connected);

	// Where they point. 40 degrees below the grip, and a hand that is itself turned in all three ways.
	const Vr::VrPose below = Vr::TurnBy(-40.0f, 0.0f, 0.0f);
	Vr::VrPose       grip  = Vr::TurnBy(20.0f, 30.0f, -10.0f);
	grip.position[0]       = 0.2f;
	grip.position[1]       = -0.3f;
	Vr::VrPose aim         = Vr::Compose(grip, below);
	aim.position[2]        = -0.1f;
	headset.hands          = {std::nullopt, pose(grip)};
	headset.aims           = {std::nullopt, pose(aim)};
	const Vr::HandPoseRule off = Vr::HandPoseRuleOf("0"), on = Vr::HandPoseRuleOf(nullptr);
	auto                   step = [&, now = uint64_t {8000}](const Vr::HandPoseRule& rule, float up = 0.0f) mutable {
		CHECK(hands.Step(now += 10, pad, headset, out, rule, up));
		return out[1].pose;
	};
	const auto held = PoseOf(headset.hands[1]);
	for (const float up: {0.0f, 12.0f}) { // off: the grip, to the last bit, whatever was set
		const auto got = step(off, up);
		CHECK(out[1].points && std::memcmp(got.orientation, held.orientation, sizeof(held.orientation)) == 0 && std::memcmp(got.position, held.position, sizeof(held.position)) == 0);
	}
	Vr::VrPose want = aim;
	std::copy(std::begin(grip.position), std::end(grip.position), want.position); // the aim's direction at the grip's place
	CHECK(near_to(step(on), want));
	// Either hand, turned, with an aim that is also to the side and over, and the setting: so many degrees from where the aim points towards what is up for it.
	const auto axis = [](const Vr::VrPose& of, int which, float sign) { // one of a pose's own directions, in the room
		Vr::VrPose turned = of, one {.valid = true};
		std::fill(std::begin(turned.position), std::end(turned.position), 0.0f);
		one.position[which] = sign;
		return std::to_array(Vr::Compose(turned, one).position);
	};
	for (const int i: {0, 1}) {
		const float side = i == 0 ? -1.0f : 1.0f;
		Vr::VrPose  held_so = Vr::TurnBy(20.0f, side * 30.0f, side * -10.0f);
		held_so.position[0] = side * 0.2f;
		Vr::VrPose points   = Vr::Compose(held_so, Vr::TurnBy(-40.0f, side * 7.0f, side * 5.0f));
		points.position[1] += 0.05f;
		headset.hands    = {};
		headset.aims     = {};
		headset.hands[i] = pose(held_so);
		headset.aims[i]  = pose(points);
		(void)step(on, 12.0f);
		const auto got = out[i].pose;
		const auto right = axis(points, 0, 1.0f), up = axis(points, 1, 1.0f), ahead = axis(points, 2, -1.0f), is_right = axis(got, 0, 1.0f), is_ahead = axis(got, 2, -1.0f);
		for (size_t n = 0; n < 3; n++) {
			CHECK(std::abs(is_ahead[n] - (0.978148f * ahead[n] + 0.207912f * up[n])) < 1e-5f && std::abs(is_right[n] - right[n]) < 1e-5f && got.position[n] == held_so.position[n]);
		}
		CHECK(out[i].points && !out[1 - i].pose.valid);
	}
	headset.hands[0].reset(); // worked out by hand: level, and 5 degrees higher than the aim
	headset.aims[0].reset();
	grip              = {.valid = true};
	aim               = below;
	headset.hands[1]  = pose(grip);
	headset.aims[1]   = pose(aim);
	const auto higher = Vr::GazeOf(step(on, 5.0f)); // -z of a hand that points 35 degrees down
	CHECK(std::abs(higher.direction[0]) < 1e-5f && std::abs(higher.direction[1] + 0.573576f) < 1e-5f && std::abs(higher.direction[2] + 0.819152f) < 1e-5f);
	// The runtime tells only the grip for a moment: no jump. Other controllers, and an app that tells no aim: the grip.
	headset.aims[1].reset();
	headset.hands[1]->position = {0.5f, 0.0f, 0.0f};
	want                       = below;
	want.position[0]           = 0.5f;
	CHECK(near_to(step(on), want));
	// Other controllers on the same pad, which do not tell where they point: nothing is left of the ones before, also when a last state of those comes late.
	pad.described = 7;
	CHECK(near_to(step(on), PoseOf(headset.hands[1])) && !out[1].points);
	headset.aims[1] = pose(aim);
	CHECK(!near_to(step(on), PoseOf(headset.hands[1])) && out[1].points);
	headset.aims[1].reset();
	CHECK(near_to(step(on), PoseOf(headset.hands[1])) && !out[1].points);
	headset.aims[1] = pose(aim); // these tell it: kept, once it is their own
	for (int i = 0; i < 6; i++) {
		(void)step(on);
	}
	headset.aims[1].reset();
	CHECK(!near_to(step(on), PoseOf(headset.hands[1])) && out[1].points);
	// Changed while nobody sees them, and seen again long after.
	const auto back = std::exchange(headset.hands[1], std::nullopt);
	CHECK(hands.Step(14000, pad, headset, out, on) && !out[1].connected);
	pad.described = 8;
	CHECK(hands.Step(14010, pad, headset, out, on) && !out[1].connected);
	headset.hands[1] = back;
	CHECK(hands.Step(14100, pad, headset, out, on) && near_to(out[1].pose, PoseOf(back)) && !out[1].points);
	pad.plugged = 2;
	(void)step(on);
	(void)step(on);
	const auto plain = PoseOf(headset.hands[1]);
	CHECK(near_to(hands.Step(9000, pad, headset, out, on, 5.0f) ? out[1].pose : Vr::VrPose {}, plain) && !out[1].points);
	// The switch's words.
	using What = Vr::HandPoseRule::What;
	CHECK(Vr::HandPoseRuleOf("0").what == What::Grip);
	for (const char* const other: {"", "1", "2", "on", "1,2,3", "1,2,3,4,5,6", "0,0,0,0,0,0x", "nan,0,0,0,0,0"}) { // what says nothing changes nothing
		CHECK(Vr::HandPoseRuleOf(other).what == What::Aim);
	}
	const auto turned = Vr::HandPoseRuleOf("90,0,0,0,0.25,0");
	CHECK(turned.what == What::Turned);
	headset.hands[1] = Pose {.position = {1, 2, 3}};
	CHECK(hands.Step(9010, pad, headset, out, turned) && std::abs(Vr::GazeOf(out[1].pose).direction[1] - 1.0f) < 1e-5f && std::abs(out[1].pose.position[1] - 2.25f) < 1e-5f);
}

void WhatIsHeard() {
	namespace Tap = Libs::Audio::Tap;
	bool                 heard = true, beside = false;
	std::vector<int16_t> sent;
	const auto           play = [&](int rate, size_t frames) { // one period of the machine's; what is left for its speakers
		const SDL_AudioSpec spec {SDL_AUDIO_F32, 2, rate};
		std::vector<float>  period(frames * 2);
		for (size_t i = 0; i < period.size(); i++) {
			period[i] = i % 2 == 0 ? 0.5f : -0.25f;
		}
		Tap::OnMix(&sent, &spec, period.data(), static_cast<int>(period.size() * sizeof(float)));
		return period;
	};
	{
		Sound sound([&] { return heard; }, [&] { return beside; }, [&](std::span<const uint8_t> samples, int channels) {
			CHECK(channels == 2);
			const auto* first = reinterpret_cast<const int16_t*>(samples.data());
			sent.insert(sent.end(), first, first + samples.size() / 2);
		});
		(void)play(48000, 512);
		CHECK(sent.empty());                                                   // (it is known to be all when the next one begins)
		CHECK(play(48000, 512)[0] == 0.0f && sent.size() == 1024);           // it is heard there, and not here
		CHECK(sent[0] == 16384 && sent[1] == -8192 && sent[1022] == 16384);
		Tap::PlayHereToo(true);
		CHECK(play(48000, 512)[0] == 0.5f && sent.size() == 2048);
		Tap::PlayHereToo(false);
		beside = true; // somebody only watches there: whoever plays here goes on hearing it
		CHECK(play(48000, 512)[0] == 0.5f && sent.size() == 3072);
		beside = false;
		sent.resize(2048);
		heard = false; // the headset is taken off
		CHECK(play(48000, 512)[1] == -0.25f && sent.size() == 2048);
		heard = true;
		(void)play(44100, 441);
		sent.clear();
		for (int i = 0; i < 100; i++) { // a second of another rate
			(void)play(44100, 441);
		}
		CHECK(sent.size() > 2 * 47000 && sent.size() <= 2 * 48480 && std::abs(sent[40000] - 16384) < 200 && std::abs(sent[40001] + 8192) < 200);
	}
	sent.clear();
	CHECK(play(48000, 512)[0] == 0.5f && play(48000, 512)[0] == 0.5f && sent.empty()); // nobody is there
}

void WhomItIsFor() {
	using Libs::Link::SoundIsFor, Libs::Link::WhomTheSoundIsFor;
	for (const bool watches: {false, true}) { // without the switch: only ever headphones, as before
		for (const int takes: {0, 2, 6, 8}) {
			CHECK((WhomTheSoundIsFor(false, takes, true, watches, true) == SoundIsFor {.headphones = !watches}) && WhomTheSoundIsFor(false, takes, true, watches, false) == SoundIsFor {});
		}
	}
	CHECK((WhomTheSoundIsFor(true, 8, true, false, false) == SoundIsFor {8, 8, false}) && (WhomTheSoundIsFor(true, 6, true, false, false) == SoundIsFor {6, 6, false}));
	CHECK((WhomTheSoundIsFor(true, 8, true, false, true) == SoundIsFor {8, 8, false}) && (WhomTheSoundIsFor(true, 2, true, false, true) == SoundIsFor {0, 0, true})); // a headset
	CHECK((WhomTheSoundIsFor(true, 8, true, true, false) == SoundIsFor {8, 0, false}));                                                                       // somebody who watches
	CHECK(WhomTheSoundIsFor(true, 8, false, false, true) == SoundIsFor {} && WhomTheSoundIsFor(true, 2, true, false, false) == SoundIsFor {});       // taken off; two loudspeakers
}

// Both ends of the library's on the loopback.
struct Pair {
	KytyLink::HostSession   host;
	KytyLink::AppSession    app {"Test"};
	KytyLink::SessionSecret secret;

	Pair() {
		const std::array<uint8_t, KytyLink::KEY_BYTES> bytes {1, 2, 3};
		KytyLink::Error                                error;
		CHECK(secret.Set(bytes, error));
		KytyLink::HostSettings settings {.secret = secret};
		settings.doors[0] = KytyLink::Address::Loopback(KytyLink::Family::V4, 0);
		CHECK(host.Begin(settings, {.width = 640, .height = 360}, error));
		app.Connect(host.Door(0), secret, {});
		CHECK(Connected());
	}
	// At both ends: the host's is there first, and what is said to the app's before its own is, a pad for one, is not kept.
	bool Connected() {
		return Within(8000, [this] { return host.Status().connection != 0 && app.Status().connection != 0; });
	}
};

void Menu() {
	Pair                     p;
	OverlayEnd               end(p.host, false);
	constexpr Libs::Vr::OverlaySize SIZE {320, 180};
	std::vector<uint8_t>     menu(size_t {SIZE.width} * SIZE.height * 4, 7), seen, room(menu.size());
	KytyLink::OverlayChange  last;
	const auto               look = [&] { // as an app keeps it
        for (KytyLink::OverlayChange c; p.app.Player().TakeOverlay(room, c); last = c) {
            seen.resize(size_t {c.width} * c.height * 4);
            for (uint32_t y = 0; y < c.part_height; y++) {
                std::memcpy(seen.data() + ((size_t {c.y} + y) * c.width + c.x) * 4, room.data() + size_t {y} * c.part_width * 4, size_t {c.part_width} * 4);
            }
        }
        return seen == menu;
	};
	size_t bytes = 0;
	CHECK(end.Show(menu.data(), SIZE, true, {}, bytes) && bytes != 0 && Within(2000, look) && last.wants_input);
	bytes = 0;
	CHECK(end.Show(menu.data(), SIZE, true, {}, bytes) && bytes == 0); // as it was
	menu[(100 * 320 + 50) * 4] = 200;
	menu[(110 * 320 + 60) * 4] = 100;
	CHECK(end.Show(menu.data(), SIZE, true, {}, bytes) && Within(2000, look) && last.x == 50 && last.y == 100 && last.part_width == 11 && last.part_height == 11);
	CHECK(end.Show(menu.data(), SIZE, false, {}, bytes) && Within(2000, [&] { return look() && !last.wants_input; }) && last.part_width == 0);
	// The performance overlay apart: what the app is told of it changes with the picture, and alone.
	using Hangs = Libs::Vr::OverlayFigures::Hangs;
	Libs::Vr::OverlayFigures at {{.x = 0, .y = 120, .width = 200, .height = 60}, Hangs::LeftHand};
	CHECK(end.Show(menu.data(), SIZE, false, at, bytes) && Within(2000, [&] { return look() && last.apart == KytyLink::OverlayArea {0, 120, 200, 60, KytyLink::OverlayAt::LeftHand}; }) && last.part_width == 0);
	at.at = Hangs::RightSleeve;
	CHECK(end.Show(menu.data(), SIZE, false, at, bytes) && Within(2000, [&] { return look() && last.apart.at == KytyLink::OverlayAt::RightSleeve; }) && last.part_width == 0);
	bytes = 0;
	CHECK(end.Show(menu.data(), SIZE, false, at, bytes) && bytes == 0);
	CHECK(end.Show(menu.data(), SIZE, false, {}, bytes) && Within(2000, [&] { return look() && last.apart == KytyLink::OverlayArea {}; }));
	// Only an app with a headset can have it so, and no older one.
	CHECK(OverlayEnd(p.host, true, true).Apart() && !OverlayEnd(p.host, true).Apart() && !OverlayEnd(p.host, false, true).Apart());
	CHECK(OverlayEnd(p.host, true).PlacesFigures() && !OverlayEnd(p.host, false).PlacesFigures());
	for (int i = 0; i < 50; i++) { // faster than they can be coded: the last one counts
		std::fill(menu.begin() + i * 4000, menu.begin() + i * 4000 + 3000, static_cast<uint8_t>(i));
		CHECK(end.Show(menu.data(), SIZE, true, {}, bytes));
	}
	CHECK(Within(2000, look));
	end.Gone();
	end.Forget();
	CHECK(Within(2000, [&] { return !look() && last.width == 0; }));
	CHECK(end.Show(menu.data(), SIZE, true, {}, bytes) && Within(2000, look)); // all of it again
	// Another app has nothing of it.
	p.app.Disconnect();
	CHECK(Within(5000, [&] { // the menu's way ends a moment after the status says that nobody is there; what was handed over in between must not count as shown
		end.Forget();
		return p.host.Status().connection == 0 && !end.Show(menu.data(), {160, 90}, true, {}, bytes);
	}));
	p.app.Connect(p.host.Door(0), p.secret, {});
	CHECK(p.Connected());
	seen.clear();
	CHECK(end.Show(menu.data(), SIZE, true, {}, bytes) && Within(2000, look));
}

// What a pad says of itself is what SDL, and so Kyty, sees.
void PadKinds() {
	KytyLink::PadDescription about {.maker = 0x054c, .product = 0x0ce6, .type = SDL_GAMEPAD_TYPE_PS5, .can = KytyLink::PAD_TOUCHPAD | KytyLink::PAD_GYRO | KytyLink::PAD_LIGHT_BAR | KytyLink::PAD_TRIGGER_EFFECTS};
	std::strcpy(about.name.data(), "DualSense");
	auto kind = KindOf(about);
	CHECK(kind.vendor == 0x054c && kind.product == 0x0ce6 && kind.type == SDL_GAMEPAD_TYPE_PS5 && kind.name == "DualSense" && kind.touchpad && kind.motion && kind.light && kind.effects);
	CHECK((kind.buttons & 1u << SDL_GAMEPAD_BUTTON_TOUCHPAD) != 0);
	about.can |= KytyLink::PAD_HEADPHONES; // (nothing that SDL has to know)
	CHECK(KindOf(about) == kind);
	about = {.maker = 0x28de, .product = 0x11ff, .type = 1}; // Steam's own, which SDL would leave out
	kind  = KindOf(about);
	CHECK(kind.vendor == 0x045e && kind.product == 0x028e && kind.type == SDL_GAMEPAD_TYPE_XBOX360 && !kind.touchpad && !kind.light && (kind.buttons & 1u << SDL_GAMEPAD_BUTTON_TOUCHPAD) == 0);
	about.type = 60000;
	about.maker = 1;
	CHECK(KindOf(about).type == SDL_GAMEPAD_TYPE_STANDARD);
}

void Pieces() {
	PadPieces           pieces({.rate = 48000, .channels = 1, .frames = 4});
	std::vector<size_t> starts;
	uint8_t             next = 0;
	const auto          add  = [&](size_t bytes) {
        std::vector<uint8_t> in(bytes);
        for (auto& b: in) {
            b = next++;
        }
        starts.clear();
        pieces.Add(in, [&](std::span<const uint8_t> piece) {
            CHECK(piece.size() == 8);
            starts.push_back(piece[0]);
        });
        return starts;
	};
	CHECK(add(6).empty() && add(2) == std::vector<size_t>({0}) && add(20) == std::vector<size_t>({8, 16}) && add(3).empty() && add(1) == std::vector<size_t>({24}));
}

void Mixed() {
	Libs::Controller::PadMix mix;
	const int                a = 0, b = 0;
	const std::vector<float> one(8, 0.25f), two(4, 0.5f);
	const auto               is = [](std::span<const float> got, size_t count, float value) { return got.size() == count && std::all_of(got.begin(), got.end(), [value](float v) { return v == value; }); };
	uint64_t                 now = 1000000;
	CHECK(is(mix.Add(now, &a, one, 48000), 8, 0.25f)); // alone: at once
	CHECK(mix.Add(now, &b, two, 48000).empty());       // a second one: both from here on
	CHECK(is(mix.Add(now += 100, &a, one, 48000), 4, 0.75f) && is(mix.Add(now, &b, two, 48000), 4, 0.75f));
	CHECK(mix.Add(now += 30000, &a, one, 48000).empty());
	CHECK(is(mix.Add(now += 40000, &a, one, 48000), 16, 0.25f)); // the other one is silent: not waited for
	const int more[8] {};
	for (const auto& port: more) {
		(void)mix.Add(now, &port, two, 48000);
	}
	CHECK(mix.Add(now, &more[7], two, 48000).empty()); // more than there is room for

	// One that leaves out 48 ms of every 213, a minute long: the other one's sound is late by no more than a port is waited for.
	Libs::Controller::PadMix with_gaps;
	std::vector<float>       piece(512);
	size_t                   in = 0;
	float                    number = 0.0f, late = 0.0f;
	for (int i = 0; i < 187 * 60; i++) {
		now += 5333;
		std::fill(piece.begin(), piece.end(), number = static_cast<float>(i));
		const auto heard = [&](std::span<const float> got) {
			in += got.size();
			late = got.empty() ? late : std::max(late, number - got.back());
		};
		heard(with_gaps.Add(now, &a, piece, 48000));
		if (i % 40 < 31) {
			std::fill(piece.begin(), piece.end(), 0.0f);
			heard(with_gaps.Add(now, &b, piece, 48000));
		}
	}
	CHECK(late <= 60.0f / 5.333f + 1.0f && in > size_t {187} * 60 * 512 * 3 / 4);
}

// One of an app's pads, all the way: its presses to SDL as Kyty sees it, and what a title does with it back to the app.
void PadOfTheApp() {
	using namespace KytyLink;
	namespace Pads = Libs::Controller;
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	CHECK(SDL_Init(SDL_INIT_GAMEPAD));
	Pair            p;
	auto&           app = p.app.Pads();
	PadDescription  about {.pad = 2, .maker = 0x054c, .product = 0x0ce6, .type = SDL_GAMEPAD_TYPE_PS5,
	                       .can = PAD_TOUCHPAD | PAD_GYRO | PAD_TRIGGER_EFFECTS | PAD_HAPTICS | PAD_LIGHT_BAR | PAD_BATTERY | PAD_MOTORS | PAD_WAVEFORM | PAD_SPEAKER | PAD_MICROPHONE};
	std::strcpy(about.name.data(), "DualSense");
	app.Describe(about);
	HostPad seen;
	CHECK(Within(2000, [&] { return p.host.Pads().Look(NowUs(), 2, seen); }));
	auto             far = std::make_shared<AppPad>(p.host.Pads(), 2, seen);
	Pads::VirtualPad plug;
	CHECK(plug.Plug(KindOf(seen.about), far));
	auto* pad = SDL_OpenGamepad(static_cast<SDL_JoystickID>(plug.Id()));
	CHECK(pad != nullptr);
	std::vector<SDL_Event> events;
	const auto             until = [&](auto is, int ms = 2000) {
        return Within(ms, [&] {
            for (SDL_Event e; SDL_PollEvent(&e);) {
                events.push_back(e);
            }
            return is();
        });
	};
	// There.
	PadState state;
	state.sticks   = {-32768, 1000, 0, 32767};
	state.triggers = {32767, 5};
	state.battery  = PadState::Battery {.percent = 70};
	state.Set(PadButton::South, true);
	state.SetTouch(0, true, 65535, 0);
	state.motion = PadState::Motion {.at_us = 0xffffff00, .gyro = {1, 2, 3}, .acceleration = {0, 9.8f, 0}};
	SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true);
	app.State(2, state);
	CHECK(until([&] { return SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH) && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == 32767; }));
	CHECK(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) == -32768 && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) == 32767 && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 5);
	CHECK(far->Now().battery == 70 && far->Now().speaker && !far->Now().headset);
	bool  down = false;
	float x = 0, y = 1;
	CHECK(SDL_GetGamepadTouchpadFinger(pad, 0, 0, &down, &x, &y, nullptr) && down && x == 1.0f && y == 0.0f);
	state.motion->at_us = 100; // (its clock began again)
	app.State(2, state);
	std::vector<Uint64> times;
	CHECK(until([&] {
		times.clear();
		for (const auto& e: events) {
			if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE && e.gsensor.sensor == SDL_SENSOR_GYRO) {
				times.push_back(e.gsensor.sensor_timestamp);
			}
		}
		return times.size() == 2;
	}));
	CHECK(times[1] - times[0] == (0x100 + 100) * 1000);
	// The title reads its pad: each press once, and not before SDL was given it.
	far->WasRead();
	CHECK(Within(2500, [&] { return p.host.Status().input.has_value(); }));
	const auto took = p.host.Status().input->worst_us;
	CHECK(took < 1000000);
	// A press that begins and ends between two states.
	state.Set(PadButton::South, false);
	state.Set(PadButton::East, true);
	state.Set(PadButton::East, false);
	app.State(2, state);
	events.clear();
	CHECK(until([&] {
		return std::count_if(events.begin(), events.end(), [](const SDL_Event& e) { return e.gbutton.button == SDL_GAMEPAD_BUTTON_EAST && (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP); }) == 2;
	}));
	// And back.
	PadEffects does;
	const auto back = [&](auto is) {
		return until([&] {
			while (app.TakeEffects(2, does)) {}
			return is();
		});
	};
	CHECK(SDL_RumbleGamepad(pad, 30000, 100, 60000) && SDL_SetGamepadLED(pad, 1, 2, 3));
	uint8_t report[43] {};
	report[0]  = 0x04; // the right trigger alone
	report[10] = 0x21;
	report[20] = 7;
	report[21] = 0x26;
	CHECK(SDL_SendGamepadEffect(pad, report, sizeof(report)));
	CHECK(back([&] { return does.low_motor == 30000 && does.high_motor == 100 && does.light && (*does.light)[2] == 3 && does.triggers[1].size == 11; }));
	CHECK(does.triggers[1].bytes[0] == 0x21 && does.triggers[1].bytes[10] == 7 && does.triggers[0].size == 0);
	report[0] = 0x08;
	CHECK(SDL_SendGamepadEffect(pad, report, sizeof(report)) && back([&] { return does.triggers[0].size == 11 && does.triggers[0].bytes[0] == 0x26 && does.triggers[1].size == 11; }));
	// Its haptics as a waveform, while which its motors rest, and its speaker.
	using Port = Pads::FarPad::Port;
	std::vector<float> tone(512);
	for (size_t i = 0; i < 256; i++) {
		tone[i * 2] = tone[i * 2 + 1] = 0.5f * std::sin(6.2831853f * 187.5f * static_cast<float>(i) / 48000.0f);
	}
	size_t        waves = 0, spoken = 0;
	int           loudest = 0;
	uint8_t       channels = 0;
	const auto    play     = [&](Port port, PadSound what, size_t& count) {
        count = 0;
        for (int i = 0; i < 40; i++) {
            CHECK(far->Play(port, &tone, tone, 48000));
            for (const auto end = NowUs() + 5333; NowUs() < end;) {
                PadSoundPiece piece;
                while (app.TakeSound(2, what, NowUs(), piece)) {
                    count++;
                    channels = piece.format.channels;
                    for (size_t s = 0; s + 1 < piece.bytes.size(); s += 2) {
                        int16_t v = 0;
                        std::memcpy(&v, piece.bytes.data() + s, 2);
                        loudest = std::max(loudest, std::abs(static_cast<int>(v)));
                    }
                }
                (void)until([] { return true; });
                while (app.TakeEffects(2, does)) {}
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
        }
	};
	play(Port::Vibration, PadSound::Waveform, waves);
	CHECK(waves >= 25 && waves <= 40 && channels == 2 && loudest > 14000 && loudest < 17500);
	CHECK(does.low_motor == 0 && does.high_motor == 0);
	CHECK(back([&] { return does.low_motor == 30000; })); // it is over
	play(Port::Speaker, PadSound::Speaker, spoken);
	CHECK(spoken >= 25 && channels == 1);
	// Something is plugged into it.
	about.can |= PAD_HEADPHONES;
	app.Describe(about);
	const auto described = seen.described;
	CHECK(Within(2000, [&] { return p.host.Pads().Look(NowUs(), 2, seen) && seen.described != described; }) && KindOf(seen.about) == KindOf(about));
	far->Is(seen.about);
	play(Port::Speaker, PadSound::Speaker, spoken);
	CHECK(spoken >= 50 && channels == 2);
	// Without a waveform: a strength and a frequency, which end by themselves.
	about.can &= ~PAD_WAVEFORM;
	far->Is(about);
	for (int i = 0; i < 10; i++) {
		CHECK(far->Play(Port::Vibration, &tone, tone, 48000));
	}
	CHECK(back([&] { return does.haptics[0].strength > 0.3f && does.haptics[0].hz > 100 && does.haptics[0].hz < 300 && does.low_motor == 30000; }));
	CHECK(back([&] { return does.haptics[0].strength == 0.0f; }));
	about.can &= ~PAD_MOTORS;
	far->Is(about);
	CHECK(SDL_RumbleGamepad(pad, 65535, 0, 5000) && back([&] { return does.haptics[0].strength == 1.0f && does.haptics[0].hz == 65.0f; })); // a pad of a headset's app
	// The microphone: only while a title listens.
	CHECK(!app.ListensTo(2));
	far->Listen(true);
	CHECK(Within(2000, [&] { return app.ListensTo(2); }));
	std::vector<uint8_t> voice(size_t {PAD_MICROPHONE_FORMAT.frames} * 2, 0x11);
	size_t               heard = 0;
	CHECK(Within(3000, [&] {
		app.Heard(2, PAD_MICROPHONE_FORMAT, voice);
		std::array<int16_t, 4096> room;
		const size_t              count = far->Hear(room);
		CHECK(count == 0 || room[0] == 0x1111);
		heard += count;
		std::this_thread::sleep_for(std::chrono::milliseconds(4));
		return heard > 5000;
	}));
	CHECK(until([&] { return !app.ListensTo(2); }, 4000)); // it does not come for more
	// The app's pad goes, and its number may be another's.
	far->Over();
	CHECK(!far->Play(Port::Speaker, &tone, tone, 48000) && !far->HasMicrophone() && !far->Now().speaker);
	plug.Unplug();
	SDL_CloseGamepad(pad);
	SDL_Quit();
}

// One thread's word that nobody listens any more crosses another's that somebody does: whoever is last, the microphone is as the last one said. Many pads at once, for
// they cross badly once in some hundred times.
void WhoeverListensLast() {
	using namespace KytyLink;
	Pair                                 p;
	auto&                                app = p.app.Pads();
	std::vector<std::unique_ptr<AppPad>> pads;
	for (uint8_t number = 0; number < MAX_PADS; number++) {
		app.Describe({.pad = number, .can = PAD_MICROPHONE});
		HostPad seen;
		CHECK(Within(2000, [&] { return p.host.Pads().Look(NowUs(), number, seen); }));
		pads.push_back(std::make_unique<AppPad>(p.host.Pads(), number, seen));
		pads.back()->Listen(true);
	}
	std::atomic<size_t> turn {0}, done {0};
	constexpr size_t    ROUNDS = 100;
	std::thread         other([&] {
        for (size_t i = 0; i < ROUNDS * MAX_PADS; i++) {
            while (turn <= i) {}
            pads[i % MAX_PADS]->Listen(false);
            done++;
        }
	});
	for (size_t i = 0; i < ROUNDS * MAX_PADS; i++) {
		turn++;
		pads[i % MAX_PADS]->Listen(true);
		while (done <= i) {}
		pads[i % MAX_PADS]->Listen(true);
		if (i % MAX_PADS == MAX_PADS - 1u) { // a word to the app takes up to 10 ms, one that is not true any more as well
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
			for (uint8_t number = 0; number < MAX_PADS; number++) {
				CHECK(Within(200, [&] { return app.ListensTo(number); }));
			}
		}
	}
	other.join();
}

// What a title reads between the moment in which an app's pad goes and the one in which it is pulled out: nothing. A lost connection does that each time.
void PadThatGoes() {
	using namespace KytyLink;
	namespace Pads = Libs::Controller;
	SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
	CHECK(SDL_Init(SDL_INIT_GAMEPAD));
	enum class Goes { Pad, App, Another };
	const auto presses_nobody_made = [](Goes goes, int stays_ms) {
		Pair           p;
		auto&          app = p.app.Pads();
		PadDescription about {.pad = 1, .maker = 0x045e, .product = 0x028e, .type = SDL_GAMEPAD_TYPE_XBOX360, .can = PAD_MOTORS | PAD_TOUCHPAD};
		app.Describe(about);
		HostPad seen;
		CHECK(Within(2000, [&] { return p.host.Pads().Look(NowUs(), 1, seen); }));
		auto             far = std::make_shared<AppPad>(p.host.Pads(), 1, seen);
		Pads::VirtualPad plug;
		CHECK(plug.Plug(KindOf(seen.about), far));
		auto* pad = SDL_OpenGamepad(static_cast<SDL_JoystickID>(plug.Id()));
		CHECK(pad != nullptr);
		int        downs = 0;
		const auto pump  = [&](int ms) {
            Within(ms, [&] {
                for (SDL_Event e; SDL_PollEvent(&e);) {
                    downs += e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN ? 1 : 0;
                }
                return false;
            });
		};
		PadState   state;
		const auto put = [&](auto change) {
			change();
			app.State(1, state);
			pump(80);
		};
		pump(50);
		for (int i = 0; i < 2; i++) {
			for (const auto button: {PadButton::South, PadButton::East}) {
				put([&] { state.Set(button, true); });
				put([&] { state.Set(button, false); });
			}
			put([&] { state.SetTouch(0, true, 100, 100); });
			put([&] { state.SetTouch(0, false, 100, 100); });
		}
		CHECK(downs == 6);
		if (goes == Goes::App) {
			p.app.Disconnect();
		} else {
			app.Gone(1);
		}
		if (goes == Goes::Another) { // that gets its number, and on which something is held at once
			CHECK(Within(2000, [&] { return !p.host.Pads().Look(NowUs(), 1, seen); }));
			app.Describe(about);
			state = {};
			state.Set(PadButton::North, true);
			app.State(1, state);
			CHECK(Within(2000, [&] { return p.host.Pads().Look(NowUs(), 1, seen) && seen.state.IsHeld(PadButton::North); }));
		}
		pump(stays_ms);
		SDL_CloseGamepad(pad);
		plug.Unplug();
		return downs - 6;
	};
	for (const auto& [goes, stays_ms]: {std::pair {Goes::Pad, 100}, std::pair {Goes::App, 50}, std::pair {Goes::App, 400}, std::pair {Goes::Another, 100}}) {
		if (const int made = presses_nobody_made(goes, stays_ms); made != 0) {
			std::printf("%d presses that nobody made, case %d, after %d ms\n", made, static_cast<int>(goes), stays_ms);
			CHECK(!"none");
		}
	}
	SDL_Quit();
}

// ---- Who is paired, and who may ask

constexpr uint64_t SECOND = 1000000;

void WhoIsPaired() {
	const uint64_t                      now = KytyLink::WallSeconds();
	std::vector<KytyLink::PairedDevice> all(3);
	const char*                         names[] = {"Tablet", "Deck", "Attic"};
	for (size_t i = 0; i < all.size(); i++) {
		std::strcpy(all[i].name.data(), names[i]);
		all[i].key.bytes.fill(static_cast<uint8_t>(i + 1));
	}
	all[0].seen_s    = now;
	all[0].connected = true;
	all[1].seen_s    = now - 3 * 86400;
	auto list        = ListOf(all, "", now);
	CHECK(list.size() == 3 && list[0].name == "Tablet" && list[0].connected && list[0].id == KytyLink::TextOf(all[0].key).data());
	CHECK(list[1].name == "Attic" && list[1].days == -1 && list[2].name == "Deck" && list[2].days == 3 && !list[2].connected);
	all[1].seen_s = 5; // by a machine whose clock began in 1970
	CHECK(ListOf(all, "", now)[2].name == "Deck" && ListOf(all, "", now)[2].days == -1);
	list = ListOf({}, "PC", now); // by the secret
	CHECK(list.size() == 1 && list[0].id.empty() && list[0].name == "PC" && list[0].connected);

	// How the list lies on the disk, which the Decky plugin reads and writes while no title runs (decky-plugin/tests/test_link.py has the same lines).
	namespace fs        = std::filesystem;
	const auto settings = Alone("format");
	const auto file     = fs::path(settings.folder) / "devices";
	fs::create_directories(settings.folder);
	KytyLink::KnownDevices known;
	KytyLink::Error        error;
	KytyLink::PublicKey    key;
	const std::string      one = "0900000000000000000000000000000000000000000000000000000000000000";
	CHECK(KytyLink::ReadKey(one, key) && known.Add(key, std::string_view("Living room  phone"), 1700000000, error) && known.Seen(key, 1700086400) && known.Store(file, error));
	std::ifstream     in(file);
	const std::string text(std::istreambuf_iterator<char>(in), {});
	CHECK(text == "KytyLink devices 1\n" + one + " 1700000000 1700086400 Living room  phone\nend\n" && Mode(file) == 0600);
	fs::remove_all(fs::path(settings.folder).parent_path());
}

// Kyty's end without its pictures, and the library's own app.
struct Paired {
	Settings              settings;
	Pairing               pairing;
	KytyLink::HostSession session;
	KytyLink::DeviceKey   own;
	KytyLink::AppPairing  asks {"Test app"};
	KytyLink::AppSession  app {"Test app"};
	std::string           why;

	explicit Paired(Settings s): settings(std::move(s)), pairing(settings) {
		KytyLink::Error        error;
		KytyLink::HostSettings host {.pairing = &pairing.Library()};
		CHECK(own.Make(error) && pairing.Begin("Kyty", why) && pairing.Begin("Kyty", why));
		host.doors[0] = KytyLink::Address::Loopback(KytyLink::Family::V4, 0);
		host.doors[1] = KytyLink::Address::Loopback(KytyLink::Family::V6, 0); // for another device: to the library a device is its address
		if (!session.Begin(host, {.width = 1280, .height = 720}, error)) { // (a machine without IPv6)
			host.doors[1] = {};
			error.Clear();
			CHECK(session.Begin(host, {.width = 1280, .height = 720}, error));
		}
	}
	~Paired() {
		session.End();
		pairing.End();
		std::filesystem::remove_all(std::filesystem::path(settings.folder).parent_path());
	}
	void Let(bool on) {
		CHECK(pairing.LetAsk(on, why));
		std::this_thread::sleep_for(std::chrono::milliseconds(250)); // until the door knows it
	}
	void               Ask() { asks.Ask(session.Door(0), own); }
	[[nodiscard]] bool CodeIsThere() {
		return Within(3000, [this] { return asks.Status().code_shown && !pairing.New().code.empty(); });
	}
	[[nodiscard]] bool IsRefused() { // as by a machine that pairs with nobody
		return Within(3000, [this] { return asks.Status().problem == KytyLink::Problem::NotStarted; }) && std::strcmp(asks.Status().note, "Turned away") != 0 && pairing.New().code.empty();
	}
	void Connect() { app.Connect(session.Door(0), {own, pairing.Library().Shown()}, {}); }
};

std::string AnotherCode(std::string code) {
	code[5] = code[5] == '9' ? '0' : static_cast<char>(code[5] + 1);
	return code;
}

// The Decky plugin's questions, over the socket.
std::string AskKyty(const std::string& folder, const std::string& question) {
	const int   fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	sockaddr_un at {};
	at.sun_family = AF_UNIX;
	(folder + "/control").copy(at.sun_path, sizeof(at.sun_path) - 1);
	std::string answer;
	if (connect(fd, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0 && send(fd, question.data(), question.size(), MSG_NOSIGNAL) >= 0) {
		answer.resize(65536);
		answer.resize(static_cast<size_t>(std::max<ssize_t>(recv(fd, answer.data(), answer.size(), 0), 0)));
	}
	close(fd);
	return answer;
}

std::string Messages() {
	std::lock_guard lock(g_messages_mutex);
	return g_messages;
}

void PairedByACode() {
	using May = NewDevices::May;
	Paired p(Alone("code"));
	CHECK(Mode(p.settings.folder) == 0700 && Mode(p.settings.folder + "/key") == 0600 && p.pairing.List().empty());

	// Asked at once, with nothing before it: a wrong code, the next one by itself, the right one.
	CHECK(p.pairing.New().may == May::Allowed && !std::filesystem::exists(p.settings.folder + "/new-devices"));
	p.Ask();
	CHECK(p.CodeIsThere() && g_code_shown);
	const auto first = p.pairing.New();
	CHECK(first.code.size() == 6 && std::all_of(first.code.begin(), first.code.end(), [](char c) { return c >= '0' && c <= '9'; }) && first.device == "Test app");
	p.asks.Send(AnotherCode(first.code));
	CHECK(Within(3000, [&] { return p.asks.Status().wrong_codes == 1; }) && p.CodeIsThere());
	p.asks.Send(p.pairing.New().code);
	CHECK(Within(3000, [&] { return p.asks.Status().paired; }) && Within(1000, [&] { return p.pairing.New().code.empty(); }) && p.pairing.New().may == May::Allowed);
	CHECK(!g_code_shown && p.pairing.New().code.empty() && p.pairing.New().device.empty());
	auto list = p.pairing.List();
	CHECK(list.size() == 1 && list[0].name == "Test app" && !list[0].connected && list[0].days == 0 && !list[0].id.empty());

	// It connects by its key, is unpaired while it is there, and does not come back by it.
	p.Connect();
	CHECK(Within(5000, [&] { return p.app.Status().link == KytyLink::LinkStep::Connected && p.pairing.List()[0].connected; }));
	CHECK(p.pairing.Unpair(list[0].id, p.why) && p.pairing.List().empty());
	CHECK(Within(3000, [&] { return p.app.Status().problem == KytyLink::Problem::Unpaired; }));
	p.Connect();
	CHECK(Within(8000, [&] { return p.app.Status().problem == KytyLink::Problem::OtherKey; }));
	p.why.clear();
	CHECK(!p.pairing.Unpair(list[0].id, p.why) && !p.why.empty() && !p.pairing.Unpair("x", p.why));

	// Blocked while a code is there: that goes, the device hears it, and nobody gets one. Allowed again, it may ask: it waits only as long as each one that did not try its code.
	p.Ask();
	CHECK(p.CodeIsThere());
	const auto before = Libs::Vr::g_link_revision.load();
	p.pairing.LetAskSoon(false); // (as the menu does)
	CHECK(Within(1000, [&] { return p.pairing.New().code.empty(); }) && !g_code_shown && p.pairing.New().may == May::Blocked && Libs::Vr::g_link_revision > before);
	CHECK(Within(1000, [&] { return p.asks.Status().problem != KytyLink::Problem::None; }));
	p.Ask();
	CHECK(p.IsRefused() && !g_code_shown);
	p.Let(true);
	p.Ask();
	CHECK(Within(3000, [&] { return p.asks.Status().step == KytyLink::PairingStep::Wait && p.asks.Status().wait_s > 0 && p.asks.Status().wait_s <= 60; }) && p.pairing.New().code.empty());
}

// Kept from one title to the next, in a file of its own.
void AllowedOrBlocked() {
	using May = NewDevices::May;
	namespace fs        = std::filesystem;
	const auto settings = Alone("new");
	const fs::path file = fs::path(settings.folder) / "new-devices";
	std::string    why;
	const auto     text = [&file] {
		std::ifstream in(file);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	const auto next = [&settings] { // what the next title says
		Pairing     p(settings);
		std::string none;
		CHECK(p.New().may == May::Blocked && p.Begin("Kyty", none)); // (before that it is not known)
		return p.New().may;
	};
	CHECK(next() == May::Allowed && !fs::exists(file));
	for (const bool on: {false, true, false}) {
		{
			Pairing p(settings);
			CHECK(!p.LetAsk(on, why) && p.Begin("Kyty", why) && p.LetAsk(on, why) && p.New().may == (on ? May::Allowed : May::Blocked));
		}
		CHECK(text() == (on ? "allowed\n" : "blocked\n") && Mode(file) == 0600 && !fs::exists(file.string() + ".new")); // (decky-plugin/tests/test_link.py has the same words)
		CHECK(next() == (on ? May::Allowed : May::Blocked));
	}
	// The title ends right after the press.
	{
		Pairing p(settings);
		CHECK(p.Begin("Kyty", why));
		p.LetAskSoon(true);
	}
	CHECK(text() == "allowed\n");
	// One that is of no use: blocked, and left as it is until the player says something.
	for (const std::string& wrong: {std::string(), std::string("allowed"), std::string("rubbish\n"), std::string("allowed\nblocked\n"), std::string(1000, 'x')}) {
		std::ofstream(file, std::ios::trunc) << wrong;
		CHECK(next() == May::Blocked && text() == wrong);
	}
	std::ofstream(file, std::ios::trunc) << "allowed\n";
	CHECK(next() == May::Allowed);
	fs::permissions(file, fs::perms::group_write, fs::perm_options::add); // another one could have written it
	CHECK(next() == May::Blocked);
	fs::permissions(file, fs::perms::group_write, fs::perm_options::remove);
	CHECK(next() == May::Allowed);
	fs::rename(file, file.string() + "-elsewhere"); // a link is not followed, wherever it leads
	fs::create_symlink(file.string() + "-elsewhere", file);
	CHECK(next() == May::Blocked);
	fs::remove(file);
	fs::create_directories(file / "full"); // cannot be read, nor written
	{
		Paired p(settings);
		CHECK(p.pairing.New().may == May::Blocked);
		p.Ask();
		CHECK(p.IsRefused());
		fs::remove_all(file);
		p.Let(true);
		// It cannot be written: it stays as it is, and that is said.
		fs::remove(file);
		fs::create_directories(file / "full");
		g_messages.clear();
		p.pairing.LetAskSoon(false);
		CHECK(Within(1000, [] { return Messages() == "New devices|Cannot be saved\n"; }) && p.pairing.New().may == May::Allowed);
		CHECK(AskKyty(p.settings.folder, "new blocked") == "KytyLink 1\nerror Cannot be saved\nend\n" && p.pairing.New().may == May::Allowed);
		p.Ask();
		CHECK(p.CodeIsThere());
		fs::remove_all(file);
		CHECK(p.pairing.LetAsk(false, p.why) && text() == "blocked\n" && Within(1000, [&] { return p.pairing.New().code.empty(); }));
	}
}

void TurnedAway() {
	Paired p(Alone("away"));
	p.pairing.TurnAway(); // nobody is there: that is not kept for the next one
	p.Ask();
	CHECK(p.CodeIsThere());
	p.pairing.TurnAway();
	CHECK(Within(1000, [&] { return p.pairing.New().code.empty(); }) && !g_code_shown && p.pairing.New().may == NewDevices::May::Allowed);
	CHECK(Within(3000, [&] { return std::strcmp(p.asks.Status().note, "Turned away") == 0; }));
	p.Ask();
	CHECK(Within(3000, [&] { return p.asks.Status().step == KytyLink::PairingStep::Wait && p.asks.Status().wait_s > 500; }) && p.pairing.New().code.empty());
}

// Five wrong codes of one device: that one is locked and hears so. Kyty knows nothing of it: "New devices" stays what it is and can be changed, the TV says nothing, and
// another device is paired meanwhile.
void Locked() {
	using May = NewDevices::May;
	Paired p(Alone("locked"));
	p.Ask();
	g_messages.clear();
	for (uint32_t i = 1; i <= 5; i++) {
		CHECK(p.CodeIsThere());
		p.asks.Send(AnotherCode(p.pairing.New().code));
		CHECK(Within(3000, [&] { return p.asks.Status().wrong_codes == i; }));
	}
	CHECK(p.asks.Status().step == KytyLink::PairingStep::TooManyTries && p.asks.Status().wait_s == 60);
	CHECK(Within(1000, [&] { return p.pairing.New().code.empty(); }) && p.pairing.New().may == May::Allowed && !g_code_shown);
	const auto is_locked = [&] {
		p.Ask();
		return Within(3000, [&] { return p.asks.Status().step == KytyLink::PairingStep::TooManyTries && p.asks.Status().wait_s > 0; }) && p.pairing.New().code.empty() && !g_code_shown;
	};
	CHECK(is_locked());
	p.Let(false);
	CHECK(p.pairing.New().may == May::Blocked && AskKyty(p.settings.folder, "list") == "KytyLink 1\nnew blocked\nend\n");
	p.Ask();
	CHECK(p.IsRefused());
	p.Let(true);
	CHECK(p.pairing.New().may == May::Allowed && AskKyty(p.settings.folder, "list") == "KytyLink 1\nnew allowed\nend\n" && is_locked());
	if (p.session.Door(1).family == KytyLink::Family::None) {
		std::printf("no IPv6 here: another device beside one that is locked was left out\n");
	} else {
		KytyLink::AppPairing other("Other app");
		other.Ask(p.session.Door(1), p.own);
		CHECK(Within(3000, [&] { return other.Status().code_shown && !p.pairing.New().code.empty(); }) && p.pairing.New().device == "Other app");
		p.Ask(); // the first one is still locked, and the other one's code stays
		CHECK(Within(3000, [&] { return p.asks.Status().step == KytyLink::PairingStep::TooManyTries; }) && !p.pairing.New().code.empty());
		other.Send(p.pairing.New().code);
		CHECK(Within(3000, [&] { return other.Status().paired && p.pairing.List().size() == 1; }));
	}
	CHECK(Messages().empty());
}

// The disk is full, as a folder in the list's place shows it: what cannot be written is said, for as long as that is so.
void NoRoomOnTheDisk() {
	namespace fs = std::filesystem;
	Paired     p(Alone("disk"));
	const auto list = fs::path(p.settings.folder) / "devices", aside = fs::path(p.settings.folder) / "aside";
	// A folder in the list's place, and the old list there again. Each in one step: Kyty may save as soon as there is room, and that must not be undone here.
	const auto change = [&] {
		if (fs::exists(list)) {
			CHECK(renameat2(AT_FDCWD, aside.c_str(), AT_FDCWD, list.c_str(), RENAME_EXCHANGE) == 0);
		} else {
			fs::rename(aside, list); // (there is none at first)
		}
	};
	const auto full = [&](bool on) {
		if (on) {
			fs::create_directories(aside / "full");
			change();
		} else if (fs::exists(aside)) {
			change();
			fs::remove_all(aside);
		} else {
			fs::remove_all(list);
		}
	};
	const auto pair = [&] {
		p.Ask();
		CHECK(p.CodeIsThere());
		p.asks.Send(p.pairing.New().code);
	};
	g_messages.clear();
	full(true);
	pair();
	CHECK(Within(3000, [] { return Messages() == "Not paired|Cannot be saved\n"; }) && p.pairing.List().empty() && !p.asks.Status().paired);
	full(false);
	pair();
	CHECK(Within(3000, [&] { return p.pairing.List().size() == 1; }) && !p.pairing.New().unsaved);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));

	// From the menu: off the list with the call, and the caller does not wait for the disk.
	const std::string id = p.pairing.List()[0].id;
	full(true);
	p.pairing.UnpairSoon(id);
	CHECK(p.pairing.List().empty());
	CHECK(Within(5000, [&] { return p.pairing.New().unsaved; }) && p.pairing.List().empty()); // (a disk that is busy takes its time)
	std::this_thread::sleep_for(std::chrono::milliseconds(1500)); // (it is tried again meanwhile)
	CHECK(p.pairing.New().unsaved && AskKyty(p.settings.folder, "list") == "KytyLink 1\nnew allowed\nnot-saved\nend\n");
	const auto before = Libs::Vr::g_link_revision.load();
	full(false); // there is room again, and the menu hears of it without having asked
	CHECK(Within(3000, [&] { return !p.pairing.New().unsaved; }) && Within(2000, [&] { return Libs::Vr::g_link_revision > before; }));
	CHECK(AskKyty(p.settings.folder, "list") == "KytyLink 1\nnew allowed\nend\n");
	std::ifstream in(list);
	CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "KytyLink devices 1\nend\n");

	// The title ends right after the press.
	pair();
	CHECK(Within(3000, [&] { return p.pairing.List().size() == 1; }));
	p.pairing.UnpairSoon(p.pairing.List()[0].id);
	p.pairing.End();
	std::ifstream after(list);
	CHECK(std::string(std::istreambuf_iterator<char>(after), {}) == "KytyLink devices 1\nend\n");
}

// One program at a time has the files, and one that are of no use are left as they are.
void WhoseFiles() {
	namespace fs        = std::filesystem;
	const auto  settings = Alone("files");
	std::string why;
	{
		Pairing first(settings), second(settings);
		CHECK(first.Begin("Kyty", why) && !second.Begin("Kyty", why) && why.find("in use") != std::string::npos && second.List().empty());
		CHECK(!second.Unpair("x", why));
		first.End();
		CHECK(second.Begin("Kyty", why) && !first.Unpair("x", why));
	}
	const fs::path folder = settings.folder;
	std::ofstream(folder / "devices") << "rubbish";
	fs::permissions(folder / "devices", fs::perms::owner_read | fs::perms::owner_write);
	{
		Pairing p(settings);
		why.clear();
		CHECK(!p.Begin("Kyty", why) && why.find("damaged") != std::string::npos && fs::file_size(folder / "devices") == 7);
		fs::remove(folder / "devices"); // tried again
		CHECK(p.Begin("Kyty", why));
	}
	fs::permissions(folder, fs::perms::others_exec, fs::perm_options::add);
	Pairing p(settings);
	CHECK(!p.Begin("Kyty", why) && why.find("chmod 700") != std::string::npos);
	fs::remove_all(folder.parent_path());
}

void ThePluginAsks() {
	Paired     p(Alone("control"));
	const auto ask = [&](const std::string& question) { return AskKyty(p.settings.folder, question); };
	CHECK(ask("list") == "KytyLink 1\nnew allowed\nend\n");
	CHECK(ask("new blocked") == "KytyLink 1\nnew blocked\nend\n" && p.pairing.New().may == NewDevices::May::Blocked);
	CHECK(ask("new allowed") == "KytyLink 1\nnew allowed\nend\n" && p.pairing.New().may == NewDevices::May::Allowed);
	std::this_thread::sleep_for(std::chrono::milliseconds(250)); // (as Let)
	p.Ask();
	CHECK(p.CodeIsThere());
	const auto code = p.pairing.New().code;
	const auto said = ask("list");
	CHECK(said == "KytyLink 1\nnew allowed\nasks Test app\nend\n" && said.find(code) == std::string::npos); // the code is on the TV alone
	p.asks.Send(code);
	CHECK(Within(3000, [&] { return p.asks.Status().paired && p.pairing.List().size() == 1; }));
	const std::string id = p.pairing.List()[0].id;
	CHECK(Within(1000, [&] { return ask("list") == "KytyLink 1\nnew allowed\ndevice " + id + " 0 0 Test app\nend\n"; }));
	p.Connect();
	CHECK(Within(5000, [&] { return ask("list").find("device " + id + " 1 0 ") != std::string::npos; }));
	// One that says nothing does not keep the next one waiting for long.
	const int   silent = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	sockaddr_un at {};
	at.sun_family = AF_UNIX;
	(p.settings.folder + "/control").copy(at.sun_path, sizeof(at.sun_path) - 1);
	CHECK(connect(silent, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0);
	const auto before = KytyLink::NowUs();
	CHECK(!ask("list").empty() && KytyLink::NowUs() - before < SECOND);
	close(silent);
	CHECK(ask("unpair " + id) == "KytyLink 1\nnew allowed\nend\n" && Within(3000, [&] { return p.app.Status().problem == KytyLink::Problem::Unpaired; }));
	for (const auto& wrong: {std::string("unpair " + id), std::string("unpair "), std::string("rubbish"), std::string(1000, 'x')}) {
		CHECK(ask(wrong).starts_with("KytyLink 1\nerror ") && ask(wrong).ends_with("\nend\n"));
	}
	p.pairing.BySecret("PC");
	CHECK(ask("list") == "KytyLink 1\nnew allowed\ndevice - 1 0 PC\nend\n");
	p.pairing.End();
	CHECK(ask("list").empty() && !std::filesystem::exists(p.settings.folder + "/control"));
}

// Which devices may start and close titles: kept by their keys, whoever is paired.
void WhoMayStart() {
	namespace fs = std::filesystem;
	const auto settings = Alone("starts");
	const auto file     = fs::path(settings.folder) / "watch-only";
	const auto text     = [&file] {
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
	};
	KytyLink::DeviceKey one, two;
	KytyLink::Error     error;
	std::string         why;
	CHECK(one.Make(error) && two.Make(error));
	const std::string a = KytyLink::TextOf(one.Shown()).data(), b = KytyLink::TextOf(two.Shown()).data();
	{
		Pairing p(settings);
		CHECK(p.Begin("Kyty", why));
		p.End();
		KytyLink::KnownDevices known;
		CHECK(known.Add(one.Shown(), std::string_view("One"), 1700000000, error) && known.Add(two.Shown(), std::string_view("Two"), 1700000000, error) && known.Store(fs::path(settings.folder) / "devices", error));
	}
	int told = 0;
	{
		Pairing p(settings, Pairing::For::Title, [&told] { told++; });
		CHECK(p.Begin("Kyty", why) && p.MayStart(one.Shown()) && p.MayStart(two.Shown()) && p.List()[0].may_start && !fs::exists(file));
		const auto ask = [&](const std::string& question) { return AskKyty(settings.folder, question); };
		CHECK(ask("list").find("watch-only") == std::string::npos);
		const auto said = ask("starts " + a + " blocked");
		CHECK(said.starts_with("KytyLink 1\nnew allowed\ndevice " + a + " 0 ") && said.ends_with("Two\nwatch-only " + a + "\nend\n") && told == 1);
		CHECK(!p.MayStart(one.Shown()) && p.MayStart(two.Shown()) && text() == a + "\n" && Mode(file) == 0600);
		CHECK(ask("starts " + a + " blocked").ends_with("watch-only " + a + "\nend\n") && text() == a + "\n"); // (once)
		CHECK(ask("starts " + b + " blocked").ends_with("watch-only " + a + "\nwatch-only " + b + "\nend\n"));
		CHECK(ask("starts " + b + " allowed").ends_with("watch-only " + a + "\nend\n") && p.MayStart(two.Shown()) && told == 4);
		for (const auto& wrong: {"starts x allowed", "starts  blocked", "starts blocked", "starts"}) {
			CHECK(ask(wrong).find("\nerror ") != std::string::npos);
		}
		// Unpaired, it is on no list, and has not got the right back when it is paired again.
		CHECK(p.Unpair(a, why) && ask("list").find(a) == std::string::npos && !p.MayStart(one.Shown()) && text() == a + "\n");
	}
	const auto next = [&](const KytyLink::DeviceKey& device) {
		Pairing p(settings);
		CHECK(p.Begin("Kyty", why));
		const bool may = p.MayStart(device.Shown());
		CHECK(Libs::Link::MayStart(settings.folder, device.Shown()) == may); // who has not got the files reads the same out of them
		return may;
	};
	CHECK(!next(one) && next(two));
	for (const std::string& wrong: {a, a + "\nx\n", std::string("x\n"), a + "\n\n"}) { // of no use: nobody may
		std::ofstream(file, std::ios::trunc) << wrong;
		CHECK(!next(two));
	}
	{
		Pairing p(settings);
		CHECK(p.Begin("Kyty", why) && !p.List()[0].may_start && p.LetStart(b, true, why) && p.MayStart(two.Shown()));
	}
	CHECK(next(two));
	fs::permissions(file, fs::perms::others_read, fs::perm_options::add);
	CHECK(!next(two));
	fs::remove(file);
	fs::create_directories(file / "full");
	{
		Pairing p(settings);
		CHECK(p.Begin("Kyty", why) && !p.MayStart(two.Shown()));
		CHECK(!p.LetStart(b, true, why) && why == "Cannot be saved" && !p.MayStart(two.Shown()));
	}
	fs::remove_all(fs::path(settings.folder).parent_path());
}

// After too many wrong codes the library says so once (KytyLink::PairingLimits has the rule, and its own tests).
void TooManyWrong() {
	using May = NewDevices::May;
	Paired p(Alone("guessed"));
	g_messages.clear();
	p.Ask();
	CHECK(p.CodeIsThere());
	const auto door = (KytyLink::PairingScreen*)&p.pairing; // (what its thread says)
	const auto file = [&p] {
		std::ifstream in(p.settings.folder + "/new-devices");
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	CHECK(file().empty());
	door->WrongCodes(37);
	CHECK(file() == "allowed\nwrong 37\n" && Mode(p.settings.folder + "/new-devices") == 0600 && p.pairing.New().may == May::Allowed && Messages().empty()); // at once: the device has not heard it yet
	door->WrongCodes(0);
	CHECK(file() == "allowed\n");
	door->WrongCodes(100);
	door->Shut();
	CHECK(p.pairing.New().may == May::Blocked && p.pairing.New().guessed && Messages() == "New devices|Blocked\n" && Within(1000, [&] { return p.pairing.New().code.empty(); }));
	CHECK(AskKyty(p.settings.folder, "list") == "KytyLink 1\nnew blocked\nguessed\nend\n");
	CHECK(file() == "blocked\nguessed\ntold\n" && AskKyty(p.settings.folder, "told").starts_with("KytyLink 1\nerror ")); // this title has told the player
	p.Ask();
	CHECK(p.IsRefused());
	CHECK(AskKyty(p.settings.folder, "new blocked") == "KytyLink 1\nnew blocked\nguessed\nend\n"); // that is no news
	CHECK(AskKyty(p.settings.folder, "new allowed") == "KytyLink 1\nnew allowed\nend\n" && !p.pairing.New().guessed && file() == "allowed\n" && Messages() == "New devices|Blocked\n");
}

// The block and the count outlive the program; only the player's word ends them, and he is told once.
void KeepsCount() {
	using May = NewDevices::May;
	namespace fs = std::filesystem;
	const auto  settings = Alone("count");
	const auto  file     = fs::path(settings.folder) / "new-devices";
	std::string why;
	const auto  has = [&file] {
		std::ifstream in(file);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	const auto with = [&](const std::string& text, auto look) { // the next program, which finds this
		{
			std::ofstream(file, std::ios::trunc) << text;
			fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
		}
		Pairing p(settings, Pairing::For::Service);
		CHECK(p.Begin("Kyty", why));
		look(p);
	};
	{
		Pairing p(settings, Pairing::For::Service);
		CHECK(p.Begin("Kyty", why));
	}
	g_messages.clear();
	with("allowed\nwrong 99\n", [&](Pairing& p) {
		CHECK(p.New().may == May::Allowed && !p.Library().IsShut());
		const auto door = (KytyLink::PairingScreen*)&p;
		door->WrongCodes(100);
		CHECK(has() == "blocked\nguessed\n");
		door->Shut();
	});
	CHECK(has() == "blocked\nguessed\n" && Messages().empty()); // it has no screen
	with(has(), [&](Pairing& p) {
		CHECK(p.New().may == May::Blocked && p.New().guessed && p.Library().IsShut());
		CHECK(AskKyty(settings.folder, "told") == "KytyLink 1\nnew blocked\nguessed\nend\n" && AskKyty(settings.folder, "told") == "KytyLink 1\nerror told already\nend\n" && has() == "blocked\nguessed\ntold\n");
	});
	with(has(), [&](Pairing& p) {
		CHECK(p.New().guessed && p.Library().IsShut() && !p.Tell(why) && p.LetAsk(true, why) && !p.Library().IsShut() && p.New().may == May::Allowed && has() == "allowed\n");
		CHECK(!p.Tell(why) && why == "nothing to tell");
	});
	with("allowed\nwrong 12\n", [&](Pairing& p) { CHECK(p.LetAsk(false, why) && has() == "blocked\n" && !p.New().guessed && p.LetAsk(true, why) && has() == "allowed\n"); });
	for (const std::string& wrong: {std::string(), std::string("allowed"), std::string("allowed\nwrong 0\n"), std::string("allowed\nwrong 100\n"), std::string("allowed\nwrong 07\n"), std::string("allowed\nwrong 7"),
	                                std::string("allowed\nwrong -1\n"), std::string("allowed\nguessed\n"), std::string("blocked\nwrong 7\n"), std::string("allowed\nwrong 7\nwrong 7\n"), std::string(5000, 'x')}) {
		with(wrong, [&](Pairing& p) { CHECK(p.New().may == May::Blocked && has() == wrong && p.LetAsk(true, why) && has() == "allowed\n"); }); // of no use, and left as it is until he says so
	}
	for (const auto& asking: {Asking {.wrong = 1}, Asking {.wrong = 99}, Asking {.allowed = false, .guessed = true}}) {
		CHECK(AskingFrom(TextOf(asking)) == asking);
	}
	// While it cannot be written it counts all the same, and is written as soon as it can be.
	fs::remove(file);
	fs::create_directories(file / "full");
	{
		Pairing p(settings, Pairing::For::Service);
		CHECK(p.Begin("Kyty", why) && p.New().may == May::Blocked && !p.LetAsk(true, why) && why == "Cannot be saved");
		((KytyLink::PairingScreen*)&p)->WrongCodes(100);
		CHECK(p.New().guessed);
		fs::remove_all(file);
		CHECK(Within(3000, [&] { return has() == "blocked\nguessed\n"; }));
	}
	fs::remove_all(fs::path(settings.folder).parent_path());
}

// What `watch` says, and that a service without anybody who watches shows no code to anybody.
void Watched() {
	namespace fs = std::filesystem;
	Paired            p(Alone("watch"));
	std::vector<char> room(65536);
	const auto        hear = [&](int fd) {
		const ssize_t got = recv(fd, room.data(), room.size(), 0);
		return std::string(room.data(), static_cast<size_t>(std::max<ssize_t>(got, 0)));
	};
	const auto watch = [&] {
		const int fd = Control::Call(p.settings.folder);
		CHECK(fd >= 0 && send(fd, "watch", 5, MSG_NOSIGNAL) == 5);
		return fd;
	};
	const int one = watch();
	CHECK(hear(one) == "KytyLink 1\nnew allowed\nend\n");
	p.Ask();
	CHECK(p.CodeIsThere());
	const auto code = p.pairing.New().code;
	CHECK(hear(one) == "KytyLink 1\nnew allowed\nasks Test app\ncode " + code + "\nend\n" && AskKyty(p.settings.folder, "list").find(code) == std::string::npos);
	std::string error;
	const auto  state = Control::Read("KytyLink 1\nnew allowed\nasks Test app\ncode " + code + "\nlater words\nend\n", error);
	CHECK(state && state->now.code == code && state->now.device == "Test app" && state->devices.empty());
	p.asks.Send(code);
	CHECK(Within(3000, [&] { return p.asks.Status().paired; }));
	std::string last;
	CHECK(Within(3000, [&] { return (last = hear(one)).find("\ndevice ") != std::string::npos && last.find("asks") == std::string::npos; }));
	CHECK(Control::Read(last, error)->devices == p.pairing.List());
	p.Connect(); // that somebody has come is no word of the devices' thread's: it is seen within a second
	CHECK(Within(3000, [&] { return hear(one).find(" 1 0 Test app\n") != std::string::npos; }));

	std::vector<int> others;
	for (size_t i = 0; i < Control::MOST_WATCHERS; i++) {
		others.push_back(watch());
	}
	CHECK(!hear(others[0]).empty() && !hear(others[Control::MOST_WATCHERS - 2]).empty() && hear(others.back()).empty()); // one too many
	for (const int fd: others) {
		close(fd);
	}
	close(one);
	for (const auto* wrong: {"", "KytyLink 2\nend\n", "KytyLink 1\nnew allowed\n", "KytyLink 1\nerror so it is\nend\n"}) {
		CHECK(!Control::Read(wrong, error));
	}
	CHECK(error == "so it is");
	const auto odd = Control::Read("KytyLink 1\nnew full\ndevice\ndevice x\ndevice - 1 -1 A  B \nwatch-only\nnot-saved\nguessed\nend\n", error);
	CHECK(odd && odd->devices.size() == 1 && odd->devices[0].id.empty() && odd->devices[0].name == "A  B " && odd->devices[0].days == -1 && odd->now.may == NewDevices::May::Full && odd->now.unsaved && odd->now.guessed);
}

// A title and the service: the service's own parts from the library, and a list with nothing in it.
class NoTitles final: public KytyLink::TitlesHere {
public:
	uint64_t             Revision() override { return 1; }
	bool                 Titles(std::vector<KytyLink::TitleFacts>& titles) override { titles.clear(); return true; }
	KytyLink::ArtLack    Art(const KytyLink::TitleId&, KytyLink::ArtKind, KytyLink::ArtSize, bool, bool, ArtCopy&) override { return KytyLink::ArtLack::NoArt; }
	KytyLink::RunAnswer  Start(const KytyLink::TitleId&, KytyLink::PlayOn, const KytyLink::TitleId&, KytyLink::LibraryText&) override { return KytyLink::RunAnswer::Failed; }
	std::optional<Ended> HasEnded(const KytyLink::TitleId&) override { return Ended {}; }
	void                 EndFromOutside(const KytyLink::TitleId&, int) override {}
	bool                 MayStart(const KytyLink::PublicKey&) override { return true; }
	void                 Log(const char*) override {}
};

void ATitleAtTheService() {
	using State = AtService::State;
	using May   = NewDevices::May;
	const auto  settings = Alone("service");
	std::string why;
	std::atomic<int>                   settled {0}, left {0};
	std::atomic<State>                 as {State::Off};
	std::atomic<bool>                  refuses {true};
	std::atomic<KytyLink::RunStep>     step {KytyLink::RunStep::Loading};
	KytyLink::Attach                   here;
	std::strcpy(here.title.data(), "MADE00001");
	const auto calls = [&]() -> AtService::Calls {
		return {.settle = [&](State state) { settled++; as = state; return !refuses.exchange(false); },
		        .now    = [&] { return KytyLink::TitleNow {.step = step, .takes_app = true}; },
		        .leave  = [&] { left++; }};
	};
	{ // no service: nothing of it is there but the library's thread
		AtService at(settings, here, calls());
		at.Begin();
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		CHECK(at.Now() == State::Alone && settled == 0 && at.List().empty());
	}
	auto off    = settings;
	off.service = false;

	Pairing                  devices(settings, Pairing::For::Service);
	NoTitles                 titles;
	KytyLink::LinkService    service;
	KytyLink::Error          error;
	KytyLink::DeviceKey      own;
	KytyLink::AppPairing     asks("Test app");
	const auto               begin = [&] {
		KytyLink::ServiceSettings s {.titles = &titles, .socket = std::filesystem::path(settings.folder) / "title"};
		CHECK(service.Begin(s, error));
	};
	CHECK(own.Make(error) && devices.Begin("Kyty", why));
	begin();
	const uint16_t port = [] { // a free one
		KytyLink::HostSession   some;
		KytyLink::SessionSecret secret;
		KytyLink::Error         none;
		CHECK(secret.Set(std::array<uint8_t, KytyLink::KEY_BYTES> {1}, none));
		KytyLink::HostSettings s {.secret = secret};
		s.doors[0] = KytyLink::Address::Loopback(KytyLink::Family::V4, 0);
		CHECK(some.Begin(s, {.width = 640, .height = 360}, none));
		return some.Door(0).port;
	}();
	const auto door = KytyLink::Address::Loopback(KytyLink::Family::V4, port);
	CHECK(service.Listen({door, {}}, &devices.Library(), error));
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	asks.Ask(door, own); // nobody is there to show a code
	CHECK(Within(3000, [&] { return asks.Status().problem == KytyLink::Problem::NotStarted; }) && devices.New().may == May::Allowed);
	{
		AtService none(off, here, calls());
		none.Begin();
		CHECK(none.Now() == State::Alone);
	}

	g_messages.clear();
	AtService at(settings, here, calls());
	at.Begin();
	CHECK(at.Now() == State::Attached && at.HasDoor()); // (with its first look)
	CHECK(Within(6000, [&] { return settled == 2; }) && as == State::Attached); // (asked again, because it could not at first)
	CHECK(Within(3000, [&] { return at.New().may == May::Allowed; }) && at.List().empty());
	CHECK(Within(3000, [&] { return service.Status().now.step == KytyLink::RunStep::Loading && service.Status().now.takes_app; }));
	step = KytyLink::RunStep::Running;
	CHECK(Within(3000, [&] { return service.Status().now.step == KytyLink::RunStep::Running; }));

	// The code is on this title's screen, and goes when it is turned away or typed.
	std::this_thread::sleep_for(std::chrono::milliseconds(250));
	asks.Ask(door, own);
	CHECK(Within(3000, [&] { return asks.Status().code_shown && !at.New().code.empty() && at.New().device == "Test app"; }) && g_code_shown && at.New().code == devices.New().code);
	asks.Send(at.New().code);
	CHECK(Within(3000, [&] { return asks.Status().paired && at.List().size() == 1 && at.New().code.empty(); }) && !g_code_shown);
	const auto id = at.List()[0].id;
	CHECK(at.MayStart(id) && devices.LetStart(id, false, why) && Within(2000, [&] { return !at.MayStart(id) && !at.List()[0].may_start; }) && !at.MayStart("x"));
	at.LetAskSoon(false);
	CHECK(Within(2000, [&] { return at.New().may == May::Blocked && devices.New().may == May::Blocked; }));
	((KytyLink::PairingScreen&)devices).WrongCodes(100);
	((KytyLink::PairingScreen&)devices).Shut();
	CHECK(Within(2000, [&] { return at.New().guessed; }) && Within(1000, [] { return Messages() == "New devices|Blocked\n"; })); // on this title's screen
	CHECK(!devices.Tell(why) && why == "told already"); // so nobody else tells him, a title that comes later neither
	at.LetAskSoon(true);
	CHECK(Within(2000, [&] { return at.New().may == May::Allowed && !at.New().guessed; }));
	at.UnpairSoon(id);
	CHECK(at.List().empty() && Within(2000, [&] { return devices.List().empty(); }));

	// The service is gone for a moment, and back; then it is switched off.
	service.End(false);
	CHECK(Within(2000, [&] { return as == State::Waits; }) && at.Now() == State::Waits);
	begin();
	CHECK(Within(3000, [&] { return as == State::Attached; }) && !at.HasDoor());
	CHECK(service.Listen({door, {}}, &devices.Library(), error) && Within(2000, [&] { return at.HasDoor(); }));
	service.End(true);
	CHECK(Within(2000, [&] { return as == State::Off; }) && left == 0);
	at.End({.why = KytyLink::RunEnd::Quit});
	devices.End();
	std::filesystem::remove_all(std::filesystem::path(settings.folder).parent_path());
}

#define CASE(name) {#name, name}
constexpr SideBySide::Case<void (*)()> CASES[] = {
	CASE(PadThatGoes), CASE(PadOfTheApp), CASE(WhoeverListensLast), CASE(NoRoomOnTheDisk), CASE(ATitleAtTheService), CASE(Locked), CASE(Watched),
	CASE(PairedByACode), CASE(ThePluginAsks), CASE(WhoMayStart), CASE(TooManyWrong), CASE(KeepsCount), CASE(PadKinds), CASE(Pieces), CASE(Mixed),
	CASE(WhoIsPaired), CASE(AllowedOrBlocked), CASE(TurnedAway), CASE(WhoseFiles), CASE(Switches), CASE(WhenDue), CASE(HowLarge), CASE(HowOften), CASE(InTurn),
	CASE(AskedAgain), CASE(Where), CASE(Secret), CASE(WhoIsToBlame), CASE(Controllers), CASE(HandsOfANewerApp), CASE(UnseenHands),
	CASE(WhatIsHeard), CASE(WhomItIsFor), CASE(Menu)};
#undef CASE

} // namespace

int main(int argc, char** argv) {
	int         code = 0;
	const auto* mine = argc < 2 ? nullptr : SideBySide::Mine(argv[1], std::span(CASES), code);
	if (mine != nullptr) {
		mine->run();
	} else if (argc < 2 && (code = SideBySide::All(std::span(CASES))) == 0) {
		std::printf("LinkTests: ok\n");
	}
	return code;
}
