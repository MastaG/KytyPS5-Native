# VR

A title made for the PS VR2 is played in a headset at another PC: Kyty sends the pictures over the home network to its
headset app, which shows them through OpenXR (SteamVR). Tried with one title, PPSA01317, one PC and one headset.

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
  together open the menu (without View: Menu and a press of the left stick).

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

1. Decky plugin, its side panel: **KytyLink** on ([KYTYLINK.md](KYTYLINK.md)). Off by default, for the whole system.
2. On the PC: KytyLink's app for a headset. **It does not exist yet**; until then the headset app below, which needs KytyLink off and `KYTY_VR_LINK=1`.

A title that supports VR then plays in the headset when one comes, else on the TV. **VR headset: Off**, on the title's page in
the plugin or in Kyty's menu, Console, keeps it on the TV; the default is Automatic. Both switches count from the title's next
start, but in the menu of a title that was started for a headset the row does it at once: Off unplugs the headset and
its controllers, Automatic plugs them in again. With `--vr` in a launcher's own arguments an Off is for that run only.

A title supports VR when its executable names the headset's library, `libSceHmd2`, among the modules it needs
(`kyty_emulator --supports-vr <title>` says so). Any other runs as with KytyLink off. One with the library only in a module
of its own is not found: it has the row in the menu, on Off, and Automatic there makes it look for a headset. A title that
goes on with a second executable keeps what the first had, an unplugged headset included.

The menu's Console tab then says what the link does: "Ready", "Connected: ..." or "Not running", with the reason
(the port is taken, or the library below is missing).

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

The one before KytyLink, which goes when KytyLink's app has a headset's face: `tools/headset-app`, built on its own (its `CMakeLists.txt` says what it needs) and from the same commit as Kyty. Kyty
listens on 127.0.0.1 only, so the app comes through a tunnel, which also decides who may:

```sh
ssh -N -L 127.0.0.1:5290:127.0.0.1:5290 <the BC-250>
headset-app
```

A cable or fast Wi-Fi: a race of PPSA01317 takes about 590 Mbit/s. The options are at the top of its `main.cpp`.

## Switches (the game's env file)

| Switch | What |
| --- | --- |
| `KYTY_VR_LINK=<port>` | with KytyLink off: the headset app's port; `1`: 5290, `0`: a headset at the BC-250 itself, through OpenXR. With the title's row on Off nothing does |
| `KYTY_OPENXR=0` | no headset at the BC-250 itself |
| `KYTY_VR_OVERLAY=0` | Kyty's menu and dialogs on the TV only, for the controllers of the BC-250 |
| `KYTY_VR_LAYERS=0` | of a title's picture only the lowest layer: no panels, no second 3D picture. `room` (test): the panels are fixed to the room and not to the head |
| `KYTY_VR_VIRTUAL=1` | test: `--vr` without any headset counts as one that is worn; player 1's pad is its controllers |
| `KYTY_VR_TEST_GAZE=<x>,<y>` or `sweep` | test: stands in for an eye tracker |
| `KYTY_VR_TRACE=1` | test: the pictures' layers and times in the log |
| `KYTY_VR_HAPTICS_DUMP=<file>` | test: the haptic sound as the title gave it |

## What is missing

- Finding and pairing without SSH, starting a game from the headset: the KytyLink service.
- 10 bits and HDR; the 90 Hz mode of a title; poses for the time a picture is shown.
- The Sense controllers' trigger effects and finger touch; the microphone.
- A picture for the TV: it shows the title's squeezed eyes meanwhile.
- A headset at the BC-250 itself was never tried here, and gets no vibration.
