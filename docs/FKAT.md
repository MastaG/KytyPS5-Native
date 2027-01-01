# FKAT

A measuring tool, off by default. Every picture says itself which one it is, in a strip of black and white blocks, so that it can be told what became of each: whether they come in the right order,
which are missing, repeated or late, how long each stays, and what a frame generator made of the time between two frames. A bar over the whole height at the left edge says the same in every piece of
it, so that a picture made of two, a torn one, shows as that. The bar is after the idea of NVIDIA's FCAT.

## Switching it on

1. `KYTY_FKAT=1` in the title's environment. The strip is in the middle of the upper edge, the bar at the left one. Kyty writes a line for every picture to `<title>.fkat.txt` beside the title's log
   (`src/graphics/picture/framegen/paceLog.h` has the lines), up to two million; the next start begins a new file.
2. At the app: `kytylink --fkat FILE`, in a window. For a run on this machine alone: `link_host_tests watch SECONDS FOLDER 0 fkat rate=280 hdr`; it writes `FOLDER/fkat.txt`.
3. `3rdparty/kytylink/tools/fkat.py FILE --host TITLE.fkat.txt --page out.html` says what it found and writes a page with a time line. `--host` alone is enough for what goes to the TV;
   `--list` gives a line for each picture: when, how long, real or generated, which, and where it is torn.

## Which way marked pictures take

With `KYTY_PRESENT_QUEUE` (on by default) a picture alone goes to the display by a compute pass, on a queue of Kyty's own. The marks were put in by draws at first, which that queue cannot do: with
`KYTY_FKAT=1` every picture then went over the graphics queue, and so did the copies of the title's display buffers. **A run with marks from before `KYTY_FKAT_PASS`, or without it, says nothing about the
compute pass and that queue**: it tested the way of pictures with a menu over them. What was found about the order of pictures, generators and the stream holds for that way.

`KYTY_FKAT_PASS=1` puts the same rectangles in the same colours into the picture by a compute pass (`src/graphics/presentation/window/markPass.h`), so that a marked picture goes the way that one without marks
goes. `link_host_tests` compares both, bit by bit. It is off by default; without it, or with `=0`, the marks are drawn. For a picture's format that a compute shader cannot write on this GPU they are drawn as well.

The log says which way the pictures of a run went. At the start: whether the marks are drawn or put in by the pass, and later once for each format in which they are drawn all the same. Each reason to go
over the graphics queue once, when it first comes ("a picture is drawn, on the graphics queue: ..."). And how many went by the pass, how many did not, and why, for the display, for the copies of the title's
buffers and for KytyLink's app: every 3600 pictures, when an app comes or goes, and at the end.

## What it shows

- **The strip**: real or generated; the title's frame, or for a generated picture both neighbours and the phase that was asked for; a count of the pictures as they are put up; the time
  (of the title's flip, as the frame is copied; of a generated picture, when it is put up); a checksum. It is drawn where a picture is put up, over what a generator made there, and once more over Kyty's menu.
- **The bar at the left edge** is drawn with the strip, in one go. It has 24 segments from the top to the bottom, each with the low 5 bits of the count, real or generated, and a sum of its own.
  Beside it is a stripe in one of 16 colours that come in a fixed order, each unlike the three after it: in a slow-motion video by a phone two colours above each other are a tear.
- **Torn**: two neighbouring segments or more belong to another picture than those above them. The script says how many pictures that are, at which heights (right to within half a segment, 2 % of the
  height), and which pictures the parts are of: `TORN: G 89..90 at 0.50, from 42 % down R 90`. In the page it is a red line under the picture, and a table.
  "Not read" is something else: less than half of the segments, or more than two beside each other, say nothing. The coder has worn them down, or the bar is there only in part.
- **Where a missing picture went**: spare (the app shows fewer), left out (the network), no free image, passed over (the coder was behind), replaced, crowded (the title was uneven), or sent and not shown.
  Pictures that the app has from after the end of the host's file are named as such.
- **The small bar under the blocks** is drawn into the title's own frames only, before the generator has them, and moves at a steady rate, 30 blocks a second. Where it is in a generated picture says of which
  moment that is: half way between its neighbours at phase 0.5. Two bars or a wide one: the generator laid the two frames over each other. FSR 3 dynamic does that with it (PPSA38500, 92 % of the pictures).
- **From the title's flip to the app's screen.** The clocks of two machines are compared by the messages there and back that the connection has anyway. That is right to within half of the
  shortest way there and back (0.1 to 0.3 ms on a cable, some ms on Wi-Fi), and the script says how much it was.

## Which tears the bar shows, and which not

The bar is drawn into Kyty's own copy of a picture, at the moment when it is put up. So it shows what goes wrong with a picture **after** that, and nothing that was wrong before.

| Where it is torn | Does the bar show it? |
|---|---|
| A picture's image is given to the next picture while the stream's copy, the coder or the display still reads it | Yes, where the new picture's bar is in it already: two pictures. Where only its content is there and its bar not yet, the lower or upper part has no bar: "not read", not "torn" |
| The app unpacks the next picture into the planes that are still being read | Yes, by the app's own reading |
| The TV or the monitor begins with the next picture in the middle of a refresh | Not to Kyty and not to the app: both see the picture before it. A capture card's or a camera's picture shows it. For people the stripe in colour is enough; the script does not read videos |
| The title goes on drawing into its frame while Kyty copies it | **No.** The bar comes after the copy and lies over both halves alike |
| A generator reads a frame that is half written, or writes on when its picture is put up already | **No** for the first: its picture gets a bar of its own, over all that it made there. The second only where it writes over the bar, and then as "not read" |
| A tear in the lowest two segments, 8 % of the height | No: one segment alone may be read wrong and does not count. At the top the strip helps out, from 4 % on |

The title's own tear would need a mark in the title's buffer **before** Kyty copies it. That is not built. What was looked at:

- *The bar into the title's buffer at the flip.* The presenter has that buffer only to read from, in the title's own tiling and often compressed. It would need a pass of its own for each kind, in the title's
  memory, for each flip; and it shows only what the title draws in the short time between that pass and the copy. Not cheap.
- *The time at the top and at the bottom of a frame* cannot be compared: a frame has one time, that of its flip, and no row has its own.
- *The same rows twice*: some rows from the title's buffer with the copy, and once more when the copy is done. If they differ, the title was drawing meanwhile. Only reading, and small: this would be the first to try.
- *The frame ledger's stamp* (`KYTY_FRAME_LEDGER=stamp`, `src/graphics/picture/ledger/stamp.h`) is the only thing now that goes into the title's own picture, behind the pass that makes it. It lies in one place, a quarter down.
  Over the whole height it would show a copy made of two frames, for titles whose upscaling Kyty knows.

For a generator the frames that it reads could have a second bar, as the strip has the small one that moves. But it lays two frames over each other or moves them, and what is left of black and white says little. The
waiting between the queues is the place to look when a generated picture is suspected.

## What it cannot

- It sees the stream, and for the TV when Kyty handed a picture over. When the TV shows it only a capture card can tell. The app says when its own screen began with a picture where the driver tells it.
- The small bar has no motion vectors and no depth: only the optical flow sees it. It shows that the generator moves things to the right moment, not that it does so for what the game says moves,
  and nothing about edges, what comes from behind, or the HUD.
- "From the flip" begins when Kyty copies the frame. What the title and its GPU work needed before that is not in it, nor is the controller.
- What a generator leaves out of its work is not tested. FSR 3 and MAKO FG take the HUD from the later frame where a title's picture comes without HUD; Kyty puts the strip into that picture as well,
  so that it counts as a part of the scene. A phase of 1.0 for every picture means that this did not happen.
- The strip covers 30 % of the width and 5.6 % of the height, the bar with its stripe 2 % of the width, and a generator sees both: do not judge the picture near them. No marks in a headset, in pictures under
  480 pixels wide, or in a build without KytyLink.
- A title that is killed loses the last 0.2 s of its lines at most; one that is left loses none.

**Size of the blocks**: 1/160 of the picture's width, 8 pixels at 1280x720. Tried on the BC-250 with noise of 3840x2160 made smaller and coded by PyroWave, 6 pictures of each kind, SDR and HDR (`fkat_sizes` of
the library). At 1280x720 all were read down to 5 % of the usual bytes (3 Mbit/s with 60 a second), at 3 % 5 of 12; none was ever read wrong. Blocks of 1/240 are as good there but nearer to failing (a margin of 0.16 instead
of 0.48), those of 1/320 fail at 10 %.

**The bar's** blocks are three quarters as wide, 6 pixels at 1280x720, and 7.5 high. Tried with the same noise, half of the pictures torn, but not on a graphics card: PyroWave's coder was done once more on the processor
(`tests/processor-coder.cpp` of the library; it leaves about as much as the card did: at 3 % 66 of 200 strips were read, and 5 of 12 there). Of 100 pictures each, SDR and HDR, 50 of them torn:

| Picture, share of the usual bytes | whole ones read | torn ones found | false tears, wrong pictures |
|---|---|---|---|
| 1280x720, 5 % | 50, 50 | 50, 50 | 0 |
| 1280x720, 3 % | 50, 41 | 49, 49 | 0 |
| 1280x720, 2 % | 39, 3 | 47, 26 | 0 |
| 1920x1080, 1 % | 13, 0 | 44, 22 | 0 |

All others were "not read". Nor was one of 300,000 bars torn that were worn down by noise until six in ten could not be read.
