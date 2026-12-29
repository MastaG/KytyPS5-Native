#!/usr/bin/env python3
"""FSR 3's own paste of the HUD against the same formula on its finished picture without HUD, as graphics/picture/framegen/hud puts on what does not move.

hud_paste.py <dump dir> <out dir>     after fg_bench ... --same --bare-b --out <out dir>"""
import json, sys
from pathlib import Path
import numpy as np
sys.dont_write_bytecode = True
dump, out = Path(sys.argv[1]), Path(sys.argv[2])
lines = {e['n']: e for e in map(json.loads, (dump / 'fg-dump.jsonl').read_text().split('\n')[:-1])}
for f in sorted(out.glob('full-*.raw')):
    n = int(f.stem[5:]); e = lines[n]; bits = 10 if e['vk_format'] == 64 else 8; top = (1 << bits) - 1
    codes = lambda raw: np.stack([(np.frombuffer(raw, np.uint32, e['w'] * e['h']) >> (bits * c)) & top for c in range(3)], -1).astype(np.int64)
    part = lambda k: codes(np.fromfile(dump / f'fg-{n:03d}.bin', np.uint8, e['w'] * e['h'] * 4, offset=e['off'][k]).tobytes())
    own, bare_picture, real, bare = codes(f.read_bytes()), codes((out / f'half-{n:03d}.raw').read_bytes()), part(0), part(4)
    c = [x / top for x in (bare, real)]
    if bits == 10:
        p = [np.power(x, .0126833) for x in c]; c = [np.power(np.maximum(x - .835938, 0) / (18.8516 - 18.6875 * x), 6.27739) * 10 for x in p]
    else:
        c = [np.where(x < .04045, x / 12.92, np.power((x + .055) / 1.055, 2.4)) for x in c]
    most = np.maximum(*c); w = np.clip((1 - np.where(most > 0, np.minimum(*c) / np.maximum(most, 1e-30), 0)) / .1, 0, 1).max(-1)
    w = np.where((np.abs(bare - real) > .0015 * top).any(-1), w, 0)[:, None]
    put = np.rint(bare_picture * (1 - w) + real * w).astype(np.int64); d = np.abs(put - own).max(-1); hud = np.abs(bare - real).max(-1) >= 3
    print(f'{n:03d}: {int(hud.sum())} HUD pixels; {int((d > 0).sum())} of {d.size} pixels differ, {int((d > 1).sum())} by more than a step, the most {d.max()}; of the HUD {int((d[hud] > 0).sum())}, the most {d[hud].max() if hud.any() else 0}; '
          f'without HUD {int((np.abs(bare_picture - own).max(-1) > 0).sum())} differ')
