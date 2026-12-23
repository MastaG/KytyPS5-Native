#include "graphics/picture/gpu/emit.h"

#if defined(__linux__)
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/controlPage.h"

#include <cstring>

namespace Picture::Gpu {
using namespace Offsets;

uint32_t Pkt3(uint32_t op, uint32_t body_dw, bool compute) {
	return (3u << 30u) | (((body_dw - 1u) & 0x3fffu) << 16u) | ((op & 0xffu) << 8u) | (compute ? 2u : 0u);
}
void SetSh(std::vector<uint32_t>& ib, uint32_t off, std::initializer_list<uint32_t> v) {
	ib.push_back(Pkt3(0x76, 1u + static_cast<uint32_t>(v.size()), true));
	ib.push_back(off);
	ib.insert(ib.end(), v.begin(), v.end());
}

// One 8x8-tile dispatch of `code` over `r`, table at `table_off` in the control buffer.
void EmitDispatch(std::vector<uint32_t>& ib, uint64_t code_off, uint64_t table_off, const LinearPlane& r, uint32_t w, uint32_t h,
                  bool compute_ring, uint32_t vgprs) {
	const uint64_t code  = CtlVa() + code_off;
	const uint64_t table = CtlVa() + table_off;
	const uint32_t rsrc1 = ((vgprs / 4u) - 1u) | (0xc0u << 12u) | (1u << 21u) | (1u << 30u); // VGPRs (wave64), denorms, DX10_CLAMP, MEM_ORDERED
	const uint32_t rsrc2 = (5u << 1u) | (1u << 7u) | (1u << 8u);                         // 5 user SGPRs, TGID_X, TGID_Y
	SetSh(ib, 0x20Cu, {static_cast<uint32_t>(code >> 8u), static_cast<uint32_t>(code >> 40u)});
	SetSh(ib, 0x212u, {rsrc1, rsrc2});
	SetSh(ib, 0x228u, {0u});
	SetSh(ib, 0x204u, {0u, 0u, 0u, 64u, 1u, 1u}); // START_X/Y/Z, NUM_THREAD_X/Y/Z
	SetSh(ib, 0x240u, {static_cast<uint32_t>(table), static_cast<uint32_t>(table >> 32u), w, h, r.pitch});
	ib.push_back(Pkt3(0x15, 4, compute_ring)); // DISPATCH_DIRECT
	ib.push_back((w + 7u) / 8u);
	ib.push_back((h + 7u) / 8u);
	ib.push_back(1u);
	ib.push_back(1u | (1u << 2u) | (1u << 6u)); // COMPUTE_SHADER_EN | FORCE_START_AT_0 | ORDER_MODE (wave64)
}

// Table: the game's T# (8 dwords, unchanged) and a typed V# over the staging region.
void WriteTableAt(uint64_t table_off, const ShaderTextureResource& t, const LinearPlane& r, uint64_t base) {
	uint32_t w[16] {};
	std::memcpy(w, t.fields, 32);
	w[8]  = static_cast<uint32_t>(base);
	w[9]  = static_cast<uint32_t>(base >> 32u) & 0xffffu;
	w[9] |= (r.bpp & 0x3fffu) << 16u;                       // STRIDE
	w[10] = r.pitch * r.h;                                  // NUM_RECORDS (elements)
	w[11] = 4u | (5u << 3u) | (6u << 6u) | (7u << 9u) |     // DST_SEL XYZW
	        ((r.format & 0x7fu) << 12u) | (1u << 24u);      // FORMAT, RESOURCE_LEVEL; OOB_SELECT 0 (structured)
	auto* dst = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 16; i++) {
		dst[i] = w[i];
	}
}

// Table for the copy shaders: source T# at +0, destination T# at +32.
void WriteCopyTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst) {
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]     = src.fields[i];
		p[8 + i] = dst.fields[i];
	}
}
// Table for pssr_pack.s (128 bytes): source colour T# at +0, destination T# at +32, depth T# at +64 (read with mode
// bit 0), exposure T# at +96 (read with mode bit 1). After David's c4afec49e (WritePssrPackTable).
void WritePssrPackTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst,
                        const ShaderTextureResource& depth, const ShaderTextureResource& exposure) {
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]      = src.fields[i];
		p[8 + i]  = dst.fields[i];
		p[16 + i] = depth.fields[i];
		p[24 + i] = exposure.fields[i];
	}
}
// Table for pssr_tm_unpack_a0.s (96 bytes): source T# (HLX's output) at +0, destination T# at +32, exposure T# at +64.
void WritePssrTmUnpackTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst,
                            const ShaderTextureResource& exposure) {
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]      = src.fields[i];
		p[8 + i]  = dst.fields[i];
		p[16 + i] = exposure.fields[i];
	}
}
// Table for scale4_a0 (two 64-byte entries): source T#, destination T#, a bilinear clamp-to-edge S#, the scale.
// The source region is the top-left sw x sh of the source image (its T# size, e.g. a render-size frame in a 4K
// target); the destination is its top-left dw x dh.
void WriteScaleTable(uint64_t table_off, const ShaderTextureResource& src, uint32_t sw, uint32_t sh, const ShaderTextureResource& dst,
                     uint32_t dw, uint32_t dh) {
	const uint32_t tw = src.Width5() + 1u, th = src.Height5() + 1u;
	auto* p = reinterpret_cast<volatile uint32_t*>(CtlCpu() + table_off);
	for (unsigned i = 0; i < 8; i++) {
		p[i]     = src.fields[i];
		p[8 + i] = dst.fields[i];
	}
	const auto clamp  = static_cast<uint32_t>(Prospero::SamplerClampMode::kClampLastTexel);
	const auto linear = static_cast<uint32_t>(Prospero::SamplerFilter::kBilinear);
	p[16] = clamp | (clamp << 3u) | (clamp << 6u); // CLAMP_X/Y/Z; normalized coordinates, no aniso
	p[17] = 0u;                                    // MIN_LOD = MAX_LOD = 0
	p[18] = (linear << 20u) | (linear << 22u);     // XY_MAG/MIN_FILTER bilinear, MIP_FILTER none
	p[19] = 0u;
	const float f[4] = {static_cast<float>(sw) / static_cast<float>(dw), static_cast<float>(sh) / static_cast<float>(dh),
	                    1.0f / static_cast<float>(tw), 1.0f / static_cast<float>(th)};
	for (unsigned i = 0; i < 4; i++) {
		uint32_t u;
		std::memcpy(&u, &f[i], 4);
		p[20 + i] = u;
	}
	p[24] = sw - 1u;
	p[25] = sh - 1u;
}
uint64_t CopyCode(uint32_t format) {
	// (by channels: the texture unit converts each side's encoding; 11_11_10 holds three)
	return format == 71 || format == 36 ? kCodeCopy4 : format == 29 ? kCodeCopy2 : kCodeCopy1;
}

} // namespace Picture::Gpu
#endif
