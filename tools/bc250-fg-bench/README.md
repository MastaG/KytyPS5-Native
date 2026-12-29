# The FSR 3 frame generator without a game

Replays the generator's inputs, dumped from a game (`KYTY_FRAMEGEN_DUMP`, `KYTY_FRAMEGEN_DUMP_AT`, `KYTY_FRAMEGEN_DUMP_FRAMES`: at least 3 in a
row), through this tree's FidelityFX: the GPU time of each pass and the generated pictures, 32-bit shaders against half precision in turns in
one process.

- `build.sh`: builds it in the toolchain image, into `_Build/fg-bench/`.
- `fg_bench <dump dir> <first n> <count> [--hdr 0|1] [--depth flags] [--loops n] [--out dir] [--same]`: on the BC-250, only with the box to itself
  (`kyty-queue`). `--depth`: 1 inverted, 2 to an infinite far plane, as the generator's log line says. `--same`: 32-bit on both sides, the noise.
- `compare.py <dump dir> <out dir> [--png]`: how far the two sides' pictures differ, and the 32-bit one from the game's own.
- `hud_paste.py <dump dir> <out dir> [<out dir of moves>]`, after `--same --hud-b still` (and `moves`): FSR 3's own HUD (side a) against the one that the emulator's
  HUD step (`framegen/hud`, the shaders as they are) puts on its picture without one (side b): how many pixels differ, by how much, and where elements moved.
  After `--same` alone it is the control: on the BC-250 FSR 3 differs from itself in patches of the scene, on the same frames (its scattered writes come in no fixed order).
- `up_bench <dump dir> <first n> <count> <render height> [--sharpen x] [--same] [--out dir]`: the same for Kyty's FSR 3.1 upscaler, 32-bit against half precision. The
  render-size colour is made of the dumped picture.
- `make_dump.py <dir>`: a made-up dump, to check on any Vulkan device that it all runs.
