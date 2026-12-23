// Where Kyty's programs and descriptor tables lie in the control buffer.
#pragma once
#include <cstdint>

#include "graphics/native_gpu/upscaler/motionReconstruct.h"

namespace Picture::Gpu::Offsets {
namespace MotionReconstruct = NativeUpscaler::MotionReconstruct;

inline constexpr uint32_t kSlots        = 64; // in-flight boundaries (each holds its frame: one at a time in practice)
inline constexpr uint32_t kTablesPerSlot = 10;
inline constexpr uint64_t kCodePack     = 0x0000;
inline constexpr uint64_t kCodeUnpack   = 0x0100;
inline constexpr uint64_t kCodePackRg   = 0x0200; // two-channel 16-bit float (pack_rg16f.s)
inline constexpr uint64_t kCodeUnpackA0 = 0x0300; // unpack writing alpha 0 (unpack_rgb0.s)
inline constexpr uint64_t kCodeCopy4    = 0x0400; // image -> image (copy*.s): HLX mode, both sides through T#s
inline constexpr uint64_t kCodeCopy2    = 0x0500;
inline constexpr uint64_t kCodeCopy1    = 0x0600;
inline constexpr uint64_t kCodeCopy4A0  = 0x0700;
inline constexpr uint64_t kCodeFgGuides = 0x0800; // frame generation guides, reduced (fg_guides.s; up to 0x800 bytes)
inline constexpr uint64_t kTables       = 0x1000; // kSlots * kTablesPerSlot * 64 bytes
inline constexpr uint64_t kFlags        = 0x10000; // one dword per slot: 1 = run the unpack
inline constexpr uint64_t kFailFlags    = kFlags + 0x100;
inline constexpr uint64_t kStamps       = 0x10400; // KYTY_NATIVE_UPSCALER_STALL: two GPU clocks per slot (16 bytes)
inline constexpr uint64_t kRefDone      = 0x10800; // KYTY_HLX_DEFER_FREE: per ring (graphics, compute) the last boundary id whose HLX reads ended,
                                            // then per ring the last TAA invocation whose early copies ended (four dwords)
inline constexpr uint64_t kCodeScale4A0 = 0x11000;
inline constexpr uint64_t kCodeClear1   = 0x12000; // clear1.s: HLX's reactive / composition masks for titles without them (TAA)
inline constexpr uint64_t kCodeCopy4Scale = 0x12100; // copy4_scale.s: HLX output x the TAA's exposure into the title's output
inline constexpr uint64_t kCodeFgHudless = 0x12200;  // fg_hudless.s: frame generation's HUD-less frame at the UI composite
inline constexpr uint64_t kHudlessTables = 0x12400;  // its tables: one 64-byte table per HUD-less slot
inline constexpr uint64_t kCompositeTables = 0x12800; // kSlots private {root pointers, scene/UI composite globals}, 128 bytes each
inline constexpr uint64_t kPassthroughTables = 0x14800; // render-sized TAA exposure copies, separate from the final composite
inline constexpr uint64_t kCodeCopy4A1 = 0x17000;
inline constexpr uint64_t kCodeCopy1Rz = 0x17100;      // copy1_rz.s: linear view depth -> reversed-Z (taa depth_linear)
inline constexpr uint64_t kCodeDespeckle4 = 0x17200;   // despeckle4.s: the composite route's colour copy with a 3x3 neighbour clamp
inline constexpr uint64_t kCodeGlintTaa = 0x17800;     // despeckle4gs.s: the route's TAA stand-in (copy4_scale) with KYTY_HLX_GLINT_RANK's clamp (up to 0x800 bytes)
inline constexpr uint64_t kCodeDespeckle4G = 0x17400;  // despeckle4g.s: as despeckle4, capped at the second brightest neighbour (up to 0x400 bytes)
inline constexpr uint64_t kCodeCalLuma = 0x16800;      // cal_luma.s: TAA calibration luminance planes (taa_static_v1)
inline constexpr uint64_t kCalTables   = 0x16A00;      // its tables: two 64-byte tables per frame generation guide set
inline constexpr uint64_t kTransparentUi = 0x18000; // linear 32x32 RGBA16F; the UI's alpha is transmittance
// upscale_composite table_bicubic_v1: kSlots private {table (64 bytes), constants (256 bytes)}, 320 bytes each
inline constexpr uint64_t kCompositeWideTables = 0x1A000;
inline constexpr uint64_t kCompositeWideBytes  = 320;
// (KYTY_NATIVE_PSSR=linear) scale4_a0 tables for the spatial write: a ring of kPssrTableCount, 128 bytes each (the
// translator runs at most a few frames ahead).
inline constexpr uint64_t kPssrTables     = 0x20000;
inline constexpr uint32_t kPssrTableCount = 32;
// (KYTY_NATIVE_PSSR=hlx-hdr, KYTY_PSSR_CB_SIL) pssr_pack.s, the route's colour copy with its opt-in repairs, and its
// tables: one 128-byte table per slot {colour T#, HLX colour T#, depth T#, exposure T#} (kept with the slot until its
// retire point, as the slot's own tables).
inline constexpr uint64_t kCodePssrPack   = 0x21000; // (up to 0x800 bytes)
inline constexpr uint64_t kPssrPackTables = 0x21800;
// (KYTY_PSSR_TONEMAP_BRIDGE) pssr_tm_unpack_a0.s, the inverse of pssr_pack.s's exposure compression into the title's
// output; per slot the exposure the frame was compressed with (16 bytes, pack.s from the exposure image) and 192 bytes
// of tables: the unpack's {HLX output T#, title output T#, exposure T#} at +0, that exposure copy's table at +128.
inline constexpr uint64_t kCodePssrTmUnpackA0  = 0x23800; // (up to 0x200 bytes)
inline constexpr uint64_t kPssrExposureSamples = 0x23A00;
inline constexpr uint64_t kPssrTmTables        = 0x24000;
inline constexpr uint64_t kPssrTmTableBytes    = 192;
// taa.motion_vectors ue4_velocity_depth_v1: mv_ue4.s (up to 0x200 bytes) and its tables, one per slot (motionReconstruct.h)
inline constexpr uint64_t kCodeMvUe4 = 0x27000;
inline constexpr uint64_t kMvTables  = 0x27200;
inline constexpr uint64_t kControlSize  = 0x2A000;
static_assert(kPssrTables + kPssrTableCount * 128u <= kCodePssrPack && kPssrPackTables + kSlots * 128u <= kCodePssrTmUnpackA0 &&
              kPssrExposureSamples + kSlots * 16u <= kPssrTmTables && kPssrTmTables + kSlots * kPssrTmTableBytes <= kCodeMvUe4);
static_assert(kMvTables + kSlots * MotionReconstruct::kTableBytes <= kControlSize);
// (KYTY_PPSA38500_TEMPORAL) The early reactive-mask copy: one 64-byte table per slot, after the composite tables.
inline constexpr uint64_t kEarlyMaskTables = 0x1F000;
static_assert(kCompositeWideTables + kSlots * kCompositeWideBytes <= kEarlyMaskTables && kEarlyMaskTables + kSlots * 64u <= kControlSize);
// (2026-11-28) Early guides: the TAA pass's depth/motion copies into HLX's regions, two 64-byte tables per slot.
inline constexpr uint64_t kEarlyTables  = 0xB000;
static_assert(kTables + kSlots * kTablesPerSlot * 64u <= kEarlyTables && kEarlyTables + kSlots * 128u <= kFlags);

} // namespace Picture::Gpu::Offsets
