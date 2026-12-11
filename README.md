# KytyPS5-Native, BC-250 consolidation branch (`dev`)

A consolidated branch of KytyPS5-Native for the AMD BC-250 (the board with the PS5's APU, GPU gfx1013), built on
MastaG's BC-250 fork (`MastaG/KytyPS5-Native`, branch `bc250`). It adds superkeka's `dev` work, ports from the
original KytyPS5 upstream and from KytyPS5 / superkeka/KytyPS5-Native pull requests, pieces of the HelixSR fork, and
fixes and diagnostics of its own.

Repository: `git.positron.app/Etisare/KytyPS5-Native`, branches `dev`, `integrate-dev`, `upstream-ports`,
`pr-ports`, `hlx-ports`.

> Unaffiliated with Sony Interactive Entertainment or PlayStation. No games, firmware, keys or saves are included.
> Use only game files you obtained legally.

This README is for people who build Kyty themselves on a BC-250, and for developers who cherry-pick from this
branch. End-user packaging (AppImage, `--doctor`, `--install-helper`, Steam shortcuts) is MastaG's and is
documented in his repositories; it is not repeated here.

Contents: [Principles](#principles) · [Branches](#branches) · [Requirements](#requirements) ·
[Building](#building) · [Installing](#installing-the-binary) · [Tested titles](#tested-titles) ·
[Diagnostics](#diagnostics) · [Content rules](#content-rules) · [Contributing](#contributing-and-cherry-picking) ·
[Switch reference](#switch-reference) · [Always-on changes](#always-on-changes) · [Credits](#credits) ·
[License](#license)

## Principles

- **New behaviour is opt-in.** A change that alters behaviour for every title goes in behind an environment switch,
  off by default, until it has been checked on all tested titles. Unset switches give the parent's behaviour; the
  commit message says where that is not exactly so. Exceptions are listed in
  [Always-on changes](#always-on-changes), each with its reason (upstream code taken as is, correctness fixes,
  video-only changes, two user decisions).
- **Caches and buffers are bounded.** A cache or retained buffer gets a size bound and an eviction rule in the same
  commit (examples: the flatten buffer, the TakeComposite shader map, the APR host-fd cache, the black box event
  directories).
- **Self-contained commit messages.** Each commit says purpose or symptom, cause, design, switches and defaults,
  cost (off and on), tests and measurements, dependencies, what is not covered, and credits. A commit can be
  cherry-picked with its message as the only documentation.
- **Measured claims only.** Unmeasured effects are marked as such in the commit messages and in this README.

## Branches

All five are published; they are merged, never rebased.

| Branch | Head | Contents |
|---|---|---|
| `integrate-dev` | `cb64966ad` | Merge of `bc250-fixes` (this fork's earlier fixes), `mastag/bc250` and superkeka's `dev` (with work by txjc, joyel24, capnclaww180, moi952), then this fork's commits on top: AvPlayer decoding and memory, pad follow and Controllers page, trackpad split, glibc mmap threshold switch, hang dump readouts, guest wait table, W write watch, stall black box step 1, and cherry-picks from MastaG. |
| `upstream-ports` | `3efe19be2` | 37 commits from the original KytyPS5 upstream (nmzik and others), base `cb232154f`. Each carries the upstream hash and an "Adapted for KytyPS5-Native" note. |
| `pr-ports` | `d9ed4556c` | Ports of KytyPS5 and superkeka/KytyPS5-Native pull requests, each followed by a commit that puts it behind a switch where it changes behaviour, plus four review fixes. Base `cb232154f`. |
| `hlx-ports` | `bb4cfa0cf` | HelixSR fork pieces (dmorazasanchez/KytyPS5-Native---BC-250-HelixSR-): keep-TAA shader hashes (addigaz, PR #9) with an HDR list and capture log, and three frame-generation memory cuts (David). Base `cb232154f`. |
| `dev` | `5fe22bd5f` | `integrate-dev` + merges of `upstream-ports` (`3522f7dc8`), `pr-ports` (`32fa6fed6`), `hlx-ports` (`cc5f61203`) + 12 cherry-picks from MastaG's `bc250` + follow-ups that put picked behaviour behind switches + review fixes (native_mutex signal guard, AMPR races, a cache bound). |

The merge commits list, per branch, what is switched, what is always on and how conflicts were resolved. The
first-parent history of `dev` after `integrate-dev` reads as a changelog: `git log --first-parent integrate-dev..dev`.

## Sources

Commits taken from other repositories keep their author; git's `(cherry picked from commit ...)` line gives the hash
in the source repository, which this table names. From 2026-12-10 on, each such commit also carries a
`Source: <repository> (branch, commit, PR)` line.

| Source repository | Branch / PR | Taken as | Commits here |
|---|---|---|---|
| [MastaG/KytyPS5-Native](https://github.com/MastaG/KytyPS5-Native) | `bc250` up to `0deaa17d` (2026-12-08) | merged into `integrate-dev` | the BC-250 base |
| [superkeka/KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native) | `dev` up to `aee64fcb` | merged into `integrate-dev` | txjc, joyel24, capnclaww180, moi952 and others |
| MastaG/KytyPS5-Native | `bc250` | 5 cherry-picks in `integrate-dev` (`2ae6e13e`..`cb232154`) | HLX preset level, Decky helper, PPSA26344 `VA_DEFER=0`, `KFD_FLUSH_ON_MAP=3` removal, APR 512-fd cache |
| MastaG/KytyPS5-Native | `bc250` | 12 cherry-picks in `dev` | `2338e9ca0`←`d9d7a8ef0`, `0b3b81229`←`45e6cd01c`, `6c2649089`←`702aa262a`, `f2e8d6697`←`f065bfdac`, `32e8fb33f`←`a2bfcbcdd`, `c6f32c3f2`←`65bde51d4`, `816b288e1`←`239b9d0cb`, `87c39662a`←`469f70b84` (Teo; itself MastaG's pick of `7fac0a29`, origin not checked), `5f445fe7e`←`ac299552c` (from superkeka/KytyPS5-Native#66, txjc), `c4ff6f568`←`8bcc56d60`, `95f18858b`←`084f2a0d9`, `cc3e83032`←`e3a67aaf4` (superkeka `ecdcf1e4`) |
| [KytyPS5/KytyPS5](https://github.com/KytyPS5/KytyPS5) | `main` (as of `d3e32515`, 2026-12-02) | branch `upstream-ports`, 37 commits | nmzik (32), Ettore (3), DIMITRIS, lordra9-svg; each with the upstream hash and an "Adapted for KytyPS5-Native" note |
| KytyPS5/KytyPS5 | PR #2615 | `pr-ports` `9c8616430` (Artyom Zabroda) | GPU thread runs queued host commands while waiting for a flip slot |
| KytyPS5/KytyPS5 | PR #2395 | `pr-ports` `f24006189` (Oguzhan Ozdemir) | retry guest accesses during a mapping replacement |
| KytyPS5/KytyPS5 | PR #2667 | `pr-ports` `f484c1b14` (Omix01) | Posix cancel type setter |
| KytyPS5/KytyPS5 | PR #2578 | `pr-ports` `4775c40d0` (lordra9-svg) | Posix solosched attribute setter |
| KytyPS5/KytyPS5 | PR #2452 | `pr-ports` `30bb0ecd6` (yasaiiko) | guest getenv/setenv |
| KytyPS5/KytyPS5 | PR #2726 | `pr-ports` `c808fa2b6` | KernelDebugOutText export |
| KytyPS5/KytyPS5 | PR #2129 | `pr-ports` `31602f98c`, `05d9b3f53` (NevesHenry) | getpeername, sceNetGetpeername |
| KytyPS5/KytyPS5 | PR #2139 | `pr-ports` `f8970e35d`, `b93c17dcd`, `ba8e0faec` (QW1CKS) | sceHttp2AbortRequest |
| KytyPS5/KytyPS5 | PR #2729 | `pr-ports` `0a85b8ae3` (Hector Mödinger S.) | CheckReachability trailing-slash paths |
| KytyPS5/KytyPS5 | `main` `75026cbe` | `pr-ports` `bbeede549` (nmzik) | synchronous AudioOut2 push waits for a free entry |
| superkeka/KytyPS5-Native | PR #39 | `pr-ports` `df6b52c1d` (moi952) | video-out buffer keeps its DCC state |
| superkeka/KytyPS5-Native | PR #62 | `pr-ports` `195723de5` (Teo) | gfx ring fairness: priority, REWIND release, stream slicing |
| superkeka/KytyPS5-Native | PR #67 | `pr-ports` `34af26c79` (Teo) | CreatedHandles cache, PickSlot cursor, translator scratch reuse |
| superkeka/KytyPS5-Native | PR #68 | `pr-ports` `ca0c24b04` (Teo) | lockless eventFlag/semaphore fast paths, single AMPR poller |
| superkeka/KytyPS5-Native | PR #72 (as MastaG's `237820e7b`) | `pr-ports` `7dc3c08df` | savedata trace |
| [dmorazasanchez/KytyPS5-Native---BC-250-HelixSR-](https://github.com/dmorazasanchez/KytyPS5-Native---BC-250-HelixSR-) | PR #9 (addigaz) | `hlx-ports` `8043056fa`, `e6c35bfbf` (hand port) | keep-TAA shader hashes |
| dmorazasanchez/KytyPS5-Native---BC-250-HelixSR- | commit `4ef35f53` (David) | `hlx-ports` `e9cffcf64`, `4c50fe86e`, `2d2e427cb` (partial port) | frame-generation memory cuts |

Each port in `pr-ports` is followed by an erewego commit that puts it behind a switch or fixes a review finding; those
commits name the PR in their message.

## Requirements

- **An AMD BC-250** with MastaG's CachyOS kernel and packages:
  [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250). Kernel parameters, BIOS VRAM setting, the
  `kyty-lodhw` GPU helper, the clock governor and the GTT size are documented there and in the README of
  [MastaG/KytyPS5-Native](https://github.com/MastaG/KytyPS5-Native) (branch `bc250`); this branch needs the same.
  The smoke runs below used kernel `7.3.8-1.487`.
- **Mesa RADV** for presentation and the Vulkan fallback.
- **DWORD alignment mode** (only for titles whose env sets `KYTY_NATIVE_GPU_PS5_REGS=...,align`; the SAROS title
  default does): `align` makes the KFD process ask the kernel for `SH_MEM_CONFIG` DWORD alignment on its VMIDs, so
  buffer atomics at unaligned offsets do not halt their waves. Kernel side: MastaG's patch
  `0041-bc250-kfd-align-dword` (`0040` in the RC set). Kyty uses it when
  `/sys/module/amdgpu/parameters/bc250_kfd_align_dword` exists (the patch's parameter, on by default); the gfx VMID
  is set through `AMDGPU_VM_OP_BC250_ALIGN` where the kernel has it. On older kernels `kyty-lodhw` writes the
  registers instead (after each KFD queue is created; a GPU reset undoes the gfx VMID's until the next start). The
  shader-patch alternative is `KYTY_NATIVE_GPU_ATOMIC_ALIGN=1`.
- **Build tools** (as the build host's `archlinux:latest` container installs them): `base-devel clang lld cmake ninja
  git glslang python nasm yasm pkgconf libx11 libxext libxrandr libxcursor libxi libxfixes libxss libxtst
  libxkbcommon wayland wayland-protocols libdecor mesa alsa-lib libpulse pipewire jack2 libusb hidapi vulkan-headers
  vulkan-icd-loader`. Kernel UAPI headers: the CI builds against kernel 7.3's (`kfd_ioctl.h` 1.18 and later); the
  KFD memory-policy call also compiles against older headers (`c6f32c3f2`).

## Building

### Emulator

```sh
git clone https://git.positron.app/Etisare/KytyPS5-Native.git
cd KytyPS5-Native
git checkout dev
git submodule update --init --recursive

CFLAGS="-march=x86-64-v3 -mtune=znver2" CXXFLAGS="-march=x86-64-v3 -mtune=znver2" \
cmake -S . -B _Build/linux-no-qt -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DKYTY_BUILD_LAUNCHER=OFF -DKYTY_NATIVE_UPSCALER=ON \
  -DSDL_PIPEWIRE=OFF -DSDL_JACK=OFF
cmake --build _Build/linux-no-qt --target kyty_emulator --parallel
```

If you wrap the build in a script, check its log for `error:` and `FAILED` and the binary's hash, not only the
script's exit status.

- `-DKYTY_NATIVE_UPSCALER=ON` builds the native upscaler and FSR 3 frame generation (as MastaG's AppImage and
  package do). `-march=x86-64-v3 -mtune=znver2` targets the BC-250's Zen 2 CPU.
- `-DSDL_PIPEWIRE=OFF -DSDL_JACK=OFF`: with SDL's PipeWire backend one title was killed at start (SDL lowers the
  real-time limit); the test board's builds leave both out.
- A Release build is linked with `--strip-all` unless `-DKYTY_KEEP_SYMBOLS=ON` (see
  [symbols](#stripped-binary-and-split-symbols)). The link writes an lld map,
  `_Build/linux-no-qt/kyty_emulator_<compiler>_<linker>.map`.
- The inherited GitHub workflow (`.github/workflows/build.yml`) builds MastaG's and superkeka's branches; whether
  it runs on git.positron.app is not verified. Build locally.

### Unit tests

The test set run for `dev` (target names; each builds an executable of the same name under `_Build/linux-no-qt`):

```sh
TESTS="native_gpu_shader_patcher_tests native_gpu_shader_scan_tests native_gpu_mapping_index_tests
  native_gpu_mapping_sync_tests native_gpu_gem_backing_tests native_gpu_pm4_translator_tests
  native_gpu_hudless_display_tests native_gpu_watch_tests native_gpu_jobs_ahead_tests native_gpu_acb_null_gate_tests
  native_gpu_integer_patcher_tests native_gpu_atomic_patcher_tests native_gpu_float_patcher_tests
  acm_conv_reverb_tests virtual_memory_allocation_tests pad_haptics_tests video_out_vrr_tests
  controller_settings_tests pad_follow_tests
  audio_out2_port_tests libc_environment_tests http2_abort_request_tests save_data_transaction_tests
  event_flag_tests semaphore_tests net_resolver_tests guest_signal_dispatch_block_tests"
cmake --build _Build/linux-no-qt --target $TESTS --parallel -- -k 0
for t in $TESTS; do f=$(find _Build/linux-no-qt -maxdepth 3 -type f -name "$t" | head -1); "$f"; echo "RC=$? $t"; done
```

Switches are read once per process, so tests of opt-in paths run the same binary again with the switch set:

```sh
KYTY_ACM_ASYNC=1 acm_conv_reverb_tests
KYTY_NATIVE_GPU_STREAM_SLICE=1 KYTY_NATIVE_GPU_REWIND_RELEASE=1 native_gpu_pm4_translator_tests
KYTY_AUDIO2_PUSH_WAIT_SLOT=1 audio_out2_port_tests
KYTY_SYNC_FASTPATH=1 event_flag_tests;  KYTY_SYNC_FASTPATH=1 semaphore_tests
KYTY_NET_OFFLINE_ISOLATE=1 net_resolver_tests
```

`ctest --test-dir _Build/linux-no-qt` runs the registered tests (including `event_queue_lifetime_wake_all`, which
sets `KYTY_EQUEUE_WAKE_ALL=1`). Known: `kernel_file_system_tests` does not compile on this branch (before the port
series as well).

The keep-TAA profile parser test is standalone (not in CMake):

```sh
mkdir -p _Build/profile-tests/scratch
clang++ -std=c++20 -fno-exceptions -Isrc -I3rdparty/nlohmann_json/include \
  experiments/auto-upscaler/tests/keep_taa_profile_test.cpp -o _Build/profile-tests/keep_taa_profile_test
_Build/profile-tests/keep_taa_profile_test beta/title-profiles/PPSA38500-01.002.001-4a8b2d1dc72d.json _Build/profile-tests/scratch
```

### Patcher tests

The atomic-alignment shader patcher is tested standalone, without a GPU:

```sh
mkdir -p _Build/instruction-tests
S="src/graphics/native_gpu/shaderIntegerPatcher.cpp src/graphics/native_gpu/shaderPatcher.cpp src/graphics/native_gpu/shaderScan.cpp"
for t in NativeGpuAtomicPatcherTests NativeGpuAtomicInlineTests; do
  clang++ -std=c++20 -O2 -Isrc tests/$t.cpp $S -o _Build/instruction-tests/$t && _Build/instruction-tests/$t
done
```

`tools/bc250-native-probe/run_native_patch_tests.sh` runs these plus the integer, float and atomic hardware probes
on the BC-250 itself (synthetic shaders only; it refuses while a game runs). Run the patcher tests after any split
or merge that touches `src/graphics/native_gpu/shader*Patcher*`.

### Stripped binary and split symbols

Crash and hang addresses can only be named with symbols from the very link that produced the deployed binary. Build
with symbols, split them off, deploy the stripped copy, keep the `.debug` and the map:

```sh
cmake -S . -B _Build/linux-no-qt -DKYTY_KEEP_SYMBOLS=ON
cmake --build _Build/linux-no-qt --target kyty_emulator --parallel
cd _Build/linux-no-qt
objcopy --only-keep-debug kyty_emulator kyty_emulator.debug
cp kyty_emulator kyty_emulator.stripped && strip --strip-all kyty_emulator.stripped
readelf -n kyty_emulator kyty_emulator.stripped kyty_emulator.debug | grep 'Build ID'   # all three must match
readelf -S kyty_emulator.stripped | grep -c '\.symtab'                                   # must be 0
sha256sum kyty_emulator.stripped
```

- Deploy `kyty_emulator.stripped`. Archive `kyty_emulator.debug`, `kyty_emulator_*.map`, `readelf -p .comment`
  (toolchain), the commit and any uncommitted diff, keyed by sha256 and GNU build-id (for gdb:
  `.build-id/<first two hex digits>/<rest>.debug`). Build-ids of 8 and 20 bytes both occur.
- A rebuild later does not reproduce the same binary when the toolchain moved (a rolling container updates it on
  every build); the archive is the only symbol source for a deployed build.
- Release flags carry no DWARF: the `.debug` holds `.symtab` only, so lookups give function names, not source lines.
  `.eh_frame` stays in the stripped binary, so backtraces unwind without the `.debug`.
- Set `KYTY_KEEP_SYMBOLS` back to `OFF` afterwards if the same build directory also makes plain builds.

## Installing the binary

These steps replace the emulator in a MastaG-style install, where the AppImage copies its program to
`~/.local/share/KytyPS5-Native/appimage/` (the CachyOS package installs elsewhere; adapt the path).

```sh
D=~/.local/share/KytyPS5-Native/appimage
pgrep -x kyty_emulator && echo "a game is running: stop it first"
cp kyty_emulator.stripped "$D/kyty_emulator.new"
sha256sum kyty_emulator.stripped "$D/kyty_emulator.new"          # must match
cp -p "$D/kyty_emulator" "$D/kyty_emulator.pre-<reason>"           # backup
mv "$D/kyty_emulator.new" "$D/kyty_emulator"
```

- The AppImage copies its own program over this directory whenever its version differs from `$D/VERSION`, so
  starting a different AppImage version replaces the binary again.
- Games started from Steam shortcuts or the launcher go through `kytyps5-run.sh` next to the binary, which applies
  the per-title settings below. `KYTY_LAUNCHER_DIRECT=1` (launcher) or running `kyty_emulator` directly skips them.

**Per-title env files**: `~/.config/KytyPS5-Native/env/<TITLE_ID>`, one `KEY=value` per line, `#` starts a
comment, surrounding spaces are stripped. Example:

```sh
# ~/.config/KytyPS5-Native/env/PPSA07631
KYTY_NATIVE_GPU_PS5_REGS=hqd,kfd_gds,shmem,align
KYTY_MALLOC_MMAP_THRESHOLD=256K
```

Order of precedence in `kytyps5-run.sh`: env file, then the in-game menu's saved choices
(`~/.config/KytyPS5-Native/menu/<TITLE_ID>`), then `title-defaults/<TITLE_ID>.json` (`beta/title-defaults/` in
the tree; its `env` block, and `env_framegen` when frame generation is on). A variable set earlier is not
overwritten. Keep a backup of an env file before a diagnostic change (`<TITLE_ID>.bak-<reason>`) and remove
diagnostic switches afterwards: several of them cost memory or time (see the reference).

## Tested titles

Smoke runs of 2026-12-10 on the BC-250 test board: build `5b0c78ab` = `dev` at `e818e565f`, kernel
`7.3.8-1.487`, one run of 120 s per title, no button presses, the board's own per-title env files (which turn on
some opt-in switches, for example `KYTY_FLIP_AHEAD=1` in six of seven). Figures are the median and 99th percentile
of the flip interval over the last 40 s. The control is the same script on 2026-12-08 with the build before the
port merges (`4dc1cfc5`).

| Title ID | Title | Save | Ended | Median / p99 (ms) | Control 12-08 | Note |
|---|---|---|---|---|---|---|
| PPSA21564 | ASTRO BOT | empty | ran 120 s | 16.6 / 19.0 | 16.7 / 18.4 | title screen in both |
| PPSA01317 | Gran Turismo 7 | empty | ran 120 s | 16.7 / 17.2 | 16.7 / 17.3 | |
| PPSA07631 | SAROS | empty | ran 120 s | 17.0 / 19.0 | 17.2 / 21.7 | language screen: not comparable |
| PPSA38500 | GTA VI | user | ran 120 s | 28.9 / 33.8 | 26.6 / 27.3 | not reproduced in an A/B right after: 26.7 / 27.4 in both runs of this build, 26.4 / 37.7 for the previous build (n = 2 vs 1) |
| PPSA01341 | Demon's Souls | user | ran 120 s | 16.7 / 19.3 | 16.7 / 19.7 | one log "error" line: the Scream assertion recovery start-up notice |
| PPSA26344 | Ghost of Yōtei | user | ran 120 s | 33.4 / 36.2 | 33.3 / 39.6 | 30 fps flip rate cap saved in the in-game menu |
| PPSA03671 | Marvel's Wolverine | user | ran 120 s | 16.7 / 18.5 | 19.6 / 71.3 | |

- Every run ran its full 120 s with no gfx stall, ring timeout, RCU stall, page fault, OOM kill or sched_ext event
  (emulator log and kernel log).
- These are short smoke runs, n = 1 per title: they show that each title starts and runs on this build, not that it
  is faster or slower than another build, and they say nothing about long sessions or other parts of a game.
- The head of `dev` (`5fe22bd5f`) adds the always-on native_mutex signal guard and three AMPR changes behind switches
  on top of the smoke build; it is deployed on the test board and has had one 120 s smoke run so far (PPSA03671,
  median 16.7 ms, p99 68.5 ms, no kernel event); the other titles have not run it yet.
- Known open issue: SAROS stops with a gfx stall (exit 70) while loading from an empty save, after the "SAROS will
  automatically suspend your cycle" notice, in about 1 of 4 starts; cause not found (the W write watch and black box
  below were built for it).

## Diagnostics

All of these are off by default. A run's end is read from the logs, not from how it looked: check the emulator log
and the kernel log for `gfx stall`, `ring ... timeout`, `rcu: INFO`, `oom-killer` and `sched_ext`, in that order.
The native watchdog (`KYTY_NATIVE_GPU_WATCH`, on unless `0` or `log`) stops a title at a gfx stall with exit code 70.

**Hang dump** (`KYTY_NATIVE_GPU_HANG_DUMP=<dir>`). The native backend keeps each ring's unfinished submissions; at a
ring timeout or gfx stall it writes into `<dir>`:

| File | Content |
|---|---|
| `slot<N>_seq<S>[_done].bin` | translated IB of each unfinished submission per slot (slot 0 = gfx), plus recent finished ones of compute slots |
| `kfd_waits.txt` | every memory `WAIT_REG_MEM` of the two oldest unfinished submissions of each compute slot: address, reference, mask, the value the CPU reads, `UNMET` marks, GPU page state, the 32 dwords around the first unmet wait |
| `unmet_labels.txt` | up to 6 unmet label addresses, one per line, for an external hook |
| `irq.txt` | title interrupts delivered, by path and guest queue: count, last context id, ms before the dump |
| `cpshadow.bin`, `cpshadow.txt` | CP shadowing state as the hang left it |

Cost: the kept submissions stay in memory (up to about 125 MB seen in a SAROS session). The directory is not made
per event: use a fresh one per run, or events mix. `docs/native-gpu-hang-debugging.md` covers rings, registers,
breadcrumbs and waves.

**W write watch** (`KYTY_NATIVE_GPU_WWATCH=1`, `KYTY_NATIVE_GPU_WWATCH_FILE=<path>`; `0b8ed3190`). Built for the
SAROS load stall: on one release shape (graphics-queue `RELEASE_MEM`, data 1, interrupt, context id 0) it arms
hardware write breakpoints (perf, two per thread) on the label 0x20 above, and records every CPU store to it, every
translated packet that writes it, each title interrupt delivered and each graphics event a thread takes. Output:
`wwatch-<pid>.txt` in `~/.local/share/KytyPS5-Native/logs/`, one block per watch with a verdict ("1 written by tid N
at title+0x..."), and at a stop the state of the interrupt threads and the guest wait chain. Refused with
`KYTY_CMD_TRAP` or `KYTY_CMD_PROBE` (same debug registers). Raises `RLIMIT_NOFILE` to 65536. Frame-time cost not
measured.

**Guest wait table** (same switch, `e81e45c0f`). Each guest thread's current wait (kind, object, guest caller, start
time) in a 1024-slot static table, and the owner, lock count and waiter count of a guest mutex read through
`/proc/self/mem`; the W watch flush prints the chain mutex, owner, what the owner waits on. `KYTY_LONG_WAITS=<ms>`
logs waits longer than that when they end (also the newly wrapped condition re-lock, timed lock, rwlock and join).

**Stall black box** (`KYTY_BLACKBOX=1`; `cb64966ad`; design: [docs/blackbox-design.md](docs/blackbox-design.md)). The
emulator gathers no evidence itself. At the watchdog's gfx stall, and only when an outside agent has armed the
process, it writes a manifest, triggers the agent and holds still for a bounded time while the agent captures the
process and the GPU; then the stop runs as without the switch.

- Protocol (run directory `/dev/shm/kyty-bb`, mode 0700): the agent creates `armed-<pid>`; at a stall the emulator
  makes `<KYTY_BLACKBOX_DIR>/<pid>-<n>-<YYYYmmdd-HHMMSS>/`, writes `manifest.txt`, writes that path into
  `trigger-<pid>`, polls for `done-<pid>` every 10 ms until the hold ends, removes both and logs one line. Hold =
  min(`KYTY_BLACKBOX_HOLD_MS` (3000), 4000, time to the watchdog's deadline minus 3500 ms); at most 4 events per
  process; the emulator prunes the event directory to the newest 20. During the hold it only opens, writes,
  renames, sleeps and reads clocks (no fork or exec).
- `manifest.txt` (key=value): `version reason pid mono boottime build_id exe_base exe_bias title_code module=<name>
  <base> <size> label=<addr> <expected> <current> <what> hang_dump wwatch gpu_deadline_mono amdgpu_timeout_mono
  hold_ms hold_end_mono`. Numbers other than pid, hold_ms and version are hex without `0x`.
- `KYTY_BLACKBOX_COREFILTER=1` writes `0x31` to `/proc/self/coredump_filter` at start, so guest memory (a shared
  memfd mapping) stays out of a core: a core then holds the host heap only.
- Box-side scripts in `tools/bc250-runs/blackbox/` (copies of what runs on the test board): `kyty-blackbox.sh` (the
  agent: arms `kyty_emulator` pids; at a trigger, process lane (`/proc` per task, then one gdb batch: backtraces,
  registers, stacks, optionally a core) and GPU lane (debugfs, ring pointers, the manifest's labels through umr,
  no wave halt) under hard timeouts, then `SIGCONT` and `done-<pid>`; keeps at most 5 event directories and 10 GB),
  `kyty-snap <pid>` (the same capture by hand, no hold), `kyty-run-manifest.sh` (binary, kernel, env diff, loggers
  of a run), `blackbox-test*.sh` with `blackbox-test-dummy.py` (agent tests without a game) and
  `blackbox-dryrun.sh` (calls helpers that are not in this repository). They need gdb, umr and passwordless
  `sudo -n`.
- Status: agent tests pass; a dry run (3 manual snaps on SAROS) took 1.8-2.1 s per snap and left no task stopped.
  Not tested: a hold at a real stall, and the frame-time cost of the switch. Only the gfx stall holds; ring
  timeouts, GPU faults, signals and exit do not.

**Symbolising an address.** The emulator is a PIE whose first `PT_LOAD` is at address 0, so `exe_base` from the
manifest (or the first `kyty_emulator` line of `/proc/<pid>/maps`) equals its load bias, and

```sh
vma=$(printf '0x%x' $(( 0x<address> - 0x<exe_base> )))
addr2line -f -C -e kyty_emulator.debug "$vma"                     # function name (no line numbers, see above)
gdb -iex 'set debuginfod enabled off' -iex 'set debug-file-directory <symbol archive>' kyty_emulator.stripped -c <core>
```

Use the `.debug` whose build-id equals the manifest's `build_id`. Title code has no symbols: express it as
`module+offset` from the manifest's `module=` lines (title code is anonymous memory, so `/proc/<pid>/maps` cannot
name it).

## Content rules

- Use only game dumps you obtained legally from your own copies. Do not attach games, keys, saves or firmware to
  issues or commits.
- No leaked SDK material in code, comments, tests or tools.
- Frame generation code is in the tree (MastaG's and the beta fork's); no title default turns it on (`32e8fb33f`).

## Contributing and cherry-picking

- **One fix per commit.** Subject `area: what changes` (`native_gpu:`, `ampr:`, `kernel:`, `avplayer:`, ...). The body
  covers, as they apply: Symptom or Purpose; Cause; Design or Change; Switches with defaults and how they are read
  (once or live); Cost off and on, measured or "not measured"; Tests and measurements with n, build and title;
  Depends on (commit hashes); Not covered; Credit.
- **Ports** are cherry-picked with `-x` and keep their original author; the "Adapted for KytyPS5-Native" paragraph
  says what differs from the source and which switch gates it. Follow-up commits that only add a switch name the
  commit they gate.
- **Authors.** This fork's own commits are authored by erewego. Co-authors are named in `Co-Authored-By` trailers
  (many commits carry one for the AI assistant they were written with). Credit the author and commit or PR of any
  work you reuse.
- **New behaviour off by default**; a cache or retained buffer gets a bound and eviction in the same commit. If a
  change cannot be switched, say so in its message.
- **Published branches are merged, not rebased.** After a merge or split, build the result and run the unit and
  patcher tests before pushing.
- To take one feature: `git log --first-parent integrate-dev..dev` and the three port branches list each commit;
  the "Depends on" lines give the order. Example: the black box needs `32e1ac883` (hang dump readout) and `0b8ed3190`
  (W watch), which needs `e81e45c0f` (wait table).

## Switch reference

Switches of this branch: those it adds on top of `mastag/bc250`, those its ports bring, and the older ones its title
defaults and diagnostics rely on. Each name and default was checked against the source at `5fe22bd5f`. The tree has
about 450 `KYTY_*` names in all; MastaG's line documents its own in `docs/BC250-CHANGES.md`, and every switch has a
comment where it is read. "Once": read at the first use, a later change has no effect; "live": re-read at run time.
Defaults of `1`-style switches: unset or any other value is off unless stated.

### Kernel, threads, sync

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_THREAD_LAYOUT` | `1` | PS5 CPU layout: Kyty's threads on host CPUs 13-15, title threads on their masks; `0` off (`host`: see `pthread.cpp`) | superkeka `e1503946` (integrate-dev) | default for every title (superkeka's); Saros, GTA VI, Wolverine series showed no frame-time difference |
| `KYTY_THREAD_RT=1` | off | real-time priorities for guest threads | superkeka `611075af` | 1 of 3 Wolverine runs with it froze (RCU stall, then OOM), 0 of 6 without |
| `KYTY_SYNC_FASTPATH=1` | off | lockless event flag wait and semaphore signal/wait while no thread is queued | superkeka#68 (txjc06, Teo) via MastaG `cfe7ad12`; pr-ports `ca0c24b04`, `e9eec7275`, `6e4b5eb5d` | not run on a title |
| `KYTY_EQUEUE_WAKE_ALL=1` | off | AddEvent/TriggerEvent wake every waiter of an event queue | nmzik `db7035c3`; upstream-ports `5e6c9315f` | on the SAROS stall's wait path; not run on a title |
| `KYTY_POSIX_SETCANCELTYPE=1` | off | registers Posix `pthread_setcanceltype`; the host thread stays deferred | KytyPS5#2667 (Omix01); pr-ports `f484c1b14`, `08919d122` | none of the 7 tested titles imports it |
| `KYTY_LIBC_GUEST_GETENV=1` | off | HLE `getenv`/`setenv` on a guest-only environment | KytyPS5#2452 (yasaiiko); pr-ports `30bb0ecd6`, `a229781a9` | takes the import from a title's own `libc.prx` |
| `KYTY_REACHABILITY_DIR_SLASH=1` | off | `sceKernelCheckReachability` reports an existing directory path ending in `/` as ENOENT | KytyPS5#2729 (Hector Mödinger S.); pr-ports `0a85b8ae3`, `4606b3e99` | not verified against hardware |
| `KYTY_MEM_TRANSIENT_RETRY=1` | off | a guest fault during a MAP_FIXED replacement waits and retries | KytyPS5#2395 (Oguzhan Ozdemir, from TheCruZ); pr-ports `f24006189`, `22dfb9706` | not run with it on |
| `KYTY_MALLOC_MMAP_THRESHOLD=<n>[K\|M]` | unset | fixes glibc's mmap threshold (4 KiB-32 MiB), trim threshold 128 KiB, before any thread | integrate-dev `f64089f31` | SAROS: 20-70 MiB freed memory kept instead of 433 MiB after 20 min (n=1 each); one mmap/munmap per large block |

### GPU and command stream

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_NATIVE_GPU_PS5_REGS=<list>` | `hqd,kfd_gds,shmem` in native mode | PS5 register settings; `align` adds SH_MEM_CONFIG DWORD alignment (see Requirements) | `654710868` (align) | title default SAROS: `hqd,kfd_gds,shmem,align` |
| `KYTY_NATIVE_GPU_ATOMIC_ALIGN=1\|2` | off | buffer atomics at unaligned offsets get an aligned offset in front of the atomic (`2`: through stubs) | `d2680f970`, `3ef8590d8` | fallback to `align` |
| `KYTY_NATIVE_GPU_POPS_SLEEP=<n>` | `0` | lengthens `s_sleep 0` in primitive-ordered pixel shader wait loops (max 0xffff) | `00fe68de8` | title default Wolverine `64` (GPU hang a few minutes in otherwise); 4 runs up to 2 h without a stall; other values untested |
| `KYTY_NATIVE_GPU_KFD_FLUSH_ON_MAP=1\|2` | `0` | after a mapping change, also invalidate KFD VMIDs (`1` while KFD work is queued, `2` always) | `574751b08`; `=3` removed (MastaG, `306156200`) | costs frame time; title default SAROS `1` |
| `KYTY_NATIVE_GPU_SPIN_PACER=skip` | off | leave out a title's GPU spin-pacer dispatch | beta fork `a98e07fc` (David) | title default Wolverine |
| `KYTY_NATIVE_GPU_VA_DEFER` | on | mapping calls do not wait for page-table updates; KFD submissions do; `0` waits in the call | beta fork, via MastaG `e3bde508` | title default Ghost of Yōtei `0` (`061f41e78`: stutter and wait timeouts with it on) |
| `KYTY_NATIVE_GPU_TYPED_BASES` | on | indirect draws keep the title's bases; `0` gives superkeka's form (`bf88f348`) | integrate-dev | `0` not measured |
| `KYTY_NATIVE_GPU_PACK_RESTORE=1` | off, once (on in the beta fork) | a preamble writes each run of adjacent restored registers (context, SH of one shader type, UCONFIG but `VGT_PRIMITIVE_TYPE`/`VGT_INDEX_TYPE`) with one SET packet; same registers, values and order, two dwords less per register that joins a run | beta fork (dmorazasanchez `08b86013e`) | not measured; at most ~20 dwords a flip in the open-world title (11 restore SETs, 1 preamble), ~280 in Saros (154 SETs, 14 preambles) |
| `KYTY_NATIVE_GPU_TYPED_BASE_ELISION=1` | off, once (on in the beta fork) | a typed SET_BASE (put before an indirect draw or dispatch with `KYTY_NATIVE_GPU_TYPED_BASES` on) is left out when the DCB's own emitted stream proves the CP holds that base: same segment, every packet since the last SET_BASE as written and one that leaves the base alone; any other packet, predication, COND_EXEC, a segment cut, a rewind or resume, a new submission or an inserted pass drops the proof. Per-flip counts with the shadow statistics | beta fork (dmorazasanchez `08b86013e`) | nothing to leave out with `KYTY_NATIVE_GPU_TYPED_BASES=0` (our title envs); 4 dwords per base left out; not measured |
| `KYTY_NATIVE_GPU_LABEL_AHEAD=1` | off | labels a wait follows run as written | superkeka `cde861cd` | the mechanism of an earlier GT7 freeze |
| `KYTY_NATIVE_GPU_RELEASE_ACKED=1` | off | retired buffers released without a new flush | txjc `c955d5b0` | |
| `KYTY_FLIP_AHEAD=1` | off, once | queue a flip's copy from the pipeline worker right behind its frame | superkeka `aee64fcb`, `5163fbeb`; one reader since `b8998840f` | the worker waits up to 8 ms per flip; effect not measured |
| `KYTY_NATIVE_GPU_EXPORT_EXPLICIT_SYNC=1` | off, once (on in the beta fork) | exported GTT buffers (display buffers the presenter imports as dma-bufs; every block with `KYTY_NATIVE_GPU_ALWAYS_VALID=0`) are created with `AMDGPU_GEM_CREATE_EXPLICIT_SYNC`, like the VRAM scan-out buffer: no implicit fence between the native CS and the presenter in either direction | beta fork (dmorazasanchez `08b86013e`) | ignored with `KYTY_FLIP_AHEAD=1`; no effect with KFD memory; risk: a torn or stale image if the presenter's copy and the title's next write to the buffer are not ordered by the flip's EOP; not measured (6x150 s vs control with `FLIP_TRACE=gpu`, present_ms / interval p99, plus a look for tearing) |
| `KYTY_VBLANK_LEAD_MS=<ms>` | `0` | vblank lead to the display | superkeka `5f3fbcaf` | 6 in superkeka's dev |
| `KYTY_VBLANK_HIGH_RATE=always` | off, once | an output rate of 119 Hz or more (configured, or the display's without `--vblank-frequency`) gives 120 vblanks a second to every title, as before `c5951f068`; without it only a title that set a non-default output mode (`sceVideoOutConfigureOutput`, the 119.88 Hz mode) gets them, the others 60 | `c5951f068` | for a title that paces itself on vblanks without asking for the mode, `always` makes it run too fast (Demon's Souls' intro video at about twice the speed); not measured otherwise |
| `KYTY_NATIVE_GPU_CTX_PRIORITY=low\|very_low` | normal | DRM context priority of the native submitter | superkeka#62 (txjc06, Teo); pr-ports `195723de5`, `736d6adbd` | not run |
| `KYTY_NATIVE_GPU_STREAM_SLICE=1` | off | slices open gfx streams at chunk boundaries (`_DW` 20480, `_WORK` 240, `_MS` 4) | same | with stream re-head / live flush / slot release untested |
| `KYTY_NATIVE_GPU_REWIND_RELEASE=1` | off | ends the open stream before inlining sleeps on a REWIND wait | same | `KYTY_NATIVE_GPU_REWIND_STREAM` (live, 1) and `_REWIND_POLL_US` (live, 2000) keep our defaults |
| `KYTY_NATIVE_GPU_HANDLES_CACHE=1` | off | CreatedHandles returns the last list while nothing changed | superkeka#67 (txjc06, Teo); pr-ports `34af26c79`, `a95809def` | correctness rests on every residency change bumping a generation |
| `KYTY_NATIVE_GPU_PICK_CURSOR=1` | off | PickSlot scans from a rotating cursor | same | |
| `KYTY_GPU_DRAIN_IN_SUBMIT_WAIT=1` | off | the GPU thread runs queued host commands while it waits for a flip-queue slot | KytyPS5#2615 (Artyom Zabroda); pr-ports `9c8616430` | 1 ms poll while waiting |
| `KYTY_VO_KEEP_DCC=1` | off | a video-out buffer registered again as the same surface keeps its DCC state | superkeka#39 (moi952); pr-ports `df6b52c1d`, `79617a17f` | Ghost of Yōtei noise after a mode change; not reproduced here |
| `KYTY_AGC_EVENT_DATA_PACKED=1` | off | interrupt event data is `(context_id << 16) \| event_id` | nmzik `8adeaa1e`; upstream-ports `1e8a65496` | on the SAROS stall's interrupt path |

### Memory, AMPR, PlayGo

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_AMPR_CROSS_WAKE=1` | off, once | a worker waiting on the other engine wakes when that engine moves, not at its 100 us poll | superkeka `ecdcf1e4` via MastaG `e3a67aaf4`; dev `cc3e83032`, `277d8753c`, `5086cd165` | not run on a title |
| `KYTY_AMPR_SINGLE_POLLER=1` | off | one waiting AMPR worker polls, the others sleep | superkeka#68 via MastaG `cfe7ad12`; pr-ports | replaces MastaG's `KYTY_APR_ONE_POLLER` |
| `KYTY_AMPR_OWNER_LOOKUP=1` | off | AMM submissions resolved to the command buffer that owns the buffer | nmzik `91bc5e2e`; upstream-ports `3efe19be2` | not run on a title |
| `KYTY_APR_DIRECT=1` | off | APR reads with O_DIRECT through an aligned per-thread buffer | superkeka `ecdcf1e4`; dev `cc3e83032` | bypasses `KYTY_APR_VIA_ALIAS` (logged once, `5fe22bd5f`) |
| `KYTY_AMM_STATS=1` | off | AMM map commands by kind every 10 s | same; `d507d2577` | |
| `KYTY_AMM_RESIDENT_PACK=1`, `KYTY_AMM_DEMOTE=1`, `KYTY_AMM_VA_BATCH=1` | off | AMM GTT reclamation, demotion of unused blocks, VA batching | txjc `c955d5b0` | on by default in superkeka's dev |
| `KYTY_AMM_WINMAP` | on | AMM direct memory in the extended guest range is mapped through `DRM_IOCTL_AMDGPU_BC250_WINMAP` windows: CPU and GPU page-table changes of a mapping call go to the kernel as one batch each, instead of mmap + mremap + munmap and one GEM_VA per piece; `2` GPU side only, `0` off. Needs the BC-250 kernel with the window map (linux-cachyos-bc250 patches 0043/0044) and the GEM backing; on any other kernel it logs `[amm-winmap] off: QUERY failed` once and maps as before | amm-winmap | measured on GTA VI only, n=1 per pair: allocate-prt 232.8 to 83.5 us (v1 module), 119.8 to 74.4 us (v3 one-job); driving, mapping time ~360 to ~150 ms/s; other titles not run |
| `KYTY_AMM_APR_ORDER` | on | maps and reads of overlapping ranges wait for each other in queue order; `0` off | superkeka `c78e0e8d` | title default Wolverine `0` (MastaG; black screen otherwise) |
| `KYTY_PLAYGO_UNKNOWN_IDS` | `1` | without a chunk list every chunk id is installed; `0` only the default number | MastaG `95f18858b` | for a title that counts chunks by asking |
| `KYTY_PLAYGO_HACK=1` | off | same as `--playgo-hack` | MastaG `6abab486c` | |

### Audio

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_AUDIO2_PUSH_WAIT_SLOT=1` | off | a synchronous AudioOut2 push returns only with a free queue entry | KytyPS5#1872 (NeySlim, landed by nmzik); pr-ports `bbeede549` | |
| `KYTY_ACM_ASYNC=1` | off | ACM batch jobs run on a thread of their own | superkeka `ad07b31b` | |

### Video (AvPlayer)

These act only while a title plays a video; the defaults are on (see [Always-on changes](#always-on-changes)).

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_AVPLAYER_THREADS=<n>` | `4` | video decoder threads; `0` or `1`: FFmpeg's single thread | `fd31a1cf4`, `7256a2021` | SAROS 4K 60 fps video kept up with 4 (falls 11 s behind with 1); resident memory 917 vs 757 MiB during it (n=1) |
| `KYTY_AVPLAYER_THREAD_PRIO=normal` | idle | decoder threads at the opener's priority instead of SCHED_IDLE | `7256a2021` | under sched_ext, idle is only the lowest weight |
| `KYTY_AVPLAYER_DROP=0` | on | late frames are dropped and the decoder skips frames until on time | `139787354` | not measured on seeks, loops, HEVC |
| `KYTY_AVPLAYER_CONVERT=sws` | direct | yuv420p (and full-range yuvj420p) frames go straight into the guest NV12 buffer; `sws` = old path | `e7b951782`, `2faba4084` | byte-identical in tests; page faults ~10k/s vs 85k/s |
| `KYTY_AVPLAYER_TRIM=0` | on | `malloc_trim(0)` after a video stops | `af8e183a1` | 1.3-10.9 ms per trim, holds glibc's arena locks |
| `KYTY_AVPLAYER_STATS=0` | on | one statistics line per video | `c283dba67` | |

### Input

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_PAD_FOLLOW=connect\|input` | off | player 1 follows the controller in use (`KYTY_PAD_FOLLOW_IDLE_MS`, 2000) | `0faf5bf86` | not run in a game |
| `KYTY_PAD_TRACKPADS=split\|single` | `split` | a pad with two trackpads splits the touch pad left/right | `0f6b4ddae` | default on by the maintainer's decision; not yet tried with a Steam Controller |
| `KYTY_DUALSENSE_BT_HAPTICS=0` | haptics on | a Bluetooth DualSense skips the HD-haptics stream | capnclaww180 `77d2eb7c` | |

### Upscaler, keep-TAA, frame generation

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_UPSCALER_KEEP_TAA_HASHES=1` | off, once | keep the title's TAA for 0.12 s while a post shader on the profile's `upscale_composite.keep_taa_shader_hashes` runs; hashes on `upscale_composite.hdr.keep_taa_shader_hashes` only while the HDR final pass is in use | addigaz (HelixSR fork PR #9) `8043056fa`, `e6c35bfbf`; hlx-ports `88b751be9`, `8d853d01b`, `b5ae61f75` | GTA VI profile lists 5 hashes, no HDR list yet; focus-view fps not measured (PR: kept TAA 30 -> 18 fps) |
| `KYTY_UPSCALER_KEEP_TAA_LOG=1` | off | logs each distinct shader hash at the keep-TAA hooks (`keep_taa_candidate`, bound 1024) | hlx-ports `bb4cfa0cf` | not run in a game |
| `KYTY_UPSCALER_COMPOSITE_KEEP_TAA=1` | off | keep the title's TAA every frame on the composite route | beta fork, via MastaG `e3bde508` | |
| `KYTY_HLX_BACKEND=vulkan` (or `KYTYPS5_HLX_BACKEND`) | D3D12 | HLX DLSS (`KYTY_UPSCALER=hlx_dlss_e`) through helixsr.dll's own Vulkan entry points (`NVSDK_NGX_VULKAN_*`), no vkd3d-proton; falls back to D3D12 when the DLL has no Vulkan kernels. HLX FSR 4 stays on D3D12 | dmorazasanchez v0.1.5 `b1fdfcc` (beta/hlx-helper) | helper only (`hlx_vulkan.cpp`); measured on GTA VI only |
| `KYTY_FRAMEGEN_TRIM_CAL_PLANES=1` | off | calibration planes only while calibrating | David `4ef35f53` (cut a); hlx-ports `e9cffcf64` | about 45 MiB GTT computed, not measured |
| `KYTY_FRAMEGEN_MV_CHECK_CHAIN=1` | off | motion-vector check's small frame blitted from `flow_color` | David `4ef35f53` (cut e); hlx-ports `2d2e427cb` | not bit-identical; not built or run at the commit |
| `KYTY_UPSCALE_PRESET=quality\|balanced\|performance` (env file `~/.config/KytyPS5-Native/env/PPSA38500`, or a line in the menu file `~/.config/KytyPS5-Native/menu/PPSA38500`) | unset: the game's own 2560x1440 | PPSA38500 01.002.001 (sha256 `4a8b2d1dc72d`, and its two regional ids): the run script applies the profile's render preset at boot with the game's own TAA too, not only with HLX: quality 2560x1440 (the game's 0.667), balanced 2304x1296 (0.6), performance 1920x1080 (0.5). A preset from title-defaults applies with HLX only. The 1080p/720p resolution cheats are left out for such a start (they patch the same code) | run script; cheat skip from the beta fork (dmorazasanchez `08b86013e`) | boot only: a change applies at the next start; `KYTY_RENDER_PRESET_PLAYER=1` is set by the run script, not by hand; no game run with the game's TAA at a preset yet |
| `KYTY_LIVE_RENDER_SCALE=menu` (or `<scale>[;<seconds>=<scale>]...`, e.g. `0.6666667;90=0.5`) | menu for PPSA38500 (title default), else off; `0` off | PPSA38500 01.002.001 (checked by its bytes; other titles and versions: no effect): the render scale changes while the game runs, through the title's own graphics reset. `menu`: the backend of the Home menu's Render resolution rows (`KYTY_RENDER_RESOLUTION`, next row) with the game's own TAA; a number: that scale at start, then a scale at each step | gta-live-scale `69e336aae`, render-scale-rows, render-resolution-rows | 2 runs with steps (2026-12-11); not checked with HLX or above 2560x1440 |
| `KYTY_RENDER_RESOLUTION=game\|scale:<N>\|fixed:<H>` (the menu file `~/.config/KytyPS5-Native/menu/<title id>`, written by the Home menu's and the Decky plugin's Render resolution rows; the env file's line wins) | no line: the title default, as before | Game: what the game renders on a PS5. Scale: N percent (50-100; 115/150 where the memory plan takes it) of the game's own size in its current graphics mode. Fixed: a render height (2160, 1800, 1656, 1440, 1296, 1080, 720; Wolverine its table's, 1872 .. 936; Astro Bot 2160, 1872, 1368) in every mode. GTA VI 01.002.001 with `KYTY_LIVE_RENDER_SCALE=menu` and its own TAA: live, and the scale it starts with (up to 2560x1440 at 4K unless the ultra-quality patch raised the budget; with HLX the render preset decides and the line is not applied). Ghost of Yotei 02.002.000 (its mapped table): the level override, an upper limit (the mode clamps it); Scale finds the mode's best level by asking for level 0 for a few frames; live with its own FSR3 at the 4K output, else at the next start; over the title-default preset. Wolverine 01.001.005 (checked by its bytes: the DRS controller's flag test and the resolution table; another version: the rows say not available): the game's own fixed path holds one step of its table (3840x2160 .. 1664x936) against its DRS, live with any upscaler, re-applied every 500 ms if the game changes it; Fixed takes the current mode's nearest height not above H (the rows offer the mode's heights), Scale the step nearest to N % of the mode's best; Game gives the step back; `KYTY_RENDER_STEP_TABLE=0` turns this backend off. Demon's Souls 01.007.000 (checked by its bytes: the display-mode table; another version: the rows say not available): at start only, the game's own display-mode table gets the size before the game builds its render targets (no dynamic resolution); Scale is N % of the Performance mode's 1440 (to a multiple of 8; Cinematic keeps native 4K), Fixed renders H in the Performance and the Cinematic mode (and the character creator); the output stays 3840x2160; `KYTY_RENDER_MODE_TABLE=0` turns this backend off. Gran Turismo 7 01.710.000 (checked by its bytes: the two render-size immediates; the same backend and switch): at start only, its render targets get WxH instead of 3840x2160 (checkerboard: W/2 x H a frame); Scale N % of 2160, Fixed H, up to 2160 (above is the game's 8K path); the output stays 3840x2160. Saros 01.005.002 (checked by its bytes: two cvar registrations; another version: the rows say not available): live, Unreal Engine's dynamic-resolution bounds (r.DynamicRes.Min/MaxScreenPercentage, the PS5 profile's 41.666 / 60 % of 3840x2160) are written once the game has set them and re-applied every 500 ms if changed; Fixed H: max = H / 2160, min = the game's or less (an upper limit); Scale N: both times N %; Game gives the game's back; `KYTY_RENDER_DRS_BOUNDS=0` turns this backend off, `KYTY_RENDER_DRS_LOCK=1` (diagnostic) sets min = max. Astro Bot 01.019.000 (checked by its bytes: the per-frame tier selection; another version: the rows say not available): live, the game's own Fixed Resolution setting holds one of its render tiers against its dynamic resolution: Fixed 2160, 1872 or 1368 (the PS5's gameplay cap; another H: the largest tier not above it); no Scale; Game gives the game's setting back; `KYTY_RENDER_FIXED_TIER=0` turns this backend off. Other titles: no effect (their render preset row stays) | render-resolution-rows | unit tests only; Wolverine: the fixed path itself held a step on the box (1 run, sel 1, 1440p output), the backend not run on the BC-250; Demon's Souls: not run on the box (the game's TAA ratios other than 1.0 and 1.5 are untried); Saros, Astro Bot, GT7: not run on the box (GT7: whether its 4K composite stretches a smaller scene is open) |

### Network and savedata

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_NET_OFFLINE_ISOLATE=1` | off, once | while the network is configured as not connected: external DNS fails, wildcard binds narrowed to 127.0.0.1, non-loopback connect/send fail, no host network info | Teo (KytyPS5-Native `7fac0a29`) via MastaG `469f70b84`; dev `87c39662a`, `e1c2e0b9b` | which titles need or tolerate it: unknown |
| `KYTY_LOG_SAVEDATA=1` | off | traces mounts, prepares, commits, cancels, unmounts | MastaG (superkeka#72); pr-ports `7dc3c08df` | |

### Logging

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_LOG_DEBUG_OUT=1` | off | registers `KernelDebugOutText`, printed to stderr | KytyPS5#2726 (Ekt0re); pr-ports `c808fa2b6`, `157187e33` | a stalled stderr reader blocks the guest thread |
| `KYTY_LOG_STREAMING_TIMING=1` | `0`, live | streaming and flip-ahead wait statistics in `logs/live.log` every 5 s | MastaG `702aa262` | |
| `KYTY_LOG_VQUERY_MAX=<n>` | `64` | VirtualQuery results logged | MastaG `95f18858b` | |
| `KYTY_LOG_AMM=1` | off | every AMM command as the engine runs it | superkeka `d5d67fde` | |

### Diagnostics

| Switch | Default | Effect | From | Note |
|---|---|---|---|---|
| `KYTY_NATIVE_GPU_HANG_DUMP=<dir>` | off | hang dump (above); readouts added in `32e1ac883` | superkeka `1c8bf021` | keeps submissions in memory (~125 MB seen) |
| `KYTY_NATIVE_GPU_WWATCH=1` | off, once | W write watch and guest wait table | `0b8ed3190`, `e81e45c0f` | ~200 perf descriptors, 1.7 MB ring; frame-time cost not measured |
| `KYTY_NATIVE_GPU_WWATCH_FILE=<path>` | `logs/wwatch-<pid>.txt` | output file | `0b8ed3190` | |
| `KYTY_LONG_WAITS=<ms>` | off | logs guest waits longer than this when they end | superkeka `ec0d8f1c` | more call sites wrapped in `e81e45c0f` |
| `KYTY_BLACKBOX=1` | off, once | black box hold at a gfx stall | `cb64966ad` | needs the agent; frame-time cost not measured |
| `KYTY_BLACKBOX_HOLD_MS=<ms>` | `3000` | hold, clamped to 0-4000 and to the watchdog deadline minus 3.5 s | same | |
| `KYTY_BLACKBOX_DIR=<dir>` | `~/.local/share/KytyPS5-Native/logs/blackbox` | event directories | same | |
| `KYTY_BLACKBOX_COREFILTER=1` | off | `coredump_filter` 0x31 at start | same | |
| `KYTY_NATIVE_GPU_WATCH_HOOK=1` | off | runs an external hang hook at a stall | superkeka `7f84fd77` | with the black box only a warning; hook children were seen stuck in D state |
| `KYTY_NATIVE_GPU_MALLOC_STATS=1` | off | host heap counter in the periodic stats | superkeka `41e034ef` | |
| `KYTY_FRAME_TIMES=<file>` (`=1`: `frametimes.csv` in the working directory) | off, once | every flip's `flip_t_s,interval_ms` streamed to the file (64 KiB stdio buffer, flushed every 10 s), and `[frame-stats]` on stderr every 10 s: fps, interval p50/p95/p99/max, share over 33.4 and 37 ms | beta fork (dmorazasanchez `08b86013e`) | own lock only, no shadow lock, works without FLIP_STATS; summary window a fixed 4096 intervals; the file grows ~4 MB an hour at 60 flips/s (~17 bytes a line); the last ≤10 s may be lost on a crash; cost not measured |
| `KYTY_STATUS_SHM=1` | off | the last 256 guest flip intervals in `/dev/shm/kyty-status` (4 KiB, layout v1 in `performanceOverlay.cpp`), replaced by each run and removed at exit; a flip costs one clock read, a mutex and two stores | status-shm-dev | read by `tools/kyty-screen` on the BC-250's USB status panel (FPS, median and p99 frame time); a crashed run leaves the file behind, readers check its pid |

## Always-on changes

No switch; they act for every title. The commit of each says why it has none (upstream code taken as is, argued
behaviour-neutral, a correctness fix, video-only, or a user decision).

- **Upstream ports** (`upstream-ports`, nmzik and others): pthread lifetime as one atomic state (`4bc9e13ef`), joined
  handles retired and recycled in batches (`0276eff70`), other raises held back while a self-raised handler runs
  (`611115464`); 24 NGS2 commits (mastering voice converter/gain/output, LFE low-pass and 32-sample limiter, int16
  truncation, system and rack lifetime and user locks, ATRAC9 delay, sampler filters in ABI layout, PCM types,
  4-tap resampler, error returns instead of exits); VideoDec2 compute queue memory and frames drained on flush;
  priority bounds; event flag EINVAL for a bad wait mode instead of exiting; `sceUserServiceTerminate` NID and
  `sceUserServiceGetForegroundUser`; AudioPropagation source destroy; `sceVrTracker2SetCoordinateSystem`. Untested
  on the tested titles beyond the smoke runs. NGS2's new user locks can be taken in the opposite order to the render
  lock if a title locks from a callback (not seen; note in `6423c586b`).
- **native_mutex signal guard** (`605615dc5`): a thread's `native_mutex` (from the pthread ports) is held with the
  guest dispatch signal blocked, so a guest handler that re-enters it no longer deadlocks the thread; the handler
  runs at the unlock. Two `sigprocmask` calls per thread create, exit, join, cancel, set-priority or cross-thread
  raise. Found in review, not seen in a run.
- **Flatten buffer bound** (`d9ed4556c`): the translator's retained flatten buffer (from superkeka#67) stays at or
  below 16 MiB and is freed after 1024 DCBs in a row that use less than a quarter of it. FlattenInto's up-front
  reserve and bulk append and the translator scratch reuse are always on with it.
- **TakeComposite map bound** (`e818e565f`): the composite route's shader classification map is cleared at 4096
  entries.
- **Interrupt bookkeeping** (`32e1ac883`, `0b8ed3190`): every delivered title interrupt is counted for `irq.txt`
  (a clock read and three relaxed atomics), and the interrupt trigger stores a thread-local merge flag.
- **AMPR**: engine pointers are atomics, cleared and drained before an engine is destroyed (`5086cd165`); a refused
  command-buffer append logs its reason (at most 32 per process; `cc3e83032`); the APR host-fd cache keeps at most
  512 files (`cb232154f`).
- **AvPlayer** (video only): the switch defaults above (4 idle decoder threads, late-frame drop, direct NV12, trim,
  stats line) and the decoder freed outside the player lock (`ba66259b5`).
- **Input**: the Controllers page in the Home menu (acts only when used), per-pad state dropped at disconnect
  (`5148d113d`, `0faf5bf86`), trackpad split (`0f6b4ddae`, user decision).
- **Ports with no switch** (`pr-ports`): Posix `pthread_attr_setsolosched_np` export, `getpeername` /
  `sceNetGetpeername` with truncation, `sceHttp2AbortRequest`; the transient-retry check on an otherwise fatal fault
  (returns at once with the switch unset).
- **hlx-ports**: no HUD-less frame-generation images for a profile without a UI composite (`4c50fe86e`, saves about
  63 MiB at 4K output, computed).
- **superkeka's dev defaults** (integrate-dev): PS5 CPU layout on, real-time priorities off.
- **Open item**: the PM4 tail-branch jump (`7e7cfb0c6`, an always-taken branch that ends its buffer is followed as a
  jump) went in without a switch, against the rule above; a switch and a log count are planned.

## Credits

- **Kyty** by InoriRus (MIT), the emulator everything descends from.
- **KytyPS5** (KytyPS5/KytyPS5), started by nmzik, with its contributors; this branch ports commits by nmzik,
  Ettore Sartori, DIMITRIS BEKAS, lordra9-svg, Artyom Zabroda, Oguzhan Ozdemir (with TheCruZ), Omix01, yasaiiko,
  NevesHenry, QW1CKS, Hector Mödinger S., Ekt0re (committed as "Travis CI") and NeySlim.
- **KytyPS5-Native** by superkeka, the native BC-250 backend; work merged from its `dev` and pull requests by txjc
  and Teo (txjc06; #60, #62, #66, #67, #68), moi952 (#39 and Decky/overlay work), joyel24 and capnclaww180.
- **MastaG**: the BC-250 fork this branch is based on (`MastaG/KytyPS5-Native`, `bc250`), the
  linux-cachyos-bc250 kernels and packages, and the 12 commits picked into `dev`; with Kim Hagen (UnicronNL) and
  onlinermm on that line.
- **dmorazasanchez's forks**: the beta packaging line and the HelixSR fork, with commits by David (frame-generation
  memory cuts, the Wolverine spin-pacer switch) and addigaz (keep-TAA hashes, PR #9). HelixSR (HLX FSR 4 / DLSS) is
  by lonewolf0622.
- ivanov-innokentii (APR host-fd bound).
- This fork's own commits: erewego.
- The full list of the 163 authors in the history of `dev`: `git shortlog -sn --no-merges dev`.

## License

GNU General Public License version 2 ([LICENSE](LICENSE)). Based on Kyty (MIT; notice in
[LICENSES/Kyty-MIT.txt](LICENSES/Kyty-MIT.txt)). Third-party components in `3rdparty/` and bundled tools keep their
own licenses.
