#include "graphics/presentation/link/appPad.h"

#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/menuPause.h"

#include "transport/sleeper.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace Libs::Link {

using namespace KytyLink;

namespace {

static_assert(static_cast<int>(PadButton::South) == SDL_GAMEPAD_BUTTON_SOUTH && static_cast<int>(PadButton::Guide) == SDL_GAMEPAD_BUTTON_GUIDE &&
              static_cast<int>(PadButton::Right) == SDL_GAMEPAD_BUTTON_DPAD_RIGHT && static_cast<int>(PadButton::Touchpad) == SDL_GAMEPAD_BUTTON_TOUCHPAD &&
              static_cast<int>(PadButton::Misc6) == SDL_GAMEPAD_BUTTON_MISC6 && MAX_TRIGGER_EFFECT >= 11);

constexpr uint64_t LISTENS_US  = 1000000; // a title that does not come for more does not listen any more
constexpr uint64_t FELT_US     = 60000;   // a strength and a frequency hold until the next piece of the sound
constexpr uint64_t WAVEFORM_US = 250000;  // after the last that can be felt, as for a DualSense of this machine (libs/dualSenseHaptics.cpp)
constexpr uint64_t BREAK_US    = 200000;  // a title that played nothing for so long begins anew

// Steam's own pad says that it is one of Valve's, and SDL leaves it out. It is an Xbox pad in all that matters.
constexpr uint16_t VALVE = 0x28de, STEAM_PAD = 0x11ff, MICROSOFT = 0x045e, XBOX_360 = 0x028e;

// KYTY_PAD_HAPTIC_RUMBLE=0: no motors for a title's haptic sound (libs/dualSenseHaptics.cpp).
bool WithoutRumble() {
	static const bool off = [] {
		const char* v = std::getenv("KYTY_PAD_HAPTIC_RUMBLE");
		return v != nullptr && std::strcmp(v, "0") == 0;
	}();
	return off;
}

int16_t Sample(float v) {
	return std::isfinite(v) ? static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)) : int16_t {0};
}

std::span<const uint8_t> Bytes(std::span<const int16_t> samples) {
	return {reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * 2};
}

} // namespace

Controller::VirtualPadKind KindOf(const PadDescription& about) {
	Controller::VirtualPadKind kind;
	kind.vendor  = about.maker;
	kind.product = about.product;
	kind.type    = about.type > SDL_GAMEPAD_TYPE_UNKNOWN && about.type < SDL_GAMEPAD_TYPE_COUNT ? static_cast<SDL_GamepadType>(about.type) : SDL_GAMEPAD_TYPE_STANDARD;
	kind.name    = about.name.data();
	if (kind.vendor == VALVE && kind.product == STEAM_PAD) {
		kind.vendor  = MICROSOFT;
		kind.product = XBOX_360;
		kind.type    = kind.type == SDL_GAMEPAD_TYPE_STANDARD ? SDL_GAMEPAD_TYPE_XBOX360 : kind.type;
	}
	const auto can = [&about](uint32_t what) { return (about.can & what) != 0; };
	kind.touchpad  = can(PAD_TOUCHPAD);
	kind.motion    = can(PAD_GYRO);
	kind.light     = can(PAD_LIGHT_BAR);
	kind.effects   = can(PAD_TRIGGER_EFFECTS);
	if (!kind.touchpad) {
		kind.buttons &= ~(1u << SDL_GAMEPAD_BUTTON_TOUCHPAD);
	}
	return kind;
}

AppPad::AppPad(HostPads& pads, uint8_t number, const HostPad& pad, const PlayerChoice* chosen, std::function<void()> no_place)
    : m_pads(pads), m_number(number), m_plugged(pad.plugged), m_chosen(chosen), m_no_place(std::move(no_place)), m_can(pad.about.can) {}

void AppPad::NoPlace() {
	if (m_no_place) {
		m_no_place();
	}
}

void AppPad::Is(const PadDescription& about) {
	m_can = about.can;
}

void AppPad::Over() {
	m_can = 0;
	std::lock_guard lock(m_mutex);
	m_over = true;
}

// ---- For SDL

// Of a pad that is gone and not pulled out yet: nothing is held, and the counts stay, for the difference to any others would be presses (VirtualPad).
Controller::FarPadState AppPad::AtRest() const {
	Controller::FarPadState out;
	out.presses = m_last.presses;
	for (size_t i = 0; i < out.touches.size(); i++) {
		out.touches[i].count = m_last.touches[i].count;
	}
	return out;
}

Controller::FarPadState AppPad::Look() {
	const uint64_t          now = NowUs();
	Controller::FarPadState out;
	HostPad                 pad;
	{
		std::lock_guard lock(m_mutex);
		if (m_over) {
			return AtRest();
		}
		if ((m_felt_until != 0 && now >= m_felt_until) || (m_waveform_until != 0 && now >= m_waveform_until)) {
			Send(now);
		}
		if (m_listened_us != 0 && now > m_listened_us + LISTENS_US) {
			m_listened_us = 0;
			m_pads.Listen(m_number, false);
		}
	}
	if (!m_pads.Look(now, m_number, pad)) {
		return AtRest();
	}
	if (pad.plugged != m_plugged) {
		Over();
		return AtRest();
	}
	const auto& s = pad.state;
	out.held      = s.held;
	out.presses   = s.presses;
	out.sticks    = s.sticks;
	out.triggers  = s.triggers;
	// (controllers of a headset that the app does not show in: some have grips and no shoulder buttons)
	out.held |= (s.grips[0] > 16383 ? 1u << SDL_GAMEPAD_BUTTON_LEFT_SHOULDER : 0u) | (s.grips[1] > 16383 ? 1u << SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER : 0u);
	for (size_t i = 0; i < 2; i++) {
		const auto& t  = s.touches[i];
		out.touches[i] = {.down = t.down, .count = t.count, .x = static_cast<float>(t.x) / 65535.0f, .y = static_cast<float>(t.y) / 65535.0f};
	}
	if (s.motion) {
		m_moved_us += s.motion->at_us - m_moved_before;
		m_moved_before = s.motion->at_us;
		out.motion     = {.at_us = m_moved_us, .gyro = s.motion->gyro, .acceleration = s.motion->acceleration};
	}
	out.taken = Graphics::MenuPause::On() && Graphics::MenuPause::g_covered_there; // (the app itself gives nothing that is meant for Steam's menu)
	m_battery = s.battery ? s.battery->percent : -1;
	m_heard   = pad.heard_us;
	m_last    = out;
	return out;
}

void AppPad::Send(uint64_t now_us) {
	if (now_us >= m_felt_until) {
		m_felt_until = 0;
		m_felt       = {};
	}
	if (now_us >= m_waveform_until) {
		m_waveform_until = 0;
	}
	PadEffects effects = m_effects;
	effects.haptics    = m_felt;
	if (m_waveform_until != 0) { // (a pad does either)
		effects.low_motor = effects.high_motor = 0;
	}
	if (!Can(PAD_MOTORS) && Can(PAD_HAPTICS)) { // (as a pad's motors are: the large one slow, the small one fast)
		const auto motor = [&effects](size_t side, uint16_t strength, float hz) {
			if (const float s = static_cast<float>(strength) / 65535.0f; s > effects.haptics[side].strength) {
				effects.haptics[side] = {.strength = s, .hz = hz};
			}
		};
		motor(0, effects.low_motor, 65.0f);
		motor(1, effects.high_motor, 180.0f);
	}
	if (!m_over) {
		(void)m_pads.SetEffects(now_us, m_number, effects); // (the session says it again and again, and only what is new goes out at once)
	}
}

void AppPad::Motors(uint16_t low, uint16_t high) {
	std::lock_guard lock(m_mutex);
	m_effects.low_motor  = low;
	m_effects.high_motor = high;
	Send(NowUs());
}

void AppPad::Light(uint8_t red, uint8_t green, uint8_t blue) {
	std::lock_guard lock(m_mutex);
	m_effects.light = {red, green, blue};
	Send(NowUs());
}

// DualSenseEffects of libs/controller.cpp: bits for what counts, then from the 11th byte on 11 for the right trigger and 11 for the left one.
void AppPad::Effect(std::span<const uint8_t> bytes) {
	constexpr size_t SIZE = 11, RIGHT = 10, LEFT = RIGHT + SIZE;
	if (bytes.size() < LEFT + SIZE) {
		return;
	}
	std::lock_guard lock(m_mutex);
	const auto      put = [&](uint8_t bit, size_t side, size_t from) {
        if ((bytes[0] & bit) != 0) {
            m_effects.triggers[side] = {.size = SIZE};
            std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(from), SIZE, m_effects.triggers[side].bytes.begin());
        }
	};
	put(0x08, 0, LEFT);
	put(0x04, 1, RIGHT);
	Send(NowUs());
}

// ---- For Kyty

void AppPad::WasRead() {
	const uint32_t heard = m_heard.load(std::memory_order_relaxed);
	if (m_read.exchange(heard, std::memory_order_relaxed) == heard) {
		return;
	}
	std::lock_guard lock(m_mutex);
	if (!m_over) {
		m_pads.WasRead(NowUs(), m_number, heard);
	}
}

Controller::FarPad::Facts AppPad::Now() const {
	return {.speaker = Can(PAD_SPEAKER | PAD_HEADPHONES), .battery = m_battery};
}

bool AppPad::MayLeave() const {
	const auto may = Vr::g_app_may_leave.load();
	return may == nullptr || may();
}

// There is one app at a time, so what is said of the app is said of this pad.
bool AppPad::Intercepted() const {
	return Graphics::MenuPause::Covers(false);
}

bool AppPad::Play(Port port, const void* source, std::span<const float> piece, uint32_t rate) {
	std::lock_guard lock(m_sound_mutex);
	const auto      stereo = m_mixes[port == Port::Speaker ? 1 : 0].Add(NowUs(), source, piece, rate);
	return port == Port::Speaker ? PlaySpeaker(stereo, rate) : PlayVibration(stereo, rate);
}

bool AppPad::PlayVibration(std::span<const float> stereo, uint32_t rate) {
	const uint64_t now = NowUs();
	if (Can(PAD_WAVEFORM) && rate == 48000) {
		if (now - m_filtered_us > BREAK_US) {
			m_filter   = {};
			m_waveform = PadPieces(PAD_WAVEFORM_FORMAT);
		}
		m_filtered_us = now;
		m_samples.resize(stereo.size());
		std::transform(stereo.begin(), stereo.end(), m_samples.begin(), Sample);
		m_filtered.resize(stereo.size() / WaveformFilter::ONE_OF * 2 + 8);
		const size_t made = m_filter.Filter(m_samples, m_filtered);
		m_waveform.Add(std::span<const uint8_t>(m_filtered).first(made), [&](std::span<const uint8_t> piece) {
			(void)m_pads.SendSound(now, m_number, PadSound::Waveform, m_waveform.Format(), piece);
		});
		if (std::any_of(stereo.begin(), stereo.end(), [](float v) { return std::isfinite(v) && std::fabs(v) > 1.0f / 1024; })) {
			std::lock_guard effects(m_mutex);
			const bool      begins = m_waveform_until == 0;
			m_waveform_until       = now + WAVEFORM_US;
			if (begins) {
				Send(now);
			}
		}
		return true;
	}
	if (!Can(PAD_HAPTICS) || WithoutRumble()) {
		return false;
	}
	if (stereo.empty()) {
		return true;
	}
	const auto touch = [&](size_t side) {
		const auto t = m_shapers[side].Add(stereo.data() + side, stereo.size() / 2, 2, static_cast<float>(rate));
		// In steps, so that nearby values are not sent.
		return PadEffects::Haptic {.strength = std::round(t.strength * 32.0f) / 32.0f, .hz = t.strength > 0.0f ? std::round(t.hz / 4.0f) * 4.0f : 0.0f};
	};
	const std::array felt {touch(0), touch(1)};
	std::lock_guard  effects(m_mutex);
	m_felt       = felt;
	m_felt_until = now + FELT_US;
	Send(now);
	return true;
}

bool AppPad::PlaySpeaker(std::span<const float> stereo, uint32_t rate) {
	if (!Can(PAD_SPEAKER | PAD_HEADPHONES) || rate != 48000) {
		return false;
	}
	auto& pieces = Can(PAD_HEADPHONES) ? m_headphones : m_speaker;
	m_samples.clear();
	if (pieces.Format().channels == 2) {
		m_samples.resize(stereo.size());
		std::transform(stereo.begin(), stereo.end(), m_samples.begin(), Sample);
	} else { // the pad's one speaker has the right side, and the left one from a title that leaves the right one silent (libs/dualSenseHaptics.cpp)
		size_t from = 0;
		for (size_t i = 1; i < stereo.size() && from == 0; i += 2) {
			from = std::fabs(stereo[i]) > 1.0f / 65536 ? 1 : 0;
		}
		for (size_t i = from; i < stereo.size(); i += 2) {
			m_samples.push_back(Sample(stereo[i]));
		}
	}
	const uint64_t now = NowUs();
	pieces.Add(Bytes(m_samples), [&](std::span<const uint8_t> piece) { (void)m_pads.SendSound(now, m_number, PadSound::Speaker, pieces.Format(), piece); });
	return true;
}

void AppPad::Listen(bool on) {
	const bool      listens = on && HasMicrophone();
	std::lock_guard lock(m_mutex); // (first of all: the time-out of Look must not close what is opened here)
	const bool      listened = m_listened_us != 0;
	m_listened_us            = listens ? NowUs() : 0;
	if (listened != listens && !m_over) {
		m_pads.Listen(m_number, listens);
	}
}

size_t AppPad::Hear(std::span<int16_t> room) {
	std::array<uint8_t, MAX_PAD_SOUND_BYTES> bytes;
	size_t                                   count = 0;
	std::lock_guard                          lock(m_mutex);
	for (PadSoundPiece piece; !m_over && room.size() - count >= bytes.size() / 2 && m_pads.TakeMicrophone(NowUs(), m_number, piece, bytes);) {
		if (piece.format.rate == 48000 && piece.format.channels == 1 && piece.format.coding == SoundCoding::Pcm16) {
			std::memcpy(room.data() + count, piece.bytes.data(), piece.bytes.size());
			count += piece.bytes.size() / 2;
		}
	}
	return count;
}

} // namespace Libs::Link
