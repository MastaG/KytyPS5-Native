#!/usr/bin/env python3
"""FSR 3's own HUD against the one that the emulator's HUD step (graphics/picture/framegen/hud) puts on FSR 3's picture without one, on dumped frames.

hud_paste.py <dump dir> <out dir> [<out dir of moves>]
  after fg_bench ... --same --hud-b still --out <out dir>: every pixel should be as FSR 3 has it, or a step beside it where the HUD is mixed with the scene (FSR 3 mixes
  before it rounds, the step after that)
  and fg_bench ... --same --hud-b moves --out <out dir of moves>: where that one differs from the first, in blocks of 64 x 64 pixels: the elements that moved, alone"""
import json, sys
from pathlib import Path
import numpy as np
sys.dont_write_bytecode = True
dump, out, moves = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]) if len(sys.argv) > 3 else None
lines = {e['n']: e for e in map(json.loads, (dump / 'fg-dump.jsonl').read_text().split('\n')[:-1])}
for f in sorted(out.glob('full-*.raw')):
    n = int(f.stem[5:]); e = lines[n]; bits = 10 if e['vk_format'] == 64 else 8; top = (1 << bits) - 1
    codes = lambda raw: np.stack([(np.frombuffer(raw, np.uint32, e['w'] * e['h']) >> (bits * c)) & top for c in range(3)], -1).astype(np.int32)
    part = lambda k: codes(np.fromfile(dump / f'fg-{n:03d}.bin', np.uint8, e['w'] * e['h'] * 4, offset=e['off'][k]).tobytes())
    own, put, real, bare = codes(f.read_bytes()), codes((out / f'half-{n:03d}.raw').read_bytes()), part(0), part(4)
    d = np.abs(put - own).max(-1); hud = np.abs(bare - real).max(-1) >= 3; whole = hud & (np.abs(own - real).max(-1) == 0)
    print(f'{n:03d}: {int((d > 0).sum())} of {d.size} pixels differ, {int((d > 1).sum())} by more than a step, the most {d.max()}; of the {int(hud.sum())} HUD pixels {int((d[hud] > 0).sum())}, '
          f'of the {int(whole.sum())} that FSR 3 takes whole from the real frame {int((d[whole] > 0).sum())}')
    if moves is None: continue
    m = (np.abs(codes((moves / f'half-{n:03d}.raw').read_bytes()) - put).max(-1) > 0).reshape(e['h'], e['w']); ys, xs = np.nonzero(m)
    blocks = sorted({(int(x) // 64 * 64, int(y) // 64 * 64) for x, y in zip(xs, ys)})
    print(f'     with elements that move {int(m.sum())} pixels otherwise, in {len(blocks)} blocks (x, y): {blocks[:24]}')
