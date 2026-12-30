// What of a game's pic2 is its logo, for Steam. pic2 is the layer that the PS5 draws over the key art: with the title's logo in
// most games, and a figure (PPSA03671), a whole picture (PPSA10112) or nothing in others. The rule is that of KytyLink's app
// (app/ui/backdrop.cpp, CutOut), so that a game has its logo in both or in neither: what is changed here is changed there too.

// Pixels of four bytes, not multiplied by alpha, as a canvas gives them.
export interface Pixels {
  width: number;
  height: number;
  data: Uint8ClampedArray;
}

const THERE = 24; // alpha from which on a pixel can be seen,
const SOLID = 200; // and from which on it is of a logo: haze and soft shadows are none, however wide they lie
const LEAST_WIDE = 0.05; // of the layer's width: less is a speck,
const MOST_SHAPE = 16; // and what is more than so many times as long as it is thick is a line
const MOST_OF_BOTH = 0.6; // of the layer's width and of its height: with more of both it is no logo
const LIGHT = 0.19; // luminance that can be read over dark key art,
const LEAST_LIGHT = 4; // and one in so many has to have it

const LINEAR = Array.from({ length: 256 }, (_, i) => (i / 255 <= 0.04045 ? i / 255 / 12.92 : ((i / 255 + 0.055) / 1.055) ** 2.4));

// Where the cut runs through something that can be seen, that becomes clear towards it, over so many pixels.
function soften(p: Pixels, over: number) {
  // `at`: the alpha of the pixel so far along this side, and so far from it.
  const side = (along: number, across: number, at: (i: number, d: number) => number) => {
    let seen = false;
    for (let i = 0; i < along && !seen; i++) seen = p.data[at(i, 0)] >= THERE;
    for (let d = 0; seen && d < Math.min(over, across); d++) {
      const t = (d + 0.5) / over;
      const share = t * t * (3 - 2 * t);
      for (let i = 0; i < along; i++) p.data[at(i, d)] = Math.floor(share * p.data[at(i, d)]);
    }
  };
  const alpha = (x: number, y: number) => (y * p.width + x) * 4 + 3;
  side(p.height, p.width, (i, d) => alpha(d, i));
  side(p.height, p.width, (i, d) => alpha(p.width - 1 - d, i));
  side(p.width, p.height, (i, d) => alpha(i, d));
  side(p.width, p.height, (i, d) => alpha(i, p.height - 1 - d));
}

// The logo with a little of what is around it; null when there is none in the layer, or only a dark one.
export function cutLogo(layer: Pixels): Pixels | null {
  const { width, height, data } = layer;
  let x0 = width, y0 = height, x1 = 0, y1 = 0; // x1 and y1: the first beyond it
  let there = 0, light = 0;
  for (let y = 0; y < height; y++)
    for (let x = 0, at = y * width * 4; x < width; x++, at += 4) {
      if (data[at + 3] < SOLID) continue;
      if (x < x0) x0 = x;
      if (x >= x1) x1 = x + 1;
      if (y < y0) y0 = y;
      y1 = y + 1;
      if ((x + y) % 4 === 0) {
        // some do
        there++;
        if (0.2126 * LINEAR[data[at]] + 0.7152 * LINEAR[data[at + 1]] + 0.0722 * LINEAR[data[at + 2]] >= LIGHT) light++;
      }
    }
  const w = x1 - x0, h = y1 - y0;
  if (w < 8 || h < 8 || w / width < LEAST_WIDE || Math.max(w, h) > MOST_SHAPE * Math.min(w, h)) return null;
  if ((w / width > MOST_OF_BOTH && h / height > MOST_OF_BOTH) || light === 0 || light * LEAST_LIGHT < there) return null;
  const around = Math.max(Math.trunc(w / 24), Math.trunc(h / 8), 4);
  const left = Math.max(x0 - around, 0), top = Math.max(y0 - around, 0);
  const wide = Math.min(x1 + around, width) - left, high = Math.min(y1 + around, height) - top;
  const cut: Pixels = { width: wide, height: high, data: new Uint8ClampedArray(wide * high * 4) };
  for (let y = 0; y < high; y++) {
    const from = ((top + y) * width + left) * 4;
    cut.data.set(data.subarray(from, from + wide * 4), y * wide * 4);
  }
  soften(cut, around);
  return cut;
}
