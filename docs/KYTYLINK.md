# KytyLink

Shows a running title on another device in the home network and plays it from there: the finished picture for a screen, or both eyes for a headset when the
title is in VR, with its sound and Kyty's menu. It is one of the ways a title gets a headset, and VR does not need it ([VR.md](VR.md)). The TV goes on. The app and the way the two talk are a project of their own,
[KytyLink](https://git.positron.app/Etisare/KytyLink) (MIT); Kyty has the host's end of it for every title, with or without VR.

**Not tried with a title, an app in a window or a second machine yet.** Made-up frames were shown to the library's own app on one machine, by the test
`link_host_tests`, which also pairs it by a code. The app's controllers were made up there, too: none in a hand has played through it.

## Turning it on

Decky plugin, its side panel: **KytyLink** on; it counts from the next start of a title. Whoever had the switch on before this version finds it off: it meant a link at this machine
alone then, and now it opens a port in the home network. Off, the default, nothing of it is there: no port, no thread, no memory. On,
and nobody there: three threads that sleep (one listens, one answers apps that look for this machine, one has the list of devices). The menu's Console tab says "Ready",
"Connected: ..." or "Not running" with the reason.

Pictures are coded by PyroWave, which Kyty's build does not make: [VR.md, The library](VR.md#the-library).

**Who may connect**: devices that are paired ([Pairing](#pairing)). Everything between the two is encrypted; what others in the network can see and do is in the library's
[SECURITY.md](https://git.positron.app/Etisare/KytyLink/src/branch/main/docs/SECURITY.md).

**Where Kyty listens**: TCP port 47800, at the machine's addresses in the home network only (192.168..., 10..., 172.16 to 31..., fd..., fe80...), and never at one that the internet can
reach. Of several network cards it takes the one that leads out of the house. When such an address goes or comes while a title runs (another network, a new lease of the router), Kyty listens
at the new one some seconds later, or as soon as the connected app has gone. Pictures go by UDP from a port that is there only while an app is.

## What is sent

- The picture as an SDR TV gets it, without Kyty's overlay, at the size that the app asks for and never larger than it is. HDR titles are turned into SDR as for an
  SDR TV (white at 203 nits, levels for gamma 2.2; `KYTY_HDR_TO_SDR=former` is the darker way of before), without the effects of the Picture tab. Never more than the app or the network takes: then pictures are smaller in bytes, or left out.
- While an app is shown the TV's picture, flips do not go to the display directly (`KYTY_DIRECT_PRESENT`), because Kyty has to have them.
- The sound; this machine is silent meanwhile unless **TV sound** says otherwise. With a headset: while it is worn.
- Kyty's menu, messages, a title's dialogs and keyboard, over the picture.
- When there is no memory for the pictures, smaller ones are tried, then the app is sent away. The title goes on. The effects of the Picture tab are left out
  when there is none for them.
- That the title has ended. When it is restarted from the menu or goes on with its next program, the app looks for it again for half a minute.

## Controllers

Each controller of the app is one of Kyty's, as if it was plugged in here: with its own kind, name, buttons, touchpad, gyro and battery, a row in the
menu's Controllers, and the settings and the mapping of its kind. The first one that is used is player 1 when nobody plays yet; else it joins with its PS button.
Back to it go vibration, light and trigger effects, and, where the app says that the controller can play them, the haptics of a DualSense as they are and its
speaker. Without that, haptics become vibration, and the speaker is heard with the game. Its microphone is off unless the game listens and the app allows it.

After a lost connection each player has the controller back that it had. A headset's two controllers: [VR.md](VR.md).

Not carried: the brightness of a DualSense's player lights. While another window than Kyty's has the BC-250's keyboard, presses do nothing, as with a
controller that is plugged in.

## Pairing

1. In the menu, Settings, Console, KytyLink opens **Linked devices**. **Pair device** there lets new devices ask, for two minutes: "Open until 14:32".
2. In the app, choose this machine; it finds it by itself. A code of six digits comes on the TV, over the game and also when the menu is closed. In a headset it is there as well.
3. Type it in the app. From then on that device gets in by itself. The first one that is paired ends the two minutes.

**After five wrong codes** nobody gets one for a while, and "Pair device" says until when: "Locked until 14:42". The TV says it as well when it happens. It is a minute the first
time, then two, four, eight and ten, so that nobody can guess; a right code, or an hour without a wrong one, and it is a minute again. The two minutes have ended then: open
"Pair device" anew.

**Until "Pair device" is used no new device can bring up a code.** Whether they always may is one line in `src/graphics/presentation/link/settings.h` (`NEW_DEVICES_ALWAYS`).
A code that is on the TV when the time ends stays as long as it is good (two minutes), and after a wrong one the app gets the next one.

**The name under the code is what the device calls itself**, and a stranger can call himself anything. So it has a place of its own, away from the digits, with 24 characters and three
digits at most. If it is not your device: the PS button (or Share and Options together, F10; Menu and View in a headset), **Turn away**; in "Linked devices" it is the last row while a code is there, and asks first. That device is then not heard for ten
minutes, and "Pair device" is closed: the same one could ask again by another address, which nobody can tell from another device. Open it again for your own.

**Linked devices** has the one that is connected first, and when each of the others was there last. Cross unpairs one after a question: its connection ends, and it does not get in again
without a new code. A device can unpair this machine from its end, too; then it goes from the list. There is room for 64. "Unpair not saved": the file cannot be written now, for
instance because the disk is full. The device does not get in, Kyty tries again, and only if the title ends before that works it is back with the next one. A new device is
not paired then: "Not paired, Cannot be saved" on the TV.

The **Decky plugin** has the same list with Unpair, Pair device and Turn away: side panel, **Linked devices**, which is there while KytyLink is on. While no game runs it reads and
changes the file itself, and Pair device is grey, because nobody would show a code. While one runs it asks Kyty.

**The files** are in `~/.config/KytyPS5-Native/kytylink.d`, a folder that only you can read: `key`, by which paired devices know this machine (without it they all have to be paired
again), and `devices`. One program at a time writes them, the one that holds a lock on the folder (`flock`): the running Kyty, else the plugin for a moment. `control` is the
socket at which Kyty answers the plugin (`link/control.h`), and only while a game runs. The code is never written to a file, a log or that socket.

**Being found**: Kyty answers questions of the home network (multicast DNS, UDP port 5353) with this machine's name, the port and a mark of its key, in the networks where it listens
and nowhere else. It works beside a program that does the same for the system. A router or a firewall may keep the question away; then the address has to be typed in the app.

### Without pairing, for tests

Who has a copy of a secret gets in as well. Kyty makes none: it reads the file that `KYTY_KYTYLINK_SECRET` names, else `kytylink.d/secret` if somebody has put one there.
"Linked devices" then says "Secret file in use", and one that came in by it is on the list while it is there and cannot be unpaired. It is as good as a key: remove the file when the test is
over.

```
(umask 077; openssl rand -hex 32 > ~/.config/KytyPS5-Native/kytylink.d/secret)
kytylink --secret FILE --connect ADDRESS      # on the other device
```

## Switches (the game's env file)

| Switch | What |
| --- | --- |
| `KYTY_KYTYLINK=0`, `1` | off or on for this title, whatever the system's switch says |
| `KYTY_KYTYLINK_SOUND=0` | the sound stays at the BC-250 |
| `KYTY_KYTYLINK_MENU=0` | Kyty's menu and dialogs on the TV only, for the BC-250's own controllers |
| `KYTY_KYTYLINK_EYES=0` | a headset is shown the TV's picture, also in VR |
| `KYTY_KYTYLINK_PADS=0` | the app's controllers, a headset's too, do nothing |
| `KYTY_KYTYLINK_PORT=<port>` | another port, 1024 to 65535; anything else and KytyLink does not run, "Wrong KYTY_KYTYLINK_PORT" |
| `KYTY_KYTYLINK_AT=<address>` | test: listens there and nowhere else, for instance at `127.0.0.1`, and is not to be found |
| `KYTY_KYTYLINK_TELLS_AT=<address:port>` | test: answers there, and nowhere else, those who look for this machine |
| `KYTY_KYTYLINK_SECRET=<file>` | test: who has a copy of this file gets in without being paired |

## Building

The library is taken from `3rdparty/kytylink`, which is not a submodule yet: `git clone https://git.positron.app/Etisare/KytyLink.git 3rdparty/kytylink`. Without it CMake warns,
and Kyty is built without KytyLink, as with `-DKYTY_KYTYLINK=OFF`. It is otherwise the same. Then the plugin's switch is greyed ("Not in this Kyty"), and with `KYTY_KYTYLINK=1` the menu
says "Not running", "Not in this build", and the log as well.
`link_off_tests` are for such a build.
`link_tests` need no GPU, and pair a device without one; `menu_headset_tests <folder>` draws the menu's pages and the code there; `virtual_pad_tests` and `headset_gamepad_tests` are about the controllers without the library; `link_host_tests` run on any Vulkan device, also one of software, with a stand-in for PyroWave, whose coder needs a graphics card.
