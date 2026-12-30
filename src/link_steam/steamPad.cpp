#include "link_steam/steamPad.h"

#include "link_steam/steamProcess.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>

namespace Libs::LinkSteam {

using KytyLink::PadButton;

namespace {

namespace fs = std::filesystem;

constexpr int MOST_EFFECTS = 16;

// Linux's names for the buttons of an Xbox pad: its X is "north" there and its Y "west", whatever is printed where.
constexpr std::array<uint16_t, 11> KEYS = {BTN_A, BTN_B, BTN_X, BTN_Y, BTN_SELECT, BTN_MODE, BTN_START, BTN_THUMBL, BTN_THUMBR, BTN_TL, BTN_TR}; // PadButton, South to RightShoulder

struct Axis {
	uint16_t code;
	int32_t  least, most, fuzz, flat;
};
constexpr std::array<Axis, 8> AXES = {{{ABS_X, -32768, 32767, 16, 128},
                                       {ABS_Y, -32768, 32767, 16, 128},
                                       {ABS_RX, -32768, 32767, 16, 128},
                                       {ABS_RY, -32768, 32767, 16, 128},
                                       {ABS_Z, 0, 255, 0, 0},
                                       {ABS_RZ, 0, 255, 0, 0},
                                       {ABS_HAT0X, -1, 1, 0, 0},
                                       {ABS_HAT0Y, -1, 1, 0, 0}}};

} // namespace

bool HasOpen(int process, const std::string& file) {
	std::error_code error;
	for (fs::directory_iterator it("/proc/" + std::to_string(process) + "/fd", error), end; !error && it != end; it.increment(error)) {
		std::error_code closed; // (meanwhile)
		if (fs::read_symlink(it->path(), closed) == file) {
			return true;
		}
	}
	return false;
}

void PadSteps::Take(const KytyLink::PadState& now) {
	for (size_t i = 0; i < m_buttons.size(); i++) {
		const auto button = static_cast<PadButton>(i);
		auto&      b      = m_buttons[i];
		b.held            = now.IsHeld(button);
		b.presses         = static_cast<uint8_t>(std::min(b.presses + KytyLink::PressesBetween(m_state, now, button), 4)); // more than that is no press of somebody's any more
	}
	m_state = now;
}

std::vector<PadSteps::Event> PadSteps::Step(uint64_t now_us) {
	std::vector<Event> events;
	for (size_t i = 0; i < m_buttons.size(); i++) {
		auto& b = m_buttons[i];
		if (b.changed_us != 0 && now_us < b.changed_us + SEEN_US) {
			continue;
		}
		const bool out = b.out ? b.held && b.presses == 0 : b.held || b.presses != 0;
		if (out == b.out) {
			continue;
		}
		b.out        = out;
		b.changed_us = now_us;
		b.presses    = static_cast<uint8_t>(b.presses - (out && b.presses != 0 ? 1 : 0));
		if (i < KEYS.size()) {
			events.push_back({EV_KEY, KEYS[i], out ? 1 : 0});
		}
	}
	const auto is = [this](PadButton b) { return m_buttons[static_cast<size_t>(b)].out ? 1 : 0; };
	const std::array<int32_t, AXES> axes = {m_state.sticks[0],
	                                        m_state.sticks[1],
	                                        m_state.sticks[2],
	                                        m_state.sticks[3],
	                                        m_state.triggers[0] * 255 / 32767,
	                                        m_state.triggers[1] * 255 / 32767,
	                                        is(PadButton::Right) - is(PadButton::Left),
	                                        is(PadButton::Down) - is(PadButton::Up)};
	for (size_t i = 0; i < axes.size(); i++) {
		const int32_t value = std::clamp(axes[i], LinkSteam::AXES[i].least, LinkSteam::AXES[i].most);
		if (std::exchange(m_axes[i], value) != value) {
			events.push_back({EV_ABS, LinkSteam::AXES[i].code, value});
		}
	}
	return events;
}

uint64_t PadSteps::Due() const {
	uint64_t due = NOT_BEFORE;
	for (const auto& b: m_buttons) {
		if (b.out ? !b.held || b.presses != 0 : b.held || b.presses != 0) {
			due = std::min(due, b.changed_us == 0 ? 0 : b.changed_us + SEEN_US);
		}
	}
	return due;
}

void PadRumble::Play(int id, int times, uint64_t now_us) {
	const auto at = m_effects.find(id);
	if (at == m_effects.end()) {
		return;
	}
	auto& one = at->second;
	if (times <= 0) {
		one.from_us.reset();
		return;
	}
	const uint64_t delay = one.effect.replay.delay * 1000ull, length = one.effect.replay.length * 1000ull;
	one.from_us  = now_us + delay;
	one.until_us = length == 0 ? std::nullopt : std::optional(*one.from_us + (delay + length) * static_cast<uint64_t>(times) - delay);
}

PadRumble::Motors PadRumble::Now(uint64_t now_us) const {
	uint32_t low = 0, high = 0;
	for (const auto& [id, one]: m_effects) {
		if (one.effect.type == FF_RUMBLE && one.from_us && now_us >= *one.from_us && (!one.until_us || now_us < *one.until_us)) {
			low += one.effect.u.rumble.strong_magnitude;
			high += one.effect.u.rumble.weak_magnitude;
		}
	}
	const auto motor = [this](uint32_t all) { return static_cast<uint16_t>(uint64_t {std::min(all, 0xffffu)} * m_gain / 0xffff); };
	return {.low = motor(low), .high = motor(high)};
}

std::unique_ptr<PadOut> SteamPad::Make() {
	const int device = open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC); // (Steam's own rules for udev let the user who is signed in have it)
	if (device < 0) {
		std::fprintf(stderr, "KytyLink: Steam: no controllers: /dev/uinput: %s\n", std::strerror(errno));
		return nullptr;
	}
	uinput_setup what {};
	what.id             = {.bustype = BUS_USB, .vendor = 0x045e, .product = 0x028e, .version = 0x0114};
	what.ff_effects_max = MOST_EFFECTS;
	std::snprintf(what.name, sizeof(what.name), "Microsoft X-Box 360 pad");
	bool good = ioctl(device, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(device, UI_SET_EVBIT, EV_ABS) == 0 && ioctl(device, UI_SET_EVBIT, EV_FF) == 0 && ioctl(device, UI_SET_FFBIT, FF_RUMBLE) == 0 &&
	            ioctl(device, UI_SET_FFBIT, FF_GAIN) == 0 && ioctl(device, UI_SET_PHYS, "kytylink/pad") == 0;
	for (const uint16_t key: KEYS) {
		good = good && ioctl(device, UI_SET_KEYBIT, key) == 0;
	}
	for (const auto& axis: AXES) {
		uinput_abs_setup setup {};
		setup.code    = axis.code;
		setup.absinfo = {.value = 0, .minimum = axis.least, .maximum = axis.most, .fuzz = axis.fuzz, .flat = axis.flat, .resolution = 0};
		good          = good && ioctl(device, UI_ABS_SETUP, &setup) == 0;
	}
	if (!good || ioctl(device, UI_DEV_SETUP, &what) != 0 || ioctl(device, UI_DEV_CREATE) != 0) {
		std::fprintf(stderr, "KytyLink: Steam: no controllers: uinput does not make one: %s\n", std::strerror(errno));
		close(device);
		return nullptr;
	}
	std::array<char, 64> name {};
	std::string          file;
	if (ioctl(device, UI_GET_SYSNAME(name.size() - 1), name.data()) >= 0) {
		std::error_code error;
		for (fs::directory_iterator it(fs::path("/sys/devices/virtual/input") / name.data(), error), end; !error && it != end; it.increment(error)) {
			if (const auto is = it->path().filename().string(); is.starts_with("event")) {
				file = "/dev/input/" + is;
			}
		}
	}
	if (file.empty()) {
		std::fprintf(stderr, "KytyLink: Steam: whether it reads a controller is not known: a first press may be lost\n");
	}
	return std::unique_ptr<PadOut>(new SteamPad(device, std::move(file)));
}

SteamPad::SteamPad(int device, std::string file): m_device(device), m_file(std::move(file)), m_reader(KytyLink::NowUs()) {}

SteamPad::~SteamPad() {
	(void)ioctl(m_device, UI_DEV_DESTROY);
	close(m_device);
}

bool SteamPad::IsRead(uint64_t now_us) {
	if (m_reader) {
		const char* const home = std::getenv("HOME");
		if (m_reader->IsThere(!m_file.empty() && home != nullptr && HasOpen(SteamProcess(home), m_file), now_us)) {
			m_reader.reset();
		}
	}
	return !m_reader;
}

void SteamPad::Send(const std::vector<PadSteps::Event>& events) {
	if (events.empty()) {
		return;
	}
	std::vector<input_event> all(events.size() + 1); // the last is the sign that these belong together
	for (size_t i = 0; i < events.size(); i++) {
		all[i].type  = events[i].type;
		all[i].code  = events[i].code;
		all[i].value = events[i].value;
	}
	all.back().type = EV_SYN;
	all.back().code = SYN_REPORT;
	(void)!write(m_device, all.data(), all.size() * sizeof(input_event));
}

PadRumble::Motors SteamPad::Hear(uint64_t now_us) {
	for (input_event event {}; read(m_device, &event, sizeof(event)) == sizeof(event);) {
		if (event.type == EV_UINPUT && event.code == UI_FF_UPLOAD) {
			uinput_ff_upload upload {};
			upload.request_id = static_cast<uint32_t>(event.value);
			if (ioctl(m_device, UI_BEGIN_FF_UPLOAD, &upload) == 0) {
				m_rumble.Upload(upload.effect);
				upload.retval = 0;
				(void)ioctl(m_device, UI_END_FF_UPLOAD, &upload); // the game waits for that
			}
		} else if (event.type == EV_UINPUT && event.code == UI_FF_ERASE) {
			uinput_ff_erase erase {};
			erase.request_id = static_cast<uint32_t>(event.value);
			if (ioctl(m_device, UI_BEGIN_FF_ERASE, &erase) == 0) {
				m_rumble.Erase(static_cast<int>(erase.effect_id));
				erase.retval = 0;
				(void)ioctl(m_device, UI_END_FF_ERASE, &erase);
			}
		} else if (event.type == EV_FF && event.code == FF_GAIN) {
			m_rumble.Gain(event.value);
		} else if (event.type == EV_FF) {
			m_rumble.Play(event.code, event.value, now_us);
		}
	}
	return m_rumble.Now(now_us);
}

} // namespace Libs::LinkSteam
