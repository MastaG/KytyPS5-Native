# Upscaler profiles

What Kyty has to know of one executable of one game to put its own upscaler and frame generation into it. A profile is data: it holds
addresses, shader hashes and offsets, and decides nothing. A title without one runs as it is, and the menu says that there is no profile.

## Files

| File | What it is | Who uses it |
|---|---|---|
| `<title id>-<version>-<first 12 digits of the executable's SHA-256>.json` | the profile, described below | run script, Decky plugin, Kyty |
| the same with `.calibration.json` | what was measured of the title's TAA, the start of Kyty's own measurement | Kyty (`adapters/calibration`), beside the profile |
| `<name>-render-<preset>.json`, written by the two `*-render-preset.py` | a plan that fixes the render size at the start: bytes in the executable, with `"source_base": "0"`, so that the offsets count from its start and every byte is compared before one is written | run script; the loader applies it |
| `<title id>-<version>.pssr.json` | how the loader opens the game's own PSSR on a base console, described at the end | Kyty (`loader/pssrUnlockFile.h`), run script, Decky plugin |
| `<title id>-<version>.drs.json` | where Unreal Engine's dynamic resolution keeps its fraction, for sizes in steps of 128x72; the last section | Kyty (`loader/drsGridFile.h`) |

`tools/upscaler-scan` writes a first version of a profile from the game's files. The rest comes from captures of the running game.

**How one is chosen.** `kytyps5-run.sh` takes the profile whose `game.version` is the game's and whose `game.title_id` or `game.title_ids` has its title
id; of several the one with the executable's hash. It copies the file into `~/.config/KytyPS5-Native/upscaler-profiles/tested` (again when the shipped
one is another; the copy it replaces is kept as `.old`) and names the copy in `KYTY_UPSCALER_PROFILE`; Kyty writes its findings beside it. The shipped
calibration goes there in the same way; `<file>.shipped` notes which one it was, so what Kyty has measured since stays until another one is shipped. A line in
the game's env file wins. Kyty itself reads that one file and knows no title.

**What Kyty checks.** Before anything is replaced: with FSR 3 the `fingerprint`, with a TAA that the pass with the hash runs; then 60 frames whose images
are what the profile says.

**A file from an older Kyty.** `schema_version` says which facts the writer of a file could know. Below 4, the version of this Kyty, a file is used
with what it has; the log has a line `profile_outdated` and the menu's Upscaling page says so, since what is missing may be known by now. So the
emulator, the run script and this folder go to a PC together.

| Version | New in it |
|---|---|
| 4 | `taa.fade_pattern`, which Kyty uses unless a switch turns it off, and `taa.jitter_order`. The field `upscaler` of the latter, a fixed length for Kyty's upscalers, was there for some days of December 2026: a file that still has it is used as the others, the field has no effect any more, and the log says so |
| 3 | `pssr`, `framegen_depth`, `taa.exact_inputs`, `taa.draw_history`, `taa.hudless.ui`, `taa.hudless.hdr_ui_table`: until then Kyty knew these of single titles |
| 1, 2 | the rest |

`taa.noise_step` did not raise it: nothing uses it unless a switch is set.

A new field raises it when a title shipped here would be worse without the field: in all files here, in `kProfileVersion`
(`titles/profileReader.h`) and in the scanner (`SCHEMA_VERSION`). Not for a field that the scripts alone read: they read
the file here, not a copy.

**What has no effect is said.** At the start the log has a line `profile_fields` with every field of `runtime` that nobody knows, that does not hold what is
meant to be there, or that this kind of profile does not use. In the files here there is none, and a test keeps it so (`tests/picture/shippedProfileTests.cpp`);
it also asks that each field has its line below.

## Values

- **path**: `[register, offset, ...]`, how the shader comes to a value. The pair of user data registers holds an address; at each offset but the last a
  pointer is loaded; the value is at the last offset. `[register]` alone: the value is in the registers themselves. At most five offsets.
- **hash**: hex digits in a string; FNV-1a 64 over the first 64 dwords of a shader's code. `KYTY_NATIVE_UPSCALER_LOG_SHADERS=1` logs them.
- **rva**: an offset from where the main executable is mapped. **format**: the number in an image descriptor (71 is RGBA16F, 22 R32F, 29 RG16F, 50
  RGB10A2, 36 RG11B10F). Offsets are in bytes, numbers are decimal.
- Notes for people may stand anywhere: `meaning`, and every name with `note` or `evidence` in it.

## A new title, step by step

1. `python3 -I tools/upscaler-scan/kyty-upscaler-scan scan <game>` writes a file into `~/.config/KytyPS5-Native/upscaler-profiles`. For a game with an
   FSR 3 that the scanner knows it is complete: go on with step 4.
2. A game with a TAA of its own: capture the passes of some frames (`KYTY_PASS_CAPTURE`). `tools/upscaler-scan/taa_detect.py` finds the pass that reads
   its own last output, `isa_paths.py` the paths by which it reads its images.
3. The least that such a profile needs: `game`, `adapter` `taa_static_v1`, `taa.shader_hash`, `taa.color`, `taa.motion`, `taa.output`, and in
   `taa.constants` the buffers that may hold the jitter. Kyty measures the rest in about a minute of play and keeps it beside the profile.
4. Name the file in the game's env file: `KYTY_UPSCALER_PROFILE=<file>`. With `KYTY_NATIVE_UPSCALER_LOG=<file>` the log shows `"event":"profile"` with
   `"usable":1`, or why not; `profile_fields` when a field was not understood; and `runtime_check` with `"verified":1` after 60 frames that are what the
   profile says. Only then is anything replaced; with `taa_static_v1` not before `taa_calibration` says `"how":"measured"` as well.
   (The first of these lines that is missing says where to look: `src/graphics/picture/README.md`, "Add a game".)
5. To ship it: the file name from the table above, `schema_version` of this Kyty, no name of the game, and `picture_tests`, which reads every file here.

"Read by" is Kyty (`src/graphics/picture`) unless it says otherwise.

## Outside `runtime`

| Field | Meaning | Read by |
|---|---|---|
| `schema` | `kyty-upscaler-profile`; without it the file is not looked at | run script, plugin |
| `schema_version` | see above | Kyty |
| `game.title_id`, `game.version` | the title id and version of the executable | run script, plugin, Kyty (for the log) |
| `game.title_ids` | all title ids with this executable, other regions among them | run script, plugin |
| `game.untested_title_ids` | those it was not checked on; the menu marks its options | run script, plugin |
| `game.sha256` | of the executable. A calibration belongs to it and to the TAA's hash | run script, Kyty |
| `capabilities.upscaler.reason` | why there is no `runtime`, in the scanner's words | Kyty, only then |
| all others | what the scanner has seen | nobody |

## `runtime`

`adapter` names the way in, and with it the fields that count:

- `ffx_agc_fsr3upscaler_v1`: the game has FSR 3 of its own.
- `taa_paths_v1`: the game has a TAA of its own, and all of it is known.
- `taa_static_v1`: the same, but only the pass and its images are known. What a run has to show (jitter, motion, exposure, depth) is measured while the
  game runs, or comes from the `.calibration.json`.

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `adapter` | see above | | not usable |
| `pssr.pro_packets` | the PSSR packets the game sends as on a PS5 Pro (`--trinity`) have been checked: Kyty's upscalers may take them | true, false | false |
| `pssr.scene_pass.shader_hash` | a compute pass before PSSR whose constants have the scene's projection; its field of view goes to FSR 3 frame generation | hash | the profile's camera |
| `pssr.scene_pass.constants_pointer` | the pointer to those constants, in the table at registers 0 and 1 | bytes | as without the pass |
| `pssr.scene_pass.projection` | the matrix, in the constants | bytes | as without the pass |
| `tone_table.kind` | the compute pass that makes the table with the game's tone curve reads all its numbers from a block of settings for the ACES output transforms; with it the player can choose another curve (the Tone curve row, `KYTY_TONE_CURVE`) | `aces_settings_v1`: 368 bytes, their places in `src/graphics/picture/adapters/tone/toneSettings.cpp` | the game's curve alone |
| `tone_table.shader_hash` | that pass | hash | the same |
| `tone_table.table_ud`, `tone_table.table_bytes` | the pair of registers with the address of its table, and all that it reads of that table | 0 to 14; bytes, 32 to 64 | the same |
| `tone_table.settings_offset` | the descriptor of the block, in the table | bytes | the same |
| `tone_table.constants_pointer`, `tone_table.constants_bytes` | the pointer to its other constants, in the table, and all that it reads of them | bytes; 4 to 64 | the same |
| `framegen_depth.inverted` | the largest depth is the nearest. Only where neither `taa.hlx_flags` nor a calibration says it | true, false | true |
| `framegen_depth.infinite_far` | the projection has no far plane | true, false | false |

### With FSR 3 of its own

Without a field marked *needed* the profile is not usable.

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `module_base` | where Kyty maps the main executable | address | 38654705664 (0x900000000) |
| `executor_return_rvas` | where FSR 3's job executor is returned to from the function that dispatches | rva, 1 to 8 | *needed* |
| `executor_job_slot`, `executor_backend_slot` | the job and the backend in the executor's stack frame | bytes from its frame pointer, below 0 | *needed* |
| `dispatcher_range` | the function that calls the executor | [first rva, end rva] | *needed* |
| `dispatcher_return_rva` | where the executor returns to in it | rva | anywhere in the range |
| `dispatcher_description_slot` | the description of the upscaling in that function's frame | bytes from its frame pointer, below 0 | *needed* |
| `shader_header_range` | the headers of FSR 3's shaders | [first rva, last rva] | *needed* |
| `header_magic` | the first dword of each header | number | 875770417 (0x34333231) |
| `fingerprint` | values in the executable; all are compared | list, not empty | *needed* |
| `fingerprint.rva` | where the value is | rva | the entry is left out |
| `fingerprint.u64_module_rva`, `fingerprint.u32` | what is there: an address in the executable, or a dword | rva, or number | the entry is left out |
| `resolution_controller.kind` | `level_table_override`: the game picks its render size from a table, and Kyty can hold one entry. The menu then offers sizes that change during play. Also read by the run script and the plugin | | the game keeps its sizes |
| `resolution_controller.levels` | the entries of the table | 16 | the same, for each of these fields |
| `resolution_controller.table_rva` | the table: 3840x2160 and down in steps of 128x72, width and height as uint32 | rva | |
| `resolution_controller.renderer_rva` | the renderer's object, which the next three are in | rva | |
| `resolution_controller.override_offset` | the entry that is held, int32; -1: the game chooses | bytes | |
| `resolution_controller.index_offset` | the entry in use, int32 | bytes | |
| `resolution_controller.table_pointer_offset` | the game's pointer to its table | bytes | |
| `resolution_controller.render_size_rva` | the width and height it renders at now | rva | |
| `resolution_controller.scale_pair_rva` | two floats, the bounds of its scale | rva | |

### With a TAA of its own: the pass and its images

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `taa.shader_hash` | the TAA's shader | hash | *needed* |
| `taa.upsampling_shader_hashes` | the same pass while the engine's own TAA upscaling is on; Kyty then turns that on with its upscalers. Also read by the run script and the plugin | hashes, at most 8 | none |
| `taa.color`, `taa.motion`, `taa.output` | the descriptors of its images | paths | *needed* |
| `taa.depth` | the same; null: it reads none | path | see `depth_source` |
| `taa.depth_source` | `depth_target`: the depth image the game drew last, through the descriptor another pass samples it with. `taa_static_v1` does that by itself | | `depth` is needed |
| `taa.formats` (`taa.formats.color`, `taa.formats.depth`, `taa.formats.motion`, `taa.formats.output`) | the formats these images have; a frame with another is refused | format | any |
| `taa.outputs` | for `taa_static_v1`, a TAA that writes two images, the picture and its history, in turn | two paths | `output` alone |
| `taa.history` | with `outputs`: where it reads its history, which shows which of the two that is | paths, the first counts | nothing is replaced |
| `taa.consumer_shader_hash` | the TAA is a draw, and this pass reads its result | hash | it is a dispatch |
| `taa.consumer_shader_hashes` | other passes that read it; only beside the one above | hashes | none |
| `taa.draw_history.view` | where such a draw has the descriptor of its own last picture; it writes the new one as its second target | `[register]`, up to 24 | `[8]` |
| `taa.draw_history.format` | the format of that image; the draw is replaced only when it is this | format | 71 |
| `taa.output_consumer.shader_hash`, `taa.output_consumer.output` | a later dispatch turns the result into the picture the game goes on with, written there: the upscaler takes that pass's place | hash, path | the TAA's place |
| `taa.keep_taa_flag` | a dword that is not 0 while the game needs its own TAA | path | never |
| `taa.exact_inputs.reactive_mask` | the descriptor of an R8 mask the TAA reads, for the upscaler's own. With it an upscaler at the last pass takes only frames whose images have exactly the `formats` (all four needed) and whose jitter was read | path | no mask, looser checks |

### Its numbers

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `taa.jitter.path` | the jitter, two floats | path | *needed* (`taa_static_v1`: measured) |
| `taa.jitter.units` | `uv`: a share of the image; `pixels`: render pixels | | `uv` |
| `taa.jitter.sign` | factors for x and y | two numbers | 1, 1 |
| `taa.motion_vectors` | `uv_current_minus_previous`, `uv_previous_minus_current`, or `ue4_velocity_depth_v1`: moving objects alone, encoded as Unreal Engine 4 does; Kyty fills in the rest from the depth | | *needed* (`taa_static_v1`: measured) |
| `taa.motion_reconstruction.view` | with that kind: the descriptor of the view's constants | path | *needed* with it |
| `taa.motion_reconstruction.clip_to_prev_clip` | the matrix in them | bytes | *needed* with it |
| `taa.motion_reconstruction.velocity_scale`, `taa.motion_reconstruction.velocity_bias` | decode the image: value x scale + bias | numbers | *needed* with it |
| `taa.render_size`, `taa.output_size` | the sizes it works at, two numbers each | paths | the images' sizes |
| `taa.size_units` | `uint32` | | floats |
| `taa.output_scale.path` | the descriptor of a buffer with the exposure the TAA multiplies its result with | path | 1 |
| `taa.output_scale.buffer_offset` | the float in it | bytes | 0 |
| `taa.camera.near`, `taa.camera.far`, `taa.camera.fov` | near and far plane and the vertical field of view, where nothing better is read | world units, radians | 0.1, 10000, 1 |
| `taa.depth_linear` | the depth is a distance; Kyty makes reversed depth of it, with a near plane of 0.1 | true, false | false |
| `taa.hlx_flags` | FidelityFX's creation flags for this input: 1 HDR, 8 inverted depth, 16 no far plane, 32 automatic exposure, 64 dynamic resolution | sum | 89; frame generation: `framegen_depth` |
| `taa.jitter_order.at`, `taa.jitter_order.from` | where the game's code takes the step of its jitters in each frame, for another number of steps in another order while one of Kyty's upscalers works at its TAA (`src/loader/taaJitterOrder.h` says what for): whole instructions that run at any place, the last of them `div rdi` (`48f7f7`), the count of frames by the number of steps, with the step in rdx after it. Not where the game works that number out at a set-up: it changes while the game runs. The change is made at every start, before the game runs; where the bytes differ, or another patch has changed them, the game's own steps stay. The log says what came of it (`[taa-jitter]`). `KYTY_TAA_JITTER_ORDER=0`, the PSSR route and Pro mode leave the game's code as it is. All of `taa.jitter_order` or nothing of it | rva; the bytes there, 5 to 8, as hex digits | the game's own steps |
| `taa.jitter_order.game` | the number of steps that the game sets its TAA up with on this route. With the game's own TAA its code keeps the number it has; this one is the least for an upscaler. While one of Kyty's upscalers makes the picture Kyty calculates it, 8 x (output / render size)^2 (`src/graphics/picture/adapters/taa/jitterRound.h`). It follows within half a second when the upscaler or the output changes, and with the render size as that settles. `KYTY_TAA_JITTER_ROUND=<steps>` sets it for a trial | steps, 1 to 72 | the game's own steps |
| `taa.jitter_order.places.at`, `taa.jitter_order.places.from` | only where the game's code has more than one sequence of places and Halton's (2, 3) is one: the instruction that takes a frame's step into ecx, when edx has the number of the sequence already. Behind it the code sets the flags before it asks for them. While one of Kyty's upscalers works, Halton's stands in for the game's own sequence there | rva; the bytes there, 5 to 8, as hex digits: `mov ecx, [...]` that runs at any place | the game's places, in Kyty's order |
| `taa.jitter_order.places.own`, `taa.jitter_order.places.halton` | the numbers of the game's own sequence on this route and of Halton's. When the game has chosen another one, or no jitter, its steps and places stay | 0 to 127, not the same | as above |
| `taa.jitter_order.places.first` | the first step to use: 1 where the game's code gives a corner of the pixel for 0 | 0 or 1 | as above |
| `taa.jitter_order.places.object`, `taa.jitter_order.places.kind_at` | the register that has the TAA's object at `taa.jitter_order.at`, by its number (rax 0, rcx 1, rbx 3, rsp 4 to rdi 7, r8 to r15), and where in the object the number of the sequence is | 0 to 15, not 2 (rdx); bytes | as above |
| `taa.noise_step.at`, `taa.noise_step.from` | where the code has a frame's number in edx, once a frame, before it writes it into the frame's record, from which the noise of its shaders goes. While one of Kyty's upscalers makes the picture, another number is written there (`src/loader/noiseOrder.h` says why; `KYTY_NOISE_ORDER=0`: the title's own). Whole instructions that run at any place and leave edx alone, in a function that calls others (Kyty's code uses its stack); behind them edx is only written into the record | rva; the bytes there, 5 to 8, as hex digits | the noise keeps the game's order |
| `taa.fade_pattern.table`, `taa.fade_pattern.table_hash` | which pixels of each block of 2x2 a see-through object has that fades between two detail levels: 32 words of 16 bits by the level of the fade, four bits a pixel. Kyty moves them with the frame while one of its upscalers makes the picture (`src/loader/fadePattern.h` says how); `KYTY_FADE_PATTERN_ORDER=0` leaves them. The game's code is changed at the start and its table never; where one byte differs nothing is changed. The log says what came of it (`[fade-pattern]`). All of `taa.fade_pattern` or nothing of it | rva; FNV-1a 64 over its 64 bytes, as hex digits | the game's own pattern |
| `taa.fade_pattern.reads`, `taa.fade_pattern.after_read` | where the code takes the table's address, each time as `lea rax, [rip + table]`; and what follows there, which has to set the flags before it asks for them | one to four rvas; 1 to 8 bytes as hex digits | the same |
| `taa.fade_pattern.frame_at`, `taa.fade_pattern.frame_code` | where the code writes the record of a frame, with the record's address in rsi and the frame's number in edx: whole instructions that run at any place, in a function that calls others (Kyty's code uses its stack) | rva; the bytes there, 5 to 8, as hex digits | the same |
| `taa.fade_pattern.records` | the two records, as rsi has them there | two rvas | the same |
| `taa.fade_pattern.indexes`, `taa.fade_pattern.thread_flags`, `taa.fade_pattern.thread_mask` | the number of the record, 0 or 1, that a thread works with: the second index for threads with one of the mask's bits in the byte at `thread_flags`, the first for all others | two rvas; bytes from the thread's block, with a sign; 1 to 255 | the same |

### What is measured, for `taa_static_v1`

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `taa.constants.buffers` | descriptors of constant buffers that may hold the jitter and the exposure | paths, none in registers | none |
| `taa.constants.tables` | tables that may hold them, by the way to their address | paths | none |
| `taa.constants.buffer_bytes` | how much of each is watched | bytes, 256 to 16384, a multiple of 64 | 2048 |
| `taa.jitter_from_image` | the TAA does not read its jitter: it is the pair of constants that moves with the picture | true, false | false |
| `taa.guide_lines` | the most lines of the copies of depth and motion | 360 to 2160 | 720 |

### The last pass, which scales the picture to the output

With a render size that is fixed at the start, Kyty's upscaler works here: the pass gets the upscaler's picture.

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `taa.upscale_composite.kind` | both read a table and the constants it points to, which begin with the scene's width and height as floats. `scene_ui_bicubic_v1`: the scene's descriptor is in the constants. `table_bicubic_v1`: it is in the table | | no last pass is known |
| `taa.upscale_composite.shader_hash` | the pass, a full-screen draw. Also read by the run script and the plugin: it offers the outputs below 4K | hash | no last pass is known |
| `taa.upscale_composite.scene` | for the first kind, as the next two lines: the scene's descriptor, by way of the constants. So it also says which registers have the table's address and where the pointer to the constants is in it | path of three numbers | no last pass is known |
| `taa.upscale_composite.table_bytes`, `taa.upscale_composite.constants_bytes` | the sizes of the two | bytes, 8 to 64 and 40 to 256 | the same |
| `taa.upscale_composite.inverse_size` | the constants go on with 1 / width and 1 / height | true, false | false |
| `taa.upscale_composite.table_ud` | the pair of registers with the table's address, and this and the next four for the second kind | 0 to 14 | no last pass is known |
| `taa.upscale_composite.table_bytes` | its size | bytes, 40 to 64 | the same |
| `taa.upscale_composite.scene_offset` | the scene's descriptor in it | bytes | the same |
| `taa.upscale_composite.constants_pointer` | the pointer to the constants in it; they begin with the scene's width and height as floats | bytes, a multiple of 8 | the same |
| `taa.upscale_composite.constants_bytes` | their size | bytes, 32 to 256 | the same |
| `taa.upscale_composite.scene_format` | the scene's format | format | 71 |
| `taa.upscale_composite.display_referred` | the scene is encoded for a display: no HDR and no automatic exposure in the upscaler | true, false | false |
| `taa.upscale_composite.draw_counts` | the vertices of the draw | list of 3 to 6 | 4 |
| `taa.upscale_composite.keep_taa_shader_hashes` | passes that need the TAA's result: while one runs the game keeps its TAA (only with `KYTY_UPSCALER_KEEP_TAA_HASHES=1`) | hashes | none |
| `taa.upscale_composite.effects_pass.shader_hash` | the full-screen draw of 3 or 4 vertices before the last pass that puts the scene and the effects made from it (glow, depth of field) together. With it the game's TAA runs, the effects are made from its result, and this draw gets the raw scene for the upscaler (`KYTY_UPSCALER_EFFECTS_FROM_TAA=0`: not). The TAA's colour must have the size of its output, and its format too where the TAA applies no exposure; where it does, the draw gets a copy with the exposure, for which the output must be four half floats (else the upscaler gets the resolved scene). Nothing may be drawn into either between the TAA and this draw: look in a pass capture | hash | the TAA is dropped, and the effects are made from the raw scene: the glow of small lights flickers |
| `taa.upscale_composite.effects_pass.table_ud`, `taa.upscale_composite.effects_pass.table_bytes` | the pair of registers with the address of its table, and all that it reads of that table | 0 to 14; bytes, 32 to 1280 | the pass is not known |
| `taa.upscale_composite.effects_pass.scene_offset` | the scene's descriptor in it: that of the TAA's output | bytes | the same |
| `taa.upscale_composite.effects_pass.scene`, `taa.upscale_composite.effects_pass.root_bytes` | in place of `table_ud` and `scene_offset`, where the registers name a table of pointers and one of them that table: the path to the scene's descriptor (register, pointer, offset), and all that the draw reads of the table of pointers | path of three numbers; bytes, 8 to 64 (`table_bytes` then at most 1216) | the same |
| `taa.upscale_composite.hdr.shader_hash`, `taa.upscale_composite.hdr.scene_format` | the pass the game has instead where it shows HDR, with the same table. Also read by the run script | hash, format | Kyty's upscalers work in SDR only |
| `taa.upscale_composite.hdr.display_referred`, `taa.upscale_composite.hdr.keep_taa_shader_hashes` | as above, for that pass | | false, none |
| `taa.startup_render_presets.patch` | the plans that fix the render size at the start, with `<preset>` in their name; read by the run script and the plugin. Kyty looks whether the object is there | file name | the game keeps its render size |
| `taa.startup_render_presets.game_lines` | the height the game itself renders at with its 4K output, where that is one size. A Render resolution saved as a percentage was a share of it, and a plan for another output is not larger, since the game plans its memory for it. Read by the run script and the plugin | lines | only a Fixed size becomes a preset |
| `taa.startup_render_presets.generator` | a script in this folder that makes such a plan for an output below 4K (`KYTY_RENDER_PRESET_SCALED=1`): `<preset> <output lines> <file> --version=<game.version>`; it prints the render size. Read by the run script | file name | the plans here, which are for 4K |
| `kind`, `presets`, `render_pair`, `setup` in `taa.startup_render_presets` | the same as numbers in the profile, of which `tools/upscaler-scan/kyty-render-preset` makes a plan; no file here has them | | |

### Frame generation

A frame's picture without its HUD, so that the HUD does not move with the scene. The three ways are described in `adapters/hud/ways.h`.

| Field | Meaning | Unit, values | Without it |
|---|---|---|---|
| `taa.hudless.encoding` | how the last pass gets HUD and scene into the display: `srgb_a2b10g10r10` blends both with sRGB alone; `replay_a2b10g10r10` also maps tones and dithers; `rgba8_composite` draws the scene, and the HUD comes after it | | the HUD moves with the scene |
| `taa.hudless.composite_shader_hash` | that pass | hash | the same |
| `taa.hudless.scene` | where it has the scene's descriptor; with `replay_a2b10g10r10` in registers | path | the same |
| `taa.hudless.ui` | for `replay_a2b10g10r10`: the registers with the HUD's descriptor | `[register]`, up to 24 | `[8]` |
| `taa.hudless.composite_shader_hashes` | for `rgba8_composite`, as all below: the same pass at other output sizes | hashes | none |
| `taa.hudless.hdr_composite_shader_hashes` | the pass where the game shows HDR | hashes | no picture without HUD in HDR |
| `taa.hudless.hdr_ui_blend_shader_hashes` | passes that blend the HUD into the scene before that one | hashes | the HUD comes after it there, too |
| `taa.hudless.hdr_ui_table.bytes` | those passes read through a table at registers 0 and 1: how much of it is read | bytes, 32 to 96 | 96 |
| `taa.hudless.hdr_ui_table.ui_offset` | the HUD's descriptor in it | bytes | 32 |
| `taa.display_mirror_x` | the last pass shows the picture mirrored, left to right: depth and motion are mirrored for frame generation | true, false | false |
| `taa.framegen_cadence` | `dynamic_only`: frame generation works only with the dynamic cadence | | both cadences |

## The game's own PSSR on a base console

`<title id>-<version>.pssr.json` (`"schema": "kyty-pssr-route"`, `"schema_version": 1`) says how one executable is made to send its PSSR packets on a base console
(`KYTY_PSSR_BASE=1`; the method is in `src/loader/pssrUnlock.h`). A title and version have the choice "PSSR" in the menu, the run script and the plugin because
this file is there. Addresses count from the executable's start, as `"0x..."`. All fields are needed but where it says so; a file with one missing or
wrong is not used, and the log names the field (`[pssr-base]`). Before anything is written every byte is compared, and what differs refuses the route.

For a game that calls the older PSSR library (`interface` `psml` or `psml_legacy`):

- It says more in a packet than the newer one, and in other places. `inputs` is written from the code that fills the packet in, never from what a run looks like: each word there
  says how a value is made. A thing whose meaning is not known is `left_out`, not guessed.
- Its flags are the newer library's 15 bits higher. `title_flags` in the log are the game's, `flags` Kyty's.
- It has no count of 0 in `blocks`: the games seen so far treat that as an error.
- With `KYTY_PSSR_TRACE=1` the line of a dispatch is `psml_dispatch`. `trouble` in `pssr_packet` says in words what keeps Kyty's upscalers from it, `mask_left_out` that there was a mask.
- `pssr_not_used` in the log: the route is open and the game runs its own TAA instead, for a setting or a scene of its own. The Upscaler row says so. With neither PSSR nor that TAA for 5 s of pictures it says that no 3D scene is there.

| Field | What it says |
|---|---|
| `game` | `title_id` and `version`, as in the name. Another region's title id is looked up by the one that `beta/image-options.json` names for it |
| `note` | for people, where the numbers come from. Not needed |
| `without_profile` | no upscaler profile is shipped for the executable: a Kyty upscaler runs on this route or not at all |
| `interface` | the PSSR library that the game calls: `mfsr2`, the newer one, or `psml` or `psml_legacy`, the older one with its later or its earlier dispatch. A call of another one gets the base console's answer, and the log says so. Not needed; without it `mfsr2` |
| `inputs` | what the older library's packets have that others do not, a word for each thing that was read in the game's code. What the file does not name is refused for Kyty's upscalers, with the reason in the log. Not needed |
| `inputs.depth` | `standard`: near is 0 and far is 1. Not needed; without it depth is reversed |
| `inputs.motion_offset` | `jitter_difference`: the motion offset is this picture's jitter less the one before, for the game's vectors hold the camera's jitter. Kyty compares the two in each packet. One that does not fit is a cut, and begins a new history (`pssr_cut` in the log), if it has a sign of one: the packet before was the game's own reset, the near or far plane is another, or the scene has no jitter after one that had. Any other is refused, and so are all while more than 6 in 600 packets do not fit (`pssr_offsets_unfit`), which the Upscaler row then says. Not needed; without it any offset but 0 is refused |
| `inputs.motion_curve` | `gamma_1`: the packets' motion gamma is 1, which bends nothing. Not needed; without it only 0 is taken |
| `inputs.reactive_mask` | `left_out`: the game gives a mask whose values' meaning is not known, and no upscaler gets it. Not needed; without it the mask's place in the older library's dispatch is not read, for only the game's code tells whether an address stands there. The log says when there is something in it |
| `inputs.previous_depth` | `left_out`: the game gives the depth of the picture before, which no upscaler of Kyty's takes. Not needed; without it a packet with one is refused |
| `held_back_mib` | for a game that takes all free direct memory at its start and the library's blocks after that: how much less it is told of until it has given the library its context's blocks. Not needed |
| `display_mirror_x` | for a game with a setting that mirrors the picture in its last pass: `pointer`, where the program keeps the address of that setting, and `value`, what it is when the picture is mirrored. PSSR's output is before that pass; frame generation, which works on the picture after it, goes by this setting and not by the profile's. Not needed |
| `code_bytes`, `image_bytes` | the size of its first segment, the code, in the file; the size that the image has at least. Copies of one version can differ in the first: then a list, with the size of each copy in which the places were read. Another size refuses the route, and the log has it |
| `compares`, `soc` | the `cmp byte [soc], 1` that choose PSSR, and the byte they read; Kyty changes the 1 to 0. Not needed with `patches` |
| `patches` | `at`, and the bytes there `from` and `to`, at most 8, as many as there were. Not needed with `compares` |
| `jitter_order` | patches like those above that give the game's jitters another order on this route (`KYTY_PSSR_JITTER_ORDER=0` leaves the game's own); where the bytes differ the game's order stays and the log says so. Not needed |
| `unchanged` | `at` and `bytes`: code around them that has to be as in the file, or another patch is in the way |
| `render_size` | `"scale_load"`: Kyty sets the render size, for each PSSR call; `"scale_code"`: Kyty sets it once, before the game runs; `"game"`: the game's dynamic resolution does |
| `scale_load` | with `"scale_load"`: where the PSSR path loads its render scale (`at`), and where Kyty's own load goes on (`resume`) |
| `scale_code` | with `"scale_code"`: the game's code that notes its render scale. `at` and `bytes`: where, and how much of it (at most 64); `sha256`: the sum of those bytes, for the file holds none of the game's code. `writes`: Kyty's own code over parts of it, each `to` at `at`, counted from the start of that code, one after the other; the bytes between them stay the game's. `scale_at`: where in `writes` the scale goes as a 32-bit float; the file has zeros there. The rows of the Render resolution then choose the size on this route, and no other size is written |
| `renderer` | with `"scale_load"`: what the renderer says of itself at each PSSR call. `support` with the bit `support_bit`, `mode` with `mode_value`; width and height of `render`, `post` and `display`; `pool` with `pool_pages` |
| `output_exposed` | `true`: what the game does after PSSR takes the output as already multiplied by the exposure that it gave PSSR, as its own TAA leaves it. No upscaler here does that, nor plain scaling, so Kyty multiplies the output by the exposure image's value on the GPU, whoever wrote it. A packet without such an image goes to no upscaler, and the log says why. Found in the game's code: its TAA applies the exposure and nothing after it does. Without it the picture is far too dark, or too bright. Not needed |
| `auto_exposure` | `true`: Kyty's upscalers that are not given the game's exposure image (all but QSSR) meter the picture themselves, for the pre-exposure in the packets does not tell them how bright it is. Not needed; without it they go by the pre-exposure |
| `vr` | `false`: the game never uses its PSSR for a VR headset, and nothing on the route changes the headset's picture. The route is open all the same; while the game shows its picture in a headset the Upscaler row says that the upscaler rests. Not needed; without it the game's PSSR is taken to serve a headset too |
| `render_lines` | `min`, `max` and `default` height of the render sizes on this route; `default` is the size without a choice. With `"scale_code"` also `step`, of which every height is a multiple, and `scale_of`, the lines that a Render resolution saved as a percentage was a share of: the same as without the route |
| `output` | width and height of the PSSR context's output |
| `blocks` | how many blocks the game allocates for the PSSR library (`shared`, `context`), and whether each by itself (`apart`) or in one piece. Kyty never reads them, so a game without memory to spare gets fewer, down to 0 |
| `blocks.size_kib` | how large such a block is and how it is aligned, 64 to 2048, a power of two: for a game that has less than its blocks of 2 MiB left and takes a count of 0 for an error. Not needed; without it 2048, as on the console |
| `blocks.memory_type` | the kind of direct memory that the game takes them with. Not needed; without it 11 |
| `blocks.table` | how many blocks the game's own table of them holds; a file that asks for more is not used. Not needed |

### A new title's PSSR route, step by step

A route is title data of the upscalers: one file as above, no C++ for the title, nothing in `beta/patches` or the Patches menu. The player sees it as
"Upscaling mode: PS5 Pro".

1. **Find the console's answer.** `sceKernelIsTrinityMode`, `sceKernelGetOperationMode` (3) and `sceAgcGetIsTrinityMode` say PS5 Pro. Find where the title
   keeps the answer and list every place that reads it.
2. **Open only the readers that belong to PSSR:** the start of the library (`sceSysmoduleLoadModule(0x137)`) and its context, the choice of the
   anti-aliasing or upscaler, the pass, the jitter and mip bias that go with it, and the release. Memory budgets, presets, display modes and ray tracing keep the
   base console's answer. Never change the kept answer or what Kyty reports: that switches all of them.
3. **`compares` or `patches`.** A `cmp byte [answer], 1` goes into `compares`. A call or another test becomes a patch of the same length, on whole
   instructions. Check that nothing jumps into the middle of one and that the flags and registers after it are what the code goes on with.
4. **`unchanged`** covers each of these places and the code that they rest on, so that another patch there refuses the route.
5. **Order.** What the title decides before its library is up has to hold when the library does not come up: its own picture has to remain then.
6. **`blocks`.** Read what the title does with the number the library asks for. A table of a fixed size needs `blocks.table`; one that takes none gets 0 and 0,
   and keeps that memory.
7. **`output` and render size.** `output` is the largest context the title makes; it may write a smaller picture of the same shape. For the render size: `"game"` where the
   title has a dynamic resolution, `"scale_load"` or `"scale_code"` where it has a fixed scale. A scale is never written as a patch: the menu, the log and the
   upscaler would not know the size. The range in `render_lines` is what the title's own checks and rounding allow.
   Look for a smallest size in front of the PSSR call: the rows offer 720 lines, and a title that goes back to its own TAA there may write a picture of the render size
   into the larger output.
8. **Jitter.** The offset in the packet has to be the one that the scene, and every pass at another size, was drawn with. Where the title changes it in between,
   `jitter_order` puts that right.
9. **Exposure.** Is an exposure image given, and is the pre-exposure the scene's or a constant? With a constant alone the file says `auto_exposure`.
10. **VR.** Does the title use PSSR for a headset? If not, `vr` is `false`. The route is open with a headset as well, so follow every place into a VR frame then:
   it is not reached there, or gives what the title's own code gives. One that would change the headset's picture has to ask the title's own VR flag.
11. **`note`** says which executable was read (the start of its sha256), what each place does, and whose finding it is.

Tests to extend: `tests/NativeGpuPssrBridgeTests.cpp` (what the file says; every file there is also read and broken field by field), the lists of titles in
`tools/kytyps5-native/tests/kyty-upscaler-test.sh` and `decky-plugin/tests/test_settings.py`.

One run with `KYTY_PSSR_TRACE=1` proves a route or not. In its log:

| Line | What it has to show |
|---|---|
| `[pssr-base] installed` | the title, the number of patches, the render size. `not installed` gives the reason |
| `[pssr-base] shared`, `context` | the library was started and the context made. `refused` gives the size and the blocks that the title asked for |
| `mfsr2_dispatch` | one for each picture; `rect` is the render size, `out` the output, `issues` 0, `reset` at cuts only, `jitter` below one pixel and changing |
| `pssr_packet` | `temporal_refusals` 0 and `hlx_contract` 1: an upscaler can take it, whichever is chosen; `action` is `hlx` when one did. `linear`: the picture is only scaled, and `reason` says why |
| `dispatch rejected`, `in_frame_refused` | none |

Then look at the picture: standing still, edges must not shake (jitter's sign or order); in motion nothing trails (motion's sign or scale); at a cut nothing of
the scene before remains.

## Unreal Engine's dynamic resolution in steps

`<title id>-<version>.drs.json`, schema `kyty-drs-grid`, `schema_version` 1. It says where the engine has the fraction of the output that it draws the next frame at,
so that Kyty can take it down to a step of 128x72 (`src/loader/drsGrid.h` says why and how). It is no upscaler profile, on purpose: the steps count with the game's
own upscaler too, a title may have no profile, and the menu must not offer an upscaler for this file. The run script and the plugin do not read it.

Kyty reads it at the start by title id and version, and changes the code before the game runs. All fields are needed. A file that cannot be used, a byte that
differs, a function with another hash: nothing is changed, and one line of the log says why (`[drs-grid]`). `KYTY_RENDER_DRS_GRID=0` leaves the engine's sizes. The
limits come from the title's entry in `src/loader/renderDrsBounds.cpp`; without one the code is changed and the sizes stay the engine's.

An address is a number, or a text as `"0x1234"`, from where the main executable is mapped. A register goes by its number: rbx 3, rbp 5, rsi 6, rdi 7, r8 to r15. The
others are Kyty's own there, or the stack's.

| Field | Meaning | Unit, values |
|---|---|---|
| `game.title_id`, `game.version` | as in the file's name | |
| `game.sha256` | of the executable that was read, for people. Kyty does not compare it: to hash the whole file would make each start longer, and the function's hash says more | |
| `drs_grid.function.at`, `drs_grid.function.bytes`, `drs_grid.function.sha256` | the function that works out the fraction, from its first byte to the next function's or its last. The facts below were read in all of it, so all of it is compared | address; bytes; SHA-256 as hex digits |
| `drs_grid.kind` | `store_indexed`: `at` stores the clamped fraction, `c5fa110488`, into an array with one for each thing that the engine scales (Unreal Engine 5). `after_clamp`: `at` is the last instruction of the clamping (Unreal Engine 4). Either way the fraction is in xmm0 | |
| `drs_grid.at`, `drs_grid.from` | the place: whole instructions that run at any place, and that no jump leads into the middle of. It has to lie before the engine compares the new fraction with the current one, or its count of frames without a change is wrong | address; the bytes there, 5 to 8, as hex digits |
| `drs_grid.next` | the bytes behind it, only compared | 1 to 8, as hex digits |
| `drs_grid.panic` | the register whose lowest bit is 1 after too many frames over the time: then the size goes down at once | register |
| `drs_grid.object`, `drs_grid.current` | the register with the engine's object, and where in it the fraction in use is; with `store_indexed` the array of them | register; bytes |
| `drs_grid.heap` | `store_indexed` alone: where the object has the address of that array when it is not in the object itself, else 0 | bytes |
| `drs_grid.budget`, `drs_grid.picture` | `store_indexed` alone: the register with the number of the thing that is worked at, and the one with the picture's number | registers |

What a run has to show: `[drs-grid]` says the sizes between the limits, and every half minute in which the size moves how often it did and at which lines;
`0 frames at none of the steps`, but for a few after a change of the output or the limits. A size that never moves proves nothing.

`tests/picture/drsGridTests.cpp` runs the generated code at every place that is shipped here.
