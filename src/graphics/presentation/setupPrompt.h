#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_SETUPPROMPT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_SETUPPROMPT_H_

#include "graphics/presentation/noticeScreen.h"

#include <cstdint>
#include <map>

namespace Libs::Graphics {

// The player's way to stop a one-time setup (progressScreen.cpp): Circle asks, then Cross stops. Two presses of two buttons, and
// none that was meant for something else: a press counts only
// - a second after the screen was there, or after its pad came (one held while a pad comes is reported as a press),
// - half a second after what it answers has shown,
// - with Steam running: 5 seconds after the PS button, which opens Steam's menu, and after every press in there: a pad is read
//   while that menu has it, and Circle and Cross are what one uses in it.
// A pad that goes away presses nothing. All times in nanoseconds of one clock.
class SetupPrompt {
public:
	enum class Press { Yes, No, Steam }; // Cross, Circle, PS
	static constexpr uint32_t kKeyboard = UINT32_MAX;

	explicit SetupPrompt(bool steam_runs): m_steam_runs(steam_runs) {}
	void Shown(uint64_t now) { m_since = now; }
	void PadCame(uint64_t now, uint32_t pad) { m_pads[pad] = now; }
	void PadWent(uint32_t pad) { m_pads.erase(pad); }
	// Whether the setup goes on, by its status file: what it has ended by itself needs no answer any more.
	void Runs(bool runs) { m_runs = runs; }
	// True for the press that stops the setup.
	bool Pressed(uint64_t now, uint32_t pad, Press press) {
		const auto after = [now](uint64_t since, uint64_t wait) { return since != 0 && now >= since + wait; };
		if (press == Press::Steam) {
			m_steam  = m_steam_runs ? now : 0;
			m_asking = m_asking && !m_steam_runs;
			return false;
		}
		if (m_steam != 0 && !after(m_steam, 5 * kSecond)) {
			m_steam = now;
			return false;
		}
		const auto came = m_pads.find(pad);
		if (!m_runs || m_stopping || !after(m_since, kSecond) || (came != m_pads.end() && !after(came->second, kSecond))) return false;
		if (m_changed != 0 && !after(m_changed, kSecond / 2)) return false;
		if (!m_asking && press == Press::No) {
			m_asking = true;
		} else if (m_asking) {
			m_asking   = false;
			m_stopping = press == Press::Yes;
		} else {
			return false;
		}
		m_changed = now;
		return m_stopping;
	}
	void Failed() { m_stopping = false; } // (the stop could not be passed on)
	[[nodiscard]] NoticePrompt Shows() const {
		if (!m_runs || m_since == 0) return NoticePrompt::None;
		return m_stopping ? NoticePrompt::Stopping : m_asking ? NoticePrompt::Question : NoticePrompt::Cancel;
	}

private:
	static constexpr uint64_t    kSecond = 1'000'000'000;
	std::map<uint32_t, uint64_t> m_pads; // when each came
	uint64_t                     m_since = 0, m_changed = 0, m_steam = 0;
	bool                         m_steam_runs, m_runs = false, m_asking = false, m_stopping = false;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_SETUPPROMPT_H_
