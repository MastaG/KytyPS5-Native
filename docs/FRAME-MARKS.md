# Frame marks

A measuring tool, off by default. Every picture says itself which one it is, in a strip of black and white blocks, so that it can be told what became of each: whether they come in the right order,
which are missing, repeated or late, how long each stays, and what a frame generator made of the time between two frames.

## Switching it on

1. `KYTY_FRAME_MARK=1` in the title's environment. The strip is in the middle of the upper edge. Kyty writes a line for every picture to `<title>.marks.txt` beside the title's log
   (`src/graphics/picture/framegen/paceLog.h` has the lines), up to two million; the next start begins a new file.
2. At the app: `kytylink --marks FILE`, in a window. For a run on this machine alone: `link_host_tests watch SECONDS FOLDER 0 marks rate=280 hdr`; it writes `FOLDER/marks.txt`.
3. `3rdparty/kytylink/tools/frame-marks.py FILE --host TITLE.marks.txt --page out.html` says what it found and writes a page with a time line. `--host` alone is enough for what goes to the TV;
   `--list` gives a line for each picture: when, how long, real or generated, and which.

## What it shows

- **The strip**: real or generated; the title's frame, or for a generated picture both neighbours and the phase that was asked for; a count of the pictures as they are put up; the time
  (of the title's flip, as the frame is copied; of a generated picture, when it is put up); a checksum. It is drawn where a picture is put up, over what a generator made there, and once more over Kyty's menu.
- **Where a missing picture went**: spare (the app shows fewer), left out (the network), no free image, passed over (the coder was behind), replaced, crowded (the title was uneven), or sent and not shown.
- **The bar under the blocks** is drawn into the title's own frames only, before the generator has them, and moves at a steady rate, 30 blocks a second. Where it is in a generated picture says of which
  moment that is: half way between its neighbours at phase 0.5. Two bars or a wide one: the generator laid the two frames over each other. FSR 3 dynamic does that with it (PPSA38500, 92 % of the pictures).
- **From the title's flip to the app's screen.** The clocks of two machines are compared by the messages there and back that the connection has anyway. That is right to within half of the
  shortest way there and back (0.1 to 0.3 ms on a cable, some ms on Wi-Fi), and the script says how much it was.

## What it cannot

- It sees the stream, and for the TV when Kyty handed a picture over. When the TV shows it only a capture card can tell. The app says when its own screen began with a picture where the driver tells it.
- The bar has no motion vectors and no depth: only the optical flow sees it. It shows that the generator moves things to the right moment, not that it does so for what the game says moves,
  and nothing about edges, what comes from behind, or the HUD.
- "From the flip" begins when Kyty copies the frame. What the title and its GPU work needed before that is not in it, nor is the controller.
- What a generator leaves out of its work is not tested. FSR 3 and MAKO FG take the HUD from the later frame where a title's picture comes without HUD; Kyty puts the strip into that picture as well,
  so that it counts as a part of the scene. A phase of 1.0 for every picture means that this did not happen.
- The strip covers 30 % of the width and 5.6 % of the height, and a generator sees it: do not judge the picture near it. No strip in a headset, in pictures under 480 pixels wide, or in a build without KytyLink.

**Size of the blocks**: 1/160 of the picture's width, 8 pixels at 1280x720. Tried on the BC-250 with noise of 3840x2160 made smaller and coded by PyroWave, 6 pictures of each kind, SDR and HDR (`mark_sizes` of
the library). At 1280x720 all were read down to 5 % of the usual bytes (3 Mbit/s with 60 a second), at 3 % 5 of 12; none was ever read wrong. Blocks of 1/240 are as good there but nearer to failing (a margin of 0.16 instead
of 0.48), those of 1/320 fail at 10 %.
