// Binding 0. The planes are a word a cell each, one after the other, and all begin behind the lists.
layout(std430, binding = 0) KYTY_HUD_ACCESS buffer Cells {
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
uint LabelAt(uint c) { return 2 * CellCount() + c; }
uint PackedAt(uint c) { return 3 * CellCount() + c; } // until hudPut.comp's first step: then the movers that touch the cell, a bit each
