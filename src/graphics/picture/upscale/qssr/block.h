// Memory of Kyty's own for the QSSR library, at one address for the processor and the GPU, outside of what the title has: its contexts and its commands.
#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace Picture::Upscale::Qssr {

class Block {
public:
	enum class For {
		Processor, // the check without a GPU, and tests
		Gpu,       // both: memory that the GPU does not see is a refusal, for it would read something else there
	};
	struct Taken {
		std::unique_ptr<Block> block; // null: `error` says why
		std::string            error;
	};
	// Zeros. `alignment`: a power of two. `name`: for a list of the mappings; it has to stay.
	static Taken Take(uint64_t bytes, uint64_t alignment, For whom, const char* name);
	// The RAM that this takes at most. The GPU gets memory in pieces of 16 MiB (Memory::RuntimeMemoryGpuPiece), so with the GPU it is a part of one more at each end.
	[[nodiscard]] static uint64_t Most(uint64_t bytes, uint64_t alignment, For whom);
	// Nobody may use it any more, the GPU included. Its RAM goes back to the system, but for the pieces at its two ends: others may have a part of them. The next block
	// comes to the same place, so they do not grow in number.
	~Block();
	Block(const Block&)            = delete;
	Block& operator=(const Block&) = delete;

	// Whether the GPU sees all of that memory of Kyty's.
	[[nodiscard]] static bool GpuSees(uint64_t at, uint64_t bytes);

	[[nodiscard]] uint64_t At() const { return at_; }
	[[nodiscard]] uint64_t Bytes() const { return bytes_; }

private:
	Block(uint64_t memory, uint64_t taken, uint64_t at, uint64_t bytes): memory_(memory), taken_(taken), at_(at), bytes_(bytes) {}
	const uint64_t memory_, taken_; // with what the alignment costs
	const uint64_t at_, bytes_;
};

} // namespace Picture::Upscale::Qssr
