// The app's pads as Steam sees them (src/link_steam/steamPad.h): what is pressed, and what vibrates. Plain calculation; with "device" it makes a real one by uinput and reads it (never in the test run).
#include "link_steam/steamPad.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

using namespace Libs::LinkSteam;
using KytyLink::PadButton;
using Event  = PadSteps::Event;
using Events = std::vector<Event>;

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("LinkSteamPadTests.cpp:%d: failed: %s\n", __LINE__, #x);                                       \
			std::fflush(stdout);                                                                                       \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)

constexpr uint64_t MS = 1000, T = 1000000;

void Held() {
	PadSteps           pad;
	KytyLink::PadState now;
	CHECK(pad.Step(T).empty() && pad.Due() == PadSteps::NOT_BEFORE);
	now.Set(PadButton::South, true);
	now.Set(PadButton::Guide, true);
	pad.Take(now);
	CHECK(pad.Due() == 0 && pad.Step(T) == (Events {{EV_KEY, BTN_SOUTH, 1}, {EV_KEY, BTN_MODE, 1}}));
	pad.Take(now); // the same state comes again and again
	CHECK(pad.Step(T + 100 * MS).empty() && pad.Due() == PadSteps::NOT_BEFORE);
	now.Set(PadButton::South, false);
	pad.Take(now);
	CHECK(pad.Step(T + 200 * MS) == (Events {{EV_KEY, BTN_SOUTH, 0}}));
	// Let go before anybody could have seen it: it stays for its time.
	now.Set(PadButton::North, true);
	pad.Take(now);
	CHECK(pad.Step(T + 300 * MS) == (Events {{EV_KEY, BTN_Y, 1}})); // Linux's name for it is BTN_WEST
	now.Set(PadButton::North, false);
	pad.Take(now);
	CHECK(pad.Step(T + 310 * MS).empty() && pad.Due() == T + 300 * MS + PadSteps::SEEN_US);
	CHECK(pad.Step(T + 325 * MS) == (Events {{EV_KEY, BTN_Y, 0}}) && pad.Due() == PadSteps::NOT_BEFORE);
}

// Pressed and let go, twice, between two states that came: both are seen, one after the other.
void Missed() {
	PadSteps           pad;
	KytyLink::PadState now;
	for (int i = 0; i < 2; i++) {
		now.Set(PadButton::East, true);
		now.Set(PadButton::East, false);
	}
	pad.Take(now);
	std::string seen;
	for (uint64_t at = T; at < T + 300 * MS; at += MS) {
		CHECK(at < pad.Due() || !pad.Step(at).empty() || pad.Due() == PadSteps::NOT_BEFORE);
	}
	PadSteps again;
	again.Take(now);
	uint64_t last = 0;
	for (uint64_t at = T; at < T + 300 * MS; at += MS) {
		for (const auto& e: again.Step(at)) {
			CHECK(e.type == EV_KEY && e.code == BTN_B && (last == 0 || at - last >= PadSteps::SEEN_US));
			seen += e.value != 0 ? '1' : '0';
			last = at;
		}
	}
	CHECK(seen == "1010");
}

void Axes() {
	PadSteps           pad;
	KytyLink::PadState now;
	now.sticks   = {-32768, 32767, 5, 0};
	now.triggers = {32767, 1};
	now.Set(PadButton::Up, true);
	now.Set(PadButton::Left, true);
	pad.Take(now);
	CHECK(pad.Step(T) == (Events {{EV_ABS, ABS_X, -32768}, {EV_ABS, ABS_Y, 32767}, {EV_ABS, ABS_RX, 5}, {EV_ABS, ABS_Z, 255}, {EV_ABS, ABS_HAT0X, -1}, {EV_ABS, ABS_HAT0Y, -1}}));
	now.Set(PadButton::Left, false);
	now.Set(PadButton::Right, true);
	now.sticks[0] = 0;
	pad.Take(now);
	CHECK(pad.Step(T + 100 * MS) == (Events {{EV_ABS, ABS_X, 0}, {EV_ABS, ABS_HAT0X, 1}}));
	// All of it goes back when the app says nothing any more: HostPads gives an empty state then, with the same count of presses.
	KytyLink::PadState nothing;
	nothing.presses = now.presses;
	pad.Take(nothing);
	CHECK(pad.Step(T + 200 * MS) == (Events {{EV_ABS, ABS_Y, 0}, {EV_ABS, ABS_RX, 0}, {EV_ABS, ABS_Z, 0}, {EV_ABS, ABS_HAT0X, 0}, {EV_ABS, ABS_HAT0Y, 0}}));
}

void Rumble() {
	const auto effect = [](int16_t id, uint16_t strong, uint16_t weak, uint16_t length, uint16_t delay = 0) {
		ff_effect e {};
		e.type                      = FF_RUMBLE;
		e.id                        = id;
		e.u.rumble.strong_magnitude = strong;
		e.u.rumble.weak_magnitude   = weak;
		e.replay                    = {.length = length, .delay = delay};
		return e;
	};
	using Motors = PadRumble::Motors;
	PadRumble rumble;
	rumble.Play(0, 1, T); // none was given
	CHECK(rumble.Now(T) == Motors {});
	rumble.Upload(effect(0, 0x8000, 0x1000, 100));
	CHECK(rumble.Now(T) == Motors {});
	rumble.Play(0, 1, T);
	CHECK((rumble.Now(T + 50 * MS) == Motors {0x8000, 0x1000}) && rumble.Now(T + 100 * MS) == Motors {});
	rumble.Upload(effect(1, 0xffff, 0, 0)); // without an end
	rumble.Play(1, 1, T);
	rumble.Play(0, 3, T);
	CHECK((rumble.Now(T + 250 * MS) == Motors {0xffff, 0x1000}) && (rumble.Now(T + 1000 * T) == Motors {0xffff, 0}));
	rumble.Gain(0x7fff);
	CHECK((rumble.Now(T + 1000 * T) == Motors {0x7fff, 0}));
	rumble.Play(1, 0, T);
	CHECK(rumble.Now(T + 1000 * T) == Motors {});
	rumble.Gain(0xffff);
	rumble.Erase(0);
	rumble.Upload(effect(2, 1, 1, 10, 20));
	rumble.Play(2, 1, T);
	CHECK(rumble.Now(T + 10 * MS) == Motors {} && (rumble.Now(T + 25 * MS) == Motors {1, 1}) && rumble.Now(T + 30 * MS) == Motors {});
	rumble.Play(2, 1, T);
	rumble.Erase(2);
	CHECK(rumble.Now(T + 25 * MS) == Motors {});
}

// Others look at a new pad first, and Steam may let go of it once more. Only what it has kept for a while it reads; when it does not come nobody waits for ever.
void Reader() {
	PadReader steam(T);
	CHECK(!steam.IsThere(false, T + 10 * MS) && !steam.IsThere(true, T + 500 * MS) && !steam.IsThere(true, T + 599 * MS));
	CHECK(!steam.IsThere(false, T + 650 * MS) && !steam.IsThere(true, T + 700 * MS) && !steam.IsThere(true, T + 799 * MS) && steam.IsThere(true, T + 800 * MS));
	PadReader nobody(T);
	CHECK(!nobody.IsThere(false, T + 1999 * MS) && nobody.IsThere(false, T + 2000 * MS));
	char      name[] = "/tmp/link-steam-pad-tests.XXXXXX";
	const int file   = mkstemp(name);
	CHECK(file >= 0 && HasOpen(getpid(), name) && !HasOpen(1, name) && !HasOpen(0, name));
	close(file);
	CHECK(!HasOpen(getpid(), name));
	unlink(name);
}

// By hand, or in a job on a machine that allows it: the kernel has the pad, a press arrives, a game's vibration comes back, and the pad is gone at the end.
int Device() {
	const auto find = [] {
		std::string found;
		if (DIR* dir = opendir("/dev/input"); dir != nullptr) {
			while (const dirent* one = readdir(dir)) {
				const std::string path = std::string("/dev/input/") + one->d_name;
				char              phys[64] {};
				if (const int fd = std::strncmp(one->d_name, "event", 5) == 0 ? open(path.c_str(), O_RDONLY | O_NONBLOCK) : -1; fd >= 0) {
					if (ioctl(fd, EVIOCGPHYS(sizeof(phys)), phys) > 0 && std::strcmp(phys, "kytylink/pad") == 0) {
						found = path;
					}
					close(fd);
				}
			}
			closedir(dir);
		}
		return found;
	};
	auto pad = SteamPad::Make();
	CHECK(pad != nullptr);
	usleep(500000); // until udev has given the file to us
	const int game = open(find().c_str(), O_RDWR | O_NONBLOCK);
	CHECK(game >= 0);
	pad->Send({{EV_KEY, BTN_THUMBR, 1}, {EV_ABS, ABS_RX, 1000}});
	pad->Send({{EV_KEY, BTN_THUMBR, 0}, {EV_ABS, ABS_RX, 0}});
	input_event all[16] {};
	const auto  got = read(game, all, sizeof(all)) / static_cast<ssize_t>(sizeof(input_event));
	CHECK(got == 6 && all[0].code == BTN_THUMBR && all[0].value == 1 && all[1].code == ABS_RX && all[1].value == 1000 && all[2].type == EV_SYN);
	if (fork() == 0) { // the upload waits for its answer
		ff_effect effect {};
		effect.type                      = FF_RUMBLE;
		effect.id                        = -1;
		effect.u.rumble.strong_magnitude = 0x4000;
		effect.replay.length             = 1000;
		const bool        good           = ioctl(game, EVIOCSFF, &effect) == 0;
		const input_event play {.time = {}, .type = EV_FF, .code = static_cast<uint16_t>(effect.id), .value = 1};
		_exit(good && write(game, &play, sizeof(play)) == sizeof(play) ? (usleep(500000), 0) : 1);
	}
	bool vibrates = false;
	for (int i = 0; i < 100 && !vibrates; i++, usleep(5000)) {
		vibrates = pad->Hear(T).low == 0x4000;
	}
	CHECK(vibrates);
	pad.reset();
	usleep(200000);
	CHECK(find().empty());
	std::printf("a real pad: made, pressed, vibrated, gone\n");
	return 0;
}

} // namespace

int main(int count, char** words) {
	if (count == 2 && std::strcmp(words[1], "device") == 0) {
		return Device();
	}
	Held();
	Missed();
	Axes();
	Rumble();
	Reader();
	std::printf("LinkSteamPadTests: all passed\n");
	return 0;
}
