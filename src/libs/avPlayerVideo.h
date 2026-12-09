#ifndef LIBS_AVPLAYERVIDEO_H_
#define LIBS_AVPLAYERVIDEO_H_

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string_view>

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

// KYTY_AVPLAYER_CONVERT=sws: the old conversion, a new NV12 frame from sws_scale for every decoded frame (1.75 MB at
// 1080x1080) and a copy from it. Unset or anything else: yuv420p frames, the usual output of the H.264, HEVC, VP8/VP9
// and MPEG decoders, go straight into the guest buffer; other formats still go through sws_scale, into one NV12 frame
// that is kept for the stream (freed at stop, seek and close). The output is the same bytes either way
// (tests/AvPlayerNv12Tests.cpp). Measured on Saros (2026-12-09): the per-frame frame was about 430 page faults per
// frame with KYTY_MALLOC_MMAP_THRESHOLD, and memory kept by glibc after each video without it.
inline bool ConvertDirect() {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_AVPLAYER_CONVERT");
		return v == nullptr || std::string_view(v) != "sws";
	}();
	return on;
}

} // namespace Libs::Audio::AvPlayer::Video

#endif /* LIBS_AVPLAYERVIDEO_H_ */
