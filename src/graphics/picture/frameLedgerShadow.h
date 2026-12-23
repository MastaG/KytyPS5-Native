#ifndef EMULATOR_SRC_GRAPHICS_PICTURE_FRAMELEDGERSHADOW_H_
#define EMULATOR_SRC_GRAPHICS_PICTURE_FRAMELEDGERSHADOW_H_

#include "graphics/picture/frameLedger.h"

#include <cstdlib>

// KYTY_FRAME_LEDGER=1 (off by default, read once): the frame ledger beside the running code. It records, answers, and its answer is compared
// with the one frame generation uses today (NativeUpscaler::FgFlipGuides). Nothing reads it for a picture, and the commands the GPU gets are
// the same with it and without: the native path's draws are observed (SafeForms::TargetWatch), not cut.
//
// The hooks are one-line calls behind LedgerOn(), LedgerRecords() or LedgerSees(); with the switch off each is one branch. Threads as in
// frameLedger.h.
namespace Picture {

class FrameLedgerShadow {
public:
	// GAME: the main output's display buffers, and its flips as they are reserved: the flip's packet carries `ctx`, which has only the low
	// byte of the request. request 0: a flip of another output. base: the registered address, 0 for a flip that shows no buffer.
	void AddSurface(uint64_t base, uint64_t bytes) { m_ledger.AddSurface(base, bytes); }
	void RemoveSurface(uint64_t base) { m_ledger.RemoveSurface(base); }
	void Reserve(uint32_t ctx, uint64_t request, uint64_t base);

	// ANY, while a part is translated: the first packet of an upscale call. `on_ring`: in the graphics ring's own order (LedgerRecords). A
	// call elsewhere is counted, and from then on the last call on the ring is not the game's last: Lost, at the ring's next event.
	void Call(bool on_ring, uint64_t packet = 0);
	// ANY: a dispatch; `starts`: it is such a packet. A call whose part is translated again is known by its packet: the snapshot an FSR 3 job
	// is recognised by is gone once the first translation has taken it.
	void Dispatch(bool on_ring, uint64_t packet, bool starts);

	// RECORD, inside a part.
	void Named(uint64_t id); // the number today's code gave the last call (the boundary's id)
	void Write(uint64_t lo, uint64_t hi) { Settle(), (void)m_ledger.Write(lo, hi - lo); }
	void Draw(const uint64_t* targets); // a draw the translator walks: the eight colour targets, 0: none
	void Flip(uint32_t ctx);            // the RELEASE_MEM that carries it
	void End(bool accepted);
	// RECORD, between two parts: a buffer of the graphics ring goes to Kyty's own command processor.
	void Lost();

	// RECORD, a buffer that runs as written (native path). The scan sees its draws before the translator sees the packets around them, and
	// with the registers the CP has there (the translator's copy lacks some): the scan's draws are kept, and counted where the translator
	// lays the stretch of memory that holds them, or walks them itself.
	void ScanBegins() { m_notes = m_note_at = m_cut_at = 0; }
	void ScanDraw(uint64_t va, uint32_t run, const uint64_t* targets); // SafeForms::TargetWatch::draw
	void RunsAsWritten() { m_from_scan = m_ran_as_written = true; }    // the next part does
	void Span(uint64_t va, uint64_t bytes);                            // this stretch runs here
	void Cut(uint64_t va);                                             // the translator walks the packet that was here
	[[nodiscard]] bool FromScan() const { return m_from_scan; }
	[[nodiscard]] bool CopySawAll() const { return !m_ran_as_written; } // the translator's copy has every register write so far

	// MARK: the flip's interrupt. passed: the ring has really passed the flip's packet.
	void Take(uint32_t ctx, uint64_t request, bool passed);

	// GPU: the flip's picture is taken; `today`: the number the running code chose for it (0: none). True: `line` holds a line for the log.
	bool Compare(uint64_t request, uint64_t buffer, uint64_t today, char* line, size_t size);

	static constexpr uint64_t kEvery = 600; // flips between two lines
	static constexpr uint64_t kTold  = 6;   // differences told one by one
	static constexpr size_t   kNotes = 4096; // draws into display buffers in one buffer or part
	static constexpr size_t   kCalls = 8;    // calls of one part known again by their packet

private:
	struct Reserved {
		std::atomic<uint64_t> request {0}, base {0};
	};
	struct Note {
		uint64_t va = 0, target = 0;
		uint32_t run = 0;
	};
	struct Opened {
		uint64_t packet = 0, id = 0; // id: Named
	};
	struct Calls {
		std::array<Opened, kCalls> list {};
		size_t                     n = 0;
	};
	struct Number {
		uint64_t frame = 0, id = 0;
	};
	struct Answer {
		uint64_t request = 0;
		Shown    shown;
	};
	struct Tally {
		uint64_t flips = 0, agree = 0, differ = 0;
		uint64_t unnumbered = 0;         // both answered, but today's code never numbered the ledger's frame
		uint64_t today_none = 0, neither = 0;
		uint64_t no_call = 0, not_seen = 0, not_finished = 0; // the ledger alone had no answer
	};

	void Settle() { // before each event of the ring
		if (m_off_ring.load(std::memory_order_relaxed) && m_off_ring.exchange(false, std::memory_order_acq_rel)) m_ledger.Lost();
	}

	FrameLedger                m_ledger;
	std::array<Reserved, 256>  m_reserved {}; // by the context's low byte. At most 16 flips of a port are pending
	std::atomic<uint64_t>      m_elsewhere {0}, m_missed {0}, m_unplaced {0}, m_renumbered {0};
	std::atomic<bool>          m_off_ring {false}; // a call elsewhere since the ring's last event

	// RECORD's own
	std::array<uint64_t, 256>          m_recorded {}; // by the low byte: the last request committed (a buffer submitted twice)
	std::array<uint64_t, FrameLedger::kFlips> m_flips {}; // of this part
	size_t                             m_flips_used = 0;
	std::array<Note, kNotes>           m_note {};
	size_t                             m_notes = 0, m_note_at = 0;
	size_t                             m_cut_at = 0; // [m_cut_at, m_note_at): the notes of the packet the translator walks now
	bool                               m_from_scan = false;      // the part runs as written: its draws are the scan's
	bool                               m_ran_as_written = false; // a part did
	Calls                              m_calls, m_again; // this part's; those of the translation before it, which was taken back

	std::mutex              m_mutex; // below. The ledger's is taken inside it, never the other way round
	std::array<Number, 256> m_numbers {}; // by the frame
	std::array<Answer, 64>  m_answers {}; // by the request
	Tally                   m_tally;
	uint64_t                m_told = 0;
};

FrameLedgerShadow& LedgerShadow(); // the running emulator's; only behind LedgerOn()

inline const bool g_ledger_on = [] {
	const char* v = std::getenv("KYTY_FRAME_LEDGER");
	return v != nullptr && v[0] == '1' && v[1] == '\0';
}();
enum class LedgerRing : uint8_t { None, Graphics, Other };
inline thread_local LedgerRing t_ledger_ring   = LedgerRing::None; // whose commands this thread translates, to run them
inline thread_local bool       t_ledger_passed = false;            // the interrupt this thread raises: its ring has passed it

inline bool LedgerOn() { return g_ledger_on; }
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

void LedgerCompare(uint64_t request, uint64_t buffer, uint64_t today); // Compare, and the line to the log

} // namespace Picture

#endif
