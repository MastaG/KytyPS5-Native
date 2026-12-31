// The map of the control buffer: which program and which descriptor tables lie where. The only place with such a number.
//
// The addresses are written into the game's command stream, and the GPU may read an old frame's tables while the CPU writes the next
// one's. So every use has its own region, and a region that is written each frame has one entry per frame in flight.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "graphics/native_gpu/upscaler/upscalerShaders.h"

namespace Picture::Gpu {

inline constexpr uint32_t kControlBytes  = 0x47000;
inline constexpr uint32_t kSlots         = 64; // frames in flight, by id % kSlots
inline constexpr uint32_t kTablesPerSlot = 10; // of SetId::Slot
inline constexpr uint32_t kGuideSets     = 6;  // frame generation's guide sets in flight
inline constexpr uint32_t kSharedSets    = 3;  // of the upscaler's images at a time: a stopped upscaler's can still be there (upscale/sharedImages.h)

// Named after their sources in graphics/native_gpu/upscaler/*.s, which say what each reads and writes.
enum class ProgramId : uint8_t {
	Pack,          // image to linear plane
	Unpack,        // linear plane to image
	PackRg16f,     // as Pack, two channels of 16-bit float
	UnpackRgb0,    // as Unpack, alpha 0
	Copy4,         // image to image, four channels
	Copy2,         // two
	Copy1,         // one
	Copy4A0,       // four, alpha 0
	FgGuides,      // frame generation: depth and motion, reduced, into linear planes
	Scale4A0,      // image to image of another size, alpha 0
	Clear1,        // zeros into a one-channel image
	Copy4Scale,    // Copy4 times an exposure
	FgHudless,     // frame generation: the scene without its HUD, as the display holds it
	CalLuma,       // calibration: a colour image's luminance, reduced, into a linear plane
	Copy4A1,       // four channels, alpha 1
	Copy1Rz,       // linear depth to reversed-Z depth
	Despeckle4,    // Copy4 that clamps a pixel to its neighbours
	Despeckle4g,   // the same against the second brightest neighbour
	Despeckle4gs,  // Copy4Scale that clamps to a neighbour of a chosen rank
	PssrPack,      // PSSR's colour input, with optional repairs and tone compression
	PssrTmUnpackA0, // its inverse for the output, alpha 0
	MvUe4,         // a full motion field from velocity, depth and the camera
	Stamp,         // KYTY_FRAME_LEDGER=stamp: a frame's number as blocks in its picture
	Scale4ExposedA1, // Scale4A0 times an exposure, alpha 1
	Copy2Add,      // Copy2 that adds two numbers: motion vectors without the camera's jitter
	TimesExposure, // an image times an exposure image's pixel, where it is
	Count
};
struct Program {
	ProgramId                 id;
	std::span<const uint32_t> words;
	uint32_t                  at, room; // bytes
	uint32_t                  vgprs;    // what the program uses, rounded up to a multiple of 4
	uint32_t                  user_sgprs = 5; // table address (2), width, height, one value of its own; 6: two of its own
};
inline constexpr Program kPrograms[] = {
    {ProgramId::Pack, k_upscaler_pack, 0x0000, 0x100, 8},
    {ProgramId::Unpack, k_upscaler_unpack, 0x0100, 0x100, 8},
    {ProgramId::PackRg16f, k_upscaler_pack_rg16f, 0x0200, 0x100, 8},
    {ProgramId::UnpackRgb0, k_upscaler_unpack_rgb0, 0x0300, 0x100, 8},
    {ProgramId::Copy4, k_upscaler_copy4, 0x0400, 0x100, 8},
    {ProgramId::Copy2, k_upscaler_copy2, 0x0500, 0x100, 8},
    {ProgramId::Copy1, k_upscaler_copy1, 0x0600, 0x100, 8},
    {ProgramId::Copy4A0, k_upscaler_copy4_a0, 0x0700, 0x100, 8},
    {ProgramId::FgGuides, k_upscaler_fg_guides, 0x0800, 0x800, 16, 6},
    {ProgramId::Scale4A0, k_upscaler_scale4_a0, 0x11000, 0x800, 64},
    {ProgramId::Clear1, k_upscaler_clear1, 0x12000, 0x100, 8},
    {ProgramId::Copy4Scale, k_upscaler_copy4_scale, 0x12100, 0x100, 8},
    {ProgramId::FgHudless, k_upscaler_fg_hudless, 0x12200, 0x200, 16},
    {ProgramId::CalLuma, k_upscaler_cal_luma, 0x16800, 0x200, 16, 6},
    {ProgramId::Copy4A1, k_upscaler_copy4_a1, 0x17000, 0x100, 8},
    {ProgramId::Copy1Rz, k_upscaler_copy1_rz, 0x17100, 0x100, 8},
    {ProgramId::Despeckle4, k_upscaler_despeckle4, 0x17200, 0x200, 40},
    {ProgramId::Despeckle4g, k_upscaler_despeckle4g, 0x17400, 0x400, 44},
    {ProgramId::Despeckle4gs, k_upscaler_despeckle4gs, 0x17800, 0x800, 52},
    {ProgramId::PssrPack, k_upscaler_pssr_pack, 0x21000, 0x800, 28},
    {ProgramId::PssrTmUnpackA0, k_upscaler_pssr_tm_unpack_a0, 0x23800, 0x200, 16},
    {ProgramId::MvUe4, k_upscaler_mv_ue4, 0x27000, 0x200, 16},
    {ProgramId::Stamp, k_upscaler_stamp, 0x10900, 0x100, 8},
    {ProgramId::Scale4ExposedA1, k_upscaler_scale4_exposed_a1, 0x11800, 0x800, 64},
    {ProgramId::Copy2Add, k_upscaler_copy2_add, 0x10800, 0x100, 8},
    {ProgramId::TimesExposure, k_upscaler_times_exposure, 0x23E00, 0x200, 12},
};

enum class SetId : uint8_t {
	Slot,          // a frame's tables, kTablesPerSlot of them
	Early,         // the TAA pass's copies of depth and motion: two tables of 64 bytes
	HdrSnap,       // HDR without HUD: the copy of the scene before the UI,
	HdrReplay,     //   the game's composite replayed over it,
	HdrEmptyUi,    //   its empty UI (a linear 32 x 32 image of zeros),
	HdrBlend,      //   and the UI blend with that image
	Flags,         // 1: the upscaler's frame is there, copy it into the game's output
	FailFlags,     // 1: it is not, use the fallback
	Stamps,        // two GPU clocks a frame, for stall diagnosis
	ImagesDone,    // the frame whose work with the upscaler's images the GPU has ended, a word a frame; then the same for early copies, whose ids are of a
	               //   count apart; and all that for each set of those images (upscale/sharedImages.h)
	Hudless,       // FgHudless
	Composite,     // the game's final composite, reading the upscaler's image: its pointers and constants
	Passthrough,   // the TAA stand-in, and the fallback scale
	Cal,           // CalLuma: input, then output, of each guide set
	TransparentUi, // a linear 32 x 32 RGBA16F image, the UI of a composite replayed without one
	CompositeWide, // as Composite, for a composite with a descriptor table: 64 bytes of table, 256 of constants
	EarlyMask,     // the TAA pass's copy of the reactive mask
	Pssr,          // PSSR's plain scaling: a ring of its own, no frame id there
	PssrPack,      // PssrPack
	PssrExposure,  // the exposure a frame was compressed with (four floats)
	PssrTm,        // PssrTmUnpackA0 and TimesExposure, and at +128 the copy of that exposure
	FrameStamp,    // Stamp: by the frame's number in the ledger, more than a ring is ever behind
	Mv,            // MvUe4, or Copy2Add
	HistoryScale,  // Scale4ExposedA1, into the history of the game's TAA
	EarlyMv,       // MvUe4 at the TAA of a frame whose last pass is upscaled: such a TAA run has a number of another count than the frames
	HistoryPlain,  // as HistoryScale, but the scene, for a frame without a picture
	Dump,          // the copies of a dump (KYTY_NATIVE_UPSCALER_DUMP_COUNT) beside an upscaler, a table an image; by the dump's number
	Effects,       // the table of the pass that puts scene and effects together, with the raw scene in it (adapters/composite/effectsPass.h)
	Tone,          // what a pass that makes a tone table is told, with a curve of Kyty's (adapters/tone/toneSettings.h): a new one only when it changes
	Count
};
struct Set {
	SetId    id;
	uint32_t at, stride, count; // bytes, bytes, entries
};
inline constexpr Set kSets[] = {
    {SetId::Slot, 0x1000, 64, kSlots * kTablesPerSlot},
    {SetId::Early, 0xB000, 128, kSlots},
    {SetId::HdrSnap, 0xD000, 64, kGuideSets},
    {SetId::HdrReplay, 0xD200, 256, kGuideSets},
    {SetId::HdrEmptyUi, 0xD800, 32 * 32 * 8, 1},
    {SetId::HdrBlend, 0xF800, 128, kGuideSets},
    {SetId::Flags, 0x10000, 4, kSlots},
    {SetId::FailFlags, 0x10100, 4, kSlots},
    {SetId::Stamps, 0x10400, 16, kSlots},
    {SetId::ImagesDone, 0x2FE00, 4, kSharedSets * 3 * kSlots},
    {SetId::Hudless, 0x12400, 64, kGuideSets},
    {SetId::Composite, 0x12800, 128, kSlots},
    {SetId::Passthrough, 0x14800, 128, kSlots},
    {SetId::Cal, 0x16A00, 64, kGuideSets * 2},
    {SetId::TransparentUi, 0x18000, 32 * 32 * 8, 1},
    {SetId::CompositeWide, 0x1A000, 320, kSlots},
    {SetId::EarlyMask, 0x1F000, 64, kSlots},
    {SetId::Pssr, 0x20000, 128, 32},
    {SetId::PssrPack, 0x21800, 128, kSlots},
    {SetId::PssrExposure, 0x23A00, 16, kSlots},
    {SetId::PssrTm, 0x24000, 192, kSlots},
    {SetId::FrameStamp, 0x10A00, 64, 24},
    {SetId::Mv, 0x27200, 128, kSlots},
    {SetId::HistoryScale, 0x29200, 128, kSlots},
    {SetId::EarlyMv, 0x2B200, 128, kSlots},
    {SetId::HistoryPlain, 0x2D200, 128, kSlots},
    {SetId::Dump, 0x2F200, 384, 8},
    {SetId::Effects, 0x31000, 1280, kSlots},
    {SetId::Tone, 0x45000, 512, 16},
};

constexpr const Program& Get(ProgramId id) {
	return kPrograms[static_cast<size_t>(id)];
}
constexpr const Set& Get(SetId id) {
	return kSets[static_cast<size_t>(id)];
}

// Whether the map can be used: the entries stand in the order of their ids; each program fits its room and asks for registers that a
// dispatch can give; each region starts at a multiple of 256 (the unit in which the GPU takes program and image addresses), lies inside
// the buffer and shares no byte with another.
constexpr bool IsSound(std::span<const Program> programs, std::span<const Set> sets) {
	const size_t n      = programs.size() + sets.size();
	const auto   region = [&](size_t i) {
		struct Region {
			uint32_t at, end;
		};
		if (i < programs.size()) return Region {programs[i].at, programs[i].at + programs[i].room};
		const Set& s = sets[i - programs.size()];
		return Region {s.at, s.at + s.stride * s.count};
	};
	if (programs.size() != static_cast<size_t>(ProgramId::Count) || sets.size() != static_cast<size_t>(SetId::Count)) return false;
	for (size_t i = 0; i < programs.size(); i++) {
		const Program& p = programs[i];
		if (static_cast<size_t>(p.id) != i || p.words.size_bytes() > p.room) return false;
		if (p.vgprs == 0 || p.vgprs % 4 != 0 || (p.user_sgprs != 5 && p.user_sgprs != 6)) return false; // (what a dispatch can say)
	}
	for (size_t i = 0; i < sets.size(); i++) {
		if (static_cast<size_t>(sets[i].id) != i) return false;
	}
	for (size_t i = 0; i < n; i++) {
		const auto a = region(i);
		if (a.at % 256 != 0 || a.end <= a.at || a.end > kControlBytes) return false;
		for (size_t j = i + 1; j < n; j++) {
			if (const auto b = region(j); a.at < b.end && b.at < a.end) return false;
		}
	}
	return true;
}
static_assert(IsSound(kPrograms, kSets));

} // namespace Picture::Gpu
