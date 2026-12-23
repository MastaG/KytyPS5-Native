// Wire format between the native upscaler boundary (nativeUpscaler.cpp) and the upscaler that serves it: the HLX
// helper (beta/hlx-helper/hlx_server.cpp keeps its own copy: a Windows build) or the in-process FSR 3.1 server
// (nativeFsr3.cpp). SOCK_SEQPACKET: Kyty -> WireLayout, server -> WireLayoutReply + six DMA-BUF fds (SCM_RIGHTS, in
// kHlxOrder), then per boundary Kyty -> WireFrame, server -> WireDone.
#pragma once
#include <cstddef>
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
// What serves the frames (gaps.md G50): a helper from 2026-12-18 on ends its reply with runs_magic, runs and why. An
// older helper (or the in-process FSR 3.1 server, which sends zeros) leaves them out: unknown, never taken as Vulkan.
// Kyty reads either length (SOCK_SEQPACKET: the shorter message arrives whole); an older Kyty reading a newer reply
// gets its first kLayoutReplyV1 bytes (the rest is cut off without an error).
constexpr uint32_t kRunsMagic = 0x3152484bu; // "KHR1"
enum Runs : uint32_t { kRunsUnknown = 0, kRunsD3d12 = 1, kRunsVulkan = 2 };
struct WireLayoutReply {
	uint32_t magic;
	int32_t  status;
	uint64_t size[kRegions]; // followed by six fds (SCM_RIGHTS), in region order
	uint32_t runs_magic;     // kRunsMagic when runs and why are filled
	uint32_t runs;           // Runs: the backend this helper serves frames on
	char     why[96];        // why it is not the one asked for (KYTY_HLX_BACKEND=vulkan), "" otherwise; NUL-terminated
};
constexpr size_t kLayoutReplyV1 = offsetof(WireLayoutReply, runs_magic);
static_assert(kLayoutReplyV1 == 56 && sizeof(WireLayoutReply) == 160, "the HLX helper's copies (hlx_server.cpp, vk/hlx_wire.h) match");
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

// HLX pipelining (dmorazasanchez's, his 0.1.3 snapshot 08b86013 and v0.1.5 b1fdfcc; beta/hlx-helper/vk/hlx_wire.h is his
// helper-side copy). Only the helper's Vulkan route (vk/hlx_run_vulkan.inc, KYTY_HLX_BACKEND=vulkan) speaks these; its
// D3D12 route and the in-process FSR 3.1 server do not, and send no note, so Kyty sends a kPrepMagic frame or a WireGo
// only after a note showed the helper takes them (nativeUpscaler.cpp, g_prep_ok).
// WireLayout.pad bit 0 (kLayoutWantSubmitted): a WireSubmitted note right after the helper submits a frame's job, before
// it waits for it (KYTY_HLX_EARLY_RELEASE, and KYTY_HLX_PRERECORD's capability check). Bit 1 (kLayoutEarlyStart): the
// helper may take kGoFenceMagic (KYTY_HLX_EARLY_START); it says so with status bit 1 in its notes.
// kPrepMagic: a WireFrame the helper records but does not submit (KYTY_HLX_PRERECORD); a WireGo with kGoMagic and its id
// submits it (cancel 1 drops it), one with kGoFenceMagic carries a sync_file (SCM_RIGHTS) the job waits for on the GPU.
constexpr uint32_t kPrepMagic           = 0x3150484bu; // "KHP1"
constexpr uint32_t kGoMagic             = 0x3147484bu; // "KHG1"
constexpr uint32_t kGoFenceMagic        = 0x4647484bu; // "KHGF"
constexpr uint32_t kSubmittedMagic      = 0x3153484bu; // "KHS1"
constexpr uint32_t kLayoutWantSubmitted = 1u;
constexpr uint32_t kLayoutEarlyStart    = 2u;
struct WireSubmitted {
	uint32_t magic;
	int32_t  status; // bit 1: the helper takes kGoFenceMagic
	uint64_t id;
};
struct WireGo {
	uint32_t magic;
	uint32_t cancel;
	uint64_t id;
};

} // namespace NativeUpscaler::Wire
