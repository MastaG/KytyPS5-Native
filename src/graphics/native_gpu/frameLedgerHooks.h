// The frame ledger's place in the running emulator: its switch, its one object, and what the hooks in the GPU path and VideoOut call.
//
// KYTY_FRAME_LEDGER=1 (off by default, read once): the ledger (graphics/picture/ledger/frameLedger.h) runs beside today's code and its
// answers are compared (frameLedgerShadow.h). No picture depends on it and the GPU gets the same commands.
// KYTY_FRAME_LEDGER=stamp: also each frame's number is written into its picture and read back from the shown one (frameLedgerStamp.h). For a
// test run only: the blocks are to be seen.
//
// Beside nativeUpscaler.cpp and not in graphics/picture/ledger/: it reads the environment and speaks of the translator's threads. A hook is
// a one-line call behind LedgerOn(), LedgerRecords() or LedgerSees(); with the switch off each is one branch.
#pragma once
#include "graphics/picture/ledger/frameLedgerShadow.h"

#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace Picture {

FrameLedgerShadow& LedgerShadow(); // the running emulator's; only behind LedgerOn()

enum class LedgerMode : uint8_t { Off, Watch, Stamp };
inline const LedgerMode g_ledger_mode = [] {
	const char* const      v = std::getenv("KYTY_FRAME_LEDGER");
	const std::string_view s = v != nullptr ? v : "";
	return s == "1" ? LedgerMode::Watch : s == "stamp" ? LedgerMode::Stamp : LedgerMode::Off;
}();
enum class LedgerRing : uint8_t { None, Graphics, Other };
inline thread_local LedgerRing t_ledger_ring   = LedgerRing::None; // whose commands this thread translates, to run them
inline thread_local bool       t_ledger_passed = false;            // the interrupt this thread raises: its ring has passed it

inline bool LedgerOn() { return g_ledger_mode != LedgerMode::Off; }
inline bool LedgerStampOn() { return g_ledger_mode == LedgerMode::Stamp; }
inline bool LedgerRecords() { return t_ledger_ring == LedgerRing::Graphics; }
inline bool LedgerSees() { return t_ledger_ring != LedgerRing::None; }

// One part of a ring's commands, from its translation to the decision whether it runs. `graphics`: false for commands of another ring, of
// which only the upscale calls are looked at.
class LedgerPart {
public:
	explicit LedgerPart(bool graphics): m_on(LedgerOn()), m_records(m_on && graphics) {
		if (m_on) t_ledger_ring = graphics ? LedgerRing::Graphics : LedgerRing::Other;
	}
	~LedgerPart() {
		if (m_on) t_ledger_ring = LedgerRing::None;
		if (m_records) LedgerShadow().End(m_accepted);
	}
	LedgerPart(const LedgerPart&)            = delete;
	LedgerPart& operator=(const LedgerPart&) = delete;

	void Translated() { // what this thread translates after it is a diagnostic copy
		if (m_on) t_ledger_ring = LedgerRing::None;
	}
	void Accept() { m_accepted = true; }

private:
	const bool m_on, m_records;
	bool       m_accepted = false;
};

Shown LedgerCompare(uint64_t request, uint64_t buffer, uint64_t today); // Compare, and its line to the log; the ledger's answer

} // namespace Picture
