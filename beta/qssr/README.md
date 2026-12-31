# Known builds of the QSSR library

`known-builds.json` lists the builds of `libScePsmlMfsr2b.prx` that Kyty was tested with. Kyty takes the library out of a game of the player's
and runs its code, so a build that is not listed here is refused. No part of the library is in this repository. The emulator reads the file from
`qssr/` beside itself, else from `/usr/share/kytyps5-native/qssr/` (`src/graphics/picture/upscale/qssr/library.h`).

| Field | Meaning |
|---|---|
| `checksum` | SHA-256, 64 digits in lower case, over the module's ELF header (64 bytes), its program headers, and then each program header of type `PT_LOAD` or `PT_OS_RELRO` in their order: its address and its length in the file, 8 bytes each, little-endian, and its bytes. The SELF header is left out, for it is another one in each game |
| `build` | how the library names itself: `<four numbers with dots> build <number>`. A file with this text and another checksum is called changed or damaged, one with another text an unknown build |
| `rank` | 0 to 1000. Of several stored builds the one with the highest is used, and the lowest goes when there are more than three |
| `weights` | where the module has the numbers of its network: `at`, the address, and `bytes`, how many. Only `kyty_emulator --qssr-check` uses it, to say whether a context has a copy of them |
| `may_stay_unanswered` | import codes that may have no function behind them, because the build was seen to do without. Any other import without one refuses the load |

Kyty's copy is in `~/.local/share/KytyPS5-Native/qssr`, with a `state.json` beside it: what is known of each copy, why the last file found was not taken
(`refused`), and the run that uses it now or did not end in order (`in_use`: title id and when it began). The menus read their reasons from there.

A build is added after it has run on the BC-250. For one that is not listed Kyty's log has its build text and the first 12 digits of its checksum; the
whole checksum is calculated from one's own file, as above. `kyty_emulator --qssr-check` shows whether Kyty can run it; Kyty makes the same check by itself when a game starts and the copy has no yes yet.
