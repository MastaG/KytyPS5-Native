#pragma once
#include "graphics/picture/ledger/frameLedger.h"
#include "graphics/picture/ledger/passTrail.h"


// Which frame each flip of the running emulator shows: FrameLedger, driven by what the emulator's hooks see (a flip's packet carries a context, a
// call has a packet and later a number, the native path's scan sees draws before the translator places them), with an answer for each flip and
// the reason when there is none. It is also compared with the code before it (NativeUpscaler::FgFlipGuides), which arrives as a number; which
// of the two counts is the caller's choice. Who calls it: native_gpu/frameLedgerHooks.h. Threads as in frameLedger.h.
namespace Picture {

struct FlipFrame { // the ledger's answer for a flip
	Shown    shown;
	uint64_t id = 0; // the number of the shown frame's boundary, which its guides carry; 0: no frame, or one that never got a boundary
};

class FlipLedger {
public:
	// GAME: the main output's display buffers, and its flips as they are reserved: the flip's packet carries `ctx`, which has only the low
	// byte of the request. request 0: a flip of another output. base: the registered address, 0 for a flip that shows no buffer.
	void AddSurface(uint64_t base, uint64_t bytes) { m_ledger.AddSurface(base, bytes); }
	void RemoveSurface(uint64_t base) { m_ledger.RemoveSurface(base); }
	void Reserve(uint32_t ctx, uint64_t request, uint64_t base);
	[[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> Surfaces() const { return m_ledger.Surfaces(); }

	// ANY, while a part is translated: the first packet of an upscale call. `on_ring`: in the graphics ring's own order (LedgerRecords). A
	// call elsewhere is counted, and from then on the last call on the ring is not the game's last: Lost, at the ring's next event.
	void Call(bool on_ring, uint64_t packet = 0);
	// ANY: a dispatch; `starts`: it is such a packet. A call whose part is translated again is known by its packet: the snapshot an FSR 3 job
	// is recognised by is gone once the first translation has taken it.
	void Dispatch(bool on_ring, uint64_t packet, bool starts);

	// RECORD, asked by the hooks before they call anything below: inline, and without a lock but once after a registration. A translated frame has
	// thousands of draws, dispatches and packets, and a handful that matter here.
	[[nodiscard]] bool     Covers(uint64_t address, uint64_t bytes = 1) { return m_ledger.Covers(address, bytes); }
	[[nodiscard]] std::pair<uint64_t, uint64_t> Range() { return m_ledger.Range(); }
	[[nodiscard]] uint32_t Epoch() const { return m_epoch; } // a write already told need not be told again while this stays the same
	[[nodiscard]] bool     Again() const { return m_again.n != 0; } // this part may be translated a second time: Dispatch wants every one
	[[nodiscard]] bool     CutWaits() const { return m_from_scan && m_cut_at < m_notes; } // what the scan saw is not all placed: CutAt, for a draw or a copy
	[[nodiscard]] bool     CutAt(uint64_t va) const { return m_cut_at != m_note_at || (m_note_at < m_notes && m_note[m_note_at].va == va); }
	[[nodiscard]] bool     CutTaken() const { return m_cut_at < m_note_at; } // the packet walked now is one of them: Draw
	[[nodiscard]] bool     SpanHolds(uint64_t va, uint64_t bytes) const {
		return m_from_scan && (m_cut_at != m_note_at || (m_note_at < m_notes && m_note[m_note_at].va >= va && m_note[m_note_at].va - va < bytes));
	}
	// Which of a draw's eight colour targets (0: none) lie in a display buffer, as bits. Asked when a target changed, not per draw.
	[[nodiscard]] uint32_t Display(const uint64_t* targets) {
		uint32_t bits = 0;
		for (uint32_t i = 0; i < 8; i++) bits |= targets[i] != 0 && Covers(targets[i]) ? 1u << i : 0u;
		return bits;
	}

	// Before anything is recorded: how a look back at the passes reads them. Without it there is none.
	void ReadsPassesWith(const PassTrail::Outside& outside) { m_trail.ReadsWith(outside); }

	// RECORD, inside a part.
	void Named(uint64_t id); // the number today's code gave the last call (the boundary's id)
	void Write(uint64_t lo, uint64_t hi) { Settle(), PlacePass(), (void)m_ledger.Write(lo, hi - lo); }
	void Draw(const uint64_t* targets); // a draw the translator walks: the eight colour targets, 0: none
	void Pass(const StoringPass& pass); // a dispatch the translator walks. It counts behind the packet: a call that begins with it comes first
	void Flip(uint32_t ctx);            // the RELEASE_MEM that carries it
	[[nodiscard]] uint64_t Frame() { return Settle(), static_cast<uint64_t>(m_ledger.Current()); } // of the last call; 0: not known
	void End(bool accepted);
	// RECORD, between two parts: a buffer of the graphics ring goes to Kyty's own command processor.
	void Lost();

	// RECORD, a buffer that runs as written (native path). The scan sees its draws before the translator sees the packets around them, and
	// with the registers the CP has there (the translator's copy lacks some): the scan's draws and copies are kept, and counted where the translator
	// lays the stretch of memory that holds them, or walks them itself.
	void ScanBegins() { m_notes = m_note_at = m_cut_at = 0, m_note_passes = 0; }
	void ScanDraw(uint64_t va, uint32_t run, const uint64_t* targets); // SafeForms::TargetWatch::draw
	void ScanCopy(uint64_t va, uint32_t run, uint64_t lo, uint64_t hi); // ... and copy
	void ScanPass(uint64_t va, uint32_t run, uint64_t shader, const uint32_t* ud); // a dispatch; `ud`: its 16 user data registers
	void RunsAsWritten() { m_from_scan = m_ran_as_written = true; }    // the next part does
	void Span(uint64_t va, uint64_t bytes);                            // this stretch runs here
	void Cut(uint64_t va);                                             // the translator walks the packet that was here
	[[nodiscard]] bool FromScan() const { return m_from_scan; }
	[[nodiscard]] bool CopySawAll() const { return !m_ran_as_written; } // the translator's copy has every register write so far

	// MARK: the flip's interrupt. passed: the ring has really passed the flip's packet. A flip without one came from the CPU.
	void Take(uint32_t ctx, uint64_t request, bool passed, FlipFrom from = FlipFrom::Graphics);

	// GPU: the flip's picture is taken; `today`: the number the code before the ledger chose for it (0: none). True: `line` holds a line for the
	// log. `answer`: the ledger's, on request.
	bool Compare(uint64_t request, uint64_t buffer, uint64_t today, char* line, size_t size, FlipFrame* answer = nullptr);

	static constexpr uint64_t kEvery = 600; // flips between two lines
	static constexpr uint64_t kTold  = 6;   // differences told one by one, of each kind
	static constexpr size_t   kNotes = 16384; // draws into display buffers, copies into them and dispatches in one buffer or part
	static constexpr size_t   kNotesForPasses = kNotes - 2048; // (dispatches leave room for the others)
	static constexpr size_t   kCalls = 8;    // calls of one part known again by their packet

private:
	struct Reserved {
		std::atomic<uint64_t> request {0}, base {0};
	};
	struct Note {
		uint64_t va = 0, target = 0, bytes = 1; // (of a draw into a target: its base)
		uint32_t run = 0;
		uint32_t pass = 0; // 1 + its place in m_note_pass; 0: a draw or a copy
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
		// What the ledger says a flip gets, whatever today's code says: each flip is in one of them.
		uint64_t                        gets_new = 0, gets_again = 0, gets_unnumbered = 0; // its frame's guides, for the first time or not; a frame without any
		std::array<uint64_t, kNoFrames> gets_none {};                                      // no frame, by the reason
		std::array<uint64_t, kNoFrames> alone {};                                          // of those, the ones today's code has an answer for
	};
	// How the answers differ. From NoFrames on: the ledger has none, by its reason.
	static constexpr size_t kSame = 0, kOtherFrame = 1, kUnnumbered = 2, kNone = 3, kKinds = kNone + kNoFrames;
	size_t                  Judge(const FlipFrame& ledger, uint64_t today);

	void Settle() { // before each event of the ring
		if (m_off_ring.load(std::memory_order_relaxed) && m_off_ring.exchange(false, std::memory_order_acq_rel)) m_ledger.Lost(), m_trail.Clear(), m_epoch++;
	}

	void Place(const Note& note);
	void PlacePass() { // the dispatch walked last, once something else comes
		if (std::exchange(m_pass_waits, false)) m_trail.Add(m_pass, m_ledger.Current());
	}

	FrameLedger                m_ledger;
	PassTrail                  m_trail;
	StoringPass                m_pass;
	bool                       m_pass_waits = false;
	std::vector<StoringPass>   m_note_pass; // the notes' dispatches, the first m_note_passes of them (never cleared: a frame has thousands)
	size_t                     m_note_passes = 0;
	std::array<Reserved, 256>  m_reserved {}; // by the context's low byte. At most 16 flips of a port are pending
	std::atomic<uint64_t>      m_elsewhere {0}, m_missed {0}, m_unplaced {0}, m_renumbered {0};
	std::atomic<bool>          m_off_ring {false}; // a call elsewhere since the ring's last event

	// RECORD's own
	uint32_t                           m_epoch = 1;
	std::array<uint64_t, 256>          m_recorded {}; // by the low byte: the last request committed (a buffer submitted twice)
	std::array<uint64_t, FrameLedger::kFlips> m_flips {}; // of this part
	size_t                             m_flips_used = 0;
	std::vector<Note>                  m_note = std::vector<Note>(kNotes);
	size_t                             m_notes = 0, m_note_at = 0;
	size_t                             m_cut_at = 0; // [m_cut_at, m_note_at): the notes of the packet the translator walks now
	bool                               m_from_scan = false;      // the part runs as written: its draws are the scan's
	bool                               m_ran_as_written = false; // a part did
	Calls                              m_calls, m_again; // this part's; those of the translation before it, which was taken back

	std::mutex              m_mutex; // below. The ledger's is taken inside it, never the other way round
	std::array<Number, 256> m_numbers {}; // by the frame
	std::array<Answer, 64>  m_answers {}; // by the request
	Tally                   m_tally;
	std::array<uint64_t, kKinds> m_told {}; // differences, by kind
};

} // namespace Picture
