// The frame ledger's rule checked by the picture itself. The ledger says which frame a flip shows from the order of the commands; today's
// code follows the same order, so both can be wrong together. Here each frame's number goes into its picture as black and white blocks, right
// behind the pass that makes it, and is read back from the display buffer's copy when the buffer is flipped.
//
// The stamp: nine columns and two rows of blocks. The first column is the reference: black above, white below. The other eight are the low
// 8 bits of the frame's number, highest first, white for 1; the lower row is the inverse of the upper one. Each bit is therefore read from two
// blocks one above the other, which bloom, a vignette or a tone curve change alike, and anything drawn over the stamp makes it unreadable, not
// wrong. It lies at the left edge about a quarter down: below the bars of a wide film picture, above and beside the usual places of a HUD.
// Sizes are parts of the picture, so a change of size on the way to the display does not matter.
//
// Pure: no GPU command, no game, no setting. The blocks are written by native_gpu/upscaler/stamp.s, which reads StampTable.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/ledger/frameLedger.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Picture {

inline constexpr uint32_t kStampAcross = 64, kStampDown = 36; // so many blocks make the picture's width and height
inline constexpr uint32_t kStampX = 1, kStampY = 8, kStampColumns = 9, kStampRows = 2; // of the grid, in blocks

// ---- Writing
struct StampTable { // as stamp.s reads it
	uint32_t picture[8] {};          // T#
	uint32_t x = 0, y = 0;           // the grid's first texel
	float    column = 0, row = 0;    // 1 / a block's width and height
	uint32_t top   = 0;              // bit c: column c of the upper row is white
	float    white = 0;
	uint32_t unused[2] {};
};
static_assert(sizeof(StampTable) == 64);
struct StampJob {
	StampTable table; // without the T#
	Size       grid;  // texels to write, from table.x and table.y
};
// Empty: the picture is too small for blocks that can be read.
std::optional<StampJob> StampFor(Size picture, uint8_t number, float white);
// What stamp.s writes at a texel of the grid (tests).
float StampTexelOf(const StampJob& job, uint32_t x, uint32_t y);

// ---- Reading
enum class StampForm : uint8_t { Eight, Ten, Half }; // four 8-bit channels; three 10-bit channels from the low bits; four half floats
inline constexpr uint32_t kStampSide = 8;             // of a block, a square of so many texels around its middle is read
inline constexpr uint32_t kStampBlocks = kStampColumns * kStampRows;
constexpr uint32_t StampBytes(StampForm f) { return f == StampForm::Half ? 8 : 4; } // of a texel
// A game may draw its picture mirrored: four ways, bit 0 left and right exchanged, bit 1 top and bottom. `ways`: bit w for way w.
struct StampAt {
	uint32_t x = 0, y = 0; // the square's first texel
};
// The squares of a display picture, way after way, row after row. Empty: it is too small.
std::vector<StampAt> StampSquares(Size display, uint32_t ways);

struct StampReading {
	enum class What : uint8_t {
		Number,
		Dim,    // the two reference blocks do not differ enough: nothing there, a black picture, or a white the game's tone curve makes dark
		Blocks, // they do, but a pair of blocks does not: something covers or smears the stamp
	};
	What    what   = What::Dim;
	uint8_t number = 0, way = 0;
	float   black = 0, white = 0; // the references as read, 0 .. 1
};
// `texels`: the squares of StampSquares one after the other. The first way that can be read counts; else what the first one says.
StampReading ReadStamp(const uint8_t* texels, StampForm form, uint32_t ways);

// What became of the copy of a flip's squares.
enum class StampCopy : uint8_t {
	NotAsked, // nobody asked for one: the flip took a way that does not come by there
	Recorded, // it is in the commands
	Format,   // the display picture has a format that StampForm does not have
	Small,    // or is too small, or blank
	NoBuffer, // every host buffer still waits for the GPU
	NoMemory, // there is none to be had
	Count
};
// The host buffers of those copies: which are free, and which copies the GPU has finished. One thread. Whoever records the next copy
// collects the finished ones: nothing else is sure to come by (the renderer's deferred operations run only while Kyty itself draws).
class StampReads {
public:
	static constexpr size_t kBuffers = 8; // more than flips are ever behind
	struct Read {
		uint64_t  request = 0, tick = 0;
		StampForm form = StampForm::Eight;
		uint32_t  ways = 0;
		bool      waits = false;
	};
	template <class Passed, class Take> void Collect(const Passed& passed, const Take& take) {
		for (size_t i = 0; i < m_reads.size(); i++) {
			if (!m_reads[i].waits || !passed(m_reads[i].tick)) continue;
			m_reads[i].waits = false;
			take(i, m_reads[i]);
		}
	}
	[[nodiscard]] std::optional<size_t> Free() const {
		for (size_t i = 0; i < m_reads.size(); i++) {
			if (!m_reads[i].waits) return i;
		}
		return std::nullopt;
	}
	void Put(size_t buffer, uint64_t request, uint64_t tick, StampForm form, uint32_t ways) { m_reads[buffer] = {request, tick, form, ways, true}; }

private:
	std::array<Read, kBuffers> m_reads {};
};

// ---- Comparing
// Any thread. A flip is judged once its answer and its reading are both here, in either order.
class StampCheck {
public:
	void Wrote(uint64_t frame) { m_wrote[frame % m_wrote.size()].store(frame, std::memory_order_release); } // its stamp is in the commands
	[[nodiscard]] float    White() const { return m_white.load(std::memory_order_relaxed); }                // for the next stamp
	[[nodiscard]] uint32_t Ways() const { return m_ways.load(std::memory_order_relaxed); }                  // to read next

	void Names(uint64_t flip, const Shown& shown); // the ledger's answer
	void Copies(uint64_t flip, StampCopy copy);
	void Reads(uint64_t flip, const StampReading& reading);
	bool Line(std::string* line); // true: a line for the log; ask again

	struct Counts {
		uint64_t flips = 0;                       // judged, or given up
		uint64_t agree = 0, differ = 0;           // the picture carries the number of the frame the ledger names, or another
		uint64_t older = 0, newer = 0;            // of `differ`: by exactly one frame
		uint64_t dim = 0, blocks = 0;             // stamped, and not readable (StampReading::What)
		uint64_t unstamped = 0;                   // the ledger names a frame that got no stamp (no place in the commands, or its image refused)
		uint64_t unnamed = 0, unnamed_read = 0;   // the ledger names none; of these: the picture carries a number
		uint64_t recorded = 0;                    // flips whose squares were copied
		// Flips that were not read, by reason; at Recorded: copied, and no reading came.
		std::array<uint64_t, static_cast<size_t>(StampCopy::Count)> not_read {};
	};
	[[nodiscard]] Counts Count() const;

	static constexpr uint64_t kEvery = 600, kTold = 6; // flips between two lines; differences told one by one
	static constexpr uint32_t kTry = 120, kHold = 600; // unreadable stamps in a row before another white is tried: at first, and once one was read

private:
	struct Pair {
		uint64_t                    flip = 0;
		std::optional<Shown>        shown;
		StampCopy                   copy = StampCopy::NotAsked;
		std::optional<StampReading> reading;
	};
	Pair& At(uint64_t flip);
	void  Judge(Pair& p);
	void  NotRead(Pair& p);
	void  Lost(StampReading::What why);
	void  Judged();

	std::array<std::atomic<uint64_t>, 256> m_wrote {}; // by the number
	std::atomic<float>                     m_white {4.0f};
	std::atomic<uint32_t>                  m_ways {15};
	mutable std::mutex                     m_mutex; // below
	std::array<Pair, 64>                   m_pairs {};
	Counts                                 m_counts;
	uint32_t                               m_dim_run = 0, m_lost_run = 0;
	bool                                   m_read_once = false;
	uint8_t                                m_way = 0;
	std::vector<std::string>               m_lines;
};

} // namespace Picture
