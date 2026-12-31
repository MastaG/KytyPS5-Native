#ifndef KYTY_LOADER_RENDER_MODE_TABLE_H_
#define KYTY_LOADER_RENDER_MODE_TABLE_H_

#include <cstdint>

// The Render resolution rows' backend for games whose render size is fixed data written before they build their render
// targets (renderModeTable.cpp). In play a change needs the game to build them again: State().live says where Kyty can have it do that; elsewhere a change in
// the Home menu applies at the next start.
// - Demon's Souls 01.007.000 (PPSA01341): its display-mode table (Performance 2560x1440 -> 4K, Cinematic native 4K).
// - Gran Turismo 7 01.710.000 (PPSA01317): the two immediates that size its render targets (3840x2160, checkerboard).
// - A title whose PSSR route sets its render size (pssrUnlock.h, scale_code): the route has written it, and the rows are its. Nothing is written here then.
// Neither has dynamic resolution. Inactive unless the executable's bytes match what was analysed; nothing is written for
// Game or no choice. KYTY_RENDER_MODE_TABLE=0 turns the backend off, KYTY_RENDER_MODE_LIVE=0 the changes in play.
namespace Loader::RenderModeTable {

enum class Game : int { None = 0, DemonsSouls = 1, Gt7 = 2 };

struct Info {
	bool decided = false;       // Setup has run: until then the rest says nothing
	int  status = 0;            // 1 this game (rows offered); -1 the game in another version (the rows say so); 0 not one of them
	Game game   = Game::None;
	int  base_h = 0;            // the size Scale is a percent of (Demon's Souls 1440: its Performance mode; GT7 2160)
	int  max_h  = 0;            // the largest height offered (2160)
	int  game_h = 0;            // the size without a choice where a PSSR route sets it (0: as on a PS5)
	int  step   = 8;            // a Scale choice comes to a multiple of it
	int  max_scale = 0;         // the largest Scale offered (Demon's Souls 150, GT7 100)
	int  width = 0, height = 0; // the render size written at this start (0: the game's own)
	bool two_modes  = false;    // the game has a Performance and a Cinematic mode, each with a size of its own; else one size, whatever the mode
	bool every_mode = false;    // Demon's Souls, Fixed: the Cinematic mode (and the character creator) renders it too
	int  cin_width = 0, cin_height = 0; // Demon's Souls, Scale below 100 with KYTY_RENDER_SCALE_CINEMATIC=1: the Cinematic
	                                    // mode's own scaled size (0: Cinematic renders what every_mode says)
	int  kind = 0, value = 0;   // the choice in effect (RenderResolution::Kind, its value)
	bool live = false;          // a choice is applied in play
};

// After the executable is mapped and relocated, before the game runs (runtimeLinker.cpp); `base`/`size`: its mapping.
void Setup(uint64_t base, uint64_t size);
Info State();
// A choice. Live: applied by the game's own thread, the next time it comes to AtOutputStatus; the last one counts. Else nothing changes now (the menu file keeps
// it for the next start).
void Request(int kind, int value);
// The game asks for the display's state (sceVideoOutGetOutputStatus), and goes on at `return_address`. True: a choice is in effect since the last call, and State()
// has its sizes.
bool AtOutputStatus(uint64_t return_address);

} // namespace Loader::RenderModeTable

#endif /* KYTY_LOADER_RENDER_MODE_TABLE_H_ */
