// The command space of the QSSR library: eight buffers of Kyty's own, each of them one picture's until the GPU has passed it.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "common/abi.h"
#include "graphics/picture/upscale/qssr/inputs.h"

namespace Picture::Upscale::Qssr {

// The object that libSceAgc's functions, and the library itself, take commands' room from (agc.cpp and agcWords.cpp, CommandBuffer): `up` grows and `down`
// sinks until they meet, less `reserved`. When that is not enough `more_room` is called, by the library without a look whether there is one.
struct CommandBuffer {
	uint32_t *bottom, *top, *up, *down;
	bool(KYTY_SYSV_ABI* more_room)(CommandBuffer*, uint32_t dwords, void* user);
	void*    user;
	uint32_t reserved;
};
static_assert(offsetof(CommandBuffer, up) == 0x10 && offsetof(CommandBuffer, down) == 0x18 && offsetof(CommandBuffer, more_room) == 0x20 &&
              offsetof(CommandBuffer, user) == 0x28 && offsetof(CommandBuffer, reserved) == 0x30);

inline constexpr uint32_t kDispatchDwords      = 12288;        // what a dispatch writes, always
inline constexpr uint32_t kCommandBytes        = 64u << 10;    // of a buffer
inline constexpr uint64_t kCommandAlignment    = 256;
static_assert(kCommandBytes >= kDispatchDwords * sizeof(uint32_t) && kCommandBytes % kCommandAlignment == 0);

// An empty buffer at `at`, all of it zero: labels lie among the commands, and one that still has the value of the picture before would let a wait pass at once. It never gets more room; `*asked` becomes true when somebody wanted some.
CommandBuffer EmptyCommandBuffer(uint64_t at, bool* asked);

// Which picture has which buffer. RECORD claims them; Release may come from any thread. A buffer is looked for by its picture alone, and there is no lock.
class CommandBuffers {
public:
	static constexpr size_t kCount = 8;
	struct Buffer {
		std::atomic<uint64_t> frame {0}; // 0: free
		Inputs                inputs;    // what it was recorded with; RECORD's
		bool                  reset = false;
	};
	[[nodiscard]] Buffer*  Of(uint64_t frame);    // null: none
	[[nodiscard]] Buffer*  Claim(uint64_t frame); // a free one, the frame's from now on; null: the GPU has all of them
	bool                   Release(uint64_t frame); // false: the frame has none
	[[nodiscard]] uint32_t Owed() const;            // buffers that are some frame's
	[[nodiscard]] uint64_t OffsetOf(const Buffer& b) const { return static_cast<uint64_t>(&b - buffers_.data()) * kCommandBytes; }

private:
	std::array<Buffer, kCount> buffers_;
};

} // namespace Picture::Upscale::Qssr
