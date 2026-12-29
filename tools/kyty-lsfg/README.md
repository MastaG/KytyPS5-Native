# kyty-lsfg

`libkyty-lsfg.so` lets Kyty run LSFG 3, Lossless Scaling's frame generation, inside its presenter (menu: Frame generation, LSFG 3 (2x)). It is a small C
interface over the frame generation backend of [MAKO Renderer](https://github.com/eugeniosegala/MAKO), which continues the lsfg-vk v2 backend. Kyty loads it
with `dlopen` when LSFG is chosen, and runs without it. Kyty's side is `src/graphics/picture/framegen/lsfg/`.

License: GPL-3.0-or-later, as MAKO Renderer. It is built apart from the emulator and is not linked into it.

MAKO's backend normally makes a Vulkan device for itself. Here it gets Kyty's, with Kyty's queue (`shared_device.h` says why and how); its source is not changed.

## What you need

- Your own `Lossless.dll`, from Lossless Scaling on Steam. Kyty looks in `~/.local/share/Steam/steamapps/common/Lossless Scaling/`, then for
  `~/Lossless.dll`; `KYTY_FRAMEGEN_LSFG_DLL` names another. Nothing of Lossless Scaling comes with Kyty.
- MAKO Renderer's source, tag `render-v5.8.0`.

## Build

    git clone --branch render-v5.8.0 https://github.com/eugeniosegala/MAKO.git
    cmake -S tools/kyty-lsfg -B build-lsfg -G Ninja -DCMAKE_BUILD_TYPE=Release -DMAKO_SOURCE=$PWD/MAKO/engine
    cmake --build build-lsfg

Put `build-lsfg/libkyty-lsfg.so` beside `kyty_emulator` or into `~/.local/lib/kyty-lsfg/`, or name it in `KYTY_LSFG_LIB`.

## Settings

The Frame generation row turns it on and off during play. The rest are environment variables, which
`src/graphics/picture/control/lsfgSwitches.h` lists: the Performance model at a flow scale of 0.5 is the default,
`KYTY_FRAMEGEN_LSFG_PERF=0` takes the Quality model, `KYTY_FRAMEGEN_LSFG_FLOW` another flow scale from 0.25 to 1.
