#include "graphics/picture/upscale/qssr/block.h"

#include "common/alignment.h"
#include "graphics/picture/base/base.h"
#include "kernel/memory.h"

namespace Picture::Upscale::Qssr {
namespace Memory = Libs::LibKernel::Memory;

Block::Taken Block::Take(uint64_t bytes, uint64_t alignment, For whom, const char* name) {
	const uint64_t taken  = bytes + alignment;
	const uint64_t memory = Memory::AllocateRuntimeMemory(0, taken, Common::VirtualMemory::Mode::ReadWrite, name);
	if (memory == 0) return {nullptr, "there is no room for " + std::to_string(bytes) + " bytes"};
	std::unique_ptr<Block> block(new Block(memory, taken, Common::AlignUp(memory, alignment), bytes));
	if (whom == For::Gpu && !GpuSees(memory, taken)) return {nullptr, "there is no room for " + std::to_string(bytes) + " bytes that the GPU can use"};
	return {std::move(block), {}};
}

uint64_t Block::Most(uint64_t bytes, uint64_t alignment, For whom) {
	return bytes + alignment + (whom == For::Gpu ? 2 * Memory::RuntimeMemoryGpuPiece() : 0);
}

bool Block::GpuSees(uint64_t at, uint64_t bytes) {
	(void)Memory::MakeRuntimeMemoryGpuResident(at, bytes); // (nothing to do for what is there already)
	return Memory::IsRuntimeMemoryGpuResident(at, bytes);
}

Block::~Block() {
	(void)Memory::DropRuntimeMemory(memory_, taken_);
	if (!Memory::FreeGuestMemory(memory_, taken_)) {
		LogJson("{\"event\":\"qssr_memory\",\"error\":\"%llu bytes could not be given back\"}", static_cast<unsigned long long>(taken_));
	}
}

} // namespace Picture::Upscale::Qssr
