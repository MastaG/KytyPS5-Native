# Kyty's own FSR 3.1

An upscaler as a server in this process: AMD FidelityFX's FSR 3.1.4 (3rdparty/fidelityfx, the SDK frame generation uses) on a thread and a Vulkan
device of its own, without Wine. It speaks the messages of the HLX helper (`upscale/wire.h`), so a frame's way to it and back is the helper's: the
images, which RADV exports as DMA-BUFs, are mapped for the game's rings by `upscale/sharedImages`, and the game waits at the same gate.
Unlike the rest of `upscale/` it needs Vulkan and FidelityFX, so CMake compiles it only with `KYTY_NATIVE_UPSCALER`: into the emulator, and into
`native_fsr3_bench` (`tests/NativeFsr3Bench.cpp`), which measures it on the board without a game.

| File | Holds |
|---|---|
| `host` | the thread: started by the session, waited for when it stops |
| `server` | one connection from its layout to its end: what is made when, and the steps of a frame |
| `connection` | the server's end of the socket; the other one is `upscale/helperLink` |
| `device`, `deviceFunctions.h` | its Vulkan instance, device and queue; the functions it uses |
| `shortage.h` | whether one of them met with too little memory: the server's answer to Kyty says so |
| `images` | the six images it shares with Kyty, the three it keeps for FidelityFX |
| `gpuJob` | one command buffer at a time: recorded, waited for, timed |
| `context` | FidelityFX's context and its call |
| `frameTimes` | what the frames cost, for the log and a file |
| `settings.h` | the switches (`control/fsr31Settings` reads them) |

Without Vulkan, tested in `tests/picture/fsr31*Tests.cpp`: `host`, `connection`, `frameTimes`, `deviceRules.h`, `frameRules.h`. The whole server, with
a made-up GPU that fails where it is told to: `tests/Fsr31ServerTests.cpp`.
