# Per-game defaults

The launcher merges `<TITLE ID>.json` after the global settings and before the player's own settings for that game,
so these are starting values the player can change in the game's settings.

`controllers` maps controls for one kind of controller (`steam`, `dualsense`, `xbox`, `usb-vvvv-pppp`), read by the
emulator itself: `"controllers": {"steam": {"LeftTrigger": "L2@128", "LeftPaddle1": "L2"}}`. Sources and targets are
the controller profile's (`src/libs/padProfiles.h`); the player's own mapping for the game in the Home menu wins.

| File | Game (version tested) | Defaults |
|---|---|---|
| PPSA26344.json | Ghost of Yōtei 02.002.000 | HLX FSR 4, Quality preset, 4K output, FSR 3 frame generation |
| PPSA21567.json | ASTRO BOT 01.018.000 (EU) | HLX FSR 4, Performance preset, FSR 3 frame generation |
| PPSA02712.json | Destruction AllStars | `KYTY_PLAYGO_UNKNOWN_IDS=0`: only the chunk ids PlayGo gives are valid. The dump has no chunk list, and the game asks one id at a time until one is refused; with every id valid it aborts at startup (#19) |
| PPSA07631.json | SAROS | `KYTY_NATIVE_GPU_KFD_FLUSH_ON_MAP=1` (queued compute work sees memory the game maps after queueing it; without it: GPU page faults, stalls, broken world geometry) and `KYTY_NATIVE_GPU_PS5_REGS=hqd,kfd_gds,shmem,align` (the default list plus DWORD alignment mode on the game's VMIDs: its buffer atomics at unaligned offsets halt the GPU otherwise; `KYTY_NATIVE_GPU_ATOMIC_ALIGN=1` patches the shaders instead, as a fallback). The flush costs frame time and is off for every other game. Steam Controller mapping (`controllers.steam`): its triggers have no resistance to stop a soft pull at, so L2 gives half the pull and the upper left back button (L4) the full pull; R4 = Cross, R5 = Circle, L5 = Triangle, the face buttons pressed most in a recorded run, so the right thumb stays on the stick |
| PPSA01341.json | Demon's Souls 01.007.000 | Scream assertion recovery on |
| PPSA03671.json | Marvel's Wolverine 01.001.005 | HLX FSR 4, Balanced preset (Fidelity 2176x1224, Performance 1408x792; with frame generation every preset renders Fidelity at most 1920x1080), 4K output, FSR 3 frame generation, `KYTY_AMM_APR_ORDER=0` (it reads a file into memory that it maps afterwards; with the read-before-map order the read and the map wait for each other and the game stops after its first frames, a black screen); `KYTY_NATIVE_GPU_POPS_SLEEP=64` (its primitive-ordered pixel shaders wait for each other in a loop that sleeps 0; on the BC-250 the waiting waves starve the ones they wait for and the GPU hangs a few minutes into play. 64 lets the older waves run; Mesa sleeps 0xffff there) |
| the open-world title's three regional files | a streaming open-world title 01.002.001 (AU/NZ tested; US/EU and JP ids) | HLX FSR 4, Performance preset (1920x1080 rendered, 4K out; Quality keeps the game's 2560x1440), FSR 3 frame generation, FIFO, native ray tracing, the streaming settings the beta fork tested (`env`). `env_16cpu` (applied only with 16 or more CPUs, an 8-core BC-250; 6-core boards keep Kyty's default): `KYTY_THREAD_LAYOUT=host`, the game's threads anywhere on CPUs 0-12, Kyty's own on 13-15 (dense-city dips 23-24 fps instead of 19-21 with no layout, 2026-12-10). Without the HLX files the game keeps its own TAA and size; the Performance preset here is for HLX only: with the game's TAA a preset applies only when the player picks one (`KYTY_UPSCALE_PRESET` in the env file or the menu file) |
