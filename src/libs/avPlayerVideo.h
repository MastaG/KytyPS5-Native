#ifndef LIBS_AVPLAYERVIDEO_H_
#define LIBS_AVPLAYERVIDEO_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string_view>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

extern "C" {
#include <libswscale/swscale.h>
}

// AvPlayer's video output: the conversion into the guest's NV12 buffer and the switches around decoding.

namespace Libs::Audio::AvPlayer::Video {

// Writes a planar 8-bit 4:2:0 frame (yuv420p) into the guest's NV12 buffer: `rows` luma rows of `pitch` bytes, the
// interleaved U/V plane right after them (pitch * rows / 2 bytes). The bytes are those of the path it replaces, which
// converted into a new NV12 frame with sws_scale and then copied it row by row over a buffer filled with the padding
// values: `width` luma bytes for each of `height` rows, floor(height / 2) chroma rows of `width` bytes (U and V
// interleaved, so an odd width ends on a U), luma padding `luma_pad` (16, or 0 for full range), chroma padding 128.
// Only the padding is filled here, not the whole buffer first. The caller checks width <= pitch and height <= rows.
inline void Yuv420pToNv12(const uint8_t* y, int y_stride, const uint8_t* u, int u_stride, const uint8_t* v,
                          int v_stride, int width, int height, uint8_t* dst, uint32_t pitch, uint32_t rows,
                          uint8_t luma_pad) {
	const auto w = static_cast<size_t>(width);
	const auto p = static_cast<size_t>(pitch);
	for (int r = 0; r < height; r++) {
		uint8_t* row = dst + static_cast<size_t>(r) * p;
		std::memcpy(row, y + static_cast<ptrdiff_t>(r) * y_stride, w);
		std::memset(row + w, luma_pad, p - w);
	}
	std::memset(dst + static_cast<size_t>(height) * p, luma_pad, (static_cast<size_t>(rows) - height) * p);

	uint8_t*     c         = dst + p * rows;
	const size_t c_bytes   = p * rows / 2;
	const int    c_rows    = height / 2;
	const int    pairs     = width / 2;
	for (int r = 0; r < c_rows; r++) {
		uint8_t*       row = c + static_cast<size_t>(r) * p;
		const uint8_t* ur  = u + static_cast<ptrdiff_t>(r) * u_stride;
		const uint8_t* vr  = v + static_cast<ptrdiff_t>(r) * v_stride;
		for (int i = 0; i < pairs; i++) {
			row[2 * i]     = ur[i];
			row[2 * i + 1] = vr[i];
		}
		if ((width & 1) != 0) {
			row[w - 1] = ur[pairs];
		}
		std::memset(row + w, 128, p - w);
	}
	const size_t done = static_cast<size_t>(c_rows) * p;
	std::memset(c + done, 128, c_bytes - done);
}

// sws_scale picks the input range from the pixel format (full only for the yuvj formats) and gives NV12 limited range
// unless told otherwise, so a full-range video came out squeezed into 16-235 while the guest is told it is full range
// (video_full_range_flag from the stream) and its padding is full-range black: a washed-out picture. Checked with this
// FFmpeg (7.1): yuvj420p luma 0/128/255 became 16/126/235, chroma 0/255 became 16/240. This sets the input range from
// the format or the frame and the output range to what the guest is told. False when swscale refuses.
inline bool MatchOutputRange(SwsContext* sws, bool src_full, bool dst_full) {
	int* inv_table = nullptr;
	int* table     = nullptr;
	int  src_range = 0;
	int  dst_range = 0;
	int  brightness = 0, contrast = 0, saturation = 0;
	if (sws_getColorspaceDetails(sws, &inv_table, &src_range, &table, &dst_range, &brightness, &contrast, &saturation) <
	    0) {
		return false;
	}
	return sws_setColorspaceDetails(sws, inv_table, src_full ? 1 : 0, table, dst_full ? 1 : 0, brightness, contrast,
	                                saturation) >= 0;
}

// KYTY_AVPLAYER_CONVERT=sws: the old conversion, a new NV12 frame from sws_scale for every decoded frame (1.75 MB at
// 1080x1080) and a copy from it, and full-range video squeezed into limited range (MatchOutputRange). Unset or anything
// else: yuv420p frames, the usual output of the H.264, HEVC, VP8/VP9 and MPEG decoders, and yuvj420p frames of a stream
// the guest is told is full range, go straight into the guest buffer; other formats still go through sws_scale, into
// one NV12 frame that is kept for the stream (freed at stop, seek and close), in the range the guest is told. For
// limited-range video the output is the same bytes as the old path (tests/AvPlayerNv12Tests.cpp); full-range video
// keeps its full range. Measured on Saros (2026-12-09): the per-frame frame was about 430 page faults per frame with
// KYTY_MALLOC_MMAP_THRESHOLD, and memory kept by glibc after each video without it.
inline bool ConvertDirect() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_AVPLAYER_CONVERT");
		return v == nullptr || std::string_view(v) != "sws";
	}();
	return on;
}

// KYTY_AVPLAYER_TRIM=0: leave glibc's heap as it is when a video stops. Unset or anything else: after a video stops
// (its decoder, frames and buffers are freed by then) malloc_trim(0) gives the free memory in glibc's heap areas back
// to the system, and one line logs how much and how long it took. Without it the decoder's freed frame pool stays in
// the process (Saros 2026-12-09: 85-115 MiB kept per video without a fixed mmap threshold).
inline bool TrimOnStop() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_AVPLAYER_TRIM");
		return v == nullptr || std::string_view(v) != "0";
	}();
	return on;
}

// The process's resident memory in MiB (/proc/self/statm), 0 where it cannot be read.
inline size_t ResidentMiB() {
	FILE* f = std::fopen("/proc/self/statm", "r");
	if (f == nullptr) {
		return 0;
	}
	unsigned long size = 0, resident = 0;
	const int n = std::fscanf(f, "%lu %lu", &size, &resident);
	std::fclose(f);
	return n == 2 ? static_cast<size_t>(resident) * 4096 / (1024 * 1024) : 0;
}

// Once after a video stopped (see TrimOnStop). Runs on the thread that stopped the player; glibc holds each arena's
// lock while it trims that arena, so other threads' allocations can wait for that long; the logged time says how long.
inline void TrimAfterVideo() {
#if defined(__GLIBC__)
	if (!TrimOnStop()) {
		return;
	}
	const size_t before = ResidentMiB();
	const auto   t0     = std::chrono::steady_clock::now();
	malloc_trim(0);
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	std::printf(
	    "AvPlayer: malloc_trim after the video: resident %zu -> %zu MiB in %.1f ms (KYTY_AVPLAYER_TRIM=0 turns it off)\n",
	    before, ResidentMiB(), ms);
#endif
}

// KYTY_AVPLAYER_THREADS=<1..16>: video decoder threads (FFmpeg frame and slice threading). Unset, empty, "0" or anything
// else that does not parse: FFmpeg's default of one thread, as before. Off by default: the worker threads are not guest
// threads, so Kyty's thread layout moves them to its host CPUs (13-15 on the BC-250) within a second, where they compete
// with Kyty's own GPU and submit threads; above 3 they only oversubscribe those CPUs. Frame threading delays output by
// about one frame per extra thread and keeps one more frame set per thread. With threads on, a seek or stop also waits
// for the frames in flight while AvPlayer's lock is held. No "auto": FFmpeg would size it from the guest CPUs (about 14).
inline std::optional<int> ParseThreads(const char* text) {
	if (text == nullptr) {
		return std::nullopt;
	}
	const std::string_view s(text);
	if (s.empty() || s.size() > 2) {
		return std::nullopt;
	}
	int n = 0;
	for (char ch : s) {
		if (ch < '0' || ch > '9') {
			return std::nullopt;
		}
		n = n * 10 + (ch - '0');
	}
	if (n < 1 || n > 16) {
		return std::nullopt;
	}
	return n;
}

inline std::optional<int> DecoderThreads() {
	static const std::optional<int> n = ParseThreads(std::getenv("KYTY_AVPLAYER_THREADS"));
	return n;
}

} // namespace Libs::Audio::AvPlayer::Video

#endif /* LIBS_AVPLAYERVIDEO_H_ */
