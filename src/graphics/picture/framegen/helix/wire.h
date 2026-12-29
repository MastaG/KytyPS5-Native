// The messages between Kyty and its helper in the mode for frame generation (beta/hlx-helper/hlx_framegen.cpp, a Windows build, which includes this file).
//  A SOCK_SEQPACKET socket. Kyty sends an Open; the server answers with an Opened and kImages descriptors (SCM_RIGHTS), in the order of
// Image. Then a Frame for each picture, once the images it is made of are written, and the server answers with a Done when the picture is.
// Which pictures the library is asked for, and in which order, Kyty decides (moments.h): some of them are for the library alone, and nobody sees them.
#pragma once
#include <cstdint>

namespace Picture::FrameGen::Helix::Wire {

constexpr uint32_t kOpenMagic = 0x314f4648u, kFrameMagic = 0x31464648u, kDoneMagic = 0x31444648u; // "HFO1", "HFF1", "HFD1"

constexpr uint32_t kLooksForSize = 600; // so many pictures long the server looks for the size they are made at (Done)

// The shared images. Real, NoHud and Output are of the frame's size and format, Depth is R32_FLOAT and Motion R16G16_FLOAT.
enum Image : uint32_t { kReal, kNoHud, kDepth, kMotion, kOutput, kImages };

struct Open {
	uint32_t magic, hdr; // hdr: BT.2100 PQ; else sRGB-encoded
	uint32_t w, h;       // of the frames
	uint32_t gw, gh;     // the largest planes of depth and motion
	uint32_t depth_inverted, ten_bit; // ten_bit: the pictures are A2B10G10R10 (with PQ always); else R8G8B8A8
};
struct Opened {
	uint32_t magic;
	int32_t  status; // 0: all is there
	uint64_t bytes[kImages];
	char     why[96];
};
struct Frame {
	uint32_t magic, reset; // reset: nothing of the frames before belongs to this one, so no picture comes of it
	uint64_t id;
	uint32_t gw, gh, no_hud, own_hud; // of this frame's planes; no_hud: NoHud is this frame's; own_hud: the picture is to have no HUD, Kyty puts it on
	float    mv_scale[2], jitter[2]; // motion times this is in pixels of its plane
	float    near_plane, far_plane, fov_y, frame_ms;
	uint32_t before, count, index, pad; // the first of `before` pictures (0: none), then the `index`th of `count` into the output
};
struct Done {
	uint32_t magic;
	int32_t  status;
	uint64_t id;
	float    gpu_ms, cpu_ms;
	uint32_t made_w, made_h; // the size the library makes its pictures at, as its log says; 0: not known (yet)
};
static_assert(sizeof(Open) == 32 && sizeof(Opened) == 144 && sizeof(Frame) == 80 && sizeof(Done) == 32);

} // namespace Picture::FrameGen::Helix::Wire
