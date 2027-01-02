#ifndef COMMON_MALLOCTUNING_H_
#define COMMON_MALLOCTUNING_H_

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace Common::Process {

// glibc serves a request from free space in its heap areas (one main arena plus one per busy thread) when it can; a
// request of at least the mmap threshold that does not fit there gets its own mapping, which goes back to the system on
// free. Free heap memory goes back only when more than the trim threshold of it lies at the top of an area. Both start
// at 128 KiB and rise when a larger mmapped block is freed (mmap threshold to that block's size, up to 32 MiB; trim
// threshold to twice that), so after the first video's frames are freed, later frame buffers and other large blocks
// come from the heap areas and their memory is kept after free. Measured on Saros (2026-12-09, one run each): without a
// fixed threshold the areas held 433 MiB of freed memory after 20 minutes and three videos; with
// GLIBC_TUNABLES=glibc.malloc.mmap_threshold=262144 they held 20-70 MiB. That run cannot tell how much of the drop
// comes from the fixed mmap threshold and how much from the trim threshold staying at 128 KiB.
//
// KYTY_MALLOC_MMAP_THRESHOLD fixes the mmap threshold with mallopt(M_MMAP_THRESHOLD), which also stops both thresholds
// from rising, and sets the trim threshold back to glibc's 128 KiB default in case a large block was freed before main()
// had raised it. That is the state the GLIBC_TUNABLES setting above gives. Unset: 256K, without a line in the log. "0" or
// "off": glibc's own, rising thresholds. The value is in bytes, or
// with a K or M suffix in KiB or MiB ("256K"); 4 KiB to 32 MiB (glibc's own limit with default settings; lower with
// glibc.malloc.hugetlb=2, where mallopt refuses and the log says so). The cost: one mmap and one munmap for each large
// block that gets its own mapping, with its pages zeroed by the kernel on first touch, and more frequent trimming and
// regrowing of the heap areas' tops.
inline constexpr size_t kMallocMmapThresholdMin = 4096;
inline constexpr size_t kMallocMmapThresholdMax = size_t {32} * 1024 * 1024;
inline constexpr size_t kMallocTrimThresholdDefault = size_t {128} * 1024;
inline constexpr size_t kMallocMmapThresholdDefault = size_t {256} * 1024; // KYTY_MALLOC_MMAP_THRESHOLD unset or empty

// The threshold in bytes, or nothing for unset, empty, "0", "off" and values that do not parse or are out of range.
inline std::optional<size_t> ParseMallocMmapThreshold(const char* text) {
	if (text == nullptr) {
		return std::nullopt;
	}
	std::string_view s(text);
	if (s.empty() || s == "0" || s == "off") {
		return std::nullopt;
	}
	size_t value  = 0;
	size_t digits = 0;
	while (digits < s.size() && s[digits] >= '0' && s[digits] <= '9') {
		value = value * 10 + static_cast<size_t>(s[digits] - '0');
		if (value > kMallocMmapThresholdMax) {
			return std::nullopt;
		}
		digits++;
	}
	if (digits == 0) {
		return std::nullopt;
	}
	const std::string_view suffix = s.substr(digits);
	size_t                 scale  = 1;
	if (suffix == "K" || suffix == "k") {
		scale = 1024;
	} else if (suffix == "M" || suffix == "m") {
		scale = size_t {1024} * 1024;
	} else if (!suffix.empty()) {
		return std::nullopt;
	}
	value *= scale;
	if (value < kMallocMmapThresholdMin || value > kMallocMmapThresholdMax) {
		return std::nullopt;
	}
	return value;
}

enum class MallocTuning { NotUsed, Fixed, Refused };

// What ApplyMallocTuning does for a given value of the variable; Fixed and Refused have called mallopt.
inline MallocTuning ApplyMallocTuning(const char* text) {
	const bool                  asked     = text != nullptr && *text != '\0';
	const std::optional<size_t> threshold = asked ? ParseMallocMmapThreshold(text) : std::optional<size_t>(kMallocMmapThresholdDefault);
	if (!threshold) {
		std::fprintf(stderr,
		             "host malloc: KYTY_MALLOC_MMAP_THRESHOLD=%s not used (off, or not 4K..32M bytes); glibc's own "
		             "thresholds stay\n",
		             text);
		return MallocTuning::NotUsed;
	}
#if defined(__GLIBC__)
	if (mallopt(M_MMAP_THRESHOLD, static_cast<int>(*threshold)) == 1) {
		const bool trim = mallopt(M_TRIM_THRESHOLD, static_cast<int>(kMallocTrimThresholdDefault)) == 1;
		if (asked || !trim) {
			std::fprintf(stderr,
			             "host malloc: mmap threshold fixed at %zu bytes, trim threshold %s (KYTY_MALLOC_MMAP_THRESHOLD)\n",
			             *threshold, trim ? "128 KiB" : "unchanged (mallopt refused)");
		}
		return MallocTuning::Fixed;
	}
	std::fprintf(stderr, "host malloc: mallopt(M_MMAP_THRESHOLD, %zu) refused; glibc's own thresholds stay\n",
	             *threshold);
	return MallocTuning::Refused;
#else
	if (asked) {
		std::fprintf(stderr, "host malloc: KYTY_MALLOC_MMAP_THRESHOLD needs glibc; ignored\n");
	}
	return MallocTuning::Refused;
#endif
}

// Once, at the start of main() and before any thread starts. Logs one line when the variable is set, or when the
// default was refused.
inline void ApplyMallocTuning() {
	ApplyMallocTuning(std::getenv("KYTY_MALLOC_MMAP_THRESHOLD"));
}

} // namespace Common::Process

#endif /* COMMON_MALLOCTUNING_H_ */
