# The path of a picture

From the game's frame to the one on screen: which frame it is, its upscaling, the frames made between, and who may have the memory for it.

| Folder | Holds | Layer |
|---|---|---|
| `base/` | the log line, the clock, sizes | 0 |
| `gpu/` | guest reads, own buffers, the control page with Kyty's programs, command words | 1 |
| `memory/` | what is free, whether something fits, which stage takes its memory first, memory lent back to the system | 1 |
| `facts/` | what is known of one executable, as plain data | 1 |
| `ledger/` | which frame a flip shows, so whose guides it has, and two checks of it: beside the code before it, and by a number in the picture | 2 |
| `upscale/`, `framegen/` | the two stages; neither knows the other | 3 |
| `adapters/` | how a game asks for upscaling: PSSR, FSR 3, its own TAA; what frame generation takes from its frame: `guideCopy`, `hud/` | 4 |
| `titles/` | reads those facts from their files (`profileReader`), checks the running executable, sets its render size | 5 |
| `control/` | the player's settings, environment switches, status and reasons | 6 |
| `run/` | one game's run: the objects that join the modules (`gameRun.h`), and what the emulator asks of them (five headers) | 7 |

A generator that needs Vulkan or a vendor's SDK is a folder of its own under `framegen/`, as Kyty's own FSR 3.1 is under `upscale/` (`fsr31`), and
`picture_tests` builds only those of its files that need neither. `picture_generator_tests` runs the frame generators whole, with the real SDK
over a made-up Vulkan device and a stand-in for MAKO FG's program (`tests/generators/`).
Frame generation is one object, `framegen/stage`: it owns what it is doing (the table in `stageState.h`, from which the menu's rows, the overlay
and whether frames are copied for it follow), asks for all its memory before any of it is taken, and gives all of it back when it pauses.
What the presenter shows when is decided in `framegen/` too (`dynamicCadence`; at 2x `realFramePace` with VRR and `slotPace` at a fixed refresh rate; `doubleCadence`, `pairs`; counted and logged by `shownCounts` and `paceLog`); it is
carried out in `presentation/window/frameGen*`, on the presenter's queue and swapchain. At 2x a real frame waits for its generated one
for half the game's interval at most, and besides for one refresh of the display with VRR, but one *vblank of the title's* at a fixed refresh rate (16.7 ms at 60 vblanks a second, also on 120 Hz): a
flip is taken at a vblank there, so a game that is not even has its frames up to one vblank from their place, and with a limit of one refresh the pictures would go out as uneven as they came. Both are longer by what the GPU needs for a
generated picture that would miss its refresh.
`dumpNumber` and `fidelityFxBytes` serve both generators.
`framegen/mako` is MAKO FG by Eugenio Segala: its terms, and what Kyty takes from it, are in `generator.h` there.

An include points to its own or a lower layer. The lower layers know no game, menu, file or setting: what they need arrives as an argument, or through one struct
of functions that `run/` or `native_gpu/nativeUpscaler.cpp` fills before the first packet.

`run/` is one object of objects, `GameRun`, each made with references to those before it: `Title` (what is known of the executable), `Choices` (the player's), `OwnPage`
(the control page), `Guides` and `HudPicture` (what frame generation takes), `Upscaler` (its run, its images, the memory it is lent), `Frames` (the game's passes
into commands; it has the frames' lock) with `InFlight` (the frame worker's), `FlipPairing`, `Changes` (what a change of the choices sets off) and `Notices` (what
the player is told). The rest of Kyty is reached through `emulator.h` alone, and asks through five headers of plain functions, one a kind of caller:
`record.h` (the translator), `marks.h` (the end marks), `present.h` (VideoOut and the presenter), `desk.h` (the menu), `start.h` (the start and the game's threads).
`native_gpu/nativeUpscaler.cpp` fills the one and answers the others with the one `GameRun` there is; `nativeUpscalerOff.cpp` answers in a build without the
upscaler. `native_gpu/nativeUpscaler.h` is all five under their former name.

The way of a frame through `adapters/`: a pass or a packet of the game's gives a `CapturedFrame`; `frameFit` says whether its images fit the upscaler's,
`writerChoice` who writes the picture, and `frameCommands` puts the work into the game's commands. `pssr/` and `composite/` (the upscaler at the game's last
pass) hold what only those two ways need. `passFilter` tells the scanner which passes have to be seen at all.

Rules, checked by `picture_rules_tests` (what still breaks them is listed in `tests/picture-rules-known.txt`, and that list only shrinks):

1. An include points to its own or a lower layer. What may be had from the rest of the emulator, and by whom, is a short list in the test (`kOutside`).
2. `getenv` only in the source files of `control/`, not in its headers: their code runs wherever they are included.
3. No title id in code (`control/imageOptionsCatalog.h` is generated from data and may hold them). What a title needs is data (`beta/title-profiles/README.md` names every field); what several titles need is a feature.
4. At most 800 lines a file, 120 a function.
5. State lives in an object with an owner: no variable at namespace scope. What a function keeps (`static`) the test does not find, so read for it: the one
   object of its kind, a count that limits or fills lines of the log, or the last number given out, and nothing else; in `run/` not even that. What cannot be
   made with its object is a `Late` member (`run/late.h`).
6. A decision has a test that needs no GPU, no game and no helper program.

Threads. RECORD translates or scans the game's commands; MARK reports the GPU's end marks; PRESENT shows pictures; each stage has one thread of its own.
RECORD, MARK and PRESENT never wait, allocate GPU memory, read files or start programs; what a frame generator needs of that is an errand of its stage's
thread (`framegen/errands.h`), and until it is over the game's frames are shown alone. PRESENT has four exceptions, all for frame generation:

- A generator's images, FidelityFX's contexts for them, for which its SDK compiles its shaders (probably the longest thing left here; not measured), and the
  import of the guide buffer. It makes them at the generator's first frame and once for each change of the frames' size, format or encoding, of the guides'
  largest size, or of that buffer, and frees them then and at the generator's end. Before it frees any it waits for its last submission (FSR 3: for its
  whole queue), for only that says when they are free. (It also waits for a GPU that is more than three frames behind it.)
- The answer of MAKO FG's program to each frame: 100 ms at most. After three late ones with no generated frame answered in time between them it asks no
  more (`mako/program.cpp`); a program that is late only now and then costs that each time. A frame that the program has promised and never makes holds
  PRESENT's queue for 3.5 s (`mako/programLink.cpp`).
- When it makes MAKO FG's generator it asks the file system whether the program, or the model, is there (`MakoModel::HostPath`, `ModelFolder`). It opens no file.
- The diagnostics, dumps and the pacing log, write their files on it.

Nobody calls out of a module while holding its lock, or does long work under a lock that one of the three takes; a line of the log that is made under
such a lock is written after it (`LogLater`). Only the few lines of `gpu/`, about errors and reads, are written where they arise.
