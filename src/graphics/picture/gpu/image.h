// Which image descriptors (T#) Kyty's compute programs take, and a linear plane of an own buffer.
#pragma once
#include <cstdint>

#include "graphics/shader/shaderBindings.h"

namespace Picture::Gpu {
using Libs::Graphics::ShaderTextureResource;
namespace Prospero = Libs::Graphics::Prospero;

struct LinearPlane {
	uint64_t offset = 0, bytes = 0;
	uint32_t w = 0, h = 0, bpp = 0, pitch = 0, format = 0; // capacity; pitch in elements, 256-byte rows
};

inline uint32_t BytesPerElement(uint32_t format) {
	switch (format) {
		case 1: return 1;  // 8_UNORM
		case 13: return 2; // 16_FLOAT (a TAA's depth)
		case 22: return 4; // 32_FLOAT
		case 29: return 4; // 16_16_FLOAT
		case 36: return 4; // 11_11_10_FLOAT (HLX: R11G11B10_FLOAT)
		case 50: return 4; // 2_10_10_10_UNORM (a display-referred composite scene; copy4 converts it into an RGBA16F region)
		case 71: return 8; // 16_16_16_16_FLOAT
		default: return 0; // deliberately narrow: each additional encoding needs its own check
	}
}
// A 2D colour view of the whole first level, whatever its format: for an input a shader of ours loads through the
// title's own T# and converts (taa.motion_reconstruction's velocity, mv_ue4.s), so no byte copy depends on the format.
inline bool Plain2DShape(const ShaderTextureResource& t) {
	return t.Type() == Prospero::ImageType::kColor2D && t.BaseLevel() == 0 && t.Depth() == 0 && t.BaseArray5() == 0 &&
	       t.Width5() + 1u >= 32 && t.Height5() + 1u >= 18;
}
inline bool Plain2D(const ShaderTextureResource& t) {
	return Plain2DShape(t) && BytesPerElement(static_cast<uint32_t>(t.Format())) != 0;
}

} // namespace Picture::Gpu
