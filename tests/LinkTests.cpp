// What KytyLink's end decides without a GPU (graphics/presentation/link): switches, sizes, speed, where it listens, its secret, the headset's controllers, and the menu
// on its way to an app of the library's own, over this machine's loopback.
#include "graphics/presentation/link/headset.h"
#include "graphics/presentation/link/homeAddress.h"
#include "graphics/presentation/link/overlayEnd.h"
#include "graphics/presentation/link/secret.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/link/sizes.h"
#include "graphics/presentation/link/sound.h"
#include "session/appSession.h"
#include "session/hostSession.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Libs::Link;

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
	CHECK(s.on && s.sound && s.menu && s.eyes && s.port == 47800 && s.at.empty() && s.folder == "/home/x/.config/KytyPS5-Native/kytylink.d");
	s = with({{"KYTY_KYTYLINK", "1"}, {"KYTY_KYTYLINK_SOUND", "0"}, {"KYTY_KYTYLINK_MENU", "0"}, {"KYTY_KYTYLINK_EYES", "0"}, {"KYTY_KYTYLINK_PORT", "50000"}, {"XDG_CONFIG_HOME", "/c"}});
	CHECK(s.on && !s.sound && !s.menu && !s.eyes && s.port == 50000 && s.folder == "/c/KytyPS5-Native/kytylink.d");
	for (const char* port: {"80", "70000", "x", "50000x"}) { // none that it could have
		CHECK(with({{"KYTY_KYTYLINK_PORT", port}}).port == 47800);
	}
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
	CHECK((Share(title, 75) == Size {2880, 1620}) && Share(title, 100) == title);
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
	PictureRate r;
	CHECK(at(r, 120, 1, now) == 60000 && at(r, 120, 2, now) == 120000);
	CHECK(at(r, 60, 2.5, now) == 120000 && at(r, 60, 4, now) == 60000); // (a slow scene alone does not count)
	CHECK(at(r, 90, 5, now) == 90000);
	now += 10000000; // it loads
	CHECK(r.Step(now) == 90000 && at(r, 90, 5, now) == 90000);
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
}

void Secret() {
	namespace fs         = std::filesystem;
	const fs::path     at = fs::temp_directory_path() / ("link-tests-" + std::to_string(getpid()));
	const fs::path     folder = at / "KytyPS5-Native" / "kytylink.d", file = folder / "secret";
	KytyLink::SessionSecret secret;
	std::string             why;
	CHECK(ReadOrMakeSecret(folder.string(), secret, why) && secret.Is() && why.empty());
	const auto mode = [](const fs::path& p) { return static_cast<unsigned>(fs::status(p).permissions()) & 0777u; };
	CHECK(mode(folder) == 0700 && mode(file) == 0600 && fs::file_size(file) == 65);
	std::string first, second;
	std::getline(std::ifstream(file), first);
	KytyLink::SessionSecret again;
	CHECK(ReadOrMakeSecret(folder.string(), again, why) && again.Is());
	std::getline(std::ifstream(file), second);
	CHECK(first.size() == 64 && first == second && first != std::string(64, first[0])); // it stays
	fs::permissions(file, fs::perms::group_read, fs::perm_options::add);
	CHECK(!ReadOrMakeSecret(folder.string(), again, why) && !again.Is() && why.find("chmod 600") != std::string::npos && why.find(first) == std::string::npos);
	fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
	fs::permissions(folder, fs::perms::others_exec, fs::perm_options::add);
	why.clear();
	CHECK(!ReadOrMakeSecret(folder.string(), again, why) && why.find("chmod 700") != std::string::npos);
	fs::remove_all(at);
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
	CHECK(((out[0].has | out[1].has) & (Libs::Vr::VR_BUTTON_VIEW | Libs::Vr::VR_BUTTON_UP)) == 0 && (out[0].has & Libs::Vr::VR_BUTTON_X) != 0);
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
	CHECK((out[0].has & Libs::Vr::VR_BUTTON_VIEW) != 0 && (out[1].has & Libs::Vr::VR_BUTTON_X) != 0 && (out[0].has & Libs::Vr::VR_BUTTON_X) == 0);
	CHECK(!PoseOf({}).valid && PoseOf(KytyLink::Pose {}).valid && ProfileName(pad) == "frame_controller_valve");
}

void WhatIsHeard() {
	namespace Tap = Libs::Audio::Tap;
	bool                 heard = true;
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
		Sound sound([&] { return heard; }, [&](std::span<const uint8_t> samples) {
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
		CHECK(Within(8000, [this] { return host.Status().connection != 0; }));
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
	CHECK(end.Show(menu.data(), SIZE, true, bytes) && bytes != 0 && Within(2000, look) && last.wants_input);
	bytes = 0;
	CHECK(end.Show(menu.data(), SIZE, true, bytes) && bytes == 0); // as it was
	menu[(100 * 320 + 50) * 4] = 200;
	menu[(110 * 320 + 60) * 4] = 100;
	CHECK(end.Show(menu.data(), SIZE, true, bytes) && Within(2000, look) && last.x == 50 && last.y == 100 && last.part_width == 11 && last.part_height == 11);
	CHECK(end.Show(menu.data(), SIZE, false, bytes) && Within(2000, [&] { return look() && !last.wants_input; }) && last.part_width == 0);
	for (int i = 0; i < 50; i++) { // faster than they can be coded: the last one counts
		std::fill(menu.begin() + i * 4000, menu.begin() + i * 4000 + 3000, static_cast<uint8_t>(i));
		CHECK(end.Show(menu.data(), SIZE, true, bytes));
	}
	CHECK(Within(2000, look));
	end.Gone();
	end.Forget();
	CHECK(Within(2000, [&] { return !look() && last.width == 0; }));
	CHECK(end.Show(menu.data(), SIZE, true, bytes) && Within(2000, look)); // all of it again
	// Another app has nothing of it.
	p.app.Disconnect();
	CHECK(Within(5000, [&] { return p.host.Status().connection == 0; }) && !end.Show(menu.data(), {160, 90}, true, bytes));
	p.app.Connect(p.host.Door(0), p.secret, {});
	CHECK(Within(8000, [&] { return p.host.Status().connection != 0; }));
	seen.clear();
	CHECK(end.Show(menu.data(), SIZE, true, bytes) && Within(2000, look));
}

} // namespace

int main() {
	Switches();
	HowLarge();
	HowOften();
	Where();
	Secret();
	Controllers();
	WhatIsHeard();
	Menu();
	std::printf("LinkTests: ok\n");
	return 0;
}
