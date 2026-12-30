// The groups of the passes that run only where there is something for them (KYTY_FRAMEGEN_HUD_SKIP): moves.cpp sets them to none before a frame, the shaders fill them in
// with either way, and the GPU reads them as the arguments of an indirect dispatch. 32 bytes each: Mesa copies those of a compute queue that are not aligned to that.
struct Groups {
	uint x, y, z;
	uint n; // of_blocks: how many blocks there are; else nothing
	uint unused[4];
};
// Binding 0. The planes are a word a cell each, one after the other, and all begin behind the lists.
layout(std430, binding = 0) KYTY_HUD_ACCESS buffer Cells {
	Groups of_hud;      // all cells, if one of them has HUD: hudCells.comp's steps 0 to 3
	Groups of_cells;    // all cells, if one of them has HUD or takes any from the real frame: its step 4, and the first one of hudPut.comp
	Groups of_elements; // one each: hudSeek.comp and hudMatch.comp
	Groups of_claims;   // one for 64 of them: hudClaim.comp
	Groups of_blocks;   // hudPut.comp's pixels: those of the blocks that its first step has listed
	uint    count[2]; // elements found, by turn; more than kElements: the pair is left as it is
	uint    broken[2]; // a loop came to its bound in that frame: nothing is made of its elements
	vec2    scene_way; // the middle one of the title's vectors over the picture, in pixels
	uint    moving;    // elements that move
	uint    unused;
	uint    counts[16];
	uint    mover[32]; // the elements that move, by slot
	Element element[2 * 512];
	Sought  sought[512]; // of this frame's
	uint    word[];
};

uint ShapeAt(uint turn, uint c) { return turn * CellCount() + c; } // the brightness of the HUD pixels of the cell's quarters, 8 bits each
uint BlockAt(uint i) { return ShapeAt(pc.turn ^ 1u, i); } // hudPut.comp's list lies there: nobody reads the older frame's shape once the newest was looked at, and the next frame's goes over it
uint LabelAt(uint c) { return 2 * CellCount() + c; }
uint PackedAt(uint c) { return 3 * CellCount() + c; } // until hudPut.comp's first step: then the movers that touch the cell, a bit each
