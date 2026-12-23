#include "graphics/picture/adapters/taa/readAhead.h"

#include <algorithm>

#include "graphics/picture/adapters/taa/numbers.h"

namespace Picture::Adapters::Taa {
namespace {
constexpr uint32_t kDescriptor = 32, kPointer = 8; // bytes

// Where the first load of a path from the table at user data `ud` ends; 0: it does not go through that table.
uint32_t EndIn(uint32_t ud, const Gpu::Path& path, uint32_t value_bytes) {
	if (path.inline_ud || path.offs.empty() || path.ud != ud) return 0;
	return path.offs[0] + (path.offs.size() == 1 ? value_bytes : kPointer);
}

// `table`: the user data of the table that was read already.
void ReadJitterAhead(Gpu::Prefetch* ahead, const UserData& ud, uint32_t table, const Calibration::Findings& found, bool matrix) {
	const Gpu::Path& path = found.jitter.path;
	// (a block that is reached another way than by one pointer in that table takes as many reads here as it saves)
	if (!found.jitter.buffer && (path.ud != table || path.offs.size() != 2)) return;
	uint64_t at = 0;
	if (!ud.Find(path, &at)) return;
	if (found.jitter.buffer) { // (the path leads to its descriptor)
		uint32_t v[4] = {};
		if (!ahead->Add(at, sizeof(v)) || Gpu::TryRead(at, v, sizeof(v)) != sizeof(v)) return;
		at = static_cast<uint64_t>(v[0]) | (static_cast<uint64_t>(v[1] & 0xffffu) << 32u);
	}
	const bool     whole = matrix && JitterIsInMatrix(found);
	const uint32_t first = whole ? kMatrixAt : std::min(found.jitter_x, found.jitter_y);
	const uint32_t last  = whole ? kMatrixAt + 15u : std::max(found.jitter_x, found.jitter_y);
	ahead->Add(at + first * 4u, (last - first + 1u) * 4u);
}
} // namespace

void ReadAhead(Gpu::Prefetch* ahead, const UserData& ud, const NativeUpscaler::Profiles::TitleProfile& facts, const Gpu::Path& output,
               const Calibration::Findings* found, bool matrix) {
	uint64_t       table = 0;
	const uint32_t from  = facts.taa_color.ud;
	if (facts.taa_color.inline_ud || !ud.Find(Gpu::Path {.ud = from, .offs = {0}}, &table)) return;
	uint32_t end = 0;
	for (const Gpu::Path* path: {&facts.taa_color, &facts.taa_depth, &facts.taa_motion, &output}) end = std::max(end, EndIn(from, *path, kDescriptor));
	if (found != nullptr && !found->jitter.buffer) end = std::max(end, EndIn(from, found->jitter.path, kPointer));
	if (!ahead->Add(table, (end + 15u) & ~15u) || found == nullptr) return;
	ReadJitterAhead(ahead, ud, from, *found, matrix);
}

} // namespace Picture::Adapters::Taa
