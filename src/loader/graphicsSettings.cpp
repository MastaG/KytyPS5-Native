#include "loader/graphicsSettings.h"

#include "graphics/picture/control/imageOptionsCatalog.h"

// See graphicsSettings.h for what this is, where it comes from (David's fork, e1dbd8364) and what differs from it.

#include "common/stringUtils.h"
#include "common/virtualMemory.h"
#include "kernel/memory.h"
#include "loader/elf.h"
#include "loader/runtimeLinker.h"
#include "loader/systemContent.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace Loader::GraphicsSettings {

namespace {

using Json = nlohmann::json;

// ---------------------------------------------------------------------------------------------------------------------
// Guest memory. Every byte is checked to lie in committed, CPU-accessible guest memory before it is touched (David's
// method: KernelVirtualQuery works on both anonymous code mappings and the GEM-backed data mappings).
// ---------------------------------------------------------------------------------------------------------------------

bool IsGuestRangeAccessible(uint64_t addr, size_t size, bool require_write) {
	if (addr < 0x10000ull || size == 0 || addr > UINT64_MAX - size) {
		return false;
	}
	uint64_t       cur = addr;
	const uint64_t end = addr + size;
	while (cur < end) {
		Libs::LibKernel::Memory::VirtualQueryInfo info {};
		if (Libs::LibKernel::Memory::KernelVirtualQuery(reinterpret_cast<const void*>(cur), 0, &info, sizeof(info)) != 0) {
			return false;
		}
		if (!info.is_committed || info.end <= cur) {
			return false;
		}
		const bool readable = (info.protection & 0x5) != 0; // CPU_READ or CPU_EXEC
		const bool writable = (info.protection & 0x2) != 0;
		if (!readable || (require_write && !writable)) {
			return false;
		}
		cur = static_cast<uint64_t>(info.end);
	}
	return true;
}

bool ReadMem(uint64_t addr, void* dst, size_t size) {
	if (dst == nullptr || !IsGuestRangeAccessible(addr, size, false)) {
		return false;
	}
	std::memcpy(dst, reinterpret_cast<const void*>(addr), size);
	return true;
}

template <typename T>
bool Read(uint64_t addr, T* out) {
	return ReadMem(addr, out, sizeof(T));
}

// ---------------------------------------------------------------------------------------------------------------------
// PPSA38500 01.002.001 and 01.003.001, RVAs in the main executable. The 01.002.001 ones are from David's fork.
// ---------------------------------------------------------------------------------------------------------------------

constexpr const char* kTitleId = "PPSA38500";

// Globals of the game, as RVAs: one set per executable version (Builds() below picks the set).
struct Rvas {
	uint64_t SettingsMgrPtr;
	uint64_t LodScale;
	uint64_t TexLodScaleBlock; // float[13]
	uint64_t SmallCullThreshold;
	uint64_t MaxTexUpgrades;
	uint64_t VehicleLodBias;
	uint64_t LodFadeDistBlock; // float[7]
	uint64_t LightCutoffDist; // float, followed by the light shadow cutoff (float)
	uint64_t SoftShadowFilter;
	uint64_t WorldHeightCount; // float, followed by the distance (float)
	uint64_t ShadowParticle;
	uint64_t ShadowAlphaTinted;
	uint64_t ReflectionMapSize;
	uint64_t ReflectionTreeClip;
	uint64_t VolRaymarch;
	uint64_t VolLighting;
	uint64_t TreeTessellation;
	uint64_t TerrainQuality;
	uint64_t TessellationScale;
	uint64_t PedFurLodDist;
	uint64_t DecalQuality;
	uint64_t AmbientLighting;
	uint64_t BvhQuality;
	uint64_t RtDynamicShadows;
	uint64_t MotionBlur;
	uint64_t MotionBlurScale;
	uint64_t ShadowTexelSize; // float[4], 1024.0 / map size
	// The sharpening chain, read from the eboot on 2026-12-11 (not in David's notes). The post pass at 0x384c3d7 runs only
	// when byte 0xbf0e53f == 1 and float 0xbf0e544 > 0 (and, when byte 0xbf0e541 == 1, byte 0xbf0e388 == 1 too).
	// 0xbf0e53f is copied from the settings object (byte +0x15c) at 0x29932e6, called from ApplySettings (0x3f73e2c).
	// 0xbf0e544 is copied from the settings manager (0xe76f510 -> [+8] -> vcall +0x50 -> float +0x2a4) at 0x628fb35.
	// 0xbf0e548 is a tunable (hash 0xf14ac935, 0x38e93a3); 0x62b7a18 computes 544 * 548 + (54c ? 550 : 0).
	uint64_t SharpenEnabled; // u8
	uint64_t SharpenGateB; // u8
	uint64_t SharpenStrength; // f32
	uint64_t SharpenMultiplier; // f32 (David's "intensity")
	uint64_t SharpenAddFlag; // u8
	uint64_t SharpenAdd; // f32
	uint64_t SharpenGateC; // u8
};

// 01.002.001 (eboot sha256 f32c890c...): David's addresses, unchanged.
constexpr Rvas kRvas01002001 = {
    .SettingsMgrPtr     = 0xe76f510,
    .LodScale           = 0xd796908,
    .TexLodScaleBlock   = 0xc38ce00,
    .SmallCullThreshold = 0xa97b700,
    .MaxTexUpgrades     = 0xa97b6fc,
    .VehicleLodBias     = 0xb03b7d0,
    .LodFadeDistBlock   = 0xc684298,
    .LightCutoffDist    = 0xb536620,
    .SoftShadowFilter   = 0xbe86d14,
    .WorldHeightCount   = 0xbe87758,
    .ShadowParticle     = 0xbe85dec,
    .ShadowAlphaTinted  = 0xbe85ddd,
    .ReflectionMapSize  = 0xbed22b8,
    .ReflectionTreeClip = 0xa921c5c,
    .VolRaymarch        = 0xbe44d68,
    .VolLighting        = 0xbe44d6c,
    .TreeTessellation   = 0xc08bb1d,
    .TerrainQuality     = 0xbe8472c,
    .TessellationScale  = 0xa91d250,
    .PedFurLodDist      = 0xc036ce0,
    .DecalQuality       = 0xd3fb78c,
    .AmbientLighting    = 0xd0b548c,
    .BvhQuality         = 0xa919914,
    .RtDynamicShadows   = 0xbe77800,
    .MotionBlur         = 0xc62c3ec,
    .MotionBlurScale    = 0xc62c3f4,
    .ShadowTexelSize    = 0xbe86b80,
    .SharpenEnabled     = 0xbf0e53f,
    .SharpenGateB       = 0xbf0e541,
    .SharpenStrength    = 0xbf0e544,
    .SharpenMultiplier  = 0xbf0e548,
    .SharpenAddFlag     = 0xbf0e54c,
    .SharpenAdd         = 0xbf0e550,
    .SharpenGateC       = 0xbf0e388,
};

// 01.003.001 (eboot sha256 a8a89fac...): each found from the 01.002.001 one by the code that refers to it (the
// instructions around every RIP-relative reference, displacements aside, located in this executable; all references
// agreed). 2026-12-22.
constexpr Rvas kRvas01003001 = {
    .SettingsMgrPtr     = 0xe68bc40,
    .LodScale           = 0xd6b2348,
    .TexLodScaleBlock   = 0xc2f0c20,
    .SmallCullThreshold = 0xa8d2170,
    .MaxTexUpgrades     = 0xa8d216c,
    .VehicleLodBias     = 0xaf961e0,
    .LodFadeDistBlock   = 0xc59ea58,
    .LightCutoffDist    = 0xb4932e0,
    .SoftShadowFilter   = 0xbde3ab4,
    .WorldHeightCount   = 0xbde44f8,
    .ShadowParticle     = 0xbde2b8c,
    .ShadowAlphaTinted  = 0xbde2b7d,
    .ReflectionMapSize  = 0xbe2f058,
    .ReflectionTreeClip = 0xa87dedc,
    .VolRaymarch        = 0xbda1b18,
    .VolLighting        = 0xbda1b1c,
    .TreeTessellation   = 0xbfe8eed,
    .TerrainQuality     = 0xbde14cc,
    .TessellationScale  = 0xa8794d0,
    .PedFurLodDist      = 0xbf93c40,
    .DecalQuality       = 0xd3170cc,
    .AmbientLighting    = 0xcfd0dcc,
    .BvhQuality         = 0xa875ba4,
    .RtDynamicShadows   = 0xbdd45a0,
    .MotionBlur         = 0xc546a5c,
    .MotionBlurScale    = 0xc546a64,
    .ShadowTexelSize    = 0xbde3920,
    .SharpenEnabled     = 0xbe6b3bf,
    .SharpenGateB       = 0xbe6b3c1,
    .SharpenStrength    = 0xbe6b3c4,
    .SharpenMultiplier  = 0xbe6b3c8,
    .SharpenAddFlag     = 0xbe6b3cc,
    .SharpenAdd         = 0xbe6b3d0,
    .SharpenGateC       = 0xbe6b208,
};

struct ByteSig {
	uint64_t             rva = 0;
	std::vector<uint8_t> bytes;
};

struct CodePatch {
	uint64_t             rva = 0;
	std::vector<uint8_t> expected;
	std::vector<uint8_t> patched;
};

// What differs between the executable versions: the globals, the fingerprints checked before anything is read or
// written, and the code sites of the restart settings (the same instructions in each version; the LOD lock's 13 loads
// differ in their displacements, so each version has its own expected and re-pointed bytes).
struct Build {
	const char*            version;
	const Rvas*            rva;
	std::vector<ByteSig>   fingerprints;
	uint64_t               shadow_map, reflection_map, hair_sim, bvh_quality; // code patches: the tiers ApplySettings sets
	uint64_t               rt_lod_light;                                      // code patch
	// The loads of area/timecycle LOD multipliers (David's fork, from 'Issue #20'), re-pointed to 32 bytes of 1.0f
	// (01.002.001: 0x9c7ef48, 01.003.001: 0x9bdd768)
	std::vector<CodePatch> lod_lock;
};

const std::vector<Build>& Builds() {
	static const std::vector<Build> builds = {
	    {"01.002.001",
	     &kRvas01002001,
	     {
	         {0x3f73dba, {0x4c, 0x8d, 0xa3, 0x18, 0x0c, 0x00, 0x00}},
	         {0x3f73f47, {0xc5, 0xfa, 0x10, 0x83, 0xe8, 0x0c, 0x00, 0x00}},
	         {0x623a070, {0xc5, 0xfa, 0x10, 0x05, 0x90, 0xc8, 0x55, 0x07}},
	         {0x036e922, {0x48, 0x8d, 0x0d, 0xd7, 0xe4, 0x01, 0x0c}},
	     },
	     0x3f74417, 0x3f73f1f, 0x3f7446d, 0x3f7444f, 0x2f2e07d,
	     {
	         {0x623a11b, {0xc5, 0xfa, 0x10, 0x2d, 0x29, 0x09, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x2d, 0x25, 0x4e, 0xa4, 0x03}},
	         {0x623a24b, {0xc5, 0xfa, 0x10, 0x05, 0x59, 0x08, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x05, 0xf5, 0x4c, 0xa4, 0x03}},
	         {0x623a25c, {0xc5, 0xf8, 0x10, 0x05, 0xec, 0x07, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0xe4, 0x4c, 0xa4, 0x03}},
	         {0x623a264, {0xc5, 0xf8, 0xc6, 0x05, 0xef, 0x07, 0x56, 0x07, 0x48}, {0xc5, 0xf8, 0xc6, 0x05, 0xdb, 0x4c, 0xa4, 0x03, 0x48}},
	         {0x623a289, {0xc5, 0xf8, 0x10, 0x05, 0xd3, 0x07, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0xb7, 0x4c, 0xa4, 0x03}},
	         {0x623a291, {0xc4, 0xe3, 0x79, 0x21, 0x05, 0xb9, 0x07, 0x56, 0x07, 0x10}, {0xc4, 0xe3, 0x79, 0x21, 0x05, 0xad, 0x4c, 0xa4, 0x03, 0x10}},
	         {0x623a2b7, {0xc5, 0xfa, 0x10, 0x05, 0xa9, 0x07, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x05, 0x89, 0x4c, 0xa4, 0x03}},
	         {0x623a2d6, {0xc5, 0xfb, 0x10, 0x0d, 0xc6, 0x07, 0x56, 0x07}, {0xc5, 0xfb, 0x10, 0x0d, 0x6a, 0x4c, 0xa4, 0x03}},
	         {0x623a2e7, {0xc5, 0xf8, 0x10, 0x05, 0x9d, 0x07, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0x59, 0x4c, 0xa4, 0x03}},
	         {0x623a306, {0xc5, 0xf9, 0x10, 0x0d, 0xa2, 0x07, 0x56, 0x07}, {0xc5, 0xf9, 0x10, 0x0d, 0x3a, 0x4c, 0xa4, 0x03}},
	         {0x623a337, {0xc5, 0xfc, 0x10, 0x05, 0x2d, 0x07, 0x56, 0x07}, {0xc5, 0xfc, 0x10, 0x05, 0x09, 0x4c, 0xa4, 0x03}},
	         {0x623a359, {0xc5, 0xf8, 0x10, 0x05, 0x2f, 0x07, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0xe7, 0x4b, 0xa4, 0x03}},
	         {0x623a367, {0xc5, 0xfa, 0x10, 0x05, 0x31, 0x07, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x05, 0xd9, 0x4b, 0xa4, 0x03}},
	     }},
	    // The fourth fingerprint's function moved and uses other registers in this version (the same load of the texture
	    // LOD block's address).
	    {"01.003.001",
	     &kRvas01003001,
	     {
	         {0x3d1dc6d, {0x4c, 0x8d, 0xa3, 0x18, 0x0c, 0x00, 0x00}},
	         {0x3d1ddfa, {0xc5, 0xfa, 0x10, 0x83, 0xe8, 0x0c, 0x00, 0x00}},
	         {0x614764d, {0xc5, 0xfa, 0x10, 0x05, 0xf3, 0xac, 0x56, 0x07}},
	         {0x1654873, {0x48, 0x8d, 0x0d, 0xa6, 0xc3, 0xc9, 0x0a}},
	     },
	     0x3d1e2d8, 0x3d1ddd2, 0x3d1e32e, 0x3d1e310, 0x2eaba7d,
	     {
	         {0x61476f8, {0xc5, 0xfa, 0x10, 0x2d, 0xc0, 0xed, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x2d, 0x68, 0x60, 0xa9, 0x03}},
	         {0x6147828, {0xc5, 0xfa, 0x10, 0x05, 0xf0, 0xec, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x05, 0x38, 0x5f, 0xa9, 0x03}},
	         {0x6147839, {0xc5, 0xf8, 0x10, 0x05, 0x83, 0xec, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0x27, 0x5f, 0xa9, 0x03}},
	         {0x6147841, {0xc5, 0xf8, 0xc6, 0x05, 0x86, 0xec, 0x56, 0x07, 0x48}, {0xc5, 0xf8, 0xc6, 0x05, 0x1e, 0x5f, 0xa9, 0x03, 0x48}},
	         {0x6147866, {0xc5, 0xf8, 0x10, 0x05, 0x6a, 0xec, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0xfa, 0x5e, 0xa9, 0x03}},
	         {0x614786e, {0xc4, 0xe3, 0x79, 0x21, 0x05, 0x50, 0xec, 0x56, 0x07, 0x10}, {0xc4, 0xe3, 0x79, 0x21, 0x05, 0xf0, 0x5e, 0xa9, 0x03, 0x10}},
	         {0x6147894, {0xc5, 0xfa, 0x10, 0x05, 0x40, 0xec, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x05, 0xcc, 0x5e, 0xa9, 0x03}},
	         {0x61478b3, {0xc5, 0xfb, 0x10, 0x0d, 0x5d, 0xec, 0x56, 0x07}, {0xc5, 0xfb, 0x10, 0x0d, 0xad, 0x5e, 0xa9, 0x03}},
	         {0x61478c4, {0xc5, 0xf8, 0x10, 0x05, 0x34, 0xec, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0x9c, 0x5e, 0xa9, 0x03}},
	         {0x61478e3, {0xc5, 0xf9, 0x10, 0x0d, 0x39, 0xec, 0x56, 0x07}, {0xc5, 0xf9, 0x10, 0x0d, 0x7d, 0x5e, 0xa9, 0x03}},
	         {0x6147914, {0xc5, 0xfc, 0x10, 0x05, 0xc4, 0xeb, 0x56, 0x07}, {0xc5, 0xfc, 0x10, 0x05, 0x4c, 0x5e, 0xa9, 0x03}},
	         {0x6147936, {0xc5, 0xf8, 0x10, 0x05, 0xc6, 0xeb, 0x56, 0x07}, {0xc5, 0xf8, 0x10, 0x05, 0x2a, 0x5e, 0xa9, 0x03}},
	         {0x6147944, {0xc5, 0xfa, 0x10, 0x05, 0xc8, 0xeb, 0x56, 0x07}, {0xc5, 0xfa, 0x10, 0x05, 0x1c, 0x5e, 0xa9, 0x03}},
	     }},
	};
	return builds;
}

const Build* g_build = nullptr; // the running executable's, set in Initialize before anything else here is used

const Rvas& R() {
	return *g_build->rva;
}

const Build* FindBuild(const std::string& version) {
	for (const auto& b: Builds()) {
		if (version == b.version) {
			return &b;
		}
	}
	return nullptr;
}

std::string KnownVersions() {
	std::string s;
	for (const auto& b: Builds()) {
		s += (s.empty() ? "" : ", ") + std::string(b.version);
	}
	return s;
}

enum class Key : uint8_t {
	LodScale,
	SmallCull,
	VehicleLodBias,
	LodFade,
	LightCutoff,
	LodLock,
	TexLodScale,
	MaxTexUpgrades,
	ShadowMap,
	SoftShadowFilter,
	WorldHeightShadows,
	ShadowParticle,
	ShadowAlphaTinted,
	ReflectionMap,
	ReflectionTreeClip,
	VolRaymarch,
	VolLighting,
	TreeTessellation,
	TerrainQuality,
	TessellationScale,
	PedFurLod,
	HairSim,
	DecalQuality,
	AmbientLighting,
	BvhQuality,
	RtDynamicShadows,
	RtLodLightShadows,
	MotionBlur,
	MotionBlurScale,
	SharpenEnabled,
	SharpenMultiplier,
};

enum class Mem : uint8_t { None, F32, I32, U8, F32x2, F32x7, F32x13 };

struct Def {
	Key                      key;
	const char*              id;
	const char*              category;
	const char*              label;
	const char*              description;
	ControlKind              kind;
	ApplyMode                mode;
	std::vector<std::string> choices;
	double                   min_value;
	double                   max_value;
	double                   step;
	const char*              unit;
	uint64_t Rvas::*         rva; // live settings: the span written; restart settings: none (read back elsewhere)
	Mem                      mem;
};

constexpr const char* kLod    = "LOD & Draw Distance";
constexpr const char* kTex    = "Texture Streaming";
constexpr const char* kShadow = "Shadows";
constexpr const char* kRefl   = "Reflections & Volumetrics";
constexpr const char* kVeg    = "Vegetation, Terrain & Hair";
constexpr const char* kRt     = "Ray Tracing";
constexpr const char* kPost   = "Post-Processing";

const std::vector<std::string> kTiers = {"Low", "Medium", "High", "Ultra"};

// David's catalogue (descriptions shortened), in his order. Ranges are his; none was measured here.
const std::vector<Def>& Catalog() {
	static const std::vector<Def> defs = {
	    {Key::LodScale, "lod_scale", kLod, "Geometry LOD scale", "World geometry LOD switch distance.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, 0.50, 1.50, 0.05, "x", &Rvas::LodScale, Mem::F32},
	    {Key::SmallCull, "small_cull_threshold", kLod, "Small object cull threshold",
	     "Screen-size cull threshold for small objects; higher culls sooner.", ControlKind::FloatSlider,
	     ApplyMode::Live, {}, 0.50, 3.00, 0.10, "x", &Rvas::SmallCullThreshold, Mem::F32},
	    {Key::VehicleLodBias, "vehicle_lod_bias", kLod, "Vehicle LOD bias", "Vehicle mesh LOD bias.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, -1.00, 2.00, 0.10, "", &Rvas::VehicleLodBias, Mem::F32},
	    {Key::LodFade, "lod_fade_distance", kLod, "LOD fade distance",
	     "Scales the 7 LOD fade bands from the game's values; shown as the first band.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, 5.0, 40.0, 2.5, "m", &Rvas::LodFadeDistBlock, Mem::F32x7},
	    {Key::LightCutoff, "light_cutoff_distance", kLod, "Local light draw distance",
	     "Local light and light shadow cutoff.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, 200.0, 1500.0, 50.0, "m", &Rvas::LightCutoffDist, Mem::F32x2},
	    {Key::LodLock, "lod_lock", kLod, "Lock timecycle LOD multipliers (1.0x)",
	     "Area and timecycle LOD multipliers read 1.0 instead.",
	     ControlKind::Toggle, ApplyMode::Restart, {}, 0, 1, 1, "", nullptr, Mem::None},
	    {Key::TexLodScale, "tex_lod_scale", kTex, "Texture LOD distance scale",
	     "Scales the 13 texture LOD bands from the game's values.", ControlKind::FloatSlider, ApplyMode::Live,
	     {}, 0.50, 1.50, 0.10, "x", &Rvas::TexLodScaleBlock, Mem::F32x13},
	    {Key::MaxTexUpgrades, "max_tex_upgrades", kTex, "Max texture upgrades per frame",
	     "Streaming mip upgrades per frame.", ControlKind::IntSlider, ApplyMode::Live, {}, 1.0, 16.0, 1.0, "",
	     &Rvas::MaxTexUpgrades, Mem::I32},
	    {Key::ShadowMap, "directional_shadow_map", kShadow, "Directional shadow map size",
	     "More GPU memory at higher sizes.",
	     ControlKind::Selector, ApplyMode::Restart, {"1280", "1536", "2048", "4096"}, 0, 3, 1, "", nullptr, Mem::None},
	    {Key::SoftShadowFilter, "soft_shadow_filter", kShadow, "Soft shadow filter",
	     "Soft shadow filter kernel.", ControlKind::Selector, ApplyMode::Live, kTiers, 0, 3, 1,
	     "", &Rvas::SoftShadowFilter, Mem::I32},
	    {Key::WorldHeightShadows, "world_height_shadows", kShadow, "World height shadows",
	     "Cascade count 1-8 and distance 50-400 m together.", ControlKind::FloatSlider, ApplyMode::Live,
	     {}, 0.0, 1.0, 0.25, "", &Rvas::WorldHeightCount, Mem::F32x2},
	    {Key::ShadowParticle, "shadow_particle", kShadow, "Particle shadows", "Particles cast shadows.",
	     ControlKind::Toggle, ApplyMode::Live, {}, 0, 1, 1, "", &Rvas::ShadowParticle, Mem::U8},
	    {Key::ShadowAlphaTinted, "shadow_alpha_tinted", kShadow, "Alpha-tinted shadows",
	     "Alpha-tinted shadow rendering.", ControlKind::Toggle, ApplyMode::Live, {}, 0, 1, 1, "",
	     &Rvas::ShadowAlphaTinted, Mem::U8},
	    {Key::ReflectionMap, "reflection_map_size", kRefl, "Environment reflection map",
	     "Reflection cubemap size.", ControlKind::Selector, ApplyMode::Restart,
	     {"128", "256"}, 0, 1, 1, "", nullptr, Mem::None},
	    {Key::ReflectionTreeClip, "reflection_tree_clip", kRefl, "Reflection tree clip distance",
	     "Trees beyond this are clipped in reflections.", ControlKind::FloatSlider, ApplyMode::Live, {}, 0.5,
	     10.0, 0.5, "m", &Rvas::ReflectionTreeClip, Mem::F32},
	    {Key::VolRaymarch, "volumetrics_raymarch", kRefl, "Volumetrics raymarch quality",
	     "Volumetric fog and cloud raymarch tier.", ControlKind::Selector, ApplyMode::Live, kTiers, 0, 3, 1,
	     "", &Rvas::VolRaymarch, Mem::I32},
	    {Key::VolLighting, "volumetrics_lighting", kRefl, "Volumetrics lighting quality",
	     "Volumetric lighting tier.", ControlKind::Selector, ApplyMode::Live, kTiers, 0, 3, 1, "",
	     &Rvas::VolLighting, Mem::I32},
	    {Key::TreeTessellation, "tree_tessellation", kVeg, "Tree tessellation", "Tree trunk and branch tessellation.",
	     ControlKind::Toggle, ApplyMode::Live, {}, 0, 1, 1, "", &Rvas::TreeTessellation, Mem::U8},
	    {Key::TerrainQuality, "terrain_quality", kVeg, "Terrain quality", "Terrain detail tier.",
	     ControlKind::Selector, ApplyMode::Live, kTiers, 0, 3, 1, "", &Rvas::TerrainQuality, Mem::I32},
	    {Key::TessellationScale, "tessellation_scale", kVeg, "Tessellation scale", "Tessellation factor scale.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, 0.0, 1.5, 0.25, "x", &Rvas::TessellationScale, Mem::F32},
	    {Key::PedFurLod, "ped_fur_lod_dist", kVeg, "Character fur/hair LOD distance",
	     "Distance at which character fur and hair simplify.", ControlKind::FloatSlider, ApplyMode::Live, {},
	     5.0, 40.0, 2.5, "m", &Rvas::PedFurLodDist, Mem::F32},
	    {Key::HairSim, "hair_sim_quality", kVeg, "Hair simulation quality",
	     "Hair simulation tier.", ControlKind::Selector,
	     ApplyMode::Restart, kTiers, 0, 3, 1, "", nullptr, Mem::None},
	    {Key::DecalQuality, "decal_quality", kVeg, "Decal quality", "Surface decal tier.",
	     ControlKind::Selector, ApplyMode::Live, kTiers, 0, 3, 1, "", &Rvas::DecalQuality, Mem::I32},
	    {Key::AmbientLighting, "ambient_lighting_quality", kVeg, "Ambient lighting quality",
	     "Ambient lighting tier.", ControlKind::Selector, ApplyMode::Live, kTiers, 0, 3, 1, "",
	     &Rvas::AmbientLighting, Mem::I32},
	    {Key::BvhQuality, "bvh_quality", kRt, "RT BVH geometry quality",
	     "Ray tracing BVH quality tier.", ControlKind::Selector,
	     ApplyMode::Restart, kTiers, 0, 3, 1, "", nullptr, Mem::None},
	    {Key::RtDynamicShadows, "rt_dynamic_shadows", kRt, "RT dynamic shadows", "Ray traced dynamic shadows.",
	     ControlKind::Toggle, ApplyMode::Live, {}, 0, 1, 1, "", &Rvas::RtDynamicShadows, Mem::U8},
	    {Key::RtLodLightShadows, "rt_lod_light_shadows", kRt, "RT LOD light shadows",
	     "Ray traced shadows on distant LOD lights.", ControlKind::Toggle, ApplyMode::Restart, {},
	     0, 1, 1, "", nullptr, Mem::None},
	    {Key::MotionBlur, "motion_blur", kPost, "Motion blur", "Motion blur on or off.", ControlKind::Toggle,
	     ApplyMode::Live, {}, 0, 1, 1, "", &Rvas::MotionBlur, Mem::U8},
	    {Key::MotionBlurScale, "motion_blur_scale", kPost, "Motion blur strength", "Motion blur scale.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, 0.0, 1.5, 0.10, "x", &Rvas::MotionBlurScale, Mem::F32},
	    {Key::SharpenEnabled, "sharpen_enabled", kPost, "In-game sharpening",
	     "The game's sharpening pass; the game can undo this when it applies its settings, and the pass also needs its "
	     "strength above 0.",
	     ControlKind::Toggle, ApplyMode::Live, {}, 0, 1, 1, "", &Rvas::SharpenEnabled, Mem::U8},
	    {Key::SharpenMultiplier, "sharpen_intensity", kPost, "Sharpening multiplier",
	     "Multiplies the game's sharpening strength, so it does nothing while that is 0.",
	     ControlKind::FloatSlider, ApplyMode::Live, {}, 0.0, 1.0, 0.05, "", &Rvas::SharpenMultiplier, Mem::F32},
	};
	return defs;
}

size_t MemSize(Mem m) {
	switch (m) {
		case Mem::F32:
		case Mem::I32: return 4;
		case Mem::U8: return 1;
		case Mem::F32x2: return 8;
		case Mem::F32x7: return 28;
		case Mem::F32x13: return 52;
		case Mem::None: break;
	}
	return 0;
}

float FloatAt(const std::vector<uint8_t>& b, size_t i) {
	float f = 0.0f;
	if ((i + 1) * 4 <= b.size()) {
		std::memcpy(&f, b.data() + i * 4, 4);
	}
	return f;
}

void PutFloat(std::vector<uint8_t>* b, size_t i, float f) {
	std::memcpy(b->data() + i * 4, &f, 4);
}

int32_t SoftShadowFilterValue(int idx) {
	static constexpr int32_t kVals[4] = {2, 7, 11, 12};
	return kVals[std::clamp(idx, 0, 3)];
}

int SoftShadowFilterIndex(int32_t filter) {
	return filter <= 4 ? 0 : filter <= 9 ? 1 : filter <= 11 ? 2 : 3;
}

// ---------------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------------

struct Setting {
	const Def* def = nullptr;

	bool   has_override = false; // in effect (live) or saved for the next start (restart)
	double desired      = 0.0;
	bool   staged_has   = false; // chosen in the menu
	double staged       = 0.0;

	bool   applied_at_startup = false; // restart settings: patched at this start
	double startup_value      = 0.0;

	bool   effective_known = false;
	double effective       = 0.0;
	bool   original_known  = false; // the game's own value, read before any write of ours
	double original        = 0.0;
	bool   overwritten     = false; // our live bytes are no longer in place

	// Live settings: the commit writes only settings marked dirty. `before` holds the game's bytes from just before our
	// first write; `ours` what we wrote last. Giving a setting back to the game restores `before` only while `ours` is
	// still in place, so a value the game set since then stays.
	bool                 dirty   = false;
	bool                 written = false;
	std::vector<uint8_t> before;
	std::vector<uint8_t> ours;
};

struct SharpenChain {
	bool    known      = false;
	uint8_t enabled    = 0;
	uint8_t gate_b     = 0;
	uint8_t gate_c     = 0;
	float   strength   = 0.0f;
	float   multiplier = 0.0f;
	uint8_t add_flag   = 0;
	float   add        = 0.0f;

	bool operator==(const SharpenChain&) const = default;
};

struct EngineState {
	bool                  active = false;
	uint64_t              base   = 0;
	uint64_t              size   = 0;
	std::string           status = "Off";
	std::string           last_action;
	std::filesystem::path config_path;
	std::filesystem::path status_path;
	std::vector<Setting>  settings;

	bool                  captured = false;      // the game's globals are initialised; originals read
	std::array<float, 13> tex_ref {};             // texture LOD bands at capture: reference for the scale shown
	bool                  commit_pending  = false;
	bool                  refresh_pending = false;
	uint64_t              verify_at_flip  = 0;
	uint64_t              flip            = 0;
	SharpenChain          sharpen;
};

constexpr uint64_t kSharpenSampleEvery = 600; // flips between samples of the sharpening chain (~10 s at 60)

std::mutex            g_mutex;
EngineState           g_state;
std::atomic<bool>     g_active {false};
std::atomic<bool>     g_needs_work {false};
std::atomic<uint64_t> g_flips {0};
std::atomic<uint64_t> g_revision {0};

void Bump() {
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

Setting* Find(EngineState& s, const std::string& id) {
	for (auto& st: s.settings) {
		if (id == st.def->id) {
			return &st;
		}
	}
	return nullptr;
}

bool ValuesEqual(const Def& d, double a, double b) {
	if (d.kind == ControlKind::FloatSlider) {
		return std::fabs(a - b) <= std::max(1e-3, d.step * 0.15);
	}
	return std::llround(a) == std::llround(b);
}

double Clamp(const Def& d, double v) {
	if (d.kind == ControlKind::Toggle) {
		return v >= 0.5 ? 1.0 : 0.0;
	}
	if (d.kind == ControlKind::Selector) {
		const int max_i = std::max(0, static_cast<int>(d.choices.size()) - 1);
		return static_cast<double>(std::clamp(static_cast<int>(std::llround(v)), 0, max_i));
	}
	v = std::clamp(v, d.min_value, d.max_value);
	if (d.kind == ControlKind::IntSlider) {
		return static_cast<double>(std::llround(v));
	}
	if (d.step > 0.0) {
		v = std::clamp(d.min_value + std::round((v - d.min_value) / d.step) * d.step, d.min_value, d.max_value);
	}
	return v;
}

// The message of a live change, at the start of EngineState::last_action.
constexpr const char* kApplying = "Applying.";
constexpr const char* kApplied  = "Applied.";
constexpr const char* kNotYet   = "Not applied yet: the game is busy. Kyty tries again.";
bool ReplaceStart(std::string* text, const char* from, const char* to) {
	const size_t n = std::strlen(from);
	if (text->compare(0, n, from) != 0) {
		return false;
	}
	text->replace(0, n, to);
	return true;
}

std::string Format(const Def& d, double v) {
	char buf[64];
	switch (d.kind) {
		case ControlKind::Toggle: return v >= 0.5 ? "On" : "Off";
		case ControlKind::Selector: {
			const int i = static_cast<int>(std::llround(v));
			if (i >= 0 && i < static_cast<int>(d.choices.size())) {
				return d.choices[static_cast<size_t>(i)];
			}
			std::snprintf(buf, sizeof(buf), "%d", i);
			return buf;
		}
		case ControlKind::IntSlider: std::snprintf(buf, sizeof(buf), "%lld%s", std::llround(v), d.unit); return buf;
		case ControlKind::FloatSlider:
			std::snprintf(buf, sizeof(buf), d.step >= 1.0 ? "%.0f%s" : "%.2f%s", v, d.unit);
			return buf;
	}
	return "";
}

// ---------------------------------------------------------------------------------------------------------------------
// Live settings: bytes <-> value
// ---------------------------------------------------------------------------------------------------------------------

// The bytes for `value`. `base`: the game's bytes the scaled blocks scale from. Empty: not encodable.
std::vector<uint8_t> Encode(const Def& d, double value, const std::vector<uint8_t>& base) {
	std::vector<uint8_t> out(MemSize(d.mem));
	switch (d.key) {
		case Key::LodFade: {
			const float b0 = FloatAt(base, 0);
			if (base.size() != out.size() || !(b0 > 0.01f)) {
				return {};
			}
			const float k = static_cast<float>(value) / b0;
			for (size_t i = 0; i < 7; i++) {
				PutFloat(&out, i, FloatAt(base, i) * k);
			}
			return out;
		}
		case Key::TexLodScale:
			if (base.size() != out.size()) {
				return {};
			}
			for (size_t i = 0; i < 13; i++) {
				PutFloat(&out, i, FloatAt(base, i) * static_cast<float>(value));
			}
			return out;
		case Key::LightCutoff:
			PutFloat(&out, 0, static_cast<float>(value));
			PutFloat(&out, 1, static_cast<float>(value) + 1.0f);
			return out;
		case Key::WorldHeightShadows:
			PutFloat(&out, 0, static_cast<float>(1.0 + 7.0 * value));
			PutFloat(&out, 1, static_cast<float>(50.0 + 350.0 * value));
			return out;
		case Key::SoftShadowFilter: {
			const int32_t v = SoftShadowFilterValue(static_cast<int>(std::llround(value)));
			std::memcpy(out.data(), &v, 4);
			return out;
		}
		default: break;
	}
	switch (d.mem) {
		case Mem::F32: {
			const auto f = static_cast<float>(value);
			std::memcpy(out.data(), &f, 4);
			return out;
		}
		case Mem::I32: {
			const auto v = static_cast<int32_t>(std::llround(value));
			std::memcpy(out.data(), &v, 4);
			return out;
		}
		case Mem::U8: out[0] = value >= 0.5 ? 1 : 0; return out;
		default: return {};
	}
}

// The value shown for a live setting's bytes. `tex_ref`: the bands the texture scale is relative to.
bool Decode(const Def& d, const std::vector<uint8_t>& b, const std::array<float, 13>& tex_ref, double* out) {
	if (b.size() != MemSize(d.mem)) {
		return false;
	}
	switch (d.key) {
		case Key::LodFade:
		case Key::LightCutoff: {
			const float f = FloatAt(b, 0);
			if (!(f > 0.0f)) {
				return false;
			}
			*out = f;
			return true;
		}
		case Key::TexLodScale:
			if (!(tex_ref[0] > 0.01f)) {
				return false;
			}
			*out = FloatAt(b, 0) / tex_ref[0];
			return true;
		case Key::WorldHeightShadows: *out = std::clamp((FloatAt(b, 1) - 50.0) / 350.0, 0.0, 1.0); return true;
		case Key::SoftShadowFilter: {
			int32_t v = 0;
			std::memcpy(&v, b.data(), 4);
			*out = SoftShadowFilterIndex(v);
			return true;
		}
		default: break;
	}
	switch (d.mem) {
		case Mem::F32: *out = FloatAt(b, 0); return true;
		case Mem::I32: {
			int32_t v = 0;
			std::memcpy(&v, b.data(), 4);
			*out = d.kind == ControlKind::Selector ? std::clamp(v, 0, static_cast<int>(d.choices.size()) - 1) : v;
			return true;
		}
		case Mem::U8: *out = b[0] != 0 ? 1.0 : 0.0; return true;
		default: return false;
	}
}

// Restart settings that have a global to read back.
bool ReadRestartEffective(const EngineState& s, Key key, double* out) {
	float   f = 0.0f;
	int32_t i = 0;
	switch (key) {
		case Key::ShadowMap: {
			if (!Read(s.base + R().ShadowTexelSize, &f) || !(f > 0.01f)) {
				return false;
			}
			const int sz = static_cast<int>(std::llround(1024.0 / f));
			*out         = sz <= 1350 ? 0 : sz <= 1700 ? 1 : sz <= 3000 ? 2 : 3;
			return true;
		}
		case Key::ReflectionMap:
			if (!Read(s.base + R().ReflectionMapSize, &i) || i <= 0) {
				return false;
			}
			*out = i >= 200 ? 1.0 : 0.0;
			return true;
		case Key::BvhQuality:
			if (!Read(s.base + R().BvhQuality, &i)) {
				return false;
			}
			*out = std::clamp(i, 0, 3);
			return true;
		default: return false;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------------------------------------------------

bool WriteJsonAtomic(const std::filesystem::path& path, const Json& doc) {
	if (path.empty()) {
		return false;
	}
	std::error_code ec;
	const auto      tmp = std::filesystem::path(path.string() + ".new");
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out) {
			return false;
		}
		out << doc.dump(2) << '\n';
		out.flush();
		if (!out) {
			std::filesystem::remove(tmp, ec);
			return false;
		}
	}
	std::filesystem::rename(tmp, path, ec);
	if (ec) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	return true;
}

Json ConfigJson(const EngineState& s) {
	Json values = Json::object();
	for (const auto& st: s.settings) {
		if (!st.has_override) {
			continue;
		}
		switch (st.def->kind) {
			case ControlKind::Toggle: values[st.def->id] = st.desired >= 0.5; break;
			case ControlKind::Selector:
			case ControlKind::IntSlider: values[st.def->id] = static_cast<int>(std::llround(st.desired)); break;
			case ControlKind::FloatSlider: values[st.def->id] = std::round(st.desired * 1000.0) / 1000.0; break;
		}
	}
	return Json {{"schema", "kyty-graphics-settings-v1"}, {"title_id", kTitleId}, {"version", g_build != nullptr ? g_build->version : ""}, {"values", values}};
}

void WriteStatus(const EngineState& s) {
	if (s.status_path.empty()) {
		return;
	}
	Json items = Json::object();
	for (const auto& st: s.settings) {
		Json item = Json::object();
		item["mode"] = st.def->mode == ApplyMode::Live ? "live" : "restart";
		if (st.effective_known) {
			item["effective"] = Format(*st.def, st.effective);
			item["effective_value"] = std::round(st.effective * 1000.0) / 1000.0;
		}
		if (st.original_known) {
			item["original"] = Format(*st.def, st.original);
			item["original_value"] = std::round(st.original * 1000.0) / 1000.0;
		}
		if (st.has_override) {
			item["override"] = std::round(st.desired * 1000.0) / 1000.0;
		}
		if (st.applied_at_startup) {
			item["patched_at_start"] = true;
		}
		if (st.overwritten) {
			item["overwritten_by_game"] = true;
		}
		items[st.def->id] = std::move(item);
	}
	Json doc {{"schema", "kyty-graphics-status-v1"}, {"title_id", kTitleId}, {"version", g_build != nullptr ? g_build->version : ""}, {"flip", s.flip},
	          {"settings", std::move(items)}};
	if (s.sharpen.known) {
		doc["sharpen_chain"] = Json {{"enabled_0xbf0e53f", s.sharpen.enabled},     {"gate_0xbf0e541", s.sharpen.gate_b},
		                             {"gate_0xbf0e388", s.sharpen.gate_c},         {"strength_0xbf0e544", s.sharpen.strength},
		                             {"multiplier_0xbf0e548", s.sharpen.multiplier}, {"add_flag_0xbf0e54c", s.sharpen.add_flag},
		                             {"add_0xbf0e550", s.sharpen.add}};
	}
	(void)WriteJsonAtomic(s.status_path, doc);
}

// Loads `values`. False when the file is unreadable or for another title/version.
bool LoadConfig(const std::filesystem::path& path, EngineState& s, std::string* why) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		*why = "cannot read " + path.string();
		return false;
	}
	const auto doc = Json::parse(in, nullptr, false);
	if (!doc.is_object()) {
		*why = path.string() + " is not a JSON object";
		return false;
	}
	if (doc.contains("title_id") && doc["title_id"].is_string() && !Common::EqualNoCase(doc["title_id"].get<std::string>(), kTitleId)) {
		*why = path.string() + " is for " + doc["title_id"].get<std::string>();
		return false;
	}
	if (doc.contains("version") && doc["version"].is_string() && !doc["version"].get<std::string>().empty() &&
	    FindBuild(doc["version"].get<std::string>()) == nullptr) { // (the values are the same in every version known here)
		*why = path.string() + " is for version " + doc["version"].get<std::string>();
		return false;
	}
	if (!doc.contains("values") || !doc["values"].is_object()) {
		return true; // read only
	}
	for (auto& st: s.settings) {
		const auto it = doc["values"].find(st.def->id);
		if (it == doc["values"].end() || !(it->is_boolean() || it->is_number())) {
			continue;
		}
		const double v  = Clamp(*st.def, it->is_boolean() ? (it->get<bool>() ? 1.0 : 0.0) : it->get<double>());
		st.has_override = true;
		st.desired      = v;
		st.staged_has   = true;
		st.staged       = v;
		st.dirty        = st.def->mode == ApplyMode::Live;
	}
	for (const auto& [key, value]: doc["values"].items()) {
		if (Find(s, key) == nullptr) {
			::printf("[GraphicsSettings] unknown setting '%s' in %s ignored\n", key.c_str(), path.string().c_str());
		}
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Restart settings: byte-checked code patches, all sites of one setting or none
// ---------------------------------------------------------------------------------------------------------------------

bool InsideModule(const EngineState& s, uint64_t rva, size_t size) {
	return rva < s.size && size <= s.size - rva;
}

bool VerifyFingerprints(const EngineState& s) {
	for (const auto& sig: g_build->fingerprints) {
		std::vector<uint8_t> actual(sig.bytes.size());
		if (!InsideModule(s, sig.rva, actual.size()) || !ReadMem(s.base + sig.rva, actual.data(), actual.size()) ||
		    actual != sig.bytes) {
			return false;
		}
	}
	return true;
}

bool ApplyCodePatches(const EngineState& s, const std::vector<CodePatch>& patches) {
	for (const auto& p: patches) {
		std::vector<uint8_t> actual(p.expected.size());
		if (p.expected.size() != p.patched.size() || p.patched.empty() || !InsideModule(s, p.rva, actual.size()) ||
		    !ReadMem(s.base + p.rva, actual.data(), actual.size()) || actual != p.expected) {
			return false;
		}
	}
	for (const auto& p: patches) {
		const uint64_t addr = s.base + p.rva;
		std::memcpy(reinterpret_cast<void*>(addr), p.patched.data(), p.patched.size());
		if (!Common::VirtualMemory::FlushInstructionCache(addr, p.patched.size())) {
			return false;
		}
	}
	return true;
}

std::vector<CodePatch> RestartPatches(Key key, double value) {
	const int tier = std::clamp(static_cast<int>(std::llround(value)), 0, 3);
	const auto on  = static_cast<uint8_t>(value >= 0.5 ? 1 : 0);
	switch (key) {
		case Key::ShadowMap: {
			// mov eax, [rbx+0xc64] -> mov eax, tier; nop. Menu 0..3 = 1280, 1536, 2048, 4096 = tiers 1, 0, 2, 3.
			static constexpr uint8_t kTier[4] = {1, 0, 2, 3};
			return {{g_build->shadow_map, {0x8b, 0x83, 0x64, 0x0c, 0x00, 0x00}, {0xb8, kTier[tier], 0x00, 0x00, 0x00, 0x90}}};
		}
		case Key::ReflectionMap: // setg cl -> mov cl, 0/1; nop (128 / 256)
			return {{g_build->reflection_map, {0x0f, 0x9f, 0xc1}, {0xb1, on, 0x90}}};
		case Key::HairSim: // mov eax, [rbx+0xce4] -> mov eax, tier; nop
			return {{g_build->hair_sim, {0x8b, 0x83, 0xe4, 0x0c, 0x00, 0x00},
			         {0xb8, static_cast<uint8_t>(tier), 0x00, 0x00, 0x00, 0x90}}};
		case Key::BvhQuality: // mov eax, [rbx+0xcbc] -> mov eax, tier; nop
			return {{g_build->bvh_quality, {0x8b, 0x83, 0xbc, 0x0c, 0x00, 0x00},
			         {0xb8, static_cast<uint8_t>(tier), 0x00, 0x00, 0x00, 0x90}}};
		case Key::RtLodLightShadows: // mov cl, [rbx+0x13c] -> mov cl, 0/1; nop x4
			return {{g_build->rt_lod_light, {0x8a, 0x8b, 0x3c, 0x01, 0x00, 0x00}, {0xb1, on, 0x90, 0x90, 0x90, 0x90}}};
		case Key::LodLock:
			if (on == 0) {
				return {}; // off = the game's own code
			}
			// 13 RIP-relative loads of the timecycle LOD multipliers re-pointed to 32 bytes of 1.0f (Builds()).
			return g_build->lod_lock;
		default: return {};
	}
}

void ApplyRestartSettings(EngineState& s) {
	for (auto& st: s.settings) {
		if (st.def->mode != ApplyMode::Restart || !st.has_override) {
			continue;
		}
		const auto patches = RestartPatches(st.def->key, st.desired);
		if (patches.empty()) {
			continue; // the LOD lock off: nothing to patch
		}
		if (ApplyCodePatches(s, patches)) {
			st.applied_at_startup = true;
			st.startup_value      = st.desired;
			::printf("[GraphicsSettings] start: %s = %s (%zu code site%s)\n", st.def->id, Format(*st.def, st.desired).c_str(),
			         patches.size(), patches.size() == 1 ? "" : "s");
		} else {
			::printf("[GraphicsSettings] start: %s NOT applied: code bytes differ from the expected ones\n", st.def->id);
		}
	}
}

bool PendingRestart(const Setting& st) {
	if (st.def->mode != ApplyMode::Restart) {
		return false;
	}
	// The LOD lock off is no patch: an "Off" override counts as the game's own code.
	const bool wants = st.has_override && !(st.def->key == Key::LodLock && st.desired < 0.5);
	return wants != st.applied_at_startup || (wants && !ValuesEqual(*st.def, st.desired, st.startup_value));
}

// ---------------------------------------------------------------------------------------------------------------------
// At flips
// ---------------------------------------------------------------------------------------------------------------------

// True once the game's settings manager exists and the late-initialised globals hold plausible values (David's gate).
bool TryCapture(EngineState& s) {
	const uint64_t b   = s.base;
	float          lod = 0.0f, tex0 = 0.0f, fade0 = 0.0f, light = 0.0f;
	uint64_t       mgr = 0;
	if (!Read(b + R().LodScale, &lod) || !Read(b + R().TexLodScaleBlock, &tex0) || !Read(b + R().SettingsMgrPtr, &mgr) ||
	    !Read(b + R().LodFadeDistBlock, &fade0) || !Read(b + R().LightCutoffDist, &light)) {
		return false;
	}
	if (mgr == 0 || lod < 0.05f || lod > 10.0f || tex0 < 0.05f || tex0 > 10.0f || fade0 < 0.5f || light < 10.0f) {
		return false;
	}
	return ReadMem(b + R().TexLodScaleBlock, s.tex_ref.data(), sizeof(s.tex_ref));
}

void Readback(EngineState& s, bool capture) {
	for (auto& st: s.settings) {
		const Def& d = *st.def;
		double     v = 0.0;
		bool       ok = false;
		if (d.mode == ApplyMode::Live) {
			std::vector<uint8_t> cur(MemSize(d.mem));
			if (ReadMem(s.base + R().*d.rva, cur.data(), cur.size())) {
				std::array<float, 13> ref = s.tex_ref;
				if (d.key == Key::TexLodScale && st.written) {
					std::memcpy(ref.data(), st.before.data(), sizeof(ref));
				}
				ok             = Decode(d, cur, ref, &v);
				st.overwritten = st.written && cur != st.ours;
			}
		} else if (d.key == Key::LodLock || d.key == Key::HairSim || d.key == Key::RtLodLightShadows) {
			// No global to read: what runs is the patch, or the game's own code.
			if (st.applied_at_startup) {
				ok = true;
				v  = st.startup_value;
			} else if (d.key == Key::LodLock) {
				ok = true;
				v  = 0.0;
			}
		} else {
			ok = ReadRestartEffective(s, d.key, &v);
		}
		st.effective_known = ok;
		if (ok) {
			st.effective = v;
			if (capture && !st.original_known && !st.applied_at_startup && !st.written) {
				st.original_known = true;
				st.original       = v;
			}
		}
	}
}

void SampleSharpen(EngineState& s, const char* when) {
	SharpenChain c;
	const uint64_t b = s.base;
	c.known = Read(b + R().SharpenEnabled, &c.enabled) && Read(b + R().SharpenGateB, &c.gate_b) &&
	          Read(b + R().SharpenGateC, &c.gate_c) && Read(b + R().SharpenStrength, &c.strength) &&
	          Read(b + R().SharpenMultiplier, &c.multiplier) && Read(b + R().SharpenAddFlag, &c.add_flag) &&
	          Read(b + R().SharpenAdd, &c.add);
	if (!c.known || c == s.sharpen) {
		return;
	}
	s.sharpen = c;
	// The pass at 0x384c3d7: enabled == 1 && strength > 0 && (gate_b != 1 || gate_c == 1).
	const bool runs = c.enabled == 1 && c.strength > 0.0f && (c.gate_b != 1 || c.gate_c == 1);
	::printf("[GraphicsSettings] sharpen chain (%s, flip %llu): enabled[53f]=%u strength[544]=%.4f multiplier[548]=%.4f "
	         "add_flag[54c]=%u add[550]=%.4f gate[541]=%u gate[388]=%u -> pass %s\n",
	         when, static_cast<unsigned long long>(s.flip), c.enabled, c.strength, c.multiplier, c.add_flag, c.add, c.gate_b,
	         c.gate_c, runs ? "runs" : "skipped");
	::fflush(stdout);
	WriteStatus(s);
}

// Writes the dirty live settings, all or none. A setting with an override gets its value; one without (given back to the
// game) gets the game's earlier bytes back only while ours are still in place. Untouched settings are not written.
bool CommitLive(EngineState& s) {
	struct Write {
		Setting*             st = nullptr;
		std::vector<uint8_t> bytes;
		std::vector<uint8_t> cur;
		bool                 restore = false;
	};
	std::vector<Write> plan;
	for (auto& st: s.settings) {
		if (st.def->mode != ApplyMode::Live || !st.dirty) {
			continue;
		}
		const size_t         n = MemSize(st.def->mem);
		std::vector<uint8_t> cur(n);
		if (!IsGuestRangeAccessible(s.base + R().*st.def->rva, n, true) || !ReadMem(s.base + R().*st.def->rva, cur.data(), n)) {
			return false; // stays dirty; retried at the next commit
		}
		if (st.has_override) {
			auto bytes = Encode(*st.def, st.desired, st.written ? st.before : cur);
			if (bytes.empty()) {
				::printf("[GraphicsSettings] live: %s not written (the game's value cannot be scaled)\n", st.def->id);
				continue;
			}
			plan.push_back({&st, std::move(bytes), std::move(cur), false});
		} else if (st.written) {
			if (cur == st.ours) {
				plan.push_back({&st, st.before, std::move(cur), true});
			} else {
				::printf("[GraphicsSettings] live: %s left as the game set it (it replaced our value)\n", st.def->id);
				st.written = false;
				st.before.clear();
				st.ours.clear();
			}
		}
	}
	for (auto& w: plan) {
		std::memcpy(reinterpret_cast<void*>(s.base + R().*w.st->def->rva), w.bytes.data(), w.bytes.size());
		double old_v = 0.0, new_v = 0.0;
		const bool shown = Decode(*w.st->def, w.cur, s.tex_ref, &old_v) && Decode(*w.st->def, w.bytes, s.tex_ref, &new_v);
		::printf("[GraphicsSettings] live (flip %llu): %s %s -> %s%s\n", static_cast<unsigned long long>(s.flip),
		         w.st->def->id, shown ? Format(*w.st->def, old_v).c_str() : "?", shown ? Format(*w.st->def, new_v).c_str() : "?",
		         w.restore ? " (given back to the game)" : "");
		if (w.restore) {
			w.st->written = false;
			w.st->before.clear();
			w.st->ours.clear();
		} else {
			if (!w.st->written) {
				w.st->before  = w.cur;
				w.st->written = true;
			}
			w.st->ours = w.bytes;
		}
	}
	for (auto& st: s.settings) {
		st.dirty = false;
	}
	::fflush(stdout);
	return true;
}

bool HasWork(const EngineState& s) {
	return s.active && (!s.captured || s.commit_pending || s.refresh_pending || s.verify_at_flip != 0);
}

} // namespace

void Initialize(Program* main_program) {
	std::scoped_lock lock(g_mutex);
	g_state = EngineState {};
	g_active.store(false, std::memory_order_release);
	g_needs_work.store(false, std::memory_order_release);
	g_flips.store(0, std::memory_order_relaxed);
	Bump();

	// KYTY_GRAPHICS_SETTINGS names the settings file; "0" or "off" turns the feature off. Unset: the per-title default
	// file below, created as {} (read only) for a title that has a settings table.
	const char* env = std::getenv("KYTY_GRAPHICS_SETTINGS");
	const bool  env_set = env != nullptr && env[0] != '\0';
	if (env_set && (std::strcmp(env, "0") == 0 || Common::EqualNoCase(env, "off"))) {
		g_state.status = "Off (KYTY_GRAPHICS_SETTINGS=" + std::string(env) + ")";
		return;
	}
	std::string title_id, version;
	if (main_program == nullptr || main_program->elf == nullptr || main_program->elf->IsShared() ||
	    main_program->base_vaddr == 0 || !SystemContentParamSfoGetString("TITLE_ID", &title_id) ||
	    !SystemContentParamSfoGetString("APP_VER", &version)) {
		g_state.status = "Off: title metadata unavailable";
		return;
	}
	// (its other regions' IDs too, gaps.md G17: the fingerprints below decide; the settings file stays kTitleId's)
	g_build = FindBuild(version);
	if (!Common::EqualNoCase(Picture::Control::Catalog::CanonicalTitle(title_id.c_str()), kTitleId) || g_build == nullptr) {
		g_state.status = "Off: no graphics settings for " + title_id + " " + version + " (PPSA38500 " + KnownVersions() + " only)";
		::printf("[GraphicsSettings] %s\n", g_state.status.c_str());
		return;
	}
	g_state.base = main_program->base_vaddr;
	g_state.size = main_program->mapped_size;
	if (!VerifyFingerprints(g_state)) {
		g_state.status = "Off: PPSA38500 code fingerprints differ (another build of the executable)";
		::printf("[GraphicsSettings] %s\n", g_state.status.c_str());
		return;
	}
	std::error_code ec;
	if (env_set) {
		g_state.config_path = env;
		g_state.status_path = std::string(env) + ".status.json";
	} else {
		const char* home    = std::getenv("HOME");
		const auto  dir     = std::filesystem::path(home != nullptr ? home : ".") / ".config" / "KytyPS5-Native" / "graphics";
		g_state.config_path = dir / (std::string(kTitleId) + ".graphics.json");
		if (!std::filesystem::exists(g_state.config_path, ec)) {
			std::filesystem::create_directories(dir, ec);
			std::ofstream(g_state.config_path) << "{}\n";
		}
	}
	if (!std::filesystem::is_regular_file(g_state.config_path, ec)) {
		g_state.status = "Off: settings file " + g_state.config_path.string() + " not found";
		::printf("[GraphicsSettings] %s\n", g_state.status.c_str());
		return;
	}
	for (const auto& d: Catalog()) {
		Setting st;
		st.def = &d;
		g_state.settings.push_back(std::move(st));
	}
	if (std::string why; !LoadConfig(g_state.config_path, g_state, &why)) {
		g_state.settings.clear();
		g_state.status = "Off: " + why;
		::printf("[GraphicsSettings] %s\n", g_state.status.c_str());
		return;
	}
	ApplyRestartSettings(g_state);
	g_state.active         = true;
	g_state.commit_pending = std::any_of(g_state.settings.begin(), g_state.settings.end(), [](const Setting& st) { return st.dirty; });
	g_state.status         = std::string(kTitleId) + " " + g_build->version;
	size_t overrides       = 0;
	for (const auto& st: g_state.settings) {
		overrides += st.has_override ? 1 : 0;
	}
	::printf("[GraphicsSettings] active for PPSA38500, %zu settings, %zu set in %s\n", g_state.settings.size(), overrides,
	         g_state.config_path.c_str());
	g_active.store(true, std::memory_order_release);
	g_needs_work.store(true, std::memory_order_release);
}

void Clear() {
	g_active.store(false, std::memory_order_release);
	g_needs_work.store(false, std::memory_order_release);
	std::scoped_lock lock(g_mutex);
	g_state = EngineState {};
	Bump();
}

void OnFrameBoundary() {
	if (!g_active.load(std::memory_order_relaxed)) {
		return;
	}
	const uint64_t flip = g_flips.fetch_add(1, std::memory_order_relaxed) + 1;
	if (!g_needs_work.load(std::memory_order_acquire) && flip % kSharpenSampleEvery != 0) {
		return;
	}
	std::scoped_lock lock(g_mutex);
	auto&            s = g_state;
	if (!s.active) {
		return;
	}
	s.flip       = flip;
	bool changed = false;
	if (!s.captured && TryCapture(s)) {
		s.captured = true;
		Readback(s, true);
		::printf("[GraphicsSettings] game values read at flip %llu\n", static_cast<unsigned long long>(flip));
		for (const auto& st: s.settings) {
			if (st.original_known) {
				::printf("[GraphicsSettings]   %s = %s\n", st.def->id, Format(*st.def, st.original).c_str());
			}
		}
		SampleSharpen(s, "start");
		WriteStatus(s);
		changed = true;
	}
	if (s.captured && s.commit_pending) {
		s.commit_pending = false;
		if (CommitLive(s)) {
			s.verify_at_flip = flip + 12; // read back after the game has run a few frames on our values
			if (!ReplaceStart(&s.last_action, kApplying, kApplied)) ReplaceStart(&s.last_action, kNotYet, kApplied);
		} else {
			if (ReplaceStart(&s.last_action, kApplying, kNotYet)) {
				::printf("[GraphicsSettings] live: not written, the game's memory was not writable; tried again at the next frames\n");
			}
			s.commit_pending = true;
		}
		changed = true;
	}
	if (s.captured && s.verify_at_flip != 0 && flip >= s.verify_at_flip) {
		s.verify_at_flip = 0;
		Readback(s, false);
		WriteStatus(s);
		for (const auto& st: s.settings) {
			if (st.overwritten) {
				::printf("[GraphicsSettings] %s: the game replaced our value (now %s)\n", st.def->id,
				         Format(*st.def, st.effective).c_str());
			}
		}
		changed = true;
	}
	if (s.captured && s.refresh_pending) {
		s.refresh_pending = false;
		Readback(s, false);
		changed = true;
	}
	if (s.captured && flip % kSharpenSampleEvery == 0) {
		SampleSharpen(s, "sample");
	}
	if (changed) {
		Bump();
	}
	g_needs_work.store(HasWork(s), std::memory_order_release);
}

MenuSnapshot Snapshot() {
	std::scoped_lock lock(g_mutex);
	MenuSnapshot     snap;
	snap.active              = g_state.active;
	snap.game_name           = g_state.active ? "PPSA38500" : "";
	snap.status_message      = g_state.status;
	snap.last_action_message = g_state.last_action;
	for (const auto& st: g_state.settings) {
		const Def&  d = *st.def;
		SettingView v;
		v.id                  = d.id;
		v.category            = d.category;
		v.label               = d.label;
		v.description         = d.description;
		v.kind                = d.kind;
		v.apply_mode          = d.mode;
		v.has_override        = st.has_override;
		v.staged_has_override = st.staged_has;
		v.effective_known     = st.effective_known;
		v.original_known      = st.original_known;
		v.pending_restart     = PendingRestart(st);
		v.overwritten_by_game = st.overwritten;
		v.formatted_effective = st.effective_known ? Format(d, st.effective) : "n/a";
		v.formatted_original  = st.original_known ? Format(d, st.original) : "";
		v.formatted_staged    = st.staged_has ? Format(d, st.staged) : "Game";
		if (st.staged_has != st.has_override || (st.staged_has && !ValuesEqual(d, st.staged, st.desired))) {
			snap.has_staged_changes = true;
		}
		snap.any_pending_restart = snap.any_pending_restart || v.pending_restart;
		snap.settings.push_back(std::move(v));
	}
	return snap;
}

uint64_t Revision() noexcept {
	return g_revision.load(std::memory_order_acquire);
}

bool StageStep(const std::string& id, int delta) {
	if (delta == 0) {
		return false;
	}
	std::scoped_lock lock(g_mutex);
	auto&            s  = g_state;
	Setting*         st = s.active ? Find(s, id) : nullptr;
	if (st == nullptr) {
		return false;
	}
	const Def&   d    = *st->def;
	const double base = st->staged_has ? st->staged : st->effective_known ? st->effective : st->original_known ? st->original : 0.0;
	if (d.kind == ControlKind::Toggle) {
		st->staged = base >= 0.5 ? 0.0 : 1.0;
	} else if (d.kind == ControlKind::Selector) {
		const int n   = static_cast<int>(d.choices.size());
		const int cur = std::clamp(static_cast<int>(std::llround(base)), 0, n - 1);
		st->staged    = static_cast<double>((cur + (delta > 0 ? 1 : n - 1)) % n);
	} else {
		st->staged = Clamp(d, base + static_cast<double>(delta) * d.step);
	}
	st->staged_has = true;
	// Stepping back onto the game's own value gives the setting back to the game (no override).
	if (st->original_known && ValuesEqual(d, st->staged, st->original)) {
		st->staged_has = false;
	}
	s.last_action = std::string(d.label) + ": " + (st->staged_has ? Format(d, st->staged) : "game's own") + ". Not applied yet.";
	Bump();
	return true;
}

namespace {

// Staged -> in effect. Returns the counts of live and restart settings changed.
std::pair<int, int> CommitStagedLocked(EngineState& s) {
	int live = 0, restart = 0;
	for (auto& st: s.settings) {
		const bool changed = st.staged_has != st.has_override || (st.staged_has && !ValuesEqual(*st.def, st.staged, st.desired));
		if (!changed) {
			continue;
		}
		st.has_override = st.staged_has;
		st.desired      = st.staged;
		if (st.def->mode == ApplyMode::Live) {
			st.dirty = true;
			live++;
		} else {
			restart++;
		}
	}
	if (live > 0) {
		s.commit_pending = true;
		g_needs_work.store(true, std::memory_order_release);
	}
	return {live, restart};
}

} // namespace

bool ApplyStaged(std::string* message) {
	std::scoped_lock lock(g_mutex);
	auto&            s = g_state;
	if (!s.active) {
		if (message != nullptr) {
			*message = s.status;
		}
		return false;
	}
	const auto [live, restart] = CommitStagedLocked(s);
	std::string msg;
	if (live > 0) {
		msg = kApplying; // (OnFrameBoundary writes it and says how that went)
	}
	if (restart > 0) {
		msg += std::string(msg.empty() ? "" : " ") + "Some changes need Save and a restart.";
	}
	s.last_action = msg.empty() ? "Nothing to apply." : msg;
	if (message != nullptr) {
		*message = s.last_action;
	}
	Bump();
	return true;
}

bool SaveConfig(std::string* message) {
	std::scoped_lock lock(g_mutex);
	auto&            s = g_state;
	if (!s.active) {
		if (message != nullptr) {
			*message = s.status;
		}
		return false;
	}
	(void)CommitStagedLocked(s);
	const bool ok = WriteJsonAtomic(s.config_path, ConfigJson(s));
	const bool restart = std::any_of(s.settings.begin(), s.settings.end(), [](const Setting& st) { return PendingRestart(st); });
	if (!ok) ::printf("[GraphicsSettings] could not write %s\n", s.config_path.string().c_str());
	s.last_action = !ok       ? "Could not save."
	                : restart ? "Saved. Choices marked \xe2\x86\xbb take effect when the game restarts."
	                          : "Saved.";
	if (message != nullptr) {
		*message = s.last_action;
	}
	Bump();
	return ok;
}

bool RestoreGameValues(std::string* message) {
	std::scoped_lock lock(g_mutex);
	auto&            s = g_state;
	if (!s.active) {
		if (message != nullptr) {
			*message = s.status;
		}
		return false;
	}
	for (auto& st: s.settings) {
		st.staged_has = false;
	}
	(void)CommitStagedLocked(s);
	const bool restart = std::any_of(s.settings.begin(), s.settings.end(), [](const Setting& st) { return PendingRestart(st); });
	s.last_action      = std::string("Back to the game's own values.") + (restart ? " Save, then restart the game for the rest." : " Save to keep this.");
	if (message != nullptr) {
		*message = s.last_action;
	}
	Bump();
	return true;
}

void RefreshReadbackNow() {
	if (!g_active.load(std::memory_order_relaxed)) {
		return;
	}
	std::scoped_lock lock(g_mutex);
	g_state.refresh_pending = true;
	g_needs_work.store(true, std::memory_order_release);
}

} // namespace Loader::GraphicsSettings
