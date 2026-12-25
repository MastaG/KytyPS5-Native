// Kyty's compute dispatches as command words, and the descriptor tables their programs read.
#pragma once
#include <cstdint>
#include <initializer_list>
#include <span>
#include <vector>

#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/controlPage.h"
#include "graphics/picture/gpu/image.h"

namespace Picture::Gpu {
using Words = std::vector<uint32_t>;

// The first word of a packet of `body` words after it. `compute`: the bit that names compute, for the shader registers it sets or for a
// packet on a compute ring.
constexpr uint32_t Pkt3(uint32_t op, uint32_t body, bool compute) {
	return (3u << 30u) | (((body - 1u) & 0x3fffu) << 16u) | ((op & 0xffu) << 8u) | (compute ? 2u : 0u);
}

struct Job {
	ProgramId program  = ProgramId::Count;
	uint64_t  table_va = 0;
	uint32_t  w = 0, h = 0; // pixels written, from the top left; the program runs in tiles of 8 x 8
	uint32_t  s4 = 0;       // the program's own value: a linear plane's pitch, or mode bits
	uint32_t  s5 = 0;       // the second one, of a program with six user SGPRs: the factor by which it reduces the image
	bool      compute_ring = false;
};
// Writes no register outside kTouchedSh (touchedRegisters.h).
void Dispatch(Words& out, const ControlPage& page, const Job& job);

// The user data registers of the pixel shader from `first` on, for a draw on the graphics ring. (Register 0 is SPI_SHADER_USER_DATA_PS_0.)
void SetPixelUserData(Words& out, uint32_t first, std::span<const uint32_t> values);

// `work`, which the GPU skips when the dword at `flag_va` is 0.
void RunIf(Words& out, uint64_t flag_va, const Words& work, bool compute_ring);

// Between two dispatches of which the second reads what the first has written, inside one list: the translator puts a barrier only round the whole.
void WaitForWrites(Words& out, bool compute_ring);

// The copy that moves every channel of an image of `format` (one that BytesPerElement takes).
ProgramId CopyFor(uint32_t format);

// The writers of descriptor tables, into the control buffer (ControlPage::Table). They end without a fence.
void WriteImages(volatile uint32_t* table, std::initializer_list<const Texture*> images);
// For Pack and Unpack: the image, then the plane at `plane_va`.
void WriteImageAndPlane(volatile uint32_t* table, const Texture& image, const LinearPlane& plane, uint64_t plane_va);
// How far a picture has been moved in its image, in the image's pixels, right and down: a frame by its camera's jitter (upscale/frame.h) until a temporal pass has
// taken that out.
struct Shift {
	float x = 0, y = 0;
};
// For Scale4A0 and Scale4ExposedA1: the top left `from_used` of `from`, where the picture is moved by `shift`, onto the top left `to_used` of `to`, where it is not.
void WriteScale(volatile uint32_t* table, const Texture& from, Size from_used, Shift shift, const Texture& to, Size to_used);

} // namespace Picture::Gpu
