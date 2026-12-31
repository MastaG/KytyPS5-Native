#!/usr/bin/env python3
"""The generated pictures fg_bench wrote, half precision against 32-bit, and 32-bit against the picture the game's run made of the same inputs.

compare.py <dump dir> <out dir> [--png]     codes: steps of the frame's own format (10 or 8 bits a channel)"""
import json, sys
from pathlib import Path
import numpy as np
sys.dont_write_bytecode = True
dump, out = Path(sys.argv[1]), Path(sys.argv[2])
lines = {e['n']: e for e in map(json.loads, (dump / 'fg-dump.jsonl').read_text().split('\n')[:-1])}

def codes(raw, e):
    a = np.frombuffer(raw, np.uint32, e['w'] * e['h']).reshape(e['h'], e['w'])
    bits = 10 if e['vk_format'] == 64 else 8
    return np.stack([(a >> (bits * c)) & ((1 << bits) - 1) for c in range(3)], -1).astype(np.int32), bits

def line(name, a, b, bits):
    d = np.abs(a - b).max(-1)
    mse = np.mean((a - b).astype(np.float64) ** 2)
    psnr = 99.9 if mse == 0 else 10 * np.log10(((1 << bits) - 1) ** 2 / mse)
    print(f'{name}: PSNR {psnr:5.1f} dB, mean {np.abs(a - b).mean():.4f} codes of {bits} bits, pixels off by >0 {100 * np.mean(d > 0):.2f} %, >1 {100 * np.mean(d > 1):.3f} %, '
          f'>4 {100 * np.mean(d > 4):.4f} %, >16 {100 * np.mean(d > 16):.4f} %, largest {d.max()}')

for f in sorted(out.glob('full-*.raw')):
    n = int(f.stem[5:]); e = lines[n]
    full, bits = codes(f.read_bytes(), e)
    half, _ = codes((out / f'half-{n:03d}.raw').read_bytes(), e)
    with open(dump / f'fg-{n:03d}.bin', 'rb') as b:
        b.seek(e['off'][1]); game, _ = codes(b.read(e['w'] * e['h'] * 4), e)
    line(f'{n:03d} half against 32-bit ', half, full, bits)
    line(f'{n:03d} 32-bit against game  ', full, game, bits)
    if '--png' in sys.argv:
        from PIL import Image
        for name, p in (('full', full), ('half', half)):
            c = p[..., ::-1] if e['vk_format'] == 44 else p
            Image.fromarray((c >> (bits - 8)).astype(np.uint8)).save(out / f'{name}-{n:03d}.png')
