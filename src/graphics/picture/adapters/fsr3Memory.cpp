#include "graphics/picture/adapters/fsr3Memory.h"

#include <algorithm>
#include <cstdio>

namespace Picture::Adapters {
namespace {
using Range = Memory::LentMemory::Range;

uint32_t BytesOf(uint32_t format) { // by the T#'s number; more than Gpu::BytesPerElement knows, since nothing is copied here
	switch (format) {
		case 1: return 1;                             // 8_UNORM
		case 13: return 2;                            // 16_FLOAT
		case 20: case 22: case 29: case 56: return 4; // 32_UINT, 32_FLOAT, 16_16_FLOAT, 8_8_8_8_UNORM
		case 64: case 71: return 8;                   // 32_32_FLOAT, 16_16_16_16_FLOAT
		default: return 0;
	}
}
bool IsHistory(const std::string& name) {
	return name.find("internal_upscaled_color") != std::string::npos || name.find("luma_history") != std::string::npos;
}

std::vector<Range> Without(const std::vector<Range>& ranges, const Range& taken) {
	std::vector<Range> out;
	for (const Range& r: ranges) {
		if (taken.second <= r.first || taken.first >= r.second) {
			out.push_back(r);
			continue;
		}
		if (taken.first > r.first) out.emplace_back(r.first, taken.first);
		if (taken.second < r.second) out.emplace_back(taken.second, r.second);
	}
	return out;
}

void LogPlan(const Range& span, uint64_t covered, const std::vector<Range>& ranges) {
	const auto  llu = [](uint64_t v) { return static_cast<unsigned long long>(v); };
	std::string list;
	for (const Range& r: ranges) {
		char b[64];
		std::snprintf(b, sizeof(b), "%s[\"0x%llx\",\"0x%llx\"]", list.empty() ? "" : ",", llu(r.first), llu(r.second));
		list += b;
	}
	LogJson("{\"event\":\"fsr3_pool\",\"span\":[\"0x%llx\",\"0x%llx\"],\"span_mib\":%.1f,\"covered_mib\":%.1f,\"ranges\":[%s]}", llu(span.first), llu(span.second),
	        static_cast<double>(span.second - span.first) / 1048576.0, static_cast<double>(covered) / 1048576.0, list.c_str());
}
} // namespace

void Fsr3Images::Bound(const std::string& name, const Gpu::Texture& image) {
	const Size size = Gpu::SizeOf(image);
	if (image.Base40() != 0) images_[name] = {image.Base40(), static_cast<uint64_t>(size.w) * size.h * BytesOf(Gpu::FormatOf(image))};
}

std::vector<Range> Fsr3Images::Lendable() const {
	Range                        span {~0ull, 0};
	std::map<uint64_t, uint64_t> histories; // by address: two names can have one image
	std::vector<Range>           others;
	for (const auto& [name, extent]: images_) {
		const auto [at, bytes] = extent;
		if (!IsHistory(name)) {
			others.emplace_back(at, at + std::max<uint64_t>(bytes, 1));
		} else if (bytes != 0) {
			span          = {std::min(span.first, at), std::max(span.second, at + bytes)};
			histories[at] = std::max(histories[at], bytes);
		}
	}
	uint64_t covered = 0;
	for (const auto& [at, bytes]: histories) covered += bytes;
	std::vector<Range> ranges;
	if (span.second > span.first && covered * 100 >= (span.second - span.first) * 98) {
		ranges = {span};
		for (const Range& other: others) ranges = Without(ranges, other);
	}
	LogPlan(span, covered, ranges);
	return ranges;
}

} // namespace Picture::Adapters
