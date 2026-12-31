#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_APPPAD_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_APPPAD_H_

#include "libs/farPad.h"
#include "libs/hapticShape.h"
#include "libs/padMix.h"
#include "libs/virtualPad.h"
#include "protocol/waveformFilter.h"
#include "session/hostPads.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace Libs::Link {

// What SDL is told of an app's pad.
[[nodiscard]] Controller::VirtualPadKind KindOf(const KytyLink::PadDescription& about);

// Cuts what a title plays into the pieces that go to a pad. Plain data, tested alone.
class PadPieces {
public:
	explicit PadPieces(KytyLink::SoundFormat format): m_format(format), m_bytes(size_t {format.frames} * format.channels * 2) {}
	[[nodiscard]] const KytyLink::SoundFormat& Format() const { return m_format; }
	// `send` gets each piece that is complete.
	template <typename Send>
	void Add(std::span<const uint8_t> samples, Send&& send) {
		m_room.insert(m_room.end(), samples.begin(), samples.end());
		size_t at = 0;
		for (; m_room.size() - at >= m_bytes; at += m_bytes) {
			send(std::span<const uint8_t>(m_room).subspan(at, m_bytes));
		}
		m_room.erase(m_room.begin(), m_room.begin() + static_cast<std::ptrdiff_t>(at));
	}

private:
	KytyLink::SoundFormat m_format;
	size_t                m_bytes;
	std::vector<uint8_t>  m_room; // less than a piece of it between two calls
};

// Which player an app's own has chosen to be, for its pads and its headset's controllers. Any thread.
class PlayerChoice {
public:
	using Choice = Controller::FarPad::Choice;
	// `anew`: chosen once more, though it may be the same one. `connection`: of the app (HostStatus).
	void Is(int player, bool anew, uint32_t connection) {
		m_connection   = connection; // (first: see Connection)
		const auto now = Now();
		if (anew || now.player != player) {
			m_now = uint64_t {now.number + 1} << 32u | static_cast<uint32_t>(player);
		}
	}
	[[nodiscard]] Choice Now() const {
		const uint64_t now = m_now;
		return {.player = static_cast<int>(now & UINT32_MAX), .number = static_cast<uint32_t>(now >> 32u)};
	}
	// Whose it is. Asked after Now(), it is that one's or a later one's: so a choice of the next app is never taken for one of the app before.
	[[nodiscard]] uint32_t Connection() const { return m_connection; }

private:
	std::atomic<uint64_t> m_now {0}; // one thread writes, this and the next
	std::atomic<uint32_t> m_connection {0};
};

// One of an app's pads as Kyty's (libs/farPad.h). It is there for as long as the app's is plugged in.
class AppPad final: public Controller::FarPad {
public:
	// `chosen`: stays longer. `no_place`: any thread.
	AppPad(KytyLink::HostPads& pads, uint8_t number, const KytyLink::HostPad& pad, const PlayerChoice* chosen = nullptr, std::function<void()> no_place = {});

	void Is(const KytyLink::PadDescription& about); // said again: it can do something else now
	void Over();                                    // its number may be another pad's from here on: whoever still has this one gets nothing done

	Controller::FarPadState Look() override;
	void                    Motors(uint16_t low, uint16_t high) override;
	void                    Light(uint8_t red, uint8_t green, uint8_t blue) override;
	void                    Effect(std::span<const uint8_t> bytes) override;
	void                    WasRead() override;
	[[nodiscard]] int       Seat() const override { return m_number + 1; }
	[[nodiscard]] Facts     Now() const override;
	[[nodiscard]] bool      MayLeave() const override;
	[[nodiscard]] Choice    Chosen() const override { return m_chosen != nullptr ? m_chosen->Now() : Choice {}; }
	[[nodiscard]] bool      Intercepted() const override;
	void                    NoPlace() override;
	bool                    Play(Port port, const void* source, std::span<const float> stereo, uint32_t rate) override;
	[[nodiscard]] bool      HasMicrophone() const override { return Can(KytyLink::PAD_MICROPHONE); }
	void                    Listen(bool on) override;
	[[nodiscard]] size_t    Hear(std::span<int16_t> room) override;

private:
	[[nodiscard]] bool Can(uint32_t what) const { return (m_can & what) != 0; }
	void               Send(uint64_t now_us); // under m_mutex
	bool               PlayVibration(std::span<const float> stereo, uint32_t rate);
	bool               PlaySpeaker(std::span<const float> stereo, uint32_t rate);

	KytyLink::HostPads&   m_pads;
	const uint8_t         m_number;
	const uint32_t        m_plugged; // HostPad::plugged: a pad that got the same number has another
	const PlayerChoice*   m_chosen;
	std::function<void()> m_no_place;
	std::atomic<uint32_t> m_can;
	std::atomic<int>      m_battery {-1};
	std::atomic<uint32_t> m_heard {0}, m_read {0}; // HostPad::heard_us of the last look, and of what the title has read

	// The thread that reads the pads.
	uint32_t m_moved_before = 0; // the app's clock, which begins again after 71 minutes
	uint64_t m_moved_us     = 1;
	Controller::FarPadState m_last;
	[[nodiscard]] Controller::FarPadState AtRest() const;

	std::mutex                               m_mutex; // for these
	bool                                     m_over        = false;
	uint64_t                                 m_listened_us = 0; // when a title listened last; 0: none does
	KytyLink::PadEffects                     m_effects;
	std::array<KytyLink::PadEffects::Haptic, 2> m_felt {}; // of the title's haptic sound
	uint64_t                                 m_felt_until     = 0;
	uint64_t                                 m_waveform_until = 0; // it plays one, and its motors rest

	std::mutex               m_sound_mutex; // for these
	Controller::PadMix       m_mixes[2];
	KytyLink::WaveformFilter m_filter;
	uint64_t                 m_filtered_us = 0;
	Haptics::Shaper          m_shapers[2];
	PadPieces                m_waveform {KytyLink::PAD_WAVEFORM_FORMAT};
	PadPieces                m_speaker {KytyLink::PAD_SPEAKER_FORMAT};
	PadPieces                m_headphones {KytyLink::PAD_HEADPHONES_FORMAT};
	std::vector<int16_t>     m_samples;
	std::vector<uint8_t>     m_filtered;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_APPPAD_H_
