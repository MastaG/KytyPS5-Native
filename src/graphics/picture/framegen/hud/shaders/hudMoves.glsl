// What the shaders of the HUD that goes with the scene (hudElements.h) share: the buffer of the cells, the lists of elements, the constants. Kyty's code, GPL-2.
#extension GL_GOOGLE_include_directive : require

const uint kElements = 512; // Hud::kElements
const uint kMoving   = 32;  // Hud::kMoving: a bit each in a cell's word
const uint kNone     = 0xffffu;

// ---- One word a cell
// packed (by hudMap.comp): how many HUD pixels the cell has (7 bits), the sums of their columns and of their rows in it (9 each), which of its quarters have any (4), and:
const uint kVeiled = 1u << 29u; // each of them is the scene, darkened by about one factor
const uint kPasted = 1u << 30u; // here or in a cell beside it a pixel differs by more than the generator's own limit: it takes HUD from the real frame
const uint kHud    = 1u << 31u; // enough of them for a cell of an element
// label, once hudCells.comp is through: the cell's element (16 bits, kNone: none), kPasted, and kNumbered.
const uint kNumbered = 1u << 31u;

struct Element {
	uint  first;                    // its first cell, in the order of the picture
	uint  pixels, sum_x, sum_y;     // its HUD pixels, and the sums of their places
	uint  left, top, right, bottom; // the box round them, in quarters of cells; right and bottom are the first ones behind it
	uint  cells, veiled;            // those with HUD pixels, and the ones of them that are kVeiled
	uint  verdict;                  // hudSeek.comp's, hudMatch.comp's, then hudClaim.comp's
	uint  before;                   // the element of the frame before that it is, if it Fits
	float off;                      // how far its way is from the scene's, in pixels
	uint  slot;                     // of those that move, from 0; kNone: it does not
	vec2  way;                      // its place less the one it had in the frame before, in pixels
};

// Verdicts, counted in `counts` at these places (Hud::Counts).
const uint kStill = 0, kMoves = 1, kUnlike = 2, kAlike = 3, kEdge = 4, kLarge = 5, kVeil = 6, kMany = 7, kFits = 15;
const uint kPairs  = 8;  // pairs looked at
const uint kBroken = 9;  // those left as they are: there were too many elements, or a loop came to its bound
const uint kStray  = 10; // cells with HUD pixels, but too few

// What hudSeek.comp leaves for hudMatch.comp: the nearest to the scene's way of those of the frame before that may be this element. A key: that distance, in 16ths of
// a pixel, and the element's number.
const uint kTried = 4;
const uint kNoKey = 0xffffffffu;
struct Sought {
	uint key[kTried + 1]; // the nearest first; the last one is not looked at, but tells that there are more
	uint found;           // of the two below
	uint unused[2];
};
const uint  kStands = 1, kInRow = 2;  // one of them is so near to where this one is that it has not moved; its like stand beside it at equal distances
const float kStandsIn = 1.0 / 1280.0; // of the width: 3 pixels of 3840. A still one's mask changes with the scene behind it
uint  Key(float pixels, uint number) { return (uint(min(pixels, 65536.0) * 16.0 + 0.5) << 9u) | number; }
uint  NumberOf(uint key) { return key & 511u; }
float DistanceOf(uint key) { return float(key >> 9u) / 16.0; }

vec2 Place(Element e) { return vec2(float(e.sum_x), float(e.sum_y)) / float(max(e.pixels, 1)); }

layout(push_constant) uniform Pc { // Hud::Constants
	ivec2 size;        // of the pictures, in pixels
	ivec2 grid;        // in cells
	ivec2 motion_size; // the title's motion vectors in the guide buffer
	vec2  motion_way;  // pixels that what is there has gone since the frame before, a unit of the vector
	uint  motion;      // where they begin, and their row, in 4-byte words
	uint  motion_row;
	uint  cell;        // pixels a side: 4, 8 or 16
	uint  turn;        // which half of `shape` and `element` is this frame's; the other one is the frame before's
	uint  step;        // of a shader that has several
	float lo, hi;      // the generator's own limits for a pixel that is HUD
	uint  weigh;       // how the generator weighs one: 0 MAKO FG's (makoHudPaste.comp); 1, 2, 3: FSR 3's for sRGB, PQ and linear frames
	float peak;        // FSR 3's MaxLuminance
	float strong;      // the difference from which a pixel counts for an element
	float t;           // where between the two frames the generated picture is
} pc;

uint CellCount() { return uint(pc.grid.x) * uint(pc.grid.y); }
uint CellAt(ivec2 c) { return uint(c.y) * uint(pc.grid.x) + uint(c.x); }
bool InGrid(ivec2 c) { return all(greaterThanEqual(c, ivec2(0))) && all(lessThan(c, pc.grid)); }
