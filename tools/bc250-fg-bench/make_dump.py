#!/usr/bin/env python3
"""A made-up dump for fg_bench (a check that it runs, no picture to judge): make_dump.py <dir> [width height count]"""
import json, sys
from pathlib import Path
import numpy as np
d = Path(sys.argv[1]); d.mkdir(parents=True, exist_ok=True)
w, h, n = (int(x) for x in (sys.argv[2:5] or (640, 360, 3)))
gw, gh = w // 2, h // 2
rng = np.random.default_rng(1)
base = np.kron(rng.integers(100, 700, (h // 8 + 9, w // 8 + 9, 3), dtype=np.uint32), np.ones((8, 8, 1), dtype=np.uint32))
al = lambda b: (b + 255) & ~255
with open(d / 'fg-dump.jsonl', 'w') as f:
    for i in range(n):
        s = 6 * i
        c = base[s:s + h, s:s + w]
        c = (c[..., 0] | c[..., 1] << 10 | c[..., 2] << 20 | 3 << 30).astype(np.uint32)
        hud = c.copy(); hud[10:40, 10:200] = 0xffffffff
        depth = np.full((gh, gw), 0.01, np.float32); depth[gh // 3:gh // 2, gw // 3:gw // 2] = 0.05
        mv = np.zeros((gh, gw, 2), np.float16); mv[...] = 3.0
        parts = [hud.tobytes(), c.tobytes(), depth.tobytes(), mv.tobytes(), c.tobytes()]
        off, blob = [], b''
        for p in parts:
            off.append(len(blob)); blob += p + b'\0' * (al(len(p)) - len(p))
        (d / f'fg-{i:03d}.bin').write_bytes(blob)
        f.write(json.dumps(dict(n=i, w=w, h=h, vk_format=64, gw=gw, gh=gh, jitter=[0, 0], mv_scale=[1, 1], frame_ms=22.7, near=0.1, far=10000.0, fov=0.8, off=off, hudless=1)) + '\n')
