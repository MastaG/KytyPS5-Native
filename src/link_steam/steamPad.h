#ifndef EMULATOR_SRC_LINK_STEAM_STEAMPAD_H_
#define EMULATOR_SRC_LINK_STEAM_STEAMPAD_H_

#include "protocol/pads.h"

#include <array>
#include <cstdint>
#include <linux/input.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Libs::LinkSteam {

// What has to happen at a pad for Steam to see an app's. A button that was pressed and let go between two states of the app's is pressed all the same, and each press and each pause lasts long enough
// to be seen by one who looks a few dozen times in a second. Plain calculation, with the time from outside.
class PadSteps {
public:
	static constexpr uint64_t SEEN_US = 25000;

	struct Event {
		uint16_t type = 0, code = 0;
		int32_t  value = 0;

		bool operator==(const Event&) const = default;
	};
	void Take(const KytyLink::PadState& now);
	// What changes now, in one go; empty: nothing.
	std::vector<Event> Step(uint64_t now_us);
	// When Step has something to do without another state; NEVER: not before.
	static constexpr uint64_t NOT_BEFORE = UINT64_MAX;
	[[nodiscard]] uint64_t Due() const;

private:
	static constexpr size_t AXES = 8;
	struct Button {
		bool     held = false, out = false;
		uint8_t  presses = 0; // that have not been out yet
		uint64_t changed_us = 0;
	};

	KytyLink::PadState        m_state;
	std::array<Button, 15>    m_buttons; // KytyLink::PadButton, South to Right
	std::array<int32_t, AXES> m_axes {}; // as they are out
};

// The vibration that a game has asked for (Linux's force feedback, FF_RUMBLE alone).
class PadRumble {
public:
	struct Motors {
		uint16_t low = 0, high = 0;

		bool operator==(const Motors&) const = default;
	};
	void Upload(const ff_effect& effect) { m_effects[effect.id].effect = effect; }
	void Erase(int id) { m_effects.erase(id); }
	void Play(int id, int times, uint64_t now_us);
	void Gain(int gain) { m_gain = static_cast<uint32_t>(gain < 0 ? 0 : gain > 0xffff ? 0xffff : gain); }
	[[nodiscard]] Motors Now(uint64_t now_us) const;

private:
	struct One {
		ff_effect               effect {};
		std::optional<uint64_t> from_us, until_us; // until: none, as long as nobody ends it
	};
	std::map<int, One> m_effects; // as many as the device says that it has
	uint32_t           m_gain = 0xffff;
};

// Whether Steam reads a pad that has just come: what is pressed before that nobody hears. That somebody has it open does not say so, for others look at a new pad as well, and before Steam does.
class PadReader {
public:
	static constexpr uint64_t STAYS_US = 100000;  // it has it for so long: Steam then knows what it is
	static constexpr uint64_t WAITS_US = 2000000; // it does not come: then it is as it is

	explicit PadReader(uint64_t made_us): m_made_us(made_us) {}
	bool IsThere(bool has_it, uint64_t now_us) {
		m_since_us = !has_it ? std::nullopt : m_since_us ? m_since_us : now_us;
		return (m_since_us && now_us >= *m_since_us + STAYS_US) || now_us >= m_made_us + WAITS_US;
	}

private:
	uint64_t                m_made_us;
	std::optional<uint64_t> m_since_us;
};
[[nodiscard]] bool HasOpen(int process, const std::string& file); // a process of this user's

// Where a pad goes: a device of this machine's, or a test's.
class PadOut {
public:
	virtual ~PadOut() = default; // it is unplugged
	// Whether what is sent is heard already. Until then nothing is sent, and what is pressed is kept. Once it is so it stays so.
	virtual bool              IsRead(uint64_t /*now_us*/) { return true; }
	virtual void              Send(const std::vector<PadSteps::Event>& events) = 0;
	// What games have asked for since the last call; then what the motors are to do now.
	virtual PadRumble::Motors Hear(uint64_t now_us) = 0;
	// Readable when there is something to hear; -1: never.
	[[nodiscard]] virtual int Handle() const = 0;
};

// A pad of this machine's, made by uinput, which Steam takes for an Xbox 360 pad: the kind that it knows without asking the player anything. It is there from Make to its end.
class SteamPad final: public PadOut {
public:
	// Null: it cannot be made, and the log says why.
	static std::unique_ptr<PadOut> Make();
	~SteamPad() override;
	SteamPad(const SteamPad&)            = delete;
	SteamPad& operator=(const SteamPad&) = delete;

	bool              IsRead(uint64_t now_us) override;
	void              Send(const std::vector<PadSteps::Event>& events) override;
	PadRumble::Motors Hear(uint64_t now_us) override;
	[[nodiscard]] int Handle() const override { return m_device; }

private:
	SteamPad(int device, std::string file);

	const int                m_device;
	const std::string        m_file;   // as others open it; empty: it is not known
	std::optional<PadReader> m_reader; // until it is there
	PadRumble m_rumble;
};

} // namespace Libs::LinkSteam

#endif // EMULATOR_SRC_LINK_STEAM_STEAMPAD_H_
