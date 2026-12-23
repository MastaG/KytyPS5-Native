#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

// Which of the game's frames a flip shows. Pure bookkeeping: no GPU command, no time, no game, no reader named.
//
// The rule: a frame is one upscale call of the game (its TAA, FSR 3 or PSSR pass). A display buffer shows the last frame opened before the
// last write into it, in the order the graphics ring runs the packets; a flip shows what its buffer shows at the flip's packet. That holds
// for a game that composes a frame before it starts the next one's upscale call. Nothing here can see a game that does not: that is what
// the check against the picture is for (KYTY_FRAME_LEDGER).
//
// Threads. RECORD: whoever translates the graphics ring's commands, one part at a time, in ring order. MARK: whoever learns that the GPU
// has finished a flip's packet. GAME: the game's own. A call that breaks a rule stated here does nothing and is counted.
namespace Picture {

enum class FrameId : uint64_t {}; // 0: none. Rising, with gaps (a part that was abandoned)
enum class FlipId : uint64_t {};  // VideoOut's full request id

enum class NoFrame : uint8_t {
	NoCall,       // the game has made no upscale call before it drew this picture
	UnseenWriter, // the flip is known, and nothing seen has written its buffer since it was last shown
	FromCpu,      // the flip came from the game's own thread, in no order with what the GPU draws
	FromCompute,  // the flip is a compute queue's
	Lost,         // commands ran that nobody recorded: the flip's own, or some before it
	NotFinished,  // no proof that the GPU has finished it
};
inline constexpr size_t kNoFrames = 6;
const char*             Name(NoFrame why); // as in the log
enum class FlipFrom : uint8_t { Graphics, Compute, Cpu };

struct Shown {
	std::variant<NoFrame, FrameId> frame = NoFrame::Lost;
	bool                           again = false; // the frame of the flip before, nothing new
};

class FrameLedger {
public:
	static constexpr size_t kSurfaces = 16, kFlips = 32; // VideoOut's buffers, and twice its queue

	// GAME: a display buffer of the main output is registered or removed. Two registrations may share a base: the buffer goes with the last, and
	// has the size of the newest. Buffers may overlap; a flip shows the one that has its base.
	void AddSurface(uint64_t base, uint64_t bytes);
	void RemoveSurface(uint64_t base);
	[[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> Surfaces() const; // base and size of those registered now. Any thread

	// RECORD. What these say counts from Commit on; Abandon takes back everything since the last Commit (the ids stay unused).
	FrameId               Open();              // at the first packet of an upscale call, whatever comes of it
	[[nodiscard]] FrameId Current() const { return m_now.current; } // the last one opened; 0: none
	// A draw, copy or compute pass writes there: every display buffer it touches. False: none. No bytes write nothing.
	bool                  Write(uint64_t address, uint64_t bytes = 1);
	// Whether these bytes touch a display buffer; nothing is recorded, and no lock is taken but once after a registration. The hooks ask this first:
	// nearly all that a game writes is elsewhere, and only what is not goes to Write.
	[[nodiscard]] bool Covers(uint64_t address, uint64_t bytes = 1) {
		if (m_changed.load(std::memory_order_relaxed)) TakeChanges();
		if (bytes == 0 || address >= m_to || address + bytes <= m_from) return false;
		for (size_t i = 0; i < m_now.used; i++) {
			const Surface& s = m_now.surfaces[i];
			if (address < s.base + s.bytes && s.base < address + bytes) return true;
		}
		return false;
	}
	// All display buffers lie in [first, second). Between two asks of a scan it does not change but by a registration.
	[[nodiscard]] std::pair<uint64_t, uint64_t> Range() {
		if (m_changed.load(std::memory_order_relaxed)) TakeChanges();
		return {m_from, m_to};
	}
	// Before Flip: whether the buffer may have a newer writer than the one seen, one that a look back at the passes could find. Nothing: it was
	// seen written since the newest call, or is not known.
	struct Unsure {
		uint64_t bytes = 0;
		uint64_t since = 0; // Flip's `place` at its last flip
		FrameId  frame {};  // of the write seen since then; 0: none
	};
	[[nodiscard]] std::optional<Unsure> AskFor(uint64_t base);
	void                  WrittenBy(uint64_t base, FrameId frame); // what the look back found
	void                  Flip(FlipId flip, uint64_t base, uint64_t place = 0); // the packet that ends the flip's frame; place: the caller's, for AskFor
	void                  Commit();
	void                  Abandon();
	// The ring runs commands here that nobody records: what they opened, wrote or flipped is not known. Not Abandon, whose commands do not
	// run (or are recorded again). No buffer shows a known frame, and no write gives it one, until the next Open. Not taken back.
	void                  Lost();

	// MARK, once per flip, in their order. passed: the GPU has finished the flip's packet and all before it. Flips recorded before it end too.
	// from: whose flip it is, the reason to give when it was not recorded.
	Shown Take(FlipId flip, bool passed, FlipFrom from = FlipFrom::Graphics);

	struct Counts {
		uint64_t opened = 0, flips = 0, shown = 0, again = 0;
		uint64_t before_call = 0; // flips whose picture was last seen written before the newest call: right for a game that shows the frame before,
		                          // and wrong when an unseen writer put the newest frame there. The two look the same from here
		uint64_t skipped     = 0; // frames opened and never shown
		uint64_t mixed       = 0; // a buffer written under two frames before it was shown: the last one counts
		uint64_t lost        = 0; // Lost
		uint64_t refused     = 0; // a table was full, or a call broke a rule
	};
	[[nodiscard]] Counts Count() const;

private:
	struct Surface {
		uint64_t base = 0, bytes = 0, serial = 0;
		FrameId  frame {};      // what it shows; 0 with written: drawn before any upscale call
		bool     written = false; // since it was last flipped
		uint64_t since   = 0;     // AskFor
	};
	struct State { // the ring's view at one point of the commands
		std::array<Surface, kSurfaces> surfaces {};
		size_t                         used = 0;
		FrameId                        current {}, flipped {}; // flipped: the frame of the last flip ...
		uint64_t                       flipped_base = 0;       // ... and its buffer
		uint64_t                       mixed = 0;
		bool                           lost  = false; // since the last Open
	};
	struct Entry {
		FlipId flip {};
		Shown  shown;
		bool   before_call = false;
	};
	struct Registered {
		uint64_t base = 0, bytes = 0;
		uint64_t serial = 0; // of its first registration: the same base, removed and registered again, is another buffer
		uint32_t times  = 0; // registrations that share it
	};
	void     TakeChanges();
	Surface* Of(uint64_t base); // the registered buffer with that base, now

	State              m_now, m_kept; // RECORD's own: with and without what is not committed
	std::vector<Entry> m_new;         // RECORD's own: flips not committed
	uint64_t           m_next = 0, m_new_opened = 0;
	uint64_t           m_from = 0, m_to = 0; // all display buffers lie in [m_from, m_to)

	mutable std::mutex                 m_mutex; // below
	std::array<Entry, kFlips>          m_flips {};
	size_t                             m_count = 0;
	std::vector<Registered>            m_registered; // at most kSurfaces
	uint64_t                           m_serial = 0;
	std::atomic<bool>                  m_changed {false}; // since RECORD looked
	Counts                             m_counts;
};

} // namespace Picture
