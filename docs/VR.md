# VR

A title made for the PS VR2 is played in a headset. Tried by one player in one headset, a Steam Frame: PPSA01317 for
whole races, through another PC with the headset app before KytyLink; and PPSA01556 with KytyLink's app in the headset itself,
once, for 157 s. Both apps show the pictures through OpenXR (SteamVR). A third title, PPSA12507, ran in VR with a made-up headset only.
PPSA01556 crashes at some of its starts in VR, in its own code. For its version 01.210.000 a patch is on from the start that is meant to prevent it
("VR start fix" on the menu's Patches page); it ran in 4 starts on the BC-250,
none of which crashed, with a made-up headset only. If it crashes, start it again. Not tried: a Quest, and a PS VR2 on a PC.
Its text over a sign that is examined lies 1.8 m away while the sign is nearer, so one of the two is seen double. A second patch for that version, "Examine
texts at what you look at", draws such a text at the distance of what is looked at. It is off; its code ran in a test with made-up captions, never in the title.

## What works

- Both eyes in 3D with the headset's own lenses, foveated pictures included; flat menus and films on a screen in the room.
- What a title lays over its 3D picture: flat panels in front of the eyes (texts, menus, effects) and a second 3D picture.
  They become part of the picture that goes to the headset. The panels are taken to be fixed to the head.
- Head and eyes, the middle and forward direction of the room, headset put on, taken off and unplugged.
- The headset's controllers: as Sense controllers for a title that opens those, else both together as one pad like others, with
  its row in Controllers, its own settings and mapping. Player 1 plays with it or with the pad that was used before it, by
  turns: whichever was pressed last. Vibration, and the haptic sound as vibration.
- Sound in the headset, the TV silent meanwhile (a row in the menu keeps both).
- Kyty's menu, messages, and a title's dialogs and keyboard in the headset, worked with its controllers. Menu and View
  together open the menu (without View: Menu and a press of the left stick). Each of them alone is Options in a title that has the Sense controllers.
- A title with Sense controllers learns where fingers rest: on the controllers of a headset that feel them by their own sensors, on others by what is pressed or pulled.
- Options held asks the title to reset the view. That a PS5 does so after a second, and for player 1's pad as well as for the right Sense controller, is taken
  to be so from one title's code. When the title reads no controller for more than 250 ms meanwhile, the second starts again. Without View, Menu that was held for longer than that before the stick is pressed resets the view first and then opens Kyty's menu.
- With KytyLink there is one center. A player who recentres in the headset's own software, SteamVR's for one, moves the headset's, and the title is asked to reset the view. Options held moves the headset's
  center in KytyLink's app to where the head is, and then the title is asked. SteamVR's own room stays as it is: no app can move that. This and SteamVR's
  recentring need KytyLink 0.1.3 or newer: with an older one Options resets the title's view alone. A title that resets its view by itself does not move the headset's center.

### What of it was seen, and where

- **In a headset** (Steam Frame, PPSA01317, on builds before this one): the picture in 3D and flat, the controllers in races,
  the sound and the haptics.
- **On the BC-250 with the headset app, but without a headset:** the head and the buttons were made up. Kyty's menu, opened,
  moved through and closed over a flat picture and in a race, one run each; the headset taken off and put on again; the app
  ended and started again. The menu, too, was on a build before this one.
- **In tests only:** the layers over a 3D picture; a title's dialogs and keyboard, messages, headset and controllers unplugged in the menu, and what
  the title gets of a button that is held while the menu closes, the app starts or the link stalls.
- **Not at all:** a title that opens Sense controllers, a second title, a second kind of headset.

## Turning it on

There is nothing to turn on for a title: with **VR headset: Automatic**, the default, one that supports VR plays in the headset when
one is there, wherever it comes from, else on the TV. The first that comes has the title until it goes. **Off**, on the
title's page in the plugin or in Kyty's menu, Console, keeps it on the TV. The row in the menu says the headset's name or
"No headset". It counts from the title's next start, but in one that a headset can come to the menu does it at once: Off unplugs
the headset and its controllers, Automatic plugs them in again. With `--vr` in a launcher's own arguments an Off is for that run only.

### Where a headset comes from

| From | What it takes | State |
| --- | --- | --- |
| Another device, by KytyLink | the plugin's **KytyLink** on ([KYTYLINK.md](KYTYLINK.md)), and its app | tried once on a Steam Frame; not on a Quest |
| Another PC, by the headset app before KytyLink | KytyLink off, and `KYTY_VR_LINK=1` in the title's env file ([below](#the-headset-app)) | tried with PPSA01317 |
| This machine, by its OpenXR runtime | `KYTY_OPENXR=1` in the title's env file, or `--vr` by hand | never tried here |

The runtime on this machine is not looked for without that word: the question loads its library, and SteamVR's starts SteamVR, for a
title that only happens to know VR. When none of the three is open, a title that supports VR runs as with Off: nothing listens or looks, and
the title is told what it is told without VR. In the code they stand side by side behind one interface
(`src/graphics/presentation/headsetSource.h`); a further one is written there and named in `headset.cpp`.

### Which title supports VR

One whose executable names the headset's library, `libSceHmd2`, among the modules it needs (`kyty_emulator --supports-vr <title>` says so).
For any other `--vr-auto`, which the run script passes, does nothing. One with the library only in a module
of its own is not found: it has the row in the menu, on Off, and Automatic there makes it look for a headset. A title that
goes on with a second executable keeps what the first had, an unplugged headset included.

## The library

The pictures are coded with [PyroWave](https://github.com/Themaister/pyrowave) (Hans-Kristian Arntzen, MIT), a library
of its own that Kyty's build does not make. Without `libpyrowave-shared.so.1` beside `kyty_emulator`, or where the
system's loader finds it, KytyLink is greyed in the plugin and "Not running" in the menu. `3rdparty/pyrowave` has the
header of the version Kyty was made with, commit a32b05e:

```sh
git clone https://github.com/Themaister/pyrowave && cd pyrowave && git checkout a32b05e
bash checkout_granite.sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && ninja -C build
cp -L build/libpyrowave-shared.so.1 <the folder of kyty_emulator>
```

Copied into the build folder before `cmake --install`, it goes into the package and the AppImage as well.

## The headset app

The one before KytyLink's app, which can do the same in a headset now; this one goes in a later version: `tools/headset-app`, built on its own (its `CMakeLists.txt` says what it needs) and from the same commit as Kyty.
With `KYTY_VR_LINK=1` and KytyLink off, Kyty waits for it; the menu's row "KytyLink" says what became of that. Kyty
listens on 127.0.0.1 only, so the app comes through a tunnel, which also decides who may:

```sh
ssh -N -L 127.0.0.1:5290:127.0.0.1:5290 <the BC-250>
headset-app
```

A cable or fast Wi-Fi: a race of PPSA01317 takes about 590 Mbit/s. The options are at the top of its `main.cpp`.

## Switches (the game's env file)

| Switch | What |
| --- | --- |
| `KYTY_VR_LINK=<port>` | with KytyLink off: waits for the headset app before KytyLink; `1`: port 5290 |
| `KYTY_OPENXR=1`, `0` | looks for a headset at this machine, or never does. Without it only `--vr` by hand does |
| `KYTY_VR_OVERLAY=0` | Kyty's menu and dialogs on the TV only, for the controllers of the BC-250 |
| `KYTY_VR_FINGERS=0` | a title with Sense controllers does not learn where fingers rest on them |
| `KYTY_VR_HAND_POSE=0` | such a title gets the hands as they are held. Without it: turned to where the controllers point, and the setting Angle on top. `<up>,<left>,<over>,<x>,<y>,<z>` (test): turned and moved by that |
| `KYTY_VR_STICK_EDGE=0` | such a title gets a stick exactly as the headset tells it. Without it: a circular rim is drawn towards a square, and a stick is at its end from 95 percent of the way. PPSA01556 then turns only when it is pushed straight to the side |
| `KYTY_VR_TRIGGER_STATE=0` | a title that asks the Sense controllers how far a trigger is in its effect hears "no effect". PPSA01556 may not fire then |
| `KYTY_VR_RESET_HOLD=0` | Options held for a second does not ask the title to reset the view |
| `KYTY_VR_RECENTRE=0` | the headset's center and the title's are two: recentring in the headset's own software does not ask the title to reset the view, and Options held does not move the headset's center |
| `KYTY_VR_UNSEEN=0` | a Sense controller that the headset's cameras do not see for 5 seconds counts as switched off, also when KytyLink's app knows that it is there, and while the headset's own menu is open. Without it: it stays connected. As long as the headset guesses its place the title gets that; after that it rests where it was last for 2 seconds, and is then not tracked |
| `KYTY_VR_MOTION=0` | a title does not learn how fast the headset and its controllers move and turn: it gets zeros that are called valid, and the turning of player 1's pad for the Sense controllers. Without it: the speeds of the last 50 ms, made from the poses |
| `KYTY_VR_LAYERS=0` | of a title's picture only the lowest layer: no panels, no second 3D picture. `room` (test): the panels are fixed to the room and not to the head |
| `KYTY_VR_START_FIX=0` | PPSA01556 01.210.000: without its patch "VR start fix", whatever the Patches page says |
| `KYTY_VR_VIRTUAL=1` | test: `--vr` without any headset counts as one that is worn; player 1's pad is its controllers |
| `KYTY_VR_TEST_GAZE=<x>,<y>` or `sweep` | test: stands in for an eye tracker |
| `KYTY_VR_TRACE=1` | test: the pictures' layers and times in the log |
| `KYTY_VR_HAPTICS_DUMP=<file>` | test: the haptic sound as the title gave it |

## What is missing

- Finding and pairing without SSH, starting a game from the headset: the KytyLink service.
- HDR (no headset here has it, and titles hand over ordinary pictures of 10 bits); the 90 Hz mode of a title; poses for the time a picture is shown.
- The Sense controllers' trigger effects; the microphone.
- A picture for the TV: it shows the title's squeezed eyes meanwhile.
- A headset at the machine itself was never tried here, and gets no vibration and no menu.
