// What writes a display buffer when the frame ledger has seen nothing that does. A diagnostic: it answers in the log and changes no answer.
//
// The ledger is told of draws and of the command processor's copies, by their addresses. When flip after flip has no writer, this looks for a few
// flips, a few times in a run, at everything else that could be one:
//   - what the shaders store into: through the very descriptors their code stores through (ShaderStores::through), wherever they lie;
//   - a second mapping of the same memory: a draw, store or copy to another address whose bytes are a display buffer's.
// It names what it finds (frame_ledger_writer), and, found or not, the last large images that shaders stored into before the flip
// (frame_ledger_store), so that a look that finds nothing still shows where the picture was put together.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "graphics/picture/base/base.h"

namespace Picture {

// Where a shader has a descriptor from: user data register `ud`, then a pointer load at each offset but the last. depth 0: in the registers.
struct DescriptorPath {
	uint32_t                ud = 0, depth = 0;
	std::array<uint32_t, 2> off {};
	bool                    operator==(const DescriptorPath&) const = default;
};
struct ShaderStores { // instructions of one shader that write memory
	uint64_t                    hash = 0;
	uint32_t                    images = 0, buffers = 0;
	uint32_t                    raw = 0;     // through an address, with no descriptor
	uint32_t                    unknown = 0; // of images and buffers: its code does not show where the descriptor is from
	std::vector<DescriptorPath> through;     // the others' descriptors, each once
	[[nodiscard]] bool          Any() const { return images + buffers + raw != 0; }
};

class WriterSearch {
public:
	struct Surface {
		uint64_t base = 0, bytes = 0;
	};
	struct Place {
		bool                    mapped = false;
		std::optional<uint64_t> backing; // where its byte is in the memory behind the mappings: the same for two mappings of one byte
	};
	struct Outside {
		size_t (*read)(uint64_t va, void* dst, size_t n)  = nullptr; // guest memory, n or 0; must not wait
		bool (*stores)(uint64_t shader, ShaderStores* out) = nullptr; // false: its code cannot be read now
		Place (*place)(uint64_t va)                        = nullptr;
	};
	enum class Kind : uint8_t { Dispatch, Draw };
	struct Pass {
		Kind            kind     = Kind::Dispatch;
		bool            graphics = true; // on the graphics ring
		uint64_t        shader   = 0;    // a draw's: the pixel shader
		const uint32_t* ud       = nullptr;
		uint32_t        count    = 0;       // of them
		const uint64_t* targets  = nullptr; // a draw's eight colour targets, 0: none
	};

	static constexpr uint32_t kPatience = 120, kFlips = 4, kLooks = 3; // flips in a row without a writer; flips a look lasts; looks a run
	static constexpr uint32_t kReads = 60000, kPerShader = 256;        // of one look
	static constexpr size_t   kFound = 16, kStores = 24, kShaders = 8192, kPlaces = 16384, kLast = 6;
	static constexpr Size     kLarge {1280, 720}; // an image of at least this is part of putting the picture together
	static constexpr uint64_t kLargeCopy = 65536;

	explicit WriterSearch(const Outside& outside): m_outside(outside) {}

	// The thread that shows pictures, at each flip of the main output. True: a look is due, and Begin starts it with the display buffers there are.
	[[nodiscard]] bool Flip(bool writer_seen);
	void               Begin(std::vector<Surface> surfaces);
	// The threads that scan or translate commands, before the two below. One load while nothing is looked for.
	[[nodiscard]] bool Looks() const { return m_looks.load(std::memory_order_acquire); }
	void               Look(const Pass& pass);
	void               Copy(bool graphics, uint64_t lo, uint64_t hi); // the command processor writes [lo, hi)

private:
	struct Display {
		Surface                 at;
		std::optional<uint64_t> backing; // of its first byte
	};
	struct Hit {
		size_t display = 0;     // which of them
		bool   second  = false; // through another address
	};
	struct Entry { // one thing named, and how often
		std::string what;
		uint32_t    times = 0;
	};
	enum Unread : uint8_t { Code, NoPointer, Unmapped, Busy, kUnreads };

	std::optional<Hit> Reaches(uint64_t lo, uint64_t hi, bool backing);
	bool               Read(uint64_t va, void* dst, size_t n); // counts why not
	bool               Descriptor(const Pass& pass, const DescriptorPath& path, std::array<uint32_t, 8>* words);
	void               Stored(const Pass& pass, const ShaderStores& stores, const DescriptorPath& path, const std::array<uint32_t, 8>& words);
	std::string        Name(const Pass& pass, uint64_t hash) const;
	std::string        Text(const Hit& hit) const;
	void               Note(std::string what);
	void               End();

	const Outside     m_outside;
	std::atomic<bool> m_looks {false};
	std::mutex        m_mutex; // over the rest, and held while Outside is asked, which waits for nothing
	uint32_t          m_unseen = 0, m_look = 0, m_left = 0;

	std::vector<Display>             m_displays;
	std::map<uint64_t, ShaderStores> m_shaders; // kept from look to look
	// Of one look.
	std::map<uint64_t, uint32_t>             m_seen; // passes looked at, by shader
	std::map<uint64_t, std::optional<uint64_t>> m_places;
	std::vector<Entry>                       m_found, m_stores; // m_stores: in the order they came last
	std::vector<std::string>                 m_last_unknown, m_last_raw;
	std::vector<uint64_t>                    m_last_targets;
	std::array<uint64_t, kUnreads>           m_unread {};
	uint32_t                                 m_reads  = 0;
	uint64_t                                 m_passes = 0, m_storing = 0, m_raw = 0, m_unknown = 0, m_copies = 0, m_dropped = 0, m_skipped = 0;
};

} // namespace Picture
