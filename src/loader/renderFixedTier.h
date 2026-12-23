#ifndef KYTY_LOADER_RENDER_FIXED_TIER_H_
#define KYTY_LOADER_RENDER_FIXED_TIER_H_

#include <cstddef>
#include <cstdint>
#include <cstring>

// The Render resolution rows' backend for Astro Bot 01.019.000 (PPSA21564; renderFixedTier.cpp): the game's own
// "Fixed Resolution" setting (its debug menu's) holds one of its render tiers against its dynamic resolution. Live: the
// game reads it every frame and rebuilds its targets on a change. Fixed only (its tiers 3840x2160, 3328x1872,
// 2432x1368: loader/renderResolution.h kTierHeights, live; the heights between them, kTierPatchHeights, by resizing
// tier 3 at start and holding it: from the next start); no Scale. Inactive unless the executable's bytes match what was
// analysed; nothing is written until a Fixed choice is made. KYTY_RENDER_FIXED_TIER=0 turns the backend off.
// A start with a Kyty upscaler has a plan applied first (KYTY_RENDER_PRESET_PATCH, title-profiles/<id>-render-<preset>.json) that puts
// one tier in place of the dynamic resolution's and resizes tier 3. That is the same executable, and the size is the plan's: Kyty holds
// nothing then, and a choice is one for the next start, when the run script picks the plan.
namespace Loader::RenderFixedTier {

// Where the game picks its tier each frame: mov rax,[rip+disp32] (G); cmp byte [rax+0x308ad5],0; ...; the last 6 bytes load the dynamic
// resolution's tier (mov eax,[rbx+0x23f0]), or, from a plan, a constant (mov eax,imm32; nop).
constexpr uint64_t kSelect        = 0xc62a77;
constexpr uint8_t  kSelectBytes[] = {0x48, 0x8b, 0x05, 0x7a, 0x02, 0x71, 0x0e, 0x80, 0xb8, 0xd5, 0x8a, 0x30, 0x00,
                                     0x00, 0x74, 0x10, 0x8b, 0x80, 0xb0, 0x93, 0x30, 0x00, 0x39, 0xc8, 0x0f, 0x84,
                                     0x6f, 0xfd, 0xff, 0xff, 0xeb, 0x0e, 0x8b, 0x83, 0xf0, 0x23, 0x00, 0x00};
constexpr size_t   kSelectLoad    = sizeof(kSelectBytes) - 6; // (its place in them)
constexpr uint64_t kHeights       = 0x84849c0;                // u32 x5: the tiers' heights, one of the copies that a resize of tier 3 changes

struct Code {
	bool known  = false; // the executable that was analysed
	int  plan_h = 0;     // the height a plan starts it at (0: no plan)
};
// `image`: the mapped executable, `size` bytes.
inline Code ReadCode(const uint8_t* image, uint64_t size) {
	if (kSelect + sizeof(kSelectBytes) > size || kHeights + 5 * 4 > size || std::memcmp(image + kSelect, kSelectBytes, kSelectLoad) != 0) return {};
	const uint8_t* load = image + kSelect + kSelectLoad;
	if (std::memcmp(load, kSelectBytes + kSelectLoad, 6) == 0) return {true, 0};
	uint32_t tier = 0, height = 0;
	std::memcpy(&tier, load + 1, 4);
	if (load[0] != 0xb8 || load[5] != 0x90 || tier > 4) return {};
	std::memcpy(&height, image + kHeights + tier * 4, 4);
	return height > 0 && height <= 2160 ? Code {true, static_cast<int>(height)} : Code {};
}

struct Info {
	int  status = 0;      // 1 active; -1 Astro Bot of another version (the rows say so); 0 not this game
	bool ready  = false;  // the game's settings object exists
	int  tier   = -1;     // the tier in use (-1 unknown)
	bool held   = false;  // Kyty's flag and tier are in place
	int  kind = 0, value = 0; // the choice in effect (RenderResolution::Kind, its value)
	int  patched_h = 0;       // tier 3 resized to this height at start (0: its own 1872)
	int  plan_h    = 0;       // the height the start's plan fixes (0: no plan); no choice changes it during play
};

// After the executable is mapped and relocated (runtimeLinker.cpp); `base`/`size`: its mapping.
void Setup(uint64_t base, uint64_t size);
Info State();
// A choice now (RenderResolution::Kind, its value): Fixed holds a tier (a height no tier has in this run: nothing now,
// the next start resizes tier 3), anything else gives the game's own back.
void Request(int kind, int value);

} // namespace Loader::RenderFixedTier

#endif /* KYTY_LOADER_RENDER_FIXED_TIER_H_ */
