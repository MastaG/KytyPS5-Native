# BC-250 branch: changes since the beta and dev merge

This branch (`bc250` in MastaG/KytyPS5-Native) starts from dmorazasanchez's beta line (its upscalers and frame
generation) with superkeka's `dev` merged in (`baf8c118`, 2026-11-28). Everything below came after that, most of it
while getting a streaming open-world title (version 01.002.001) to run well on an AMD BC-250 with the
linux-cachyos-bc250 kernels. Contributors: MastaG, Kim Hagen (UnicronNL), erewego, onlinermm, with Claude.

Switches are environment variables (env file `~/.config/KytyPS5-Native/env/<title>`, title defaults in
`beta/title-defaults/`). "Default" means what you get without setting anything.

## Asset streaming (APR / AMM)

| Change | Switch | Default |
|---|---|---|
| The title's files are opened with `POSIX_FADV_RANDOM`: the page cache no longer reads ahead data the title never asks for (disk reads ~1.5x the title's before, ~1x after) | `KYTY_APR_FADVISE=random\|normal\|sequential` | random |
| Reads of the submissions behind a queue's front are issued early; submissions that end in completion signals are passed too | `KYTY_APR_LOOKAHEAD=<n>` | 2 for every title |
| APR read-ahead into the page cache (Kim Hagen) | `KYTY_APR_READAHEAD_MB=32` | off |
| AMM automatic pool: a map takes one free range that holds it (best fit) before gathering pieces. Tile commits were cut into ~4 physical pieces each; the single AMM worker was busy 2.3-3.2 s of every 5 s while driving, now 0.9-1.7 s | - | on |
| Direct memory arena: `KYTY_DIRECT_MEMORY_MB` raises (never lowers) the direct arena; that title asks 121 MiB more than a base console reports (onlinermm, #2) | `KYTY_DIRECT_MEMORY_MB` | 12800 for the open-world title |
| A submission's map commands can share one GPU TLB flush (needs kernel patch 0032 below; the flag is only sent when `/sys/module/amdgpu/parameters/bc250_va_defer_tlb_flush` reads 1) | `KYTY_NATIVE_GPU_VA_BATCH=1` | off |

## GPU mapping and submission

| Change | Switch | Default |
|---|---|---|
| GPU mapping calls return at once; the wait moves to the next GPU submission. Better in play on the BC-250 | `KYTY_NATIVE_GPU_VA_DEFER=1` | on for the open-world title |
| Page-table updates use `AMDGPU_VM_EXPLICIT_SYNC` when the kernel has it (kernel 0030/0031): a remap no longer waits for all of the title's GPU work | probed at start | on |
| A ring's highest finished sequence answers `WAIT_CS` for every earlier one (Kim Hagen) | - | on |
| GPU-only memory (type 11) as write-combined, unsnooped buffers. Dead end for this title: its watchdog asserts | `KYTY_NATIVE_GPU_GARLIC=1` | off |
| Settings the PM4 translator read per draw and per submission (one ~170,000 times a second) are read once: ~4% of the translator thread | - | on |
| A CPU that is late with the GPU's next work no longer ends the title ("The GPU stopped"). After 3 s, or before amdgpu's timer for the job runs out, the watchdog ends the chain that the GPU waits in, and the rest goes on in a new one | `KYTY_NATIVE_GPU_WATCH_STREAM_END=1` | off until it has run on the box: the title ends, as before |
| Time in which Kyty's watchdog itself did not run (the process stopped, the machine starved) is not counted as a graphics job that hangs; the log says so. Time in which the machine waits for memory while the watchdog runs does count: a hang can be the cause of that. Where amdgpu may reset the GPU (`amdgpu.gpu_recovery` other than 0) it counts again shortly before that reset is due, for the board does not come back from one | `KYTY_NATIVE_GPU_WATCH_STANDSTILL=1` | off until it has run on the box: it counts, as before |
| A hang found close to the end of amdgpu's timer, or after it, still gets the wave kill (2 s from then). With `amdgpu.gpu_recovery=0` nothing else frees the ring. The log says of a stall whether the GPU waits for a stream chunk or stands in the last one | - | on |
| A compute queue may wait for a label of the title's for as long as the title likes, as on the PS5; one that neither moves nor waits ends the title after 24 s, also when the work in front of a wait never ends and when other queues move. Not for a queue whose buffers run as written (`KYTY_NATIVE_GPU_PASSTHROUGH_ACB`): a wait inside such a buffer is not known to it, and still counts as stuck | `KYTY_NATIVE_GPU_RING_WAITS=1` | off until it has run on the box: a queue that waits counts as stuck, once no queue has moved for 24 s |
| One queue that stands no longer holds up, for 12 s, what the others have done | - | on |
| GemBacking's lock with timing (`[gem-lock]` lines) | `KYTY_GEM_LOCK_STATS=1` | off, a plain mutex |
| Look-ups of guest addresses keep their last ranges until a mapping changes, finished GPU writes are dropped once a frame (`2`: each kept range is compared with a fresh look-up, differences are logged) | `KYTY_NATIVE_GPU_KEEP_RANGES=0` turns it off | on; PPSA07631: 5 % less CPU on the submitting thread |
| A `.zar` request that cuts blocks at its ends is one read of the drive instead of up to three in a row (zstd and LZ4 archives) | `KYTY_ZAR_ONE_READ=0` turns it off | on; PPSA07631: 36 % fewer reads, freezes after the first picture 5 to 11 % shorter |

## Threads and waits (Linux)

| Change | Switch | Default |
|---|---|---|
| Event flags wake only the waiters a set releases, in order, each one's clear mode applied before the next (Kim Hagen) | `KYTY_EVENT_FLAG_WAKE_ALL=1` restores wake-all | on |
| Guest waits sleep until signalled instead of waking every 10 ms | `KYTY_GUEST_WAIT_SLICE_US=10000` restores slices | on |
| Guest signals arrive only as host signals; exiting threads stop taking them before their TLS is freed (from nmzik's signal-poll work) | - | on |
| `KYTY_FLIP_RATE=0\|1\|2` overrides the flip rate a title asks for (Kim Hagen); `40`: 40 frames a second, for a 120 Hz screen with VRR (elsewhere 30) | `KYTY_FLIP_RATE` | title's own (the open-world title defaults to 1; HOME menu "Frame rate cap" sets it live) |
| A game that takes no smaller time step than its own frame rate allows keeps its speed above it: the smallest step follows the frame rate cap, live. For titles with a `time_step` entry in `beta/title-defaults` (the open-world title's three ids) | `KYTY_REAL_TIME_STEP=0` turns it off | on |

## Upscaling, frame generation, HDR

| Change | Notes |
|---|---|
| QSSR, Sony's upscaler for the PS5, from a game of the player's (its first step: nothing is upscaled with it yet). A game that brings a build of the library that Kyty knows leaves a copy in `~/.local/share/KytyPS5-Native/qssr` when it starts; `kyty_emulator --qssr-check` loads the copy without a game and says how much memory a context takes. Kyty ships no part of the library | Off. `KYTY_QSSR=1` turns it on, `KYTY_QSSR_STORE=0` the copy off |
| Upscaler profiles: `kytyps5-run.sh` picks a tested profile and its title defaults by itself; a TAA profile for the open-world title (`beta/title-profiles/`, also its US/EU and JP ids) | game TAA, HLX (FSR 4 / HelixSR), FSR 3 FG |
| Merged the beta fork's main through `b37cf543`: HLX profile, render presets as eboot patches (quality 1440p->4K, balanced 1296p, performance 1080p); the run script sets up HLX (HelixSR zip, helper, Proton) by itself | |
| HDR: a title's HDR final composite (`upscale_composite.hdr`; the open-world title's from Vad). The final pass the title actually draws picks the variant. In HDR a profile with only an SDR composite keeps the game's TAA | |
| An upscaler that has too little memory waits and starts by itself when there is room again, for all it took last time and 64 MiB more, 10 s on end at first and up to 10 min 40 s after starts that did not last; one that runs gives its memory back when the system runs short. Frame generation goes on beside one that waits | On by default. `KYTY_HLX_MEMORY_GUARD=0`: it starts even where it does not fit and stays when the system runs short; one that ends for lack of memory has failed then, and does not come back by itself |
| An upscaler that is late with a frame (0.5 s) goes on: the game's picture stays until it has caught up, for which it has 2 s. When it does not, and the third time that it was late, each within a minute of the one before, it stops and comes back by itself, after 5 to 10 s at first and up to 10 min 40 s; what the whole machine stood still for does not count. So does one that gives no answer at its start; a trial (15 s) is waited for once more as long where the machine stood still for most of that time. The choice stays in all these cases. It has failed when its program ended or answered wrongly | `KYTY_HLX_PATIENCE=1`. Off until it has run on the box: the first late answer ends it for good |
| Whether an upscaler failed for lack of memory is told by how long the machine stood still for memory while its answer was waited for, not only by what is left. Less than 64 MiB counts only together with such a stall | `KYTY_HLX_PATIENCE=1`. Off until it has run on the box: less than 64 MiB within the last second is lack of memory, as before |
| A stopped upscaler's shared images are freed when the GPU itself has shown that it is through every frame that used them, not a second after the last use | On by default since 2026-12-24, for every upscaler. `KYTY_HLX_DEFER_FREE=0`: after a second, as before |
| An upscaler's shared images and its context take the render and output sizes in use, not always those of 4K: at 2560x1440 FSR 3.1.6 (Kyty) takes 334 MiB instead of 706, HLX FSR 4 477 instead of 677. When the game draws a larger picture later, the upscaler starts again with larger ones | On by default since 2026-12-25, for every title; no row in the menu any more, and a line of the former one is not read. `KYTY_UPSCALER_FIT=0` in the game's settings file: always for 4K |
| The open-world title with an upscaler at its last pass: the title's own TAA runs again, and its glow and other effects are made from what it writes. The one pass that adds them to the scene reads the raw scene, straight from the title's own image, so the upscaler still gets that one. Before, the glow was made from the raw scene, which moves a little every frame: the light of small lamps flickered, and was too bright. The pass is named in the title's profile (`effects_pass`) | On by default since 2026-12-26. `KYTY_UPSCALER_EFFECTS_FROM_TAA=0`: the TAA is dropped, as before |
| HLX composite route (the open-world title): the colour copy into HLX clamps each pixel to its 8 neighbours (`despeckle4.s`), since the route skips the title's TAA that averaged away single-pixel noise; fixes black specks on water with HLX FSR 4 / DLSS (lonewolf0622x) | `KYTY_HLX_DESPECKLE=0` turns it off |
| A second controller is a player only once it joins with its PS button (Player 1, Player 2, Cancel), as on a PS5; a title that counts its users starts solo with several controllers on. Until one is used, player 1 is the one that comes first in Steam (its Reorder Controllers), when Steam Input knows the controllers. The first controller used is player 1: a wireless adapter that shows a pad nobody holds does not keep that place. A player whose controller goes off keeps its place; the Controllers page has it leave | On by default. `KYTY_PAD_PLAYERS=all`: every connected controller is a player, as before. It replaces `KYTY_PAD_FOLLOW` |
| A controller's page in the menu (and the Decky plugin): how bright its light bar is, a dead zone for its sticks, where its triggers start and end. For this game or all games, per kind of controller; the format is in `src/libs/padProfiles.h` | Bright, off and the whole way by default: a title reads what it read before |
| A title's message boxes (sceMsgDialog) and its save-data dialog (sceSaveDataDialog: list of saves, overwrite and delete questions, no space, progress) are shown over the picture and wait for the player. Only the player's own button overwrites or deletes a save; before, the first save and "Yes" were answered unseen | On by default since 2026-12-25. `KYTY_MSG_DIALOG=0`: message boxes are answered with their first button, unseen. `KYTY_SAVE_DIALOG=0`: save dialogs are declined, unseen (no save chosen, nothing overwritten or deleted) |
| A title's ATRAC9 decode jobs (sceAjm) say what ran out, input or output room, as on a console, and take the input that follows the last sample of a trimmed sound | On by default since 2026-12-25. `KYTY_AJM_AT9_ENDS=0`: a job that fits reports 0, and that input stays unconsumed |
| The names, symbols and relocations that only the loader reads stay out of the title's memory, so the rest of its last writable page is zero, as console patches expect it that keep their data there | On by default, `KYTY_LINK_TABLES_APART=0` copies them there as before |
| The console's dialog for parts of a game that are not installed (scePlayGoDialog) is over and accepted as soon as it opens: Kyty installs nothing. A title that waits for its end no longer waits for ever | |
| In-game menu: the upscaler and frame generation choice is saved per title (`~/.config/KytyPS5-Native/menu/<title>`) and sticks across restarts (env file > menu > title defaults); the open-world title starts with the game's TAA at native resolution. The menu says when a render resolution change needs a restart | |
| Frame generation HUD-less frame from the title's own composite, so FSR 3 stops interpolating the HUD (minimap, money, prompts); also at output 1080 and at a working height in fixed 2x (onlinermm, #3). SDR only. Since 2026-12-29 also behind an upscaler (KYTY_UPSCALE_OUTPUT below the display): the display is copied after the title's pass has scaled the upscaler's picture, in place of that picture stretched otherwise | `KYTY_FRAMEGEN_HUDLESS=0` turns it off |
| Frame generation: at the screen's border, where a source position is off screen, the current frame's own pixel, faded in: a vignette no longer shows as a frame in fast motion | `KYTY_FRAMEGEN_EDGE=0` turns it off |
| Frame generation: a shadow that stays on screen over moving ground (the player's or a vehicle's own) is no longer dragged with the ground's vectors: where the sources disagree and the unmoved pixel agrees better, the current frame | `KYTY_FRAMEGEN_LOCAL=0` turns it off; `strength,lo,hi` tunes it (default `1,0.10,0.30`) |
| Frame generation: the edge of something that stays on screen in front of fast ground (the player on a motorbike) is no longer dragged along as a copy | `KYTY_FRAMEGEN_PG=0` turns it off |
| Frame generation: a steadier shadow mask for the fix above, so fine detail (skyscraper windows) flickers less and shadows get no bright specks | `KYTY_FRAMEGEN_STEADY=0` turns it off |
| Without VRR the title's vblanks follow the display's (59.94 a second on such a TV), so no picture is repeated or dropped every 16 s | `KYTY_VBLANK_FOLLOW=0` turns it off; `KYTY_VBLANK_LEAD_MS` (6): how long before the display's |
| Without VRR and without frame generation, on a screen of 120 Hz: a frame that has missed its vblank by a little is shown at the refresh in between, not a whole vblank late (52 frames a second: held for 2 or 3 refreshes in place of 2 or 4). The title is told what it was told before | `KYTY_FRAMEGEN_PACE=0` turns it off |
| Frame generation at 2x, FSR 3 and MAKO FG: with VRR the real frame is shown midway between two generated ones (before, FSR 3's stood for one refresh only); at a fixed refresh rate each picture gets the refresh nearest to its time | `KYTY_FRAMEGEN_PACE=0` turns it off; `KYTY_FRAMEGEN_PACE_LEAD`, `KYTY_FRAMEGEN_DRAW_AHEAD` (the names with `KYTY_MAKO_FG_` still work) |
| Frame generation at 2x holds the game at half of what the display or the frame limit takes where twice its rate would be more: with a limit of 60 a game that could do 40 has 30, and 60 are shown (before, 2x paused). A game that reaches the limit by itself keeps all its frames, and frame generation is idle. Where that would leave the game less than 20 frames a second it pauses. A stutter counts as one missed frame, however long it was: six or seven of 30 make a game too slow (the count has no switch of its own) | `KYTY_FRAMEGEN_HOLD=0` turns it off |
| A frame generation or an upscaler that does not run says so in the performance overlay (`FG paused`) and beside its row in the Home menu and Decky, with the reason; a pause of frame generation for memory or a frame limit is a message once | no switch |
| The performance overlay (Bar, Compact, Full) says what the game renders at, what upscales it and to what size | no switch |
| Frame generation, dynamic 60: every real frame is shown, with generated ones only for what is missing up to 60 (at 36 frames a second 24 generated pictures in place of 48). The game gets more frames, motion is less even | `KYTY_FRAMEGEN_DYNAMIC_REAL=0` turns it off |
| Pictures are timed by what the display takes: no more a second than gamescope's frame limit lets through, so none waits in line behind it, with VRR also in a game without frame generation; and on a screen of 90 or 144 Hz without VRR the pictures of 2x go out at the screen's own refreshes (at 144 Hz up to 120 a second in place of 60) | `KYTY_DISPLAY_PACE=0` turns it off |
| A game that runs with Steam unloaded gets the frame limit that is set in Steam (Performance): the Decky plugin keeps it in `~/.config/KytyPS5-Native/steam-frame-limit`, `kytyps5-run.sh` gives it to gamescope before the game starts. Seen on one box: gamescope's limit was 60 from 3.6 s after Steam's start while Steam's settings said 120, and frame generation 2x had 30 real frames. Without the plugin the limit is left as it is | no switch |
| Frame generation (FSR 3, fixed 2x): optical flow can read the frame itself at its half-size grid (bilinear, as the copy's blit) instead of a half-size copy made every frame; the FidelityFX Vulkan backend batches its barriers, drops end-of-frame transitions and discards it did not need, and keeps the views of Kyty's depth, motion and HUD-less images (David, a49d9386c and 57616c144) | `KYTY_FRAMEGEN_FLOW_DIRECT=0` turns the first off (on by default); the backend part has no switch |
| Frame generation (FSR 3): colours, weights and masks of the pass that puts the generated frame together as 16-bit floats, a little less GPU time (about 0.2 ms a picture at 4K); positions, vectors and depth stay 32-bit. Colours can differ by a step of the format | On by default; `KYTY_FRAMEGEN_FP16=0` turns it off |
| FSR 3.1.6 (Kyty), the upscaler: AMD's 16-bit floats in the pass that puts the picture together, 0.10 to 0.14 ms less a picture at 4K | On by default; `KYTY_FSR3_FP16=0` turns it off |
| Frame generation (FSR 3), HDR: places neither real frame shows are blended in with 256 steps in place of 4, as in AMD's own HLSL shaders | On by default in HDR; `KYTY_FRAMEGEN_FILL_IMAGE=0` turns it off, `=1` has it in SDR too, where it changes nothing |
| FSR 3 upscaling and frame generation have AMD's changes up to 3.1.6 (SDK 2.4.0) that do something here: sharpening gives fewer negative colours (`3rdparty/fidelityfx/KYTY.md` lists all) | No switch |
| Frame generation (FSR 3): the pass that puts the generated frame together reads the pictures through the texture filter, 4 reads a pixel in place of 16 single ones blended by hand | On by default; `KYTY_FRAMEGEN_FILTERED_READS=0` turns it off |
| With frame generation on, a game's frame goes to the GPU in about 16 jobs instead of one: a generated picture no longer waits 24 to 48 ms behind the game's whole next frame when the GPU is full. PPSA38500 at a limit of 120 with its own upscaler: from 12 gaps over 40 ms a second to none, for 0.4 to 0.7 of 36.5 frames a second. Not for a frame that a check on the CPU stands in front of (PPSA26344) | On by default; `KYTY_FRAMEGEN_GPU_TURNS=0` turns it off |
| With MAKO FG's own program the game's frame is cut in the same way where it waits for an HLX upscaler, behind a wait on the CPU, and where the translator takes it: the copy of the program's picture no longer waits for the game's whole frame. PPSA38500 at a limit of 120: the picture is ready 16.5 ms after the flip instead of 27, and 36 gaps over 25 ms a second are gone, for 0.4 of 36 real frames a second. Kyty's own MAKO FG and FSR 3 are ready before that frame begins, and do without | On by default with that program; `KYTY_FRAMEGEN_GPU_TURNS_HELD=0` turns it off, `=1` cuts with every generator |
| Pictures for the display go to a compute queue of Kyty's own, beside the game's frame, which holds the one graphics queue for 20 to 30 ms: the pass that puts a picture on the display, frame generation with MAKO FG's own program, and the copy of the game's display buffer (but not of one whose colour compression only the graphics queue can undo, such as PPSA12544's); the performance overlay is drawn into a small image of its own and laid over there. What needs draws (menu, notices, post effects, KytyLink's pictures, a headset's, FSR 3's and Kyty's MAKO frame generation) still goes over the graphics queue, in its turn. PPSA38500 at a limit of 120 with MAKO FG's program, one run each: the generated picture is ready 10 ms after the flip, with the game's frame in one piece, in place of 16 with it cut and 26 without | On by default; `KYTY_PRESENT_QUEUE=0` turns it off (read at the start), `KYTY_PRESENT_QUEUE_HIGH=1` asks for high priority (off), `KYTY_PRESENT_QUEUE_FLIPS=0` leaves the copies of the display buffers on the graphics queue. While every picture goes that way the game's frame is not cut (the two rows above), and a flip that is queued ahead and goes by the pass is not drawn ahead. A full GPU starves that queue: when the pass that shows a picture takes more than 25 ms of the GPU, in place of about 2, for a second without a break, all goes over the graphics queue for a minute, the second time for five, then for the rest of the run (a notice the first time, and when it is for the rest of the run; the menu's Graphics page and the log say it each time, and every 3600 pictures the log has the middle and the longest time of that pass). With `KYTY_PRESENT_QUEUE_HIGH=1` the queue asks for high priority, which helps beside work that fills all compute units (a made-up load: a picture done after 1 ms in place of 177) and can cost pictures otherwise: PPSA21564 with MAKO FG's program at a limit of 120, two pairs of runs, high against normal: generated picture ready after 7.7 and 7.3 ms against 4.5 and 4.5, real ones too early 25 and 24 % against 4 and 4 %, shown 118.8 and 118.0 a second against 119.5 and 119.8. The kernel gives it only to a process with CAP_SYS_NICE: `kyty-gpu-right` starts Kyty with that one right, and only when the switch is on. It is installed on request only: by the plugin's row for the switch (Flags, GPU, Presentation), which says why when that fails, or by `install-helper.sh --gpu-priority`; while the switch is on the plugin puts it right at each start, and takes away the one it brought when the switch is off for every game. Only the player's own group may run it (a group that others are in gets none), and it goes with the GPU helper. It would let the player start any other program with that right too. Kyty gives the right up once its GPU queues are made. With the switch on and no such right, or no queue of Kyty's own, it is normal priority, and a notice says so. The log says when the device has no such queue; the picture is the same then. At most three images of an eighth of the display for the overlay |
| In a generated picture a HUD element that is tied to a place in the scene (a shop's sign at a door) stands between its places in the two real frames, in place of where the newer one has it: it no longer jumps against the scene while the camera turns. FSR 3 and Kyty's MAKO FG, 2x and dynamic, for a title whose frames come without their HUD too. What stands still, and what cannot be matched safely, is as before | On by default; `KYTY_FRAMEGEN_HUD_MOVES=0` (live) turns it off. 2 MiB, 0.3 ms of a real frame at 4K |

## Patches and menus

| Change | Notes |
|---|---|
| PS Patch System XML files: `--game-patch <file>.xml`; patch numbers kept as written | |
| `kytyps5-run.sh` installs shipped PS Patch System files on first start (bc250-emulators ships deFIATer's pack, and ZiZc3's VI-Patch v1.7 for version 01.002.001); a local copy in the package's `patches/` wins | |
| Game menu: the patch list fits the screen (smaller rows, the window follows the selection, a scroll bar) | |
| `--addcont-dir=` in the launch options; a missing `.zar`'s folder is found | |

## Audio, logging, diagnostics

| Change | Switch |
|---|---|
| ACM convolution reverb and its FFT run: phone calls and boomboxes were silent (erewego) | - |
| Run a game without logging | `KYTYPS5_LOG=0` |
| A DualSense on Bluetooth can skip the HD-haptics stream (report 0x39, ~47 a second), which makes BlueZ drop the pad after minutes on some adapters (bluez#2431): its haptics then drive the rumble motors and the pad speaker's sound plays on the main output; USB and USB Bluetooth bridges unchanged (capnclaww180, PR #6) | `KYTY_DUALSENSE_BT_HAPTICS=0` |
| The game's unit (Steam unloaded) runs with `MemorySwapMax=0`: the emulator's own memory (~0.7 GB) is never swapped to disk; swapped heaps, stacks and guest code cost a 0.1-0.25 ms disk read per touch, dozens per frame in the heaviest scenes | `KYTYPS5_SWAP=1` allows swap |
| The AppImage ships what the kytyps5-native-git package does: the HLX upscaler helper (built with Arch's wineg++ against NVIDIA's public NGX headers), the official HelixSR 3.4.1 release zip (complete and unmodified, as its licence asks) and VI-Patch v1.7's PS Patch System file; kytyps5-run finds the HelixSR zip next to itself before `/usr/share/helixsr` (`packaging/appimage/hlx-extras.sh`, CI job appimage) | - |
| Direct present: the log names the video-out format; `KYTY_DIRECT_PRESENT_RGBA_TEST=1` shows R8G8B8A8 buffers as XRGB8888 (colours swapped, measurement only) | test only |

## Packaging

| Change | Notes |
|---|---|
| An AppImage, `KytyPS5-Native-x86_64.AppImage`, built and released by CI on every push to `bc250` (`packaging/appimage/`) | `--doctor` checks the requirements, `--install-helper` installs kyty-lodhw as a service, adds the user to `render`, turns zswap's shrinker off and opens KytyLink's port for the home network (ufw or firewalld, `tools/kytyps5-native/kytylink-firewall.sh`), `--add-shortcuts <folder> [--prune]` adds the folder's games to Steam (collection KytyPS5) with bc250-emulators' syncer; update information for AppImageUpdate |
| The emulator is compiled by a profile of real runs of seven titles (`tools/pgo/`, `src/profileGuided.cmake`): on a PC the scan of the game's commands was 10 % and their translation 21 % faster in a recording with a profile of part of it | `-DKYTY_PGO=OFF` builds without, `COUNT` an emulator that counts. Written by clang 23; clang 21 cannot read it ("unsupported instrumentation profile format version") and builds without it. So CI's builds have none, for they are made with Ubuntu 24.04's clang |
| CI builds the fork with the native upscaler and frame generation, for x86-64-v3 / Zen 2 (as the kytyps5-native-git package) | |

## Kernel (linux-cachyos-bc250, stable and RC)

| Patch | What |
|---|---|
| 0024-0028 | KFD EOP events, NO_HWS static-VMID TLB flush, TLB flush type knob, KFD VMID flushes over MMIO (from this fork's bc250-amdgpu work) |
| 0030/0031 | `AMDGPU_VM_EXPLICIT_SYNC` for GEM_VA (Natalie Vock's series as Valve carries it, ported to 7.3.6 and 7.4-rc4) |
| 0032 | `AMDGPU_VM_BC250_DEFER_TLB_FLUSH`: a GEM_VA can skip its TLB flush, the next update of the VM pays it; `amdgpu.bc250_va_defer_tlb_flush` (default 1) is the marker and the off switch |

## Measured and ruled out

- The title is GPU-bound on the BC-250: GPU 98-100% busy at native 1440p (2100 MHz), ~30 fps steady.
- Frame "spikes" of 50 ms on the overlay are mostly 60 Hz quantisation of 34-45 ms frames (no VRR: the monitor's
  range is 40-60 Hz, below which the title runs). Camera pans add real 50-67 ms frames: the PM4 translator thread
  goes from 64% to 76% busy and the GPU works ~10 ms more while new content streams in.
- TLB flush storms during pans are real (~280 per slow frame) but not the cause: kernel 0032 with batching removed
  90% of them without better frame times.
- Direct scanout is not possible in HDR (10-bit PQ buffers need a depth-30 X pixmap that gamescope's Xwayland lacks);
  the Vulkan present path costs ~1 ms per frame.
- No gain: snooped vs unsnooped vs VRAM bandwidth (all ~435 GB/s), GPU TLB (92% of PTEs are 2 MiB), memory
  compaction before launch, Low Local Shadows patch, 2230 MHz (rejected), GARLIC.
- Scheduler: scx_lavd preferred over BORE by feel (shorter spikes; BORE ~2 fps more on average).
