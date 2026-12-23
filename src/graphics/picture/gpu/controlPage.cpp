#include "graphics/picture/gpu/controlPage.h"

#if defined(__linux__)
#include "graphics/native_gpu/upscaler/upscalerShaders.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/gpu/controlLayout.h"
#include "graphics/picture/gpu/kfd.h"

#include <cstring>
#include <mutex>

namespace Picture::Gpu {
using namespace Offsets;
namespace {
KfdBuffer g_control; // code and tables; made once, never freed (EnsureControl)
} // namespace

// The control buffer once it exists: tables are written through Cpu, the GPU reads them at Va.
bool     CtlReady() { return g_control.cpu != nullptr; }
uint8_t* CtlCpu() { return g_control.cpu; }
uint64_t CtlVa() { return g_control.va; }

// The control buffer (shader code, descriptor tables, flags): once, for the upscaler and frame generation.
bool EnsureControl(bool transparent_ui_alpha_one) {
	static std::mutex m;
	std::lock_guard   lock(m);
	if (CtlReady()) {
		return true;
	}
	KfdBuffer control;
	if (!control.Create(kControlSize, true)) {
		LogJson("{\"event\":\"error\",\"what\":\"control buffer\"}");
		return false;
	}
	std::memset(control.cpu, 0, kControlSize);
	// Such a title's composite is UI.rgb + scene.rgb * UI.a. A UI-free texel has alpha 1, not 0.
	if (transparent_ui_alpha_one) {
		auto* rgba = reinterpret_cast<uint16_t*>(control.cpu + kTransparentUi);
		for (unsigned i = 0; i < 32u * 32u; ++i) rgba[4u * i + 3u] = 0x3c00; // FP16 1.0
	}
	std::memcpy(control.cpu + kCodePack, k_upscaler_pack, sizeof(k_upscaler_pack));
	std::memcpy(control.cpu + kCodeUnpack, k_upscaler_unpack, sizeof(k_upscaler_unpack));
	std::memcpy(control.cpu + kCodePackRg, k_upscaler_pack_rg16f, sizeof(k_upscaler_pack_rg16f));
	std::memcpy(control.cpu + kCodeUnpackA0, k_upscaler_unpack_rgb0, sizeof(k_upscaler_unpack_rgb0));
	std::memcpy(control.cpu + kCodeCopy4, k_upscaler_copy4, sizeof(k_upscaler_copy4));
	std::memcpy(control.cpu + kCodeCopy2, k_upscaler_copy2, sizeof(k_upscaler_copy2));
	std::memcpy(control.cpu + kCodeCopy1, k_upscaler_copy1, sizeof(k_upscaler_copy1));
	std::memcpy(control.cpu + kCodeCopy4A0, k_upscaler_copy4_a0, sizeof(k_upscaler_copy4_a0));
	static_assert(sizeof(k_upscaler_copy4_a1) <= 0x100);
	std::memcpy(control.cpu + kCodeCopy4A1, k_upscaler_copy4_a1, sizeof(k_upscaler_copy4_a1));
	static_assert(sizeof(k_upscaler_copy1_rz) <= 0x100 && kCodeCopy1Rz + 0x100 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeCopy1Rz, k_upscaler_copy1_rz, sizeof(k_upscaler_copy1_rz));
	static_assert(sizeof(k_upscaler_despeckle4) <= 0x200 && kCodeDespeckle4 + 0x200 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeDespeckle4, k_upscaler_despeckle4, sizeof(k_upscaler_despeckle4));
	static_assert(sizeof(k_upscaler_despeckle4g) <= 0x400 && kCodeDespeckle4G + 0x400 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeDespeckle4G, k_upscaler_despeckle4g, sizeof(k_upscaler_despeckle4g));
	static_assert(sizeof(k_upscaler_despeckle4gs) <= 0x800 && kCodeGlintTaa + 0x800 <= kTransparentUi);
	std::memcpy(control.cpu + kCodeGlintTaa, k_upscaler_despeckle4gs, sizeof(k_upscaler_despeckle4gs));
	static_assert(sizeof(k_upscaler_fg_guides) <= 0x800);
	std::memcpy(control.cpu + kCodeFgGuides, k_upscaler_fg_guides, sizeof(k_upscaler_fg_guides));
	static_assert(sizeof(k_upscaler_scale4_a0) <= 0x1000 && kCodeScale4A0 + 0x1000 <= kControlSize);
	std::memcpy(control.cpu + kCodeScale4A0, k_upscaler_scale4_a0, sizeof(k_upscaler_scale4_a0));
	static_assert(sizeof(k_upscaler_clear1) <= 0x100 && kCodeClear1 + 0x100 <= kControlSize);
	std::memcpy(control.cpu + kCodeClear1, k_upscaler_clear1, sizeof(k_upscaler_clear1));
	static_assert(sizeof(k_upscaler_copy4_scale) <= 0x100 && kCodeCopy4Scale + 0x100 <= kControlSize);
	std::memcpy(control.cpu + kCodeCopy4Scale, k_upscaler_copy4_scale, sizeof(k_upscaler_copy4_scale));
	static_assert(sizeof(k_upscaler_fg_hudless) <= 0x200 && kCodeFgHudless + 0x200 <= kHudlessTables);
	std::memcpy(control.cpu + kCodeFgHudless, k_upscaler_fg_hudless, sizeof(k_upscaler_fg_hudless));
	static_assert(sizeof(k_upscaler_cal_luma) <= 0x200 && kCodeCalLuma + 0x200 <= kCalTables && kCalTables + 0x300 <= kControlSize);
	std::memcpy(control.cpu + kCodeCalLuma, k_upscaler_cal_luma, sizeof(k_upscaler_cal_luma));
	static_assert(sizeof(k_upscaler_pssr_pack) <= 0x800 && kCodePssrPack + 0x800 <= kPssrPackTables);
	std::memcpy(control.cpu + kCodePssrPack, k_upscaler_pssr_pack, sizeof(k_upscaler_pssr_pack));
	static_assert(sizeof(k_upscaler_pssr_tm_unpack_a0) <= 0x200 && kCodePssrTmUnpackA0 + 0x200 <= kPssrExposureSamples);
	std::memcpy(control.cpu + kCodePssrTmUnpackA0, k_upscaler_pssr_tm_unpack_a0, sizeof(k_upscaler_pssr_tm_unpack_a0));
	static_assert(sizeof(k_upscaler_mv_ue4) <= 0x200 && kCodeMvUe4 + 0x200 <= kMvTables);
	std::memcpy(control.cpu + kCodeMvUe4, k_upscaler_mv_ue4, sizeof(k_upscaler_mv_ue4));
	*reinterpret_cast<volatile uint32_t*>(control.cpu + kRefDone)      = 0;
	*reinterpret_cast<volatile uint32_t*>(control.cpu + kRefDone + 4u) = 0;
	__builtin_ia32_sfence();
	g_control = control; // (readers test control.cpu, written last below)
	return true;
}

} // namespace Picture::Gpu
#endif
