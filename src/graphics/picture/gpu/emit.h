// Command words of Kyty's compute dispatches, and the descriptor tables they read.
#pragma once
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "graphics/picture/gpu/image.h"

namespace Picture::Gpu {

uint32_t Pkt3(uint32_t op, uint32_t body_dw, bool compute);
void     SetSh(std::vector<uint32_t>& ib, uint32_t off, std::initializer_list<uint32_t> v);
void     EmitDispatch(std::vector<uint32_t>& ib, uint64_t code_off, uint64_t table_off, const LinearPlane& r, uint32_t w, uint32_t h,
                      bool compute_ring, uint32_t vgprs = 8);
void     WriteTableAt(uint64_t table_off, const ShaderTextureResource& t, const LinearPlane& r, uint64_t base);
void     WriteCopyTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst);
void     WritePssrPackTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst,
                            const ShaderTextureResource& depth, const ShaderTextureResource& exposure);
void     WritePssrTmUnpackTable(uint64_t table_off, const ShaderTextureResource& src, const ShaderTextureResource& dst,
                                const ShaderTextureResource& exposure);
void     WriteScaleTable(uint64_t table_off, const ShaderTextureResource& src, uint32_t sw, uint32_t sh, const ShaderTextureResource& dst,
                         uint32_t dw, uint32_t dh);
uint64_t CopyCode(uint32_t format);

} // namespace Picture::Gpu
