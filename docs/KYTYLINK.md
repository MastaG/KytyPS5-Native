# KytyLink

Shows a running title on another device in the home network and plays it from there: the finished picture for a screen, or both eyes for a headset when the
title is in VR, with its sound and Kyty's menu. It is one of the ways a title gets a headset, and VR does not need it ([VR.md](VR.md)). The TV goes on. The app and the way the two talk are a project of their own,
[KytyLink](https://git.positron.app/Etisare/KytyLink) (MIT); Kyty has the host's end of it for every title, with or without VR.

**Not tried with a title, an app in a window or a second machine yet.** Made-up frames were shown to the library's own app on one machine, by the test
`link_host_tests`. The app's controllers were made up there, too: none in a hand has played through it.

## Turning it on

Decky plugin, its side panel: **KytyLink** on; it counts from the next start of a title. Off, the default, nothing of it is there: no port, no thread, no memory. On,
and nobody there: one thread that waits. The menu's Console tab says "Ready", "Connected: ..." or "Not running" with the reason.

Pictures are coded by PyroWave, which Kyty's build does not make: [VR.md, The library](VR.md#the-library).

**Who may connect**: until there is pairing, whoever has the secret in `~/.config/KytyPS5-Native/kytylink.d/secret`. Kyty makes it at the first start with KytyLink on.
Copy it to the other device and give it to the app (`kytylink --secret FILE --connect <the BC-250>`). It is as good as a key: anybody who has it can play and watch.
Everything between the two is encrypted.

**Where Kyty listens**: TCP port 47800, at the machine's addresses in the home network only (192.168..., 10..., 172.16 to 31..., fd..., fe80...), and never at one that the internet can
reach. Of several network cards it takes the one that leads out of the house. Pictures go by UDP from a port that is there only while an app is.

## What is sent

- The picture as an SDR TV gets it, without Kyty's overlay, at the size that the app asks for and never larger than it is. HDR titles are turned into SDR, without the
  effects of the Picture tab. Never more than the app or the network takes: then pictures are smaller in bytes, or left out.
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

## Linked devices

The menu's row KytyLink (Settings, Console) opens the list: name, kind, connected or last seen. Cross unpairs one after a question, and ends its connection. Until
there is pairing nothing is on it but the app that is connected, which came in by the secret file and cannot be unpaired: a new secret shuts it out.

## Switches (the game's env file)

| Switch | What |
| --- | --- |
| `KYTY_KYTYLINK=0`, `1` | off or on for this title, whatever the system's switch says |
| `KYTY_KYTYLINK_SOUND=0` | the sound stays at the BC-250 |
| `KYTY_KYTYLINK_MENU=0` | Kyty's menu and dialogs on the TV only, for the BC-250's own controllers |
| `KYTY_KYTYLINK_EYES=0` | a headset is shown the TV's picture, also in VR |
| `KYTY_KYTYLINK_PADS=0` | the app's controllers, a headset's too, do nothing |
| `KYTY_KYTYLINK_PORT=<port>` | another port, 1024 to 65535 |
| `KYTY_KYTYLINK_AT=<address>` | test: listens there and nowhere else, for instance at `127.0.0.1` |

## Building

The library is taken from `3rdparty/kytylink`. Without it, or with `-DKYTY_KYTYLINK=OFF`, Kyty is built without KytyLink and is otherwise the same.
`link_tests` need no GPU; `virtual_pad_tests` and `headset_gamepad_tests` are about the controllers without the library; `link_host_tests` run on any Vulkan device, also one of software, with a stand-in for PyroWave, whose coder needs a graphics card.
