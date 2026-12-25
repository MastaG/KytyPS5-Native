#include "graphics/picture/adapters/calibration/constants.h"

#include <algorithm>
#include <cmath>

namespace Picture::Adapters::Calibration {
namespace {
constexpr uint64_t kFirst = 0x10000; // no buffer begins below

struct Buffer {
	uint64_t base = 0, size = 0; // bytes
};
bool ReadBuffer(const uint32_t* ud, uint32_t have, const Gpu::Path& path, Buffer* out) {
	uint32_t v[4] {};
	if (!Gpu::ReadPath(ud, have, path, v, sizeof(v))) return false;
	const uint32_t stride = v[1] >> 16u & 0x3fffu; // bytes a record; 0: the count is one of bytes
	*out = {.base = static_cast<uint64_t>(v[0]) | (static_cast<uint64_t>(v[1] & 0xffffu) << 32u), .size = static_cast<uint64_t>(v[2]) * std::max(stride, 1u)};
	return out->base >= kFirst;
}

// The largest of n, n / 2, n / 4 ... down to `least` bytes that can be read.
bool ReadStart(uint64_t at, float* to, size_t n, size_t least) {
	for (; n >= least; n /= 2) {
		if (Gpu::TryRead(at, to, n) == n) return true;
	}
	return false;
}
} // namespace

bool ReadConstant(const uint32_t* ud, uint32_t have, const Block& block, uint32_t dword, float* out) {
	uint64_t at = 0;
	if (block.buffer) {
		Buffer buffer;
		if (!ReadBuffer(ud, have, block.path, &buffer)) return false;
		at = buffer.base;
	} else if (!Gpu::ResolvePath(ud, have, block.path, &at)) {
		return false;
	}
	return Gpu::TryRead(at + dword * 4u, out, 4) == 4 && std::isfinite(*out);
}

std::optional<Constants> ReadConstants(const uint32_t* ud, uint32_t have, const std::vector<Block>& blocks, uint32_t buffer_bytes, float missing) {
	const Gpu::SingleAttempt once; // (several sizes are tried, and each would wait for a taken lock)
	Constants                out;
	bool                     any = false;
	for (const Block& block: blocks) {
		std::vector<float>& floats = out.emplace_back((block.buffer ? buffer_bytes : kTableBytes) / 4, missing);
		if (block.buffer) {
			Buffer buffer;
			if (!ReadBuffer(ud, have, block.path, &buffer)) continue;
			any |= ReadStart(buffer.base, floats.data(), buffer.size >= 16 ? std::min<uint64_t>(buffer_bytes, buffer.size) : buffer_bytes, 16);
		} else {
			uint64_t at = 0;
			if (!Gpu::ResolvePath(ud, have, block.path, &at)) continue;
			any |= ReadStart(at, floats.data(), kTableBytes, 64);
		}
	}
	return any ? std::optional(std::move(out)) : std::nullopt;
}

} // namespace Picture::Adapters::Calibration
