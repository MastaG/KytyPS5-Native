# The path of a picture

From the game's frame to the one on screen: which frame it is, its upscaling, the frames made between, and who may have the memory for it.

| Folder | Holds | May include |
|---|---|---|
| `base/` | log lines, clock, ids, reasons | nothing of the others |
| `gpu/`, `memory/` | guest reads, own buffers, command words; what is free and what fits | `base/` |
| `ledger/` | which frame a flip shows | the above |
| `upscale/`, `framegen/` | the two stages; neither knows the other, a game, a menu or an environment variable | the above |
| `adapters/` | how a game asks for upscaling: PSSR, FSR 3, its own TAA | the above |
| `titles/` | facts of one executable, from data | the above |
| `control/` | the player's settings, environment switches, status and reasons | all |

Rules, checked by `picture_rules_tests` (what still breaks them is listed in `tests/picture-rules-known.txt`, and that list only shrinks):

1. An include points to its own or a lower row.
2. `getenv` only in `control/`.
3. No title id in code. What a title needs is data; what several titles need is a feature.
4. At most 800 lines a file, 120 a function.
5. State lives in an object with an owner, not in globals. (Not checked: read for it.)
6. A decision has a test that needs no GPU, no game and no helper program.

Threads. RECORD translates or scans the game's commands; MARK reports the GPU's end marks; PRESENT shows pictures; each stage has one thread of its own.
RECORD, MARK and PRESENT never wait, allocate GPU memory, read files or start programs. Nobody calls out of a module while holding its lock.
