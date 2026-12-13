#ifndef KYTY_LOADER_RENDER_MODE_TABLE_H_
#define KYTY_LOADER_RENDER_MODE_TABLE_H_

#include <cstdint>

// The Render resolution rows' backend for games whose render size is fixed data written before they build their render
// targets (renderModeTable.cpp), at start only: a change in the Home menu applies at the next start.
// - Demon's Souls 01.007.000 (PPSA01341): its display-mode table (Performance 2560x1440 -> 4K, Cinematic native 4K).
// - Gran Turismo 7 01.710.000 (PPSA01317): the two immediates that size its render targets (3840x2160, checkerboard).
// Neither has dynamic resolution. Inactive unless the executable's bytes match what was analysed; nothing is written for
// Game or no choice. KYTY_RENDER_MODE_TABLE=0 turns the backend off.
namespace Loader::RenderModeTable {

enum class Game : int { None = 0, DemonsSouls = 1, Gt7 = 2 };

struct Info {
	int  status = 0;            // 1 this game (rows offered); -1 the game in another version (the rows say so); 0 not one of them
	Game game   = Game::None;
	int  base_h = 0;            // the size Scale is a percent of (Demon's Souls 1440: its Performance mode; GT7 2160)
	int  max_h  = 0;            // the largest height offered (2160)
	int  max_scale = 0;         // the largest Scale offered (Demon's Souls 150, GT7 100)
	int  width = 0, height = 0; // the render size written at this start (0: the game's own)
	bool every_mode = false;    // Demon's Souls, Fixed: the Cinematic mode (and the character creator) renders it too
	int  kind = 0, value = 0;   // the choice in effect at this start (RenderResolution::Kind, its value)
};

// After the executable is mapped and relocated, before the game runs (runtimeLinker.cpp); `base`/`size`: its mapping.
void Setup(uint64_t base, uint64_t size);
Info State();
// A choice for the next start (the menu file keeps it): nothing changes now.
void Request(int kind, int value);

} // namespace Loader::RenderModeTable

#endif /* KYTY_LOADER_RENDER_MODE_TABLE_H_ */
