#ifndef KYTY_LOADER_RENDER_FIXED_TIER_H_
#define KYTY_LOADER_RENDER_FIXED_TIER_H_

#include <cstdint>

// The Render resolution rows' backend for Astro Bot 01.019.000 (PPSA21564; renderFixedTier.cpp): the game's own
// "Fixed Resolution" setting (its debug menu's) holds one of its render tiers against its dynamic resolution. Live: the
// game reads it every frame and rebuilds its targets on a change. Fixed only (its tiers 3840x2160, 3328x1872,
// 2432x1368: loader/renderResolution.h kTierHeights, live; the heights between them, kTierPatchHeights, by resizing
// tier 3 at start and holding it: from the next start); no Scale. Inactive unless the executable's bytes match what was
// analysed; nothing is written until a Fixed choice is made. KYTY_RENDER_FIXED_TIER=0 turns the backend off.
namespace Loader::RenderFixedTier {

struct Info {
	int  status = 0;      // 1 active; -1 Astro Bot of another version (the rows say so); 0 not this game
	bool ready  = false;  // the game's settings object exists
	int  tier   = -1;     // the tier in use (-1 unknown)
	bool held   = false;  // Kyty's flag and tier are in place
	int  kind = 0, value = 0; // the choice in effect (RenderResolution::Kind, its value)
	int  patched_h = 0;       // tier 3 resized to this height at start (0: its own 1872)
};

// After the executable is mapped and relocated (runtimeLinker.cpp); `base`/`size`: its mapping.
void Setup(uint64_t base, uint64_t size);
Info State();
// A choice now (RenderResolution::Kind, its value): Fixed holds a tier (a height no tier has in this run: nothing now,
// the next start resizes tier 3), anything else gives the game's own back.
void Request(int kind, int value);

} // namespace Loader::RenderFixedTier

#endif /* KYTY_LOADER_RENDER_FIXED_TIER_H_ */
