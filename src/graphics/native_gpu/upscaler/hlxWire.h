// Wire format between the native upscaler boundary (nativeUpscaler.cpp) and the upscaler that serves it: the HLX
// helper (beta/hlx-helper/hlx_server.cpp keeps its own copy: a Windows build) or the in-process FSR 3.1 server
// (nativeFsr3.cpp). SOCK_SEQPACKET: Kyty -> WireLayout, server -> WireLayoutReply + six DMA-BUF fds (SCM_RIGHTS, in
// kHlxOrder), then per boundary Kyty -> WireFrame, server -> WireDone.
#pragma once
#include <cstdint>

namespace NativeUpscaler::Wire {

constexpr uint32_t kLayoutMagic = 0x314c484bu, kFrameMagic = 0x3146484bu, kDoneMagic = 0x3144484bu;
// The six shared textures, in wire order.
enum Region : uint32_t { kColor, kDepth, kMotion, kReactive, kComposition, kOutput, kRegions };
struct WireRegion {
	uint64_t offset;
	uint32_t w, h, pitch, format, bpp, pad; // format: the GFX10 image format (BytesPerElement's list)
};
struct WireLayout {
	uint32_t   magic, count;
	uint64_t   total;
	WireRegion r[kRegions];
	uint32_t   flags, pad; // FidelityFX upscale context flags (FFX_UPSCALE_ENABLE_*; bits 0..6 equal FFX_FSR3UPSCALER_ENABLE_*)
};
struct WireLayoutReply {
	uint32_t magic;
	int32_t  status;
	uint64_t size[kRegions]; // followed by six fds (SCM_RIGHTS), in region order
};
// Backends a frame asks for: the HLX helper serves 0 and 1, the in-process server 2.
enum Backend : uint32_t { kBackendHlxFsr4 = 0, kBackendHlxDlss = 1, kBackendFsr3 = 2 };
struct WireFrame {
	uint32_t magic, reset;
	uint64_t id;
	uint32_t rw, rh, ow, oh;
	float    jitter[2], mv_scale[2], pre_exposure, frame_ms;
	uint32_t backend, pad;
	// The title's camera and sharpening, as its FSR3 receives them. Description offsets verified in its provider
	// adapter (re/provider-adapter.disasm 0x3a82..0x3ad1: public ffxDispatchDescUpscale +0x188/+0x18c/+0x19c..+0x1ab,
	// FidelityFX API header layout, copied to the internal description at rbp-0x760 +0x708/+0x70c/+0x71c..+0x72b).
	float    camera_near, camera_far, fov_y, meters_per_unit;
	uint32_t sharpen;
	float    sharpness;
};
struct WireDone {
	uint32_t magic;
	int32_t  status;
	uint64_t id;
	float    gpu_ms_total, gpu_ms_hlx, cpu_ms; // gpu_ms_hlx: the upscaler's own dispatch
	uint32_t pad;
};

} // namespace NativeUpscaler::Wire
