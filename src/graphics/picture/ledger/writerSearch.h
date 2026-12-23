// What writes a display buffer when the frame ledger has seen nothing that does. A diagnostic: it answers in the log and changes no answer.
//
// The ledger is told of draws and of copies the translator walks. When flip after flip has no writer, this looks at everything else that could
// be one, for a few flips and a few times in a run: the passes whose shader stores to memory and that can reach a descriptor of a display
// buffer, and copies into one. What it finds is a candidate; `stored` says that the shader's own code stores through that very descriptor.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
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
	uint32_t                    raw = 0; // through an address, with no descriptor: where they go is not looked for
	std::vector<DescriptorPath> through; // the descriptors of those whose origin its code shows
	[[nodiscard]] bool          Any() const { return images + buffers + raw != 0; }
};

class WriterSearch {
public:
	struct Surface {
		uint64_t base = 0, bytes = 0;
	};
	struct Outside {
		size_t (*read)(uint64_t va, void* dst, size_t n)  = nullptr; // guest memory, n or 0; must not wait
		bool (*stores)(uint64_t shader, ShaderStores* out) = nullptr; // false: its code cannot be read now
	};
	enum class Kind : uint8_t { Dispatch, Draw };
	struct Pass {
		Kind            kind     = Kind::Dispatch;
		bool            graphics = true; // on the graphics ring
		uint64_t        shader   = 0;    // a draw's: the pixel shader
		const uint32_t* ud       = nullptr;
		uint32_t        count    = 0; // of them
		uint64_t        target   = 0; // a draw's first colour target
	};

	static constexpr uint32_t kPatience = 120, kFlips = 4, kLooks = 3; // flips in a row without a writer; flips a look lasts; looks a run
	static constexpr uint32_t kReads = 20000, kPerShader = 256;        // of one look
	static constexpr size_t   kFound = 16, kShaders = 8192, kLast = 6;

	explicit WriterSearch(const Outside& outside): m_outside(outside) {}

	// The thread that shows pictures, at each flip of the main output. True: a look is due, and Begin starts it with the display buffers there are.
	[[nodiscard]] bool Flip(bool writer_seen);
	void               Begin(std::vector<Surface> surfaces);
	// The threads that scan or translate commands, before the two below. One load while nothing is looked for.
	[[nodiscard]] bool Looks() const { return m_looks.load(std::memory_order_acquire); }
	void               Look(const Pass& pass);
	void               Copy(bool graphics, uint64_t lo, uint64_t hi); // the command processor writes [lo, hi)

private:
	struct Found {
		std::string    what; // pass, ring, hash: which one it is
		DescriptorPath at;
		bool           image = false, stored = false, copy = false;
		uint64_t       base = 0, bytes = 0;
		Size           size {};
		uint32_t       format = 0, times = 0;
		ShaderStores   stores;
		std::string    table; // the images beside it
	};
	const Surface* In(uint64_t lo, uint64_t hi) const;
	size_t         Read(uint64_t va, uint32_t* to);
	void           Table(const Pass& pass, const ShaderStores& stores, const uint32_t* words, uint32_t count, DescriptorPath at);
	void           Note(Found&& found);
	void           End();

	const Outside     m_outside;
	std::atomic<bool> m_looks {false};
	std::mutex        m_mutex; // over the rest, and held while Outside reads, which waits for nothing
	uint32_t          m_unseen = 0, m_look = 0, m_left = 0;

	std::vector<Surface>             m_surfaces;
	std::map<uint64_t, ShaderStores> m_shaders; // kept from look to look
	std::map<uint64_t, uint32_t>     m_seen;    // passes looked at, by shader
	std::vector<Found>               m_found;
	std::vector<std::string>         m_last_passes;  // the last shaders that store, in the order they came last
	std::vector<uint64_t>            m_last_targets; // the last colour targets
	uint32_t                         m_reads = 0;
	uint64_t                         m_passes = 0, m_storing = 0, m_raw = 0, m_unread = 0, m_copies = 0, m_dropped = 0;
};

} // namespace Picture
