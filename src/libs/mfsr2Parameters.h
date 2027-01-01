// The structures a title passes to PSSR 2 (libPsml.cpp) and, laid out the same, to the QSSR library it brings (qssrMeasure.cpp).
#pragma once
#include <cstddef>
#include <cstdint>

namespace Libs::LibPsml {

struct MemoryRequirements {
	uint64_t block_size;
	uint64_t alignment;
	uint64_t block_count;
};

struct DirectMemoryBlock {
	uint64_t offset;
	uint64_t size;
};

namespace Mfsr2 {

struct ContextParameters {
	uint32_t                 profile;
	uint32_t                 reserved;
	const void*              shared;
	const DirectMemoryBlock* blocks;
	uint64_t                 block_count;
	const char*              name;
	uint16_t                 width;
	uint16_t                 height;
	uint32_t                 color_space;
};
static_assert(offsetof(ContextParameters, width) == 0x28);

// What the library's longer calls for the size and the creation of a context take behind ContextParameters. The plain ones are the same with Plain().
struct ContextExtension {
	uint32_t    version;        // 1 to 4: which fields count
	uint16_t    network_width;  // what the network makes; 0 (version 4): the output. A filter of the library's takes it to the output
	uint16_t    network_height;
	int32_t     filter;         // which one: 0 to 2; -1: the library's choice
	uint8_t     own_exposure;   // (stored in the context; what it does has not been settled. The plain calls have 1)
	uint8_t     reserved[3];
	const char* weights;        // by name; null: its own choice
	uint8_t     memory_outside; // (the memory of a context is planned otherwise. The plain calls have 0)
	uint8_t     reserved2[7];
	static constexpr ContextExtension Plain() { return {4, 0, 0, -1, 1, {}, nullptr, 0, {}}; }
};
static_assert(offsetof(ContextExtension, filter) == 0x08 && offsetof(ContextExtension, own_exposure) == 0x0c && offsetof(ContextExtension, weights) == 0x10 &&
              offsetof(ContextExtension, memory_outside) == 0x18);

struct DispatchParameters {
	const uint32_t* output;
	const uint32_t* color;
	const uint32_t* motion;
	const uint32_t* depth;
	const uint32_t* exposure;
	const uint32_t* particle_mask;
	float           pre_exposure;
	uint32_t        x;
	uint32_t        y;
	uint32_t        width;
	uint32_t        height;
	float           jitter[2];
	float           motion_scale[2];
	float           motion_offset[2];
	float           depth_range[2];
	uint8_t         reset;
	uint8_t         reserved;
	uint8_t         encoding; // 0 is linear
	uint8_t         particle_bits;
	uint32_t        flags;
	float           sharpness; // (tools/upscaler-scan PSML_ABIS: +0x6c; inside the struct's 0x70 bytes either way)
};
static_assert(offsetof(DispatchParameters, x) == 0x34);
static_assert(offsetof(DispatchParameters, flags) == 0x68);
static_assert(offsetof(DispatchParameters, sharpness) == 0x6c && sizeof(DispatchParameters) == 0x70);

} // namespace Mfsr2

} // namespace Libs::LibPsml
