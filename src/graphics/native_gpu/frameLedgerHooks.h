// The frame ledger's place in the running emulator: its switch, its one object, and what the hooks in the GPU path and VideoOut call.
//
// KYTY_FRAME_LEDGER=1 (off by default, read once): the ledger (graphics/picture/ledger/frameLedger.h) runs beside today's code and its
// answers are compared (frameLedgerShadow.h). No picture depends on it and the GPU gets the same commands.
// When flip after flip has no writer, what could be one is looked for and named in the log, with 1 and 2 (frameLedgerWriters.h).
// KYTY_FRAME_LEDGER=2: the ledger decides whose guides a flip has, for every generator (LedgerGuides, asked in VideoOut alone). A flip without a
// frame has none, and the log says why (flips_get in the frame_ledger line). Today's code is still asked, to log where it differs.
// KYTY_FRAME_LEDGER=stamp: also each frame's number is written into its picture and read back from the shown one (frameLedgerStamp.h). For a
// test run only: the blocks are to be seen.
//
// Beside nativeUpscaler.cpp and not in graphics/picture/ledger/: it reads the environment and speaks of the translator's threads. A hook is
// a one-line call behind LedgerOn(), LedgerRecords() or LedgerSees(); with the switch off each is one branch.
#pragma once
#include "graphics/picture/framegen/guideFrame.h"
#include "graphics/picture/ledger/frameLedgerShadow.h"
#include "graphics/picture/ledger/missingGuides.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

namespace Picture {

FrameLedgerShadow& LedgerShadow(); // the running emulator's; only behind LedgerOn()

enum class LedgerMode : uint8_t { Off, Watch, Decide, Stamp };
inline const LedgerMode g_ledger_mode = [] {
	const char* const      v = std::getenv("KYTY_FRAME_LEDGER");
	const std::string_view s = v != nullptr ? v : "";
	return s == "1" ? LedgerMode::Watch : s == "2" ? LedgerMode::Decide : s == "stamp" ? LedgerMode::Stamp : LedgerMode::Off;
}();
enum class LedgerRing : uint8_t { None, Graphics, Other };
inline thread_local LedgerRing t_ledger_ring   = LedgerRing::None; // whose commands this thread translates, to run them
inline thread_local bool       t_ledger_passed = false;            // the interrupt this thread raises: its ring has passed it
inline thread_local FlipFrom   t_ledger_from   = FlipFrom::Graphics; // and which kind of ring that is

// What the ledger costs: the time of its own calls, the hook around them included, by the thread they are made on. On RECORD, where they are
// many and short, one call of kLedgerEach is timed; the clock's own time is taken off. Every 600 flips a line, frame_ledger_cost. Not in it:
// the inline questions the hooks ask first (FrameLedgerShadow::Covers and the ones beside it: a few loads each, too short for this clock; the
// whole is measured in frame_ledger_hooks_tests), and what the native path's scan loses by looking at each draw apart (SafeForms::TargetWatch).
enum class LedgerThread : uint8_t { Record, Mark, Present };
inline constexpr uint32_t kLedgerEach = 61; // (a prime: no beat with the commands of a frame)
void                      LedgerSpent(LedgerThread thread, uint64_t ticks);
inline thread_local uint32_t t_ledger_untimed = 0; // RECORD's calls since the last timed one
class LedgerTime {
public:
	explicit LedgerTime(LedgerThread thread): m_thread(thread) {
		if (thread == LedgerThread::Record && ++t_ledger_untimed < kLedgerEach) return;
		if (thread == LedgerThread::Record) t_ledger_untimed = 0;
		m_from = __builtin_ia32_rdtsc();
	}
	~LedgerTime() {
		if (m_from != 0) LedgerSpent(m_thread, __builtin_ia32_rdtsc() - m_from);
	}
	LedgerTime(const LedgerTime&)            = delete;
	LedgerTime& operator=(const LedgerTime&) = delete;

private:
	const LedgerThread m_thread;
	uint64_t           m_from = 0;
};
// What RECORD goes to the ledger for: a new colour target near a display buffer (the native path's scan), a draw or another write into a display buffer, a dispatch that may start an
// upscale call, a display draw the native path's scan saw or the place where it runs, and the rest (flips, numbers, the end of a part).
enum class LedgerCall : uint8_t { Look, Draw, Write, Dispatch, Scan, Other, Count };
inline std::array<std::atomic<uint64_t>, static_cast<size_t>(LedgerCall::Count)> g_ledger_calls {};
inline uint64_t LedgerCalls(LedgerCall c) { return g_ledger_calls[static_cast<size_t>(c)].load(std::memory_order_relaxed); } // since the start
// The ledger for one call from RECORD, counted and timed: LedgerRecord(LedgerCall::Write)->Write(...). The arguments are part of the time.
class LedgerRecord {
public:
	explicit LedgerRecord(LedgerCall c) { // (one thread at a time but for another ring's dispatches: a count may be lost, no lock is worth it)
		auto& n = g_ledger_calls[static_cast<size_t>(c)];
		n.store(n.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	}
	FrameLedgerShadow* operator->() const { return &LedgerShadow(); }

private:
	LedgerTime m_time {LedgerThread::Record};
};

inline bool LedgerOn() { return g_ledger_mode != LedgerMode::Off; }
inline bool LedgerDecides() { return g_ledger_mode == LedgerMode::Decide; }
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
		if (m_records) LedgerRecord(LedgerCall::Other)->End(m_accepted);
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

// RECORD: the title's own TAA has come (Taa::Adapter::Options::began).
void  LedgerCallBegan(uint64_t packet);
// RECORD: something writes the output image (its T#) of a PSSR packet (Pssr::PacketRoute), which may be a display buffer itself.
void  LedgerOutputWritten(const uint32_t (&output)[8]);
void  LedgerTake(uint32_t ctx, uint64_t request);                       // Take, from the thread that raises the flip's interrupt
FlipFrame LedgerCompare(uint64_t request, uint64_t buffer, uint64_t today); // Compare, and its line to the log; the ledger's answer
// Why frame generation has had no guides for some time, for the player; None unless the ledger decides. wanted: whether anything takes guides now.
NoGuides LedgerMissing(bool wanted);
// Whose guides a flip's picture has, for Presenter::SetFrameGuides: the ledger's answer where it decides, else today's. The ledger never leaves
// it open (0): what it does not know has no guides. A flip of an output it does not watch comes with an empty answer.
inline uint64_t LedgerGuides(const FlipFrame& ledger, uint64_t today) {
	if (!LedgerDecides()) return today;
	return ledger.id != 0 ? ledger.id : FrameGen::kNoGuides;
}

} // namespace Picture
