# KytyLink

Shows a running title on another device in the home network and plays it from there: the finished picture for a screen, or both eyes for a headset when the
title is in VR, with its sound and Kyty's menu. It is one of the ways a title gets a headset, and VR does not need it ([VR.md](VR.md)). The TV goes on. The app and the way the two talk are a project of their own,
[KytyLink](https://github.com/erewego/KytyLink) (MIT); Kyty has the host's end of it for every title, with or without VR.

**What was tried**, by one player, with the BC-250 on a cable, 28 and 29 December 2026:

- A Windows PC, the app in a window: PPSA38500, five sessions of 4 to 13 minutes with keyboard, mouse and DualSense, at 2560x1440, in SDR and on an HDR screen, with and without frame
  generation. Paired by the code on the TV. 13 to 16 ms from Kyty to the screen by the app's own count, hardly a picture lost.
- A Steam Frame on Wi-Fi: PPSA01556 in VR, once, 157 s: 55 to 66 pictures a second of 4000x2040 for both eyes, 18 to 21 ms. PPSA36082 flat, 4 minutes on the app's screen in the headset and
  8 minutes in a window started from Steam. In the first evening the title's own pace, the text and the angle of the controllers were not good; what was changed since has not been in a headset yet.
- PPSA01317 in VR with the headset app before this one ([VR.md](VR.md#the-headset-app)).

**Not tried**: a Quest, a Mac, a PS VR2 on a PC, HDR in a headset, and two players through the app. The sign "Weak network" compares
the rate with the one that was asked for. On the Steam Frame that is close to what its Wi-Fi carries, so the sign can show while the picture runs well (0.1 to 0.8 of a hundred pictures were lost). Everything else here was run with made-up frames and controllers by the tests, `link_host_tests` above all, on the BC-250's GPU as well.

## Turning it on

Decky plugin, its side panel: **KytyLink** on; it counts from the next start of a title. Without the plugin: `kytyps5-run.sh --kytylink on` and `off`, or the same with the AppImage. Whoever had the switch on before this version finds it off: it meant a link at this machine
alone then, and now it opens a port in the home network. Off, the default, nothing of it is there: no port, no thread, no memory. On,
and nobody there: four threads that sleep (one listens, one answers apps that look for this machine, one has the list of devices, one looks every two seconds for
[the service](#the-service)). The menu's Console tab says "Ready",
"Connected: ..." or "Not running" with the reason, and under it the version of KytyLink's library that this Kyty is built with; the plugin's side panel has that
version by its switch, also when no title runs. It is the one of the submodule `3rdparty/kytylink`, and nobody writes it down here.

**The firewall** has to let the home network in. The plugin's switch sees to it, on and off, and so does the AppImage's `--install-helper` (`--remove-helper` takes it back), or
`install-helper.sh` of a release. `--kytylink on` cannot, for it does not run as root: when it is needed it says the command, `sudo sh .../kytylink-firewall.sh open`. More: [The firewall](#the-firewall).

Pictures are coded by PyroWave, which Kyty's build does not make: [VR.md, The library](VR.md#the-library).

**Who may connect**: devices that are paired ([Pairing](#pairing)). Everything between the two is encrypted; what others in the network can see and do is in the library's
[SECURITY.md](https://github.com/erewego/KytyLink/blob/main/docs/SECURITY.md).

**Where Kyty listens**: TCP port 47800, at the machine's addresses in the home network only (192.168..., 10..., 172.16 to 31..., fd..., fe80...), and never at one that the internet can
reach. Of several network cards it takes the one that leads out of the house. When such an address goes or comes while a title runs (another network, a new lease of the router), Kyty listens
at the new one some seconds later, or as soon as the connected app has gone. Pictures go by UDP from a port that is there only while an app is.

## What is sent

- The picture as the TV gets it, without Kyty's overlay, at the size that the app asks for and never larger than it is. Never more than the app or the network takes: then pictures are smaller in bytes, or left out.
- **HDR**: an app whose screen shows HDR gets an HDR title's picture as it is, 10 bits in PQ, with the effects of the Picture tab as on an HDR TV. When the title changes between HDR and
  SDR, or the app's window its screen, the pictures follow without a new connection. It takes a quarter more bits. Made smaller, it is the light that is averaged, so that glints stay
  as bright. All other apps get SDR: made as for an SDR TV (white at 203 nits, levels for gamma 2.2) unless the player sets it otherwise at the app, without the effects of the
  Picture tab. Both eyes of a title in VR are SDR. Tried on one HDR screen, at a Windows PC; not in a headset.
- **Full colour** (4:4:4), on by default at the app: colour at every pixel, so that coloured text and thin lines are sharp. Without it pictures are coded in
  4:2:0, with colour at half the size each way. It takes half as many bits again, 1.5 a pixel in SDR and 1.875 in HDR: with that brightness is as good as before (measured with made-up
  pictures, in the library's `tests/full-colour.cpp`), and more of the graphics card's time and memory. With too few bits it looks worse than 4:2:0, so that goes out instead when the
  app's Bitrate leaves less than a quarter more than 4:2:0 takes, or the network does not carry it. That is found out without showing it: each connection begins in 4:2:0, whose pictures go out as fast as those
  in 4:4:4 would, and after about a second 4:4:4 follows, or not. The next try is after a minute, then ever more rarely, up to every ten, and at once when the player changes Full colour or Bitrate. Both eyes of a title in VR stay in 4:2:0, and so does a picture of more than
  18.9 million pixels. Without memory for it the app gets 4:2:0 at the same size and says so; only then smaller pictures are tried. The next connection tries again. On the BC-250, 1920x1080 with 60 a
  second (one run): coding 2.7 ms and not 2.3, waiting included, and 186 Mbit/s and not 124. The log says which it is ("pictures of 1920x1080, in 4:4:4"), and once why an app gets 4:2:0 that wants more.
- **How bright the app's screen goes** takes the place of what "Adjust HDR" saved for the TV, as long as the title is seen there in HDR: games ask for it (`sceSystemServiceGetHdrToneMapLuminance`) and
  draw their picture for such a screen. The app has it from Windows; on Linux it says nothing, and then the TV's values stay. `KYTY_HDR_*_NITS` go before it, nothing of it is saved, and when the
  app goes or the title is SDR, the TV's values are back. Many games ask only when they start: an app that is there by then counts from the first time on, one that comes later may come too late
  until the next start. The app is told what the title was given last, and tells its screen (HDR metadata).
- **What the player sets at the app** counts from the next picture on, without a new connection, for that app alone; the TV stays as it is, with `KYTY_HDR_TO_SDR`.
  **Bitrate**: a ceiling for all that is sent for the pictures but what was lost and is sent again. Where it would leave less than a tenth of a bit for a pixel, every second picture is
  sent, or every third: 3840x2160 with 50 Mbit/s is 30 a second. For SDR that is made of an HDR title: **Brightness**, from 100 to 300 nits for SDR's white, and **Tone mapping**.
  Natural is the TV's. Highlights gives way from 40 nits on (ITU-R BT.2390's curve for 4000 nits), so that there is more to see in what is bright. Contrast gives way from 0.9 of white
  on, with a tenth more contrast around middle grey. Both go by the strongest of red, green and blue, so that a bright colour does not become
  another one. Middle grey is the same in all three.
- While an app is shown the TV's picture, flips do not go to the display directly (`KYTY_DIRECT_PRESENT`), because Kyty has to have them.
- The sound; this machine is silent meanwhile unless **TV sound** says otherwise, or the app chose Watch. With a headset: while it is worn.
- Kyty's menu, messages, a title's dialogs and keyboard, over the picture.
- When there is no memory for the pictures, smaller ones are tried, then the app is sent away. The title goes on. The effects of the Picture tab are left out
  when there is none for them.
- That the title has ended. When it is restarted from the menu or goes on with its next program, the app looks for it again for half a minute. By the service it also hears how: only when the player
  left by the menu, or the title ended itself without an error, a minute after its first picture or later and at most half a minute after somebody pressed
  something in it, does Kyty say that the player did it, and then the app is silent. A title that ends itself otherwise may have given up, and the app says that it ended. An older Kyty says it of some ends from outside as well: the app and Kyty belong to the same version

## Controllers

Each controller of the app is one of Kyty's, as if it was plugged in here: with its own kind, name, buttons, touchpad, gyro and battery, a row in the
menu's Controllers, and the settings and the mapping of its kind. Others than the first join with Share and Options together (View and Menu on a Steam Controller or an Xbox pad, Minus and Plus on a Switch pad), or their PS button:
Kyty asks who plays with it, there as on the TV. Pressing anything else on one that has no player shows a line that says so.
While the question is there nobody else's input gets to the game. So it closes after 20 seconds, anybody can take it away (Circle or the PS button, Escape or F10), and that controller can ask again only a minute later.

**Which player** the one at the app is, he says there, and his first controller has that place as soon as it comes, without a press:

- **Play**, also with an app that knows no other choice: player 1. The controller at this machine that was player 1 is nobody's then and does nothing until Share and Options are pressed on it together, or its PS button: then the menu asks who plays with it. When the app goes, whichever of its controllers was player 1 last, it is player 1 again at once,
  unless it was switched off or has joined as another player; then the place is free, and the first press takes it. One that was put on player 1 on the menu's Controllers page gives way too, and is there again afterwards. So does a keyboard that is player 1 (`--keyboard-player 1`):
  while the app is there it is shared with player 1.
  While one of the app's controllers is away, with an empty battery or because the hands in the headset are down, the place waits for it or for another one of the app; a press at the machine does not take it. When the connection is lost the app counts as gone as soon as that is noticed.
  Whoever is at the machine gets the place at any time with Share and Options together on his controller, or its PS button; then the app's has to join in the same way.
- **Play as Player 2**: player 1 keeps his place. When somebody is player 2 the app shows it ("Taken"), and one that comes too late is told and sent away. A player whose controller is off keeps his place on the console, but an app may have it. In VR there is no player 2 ("VR game").
- **Watch**: he only looks on. His controllers are there, are no player's and take no place; in the game, in the title's dialogs and in Kyty's menu their presses do nothing. The PS button, or Share and Options together, asks who plays, as above, and that question is seen by all. A controller that joined is a player's as any other; those that did not still watch,
  and so does one that is made to leave on the menu's Controllers page. Choosing Play at the app ends it for all. The TV keeps its sound, its HDR and its pictures a second. There is no switch for it in Kyty: nothing of this happens unless an app asks for it. Not in VR ("VR game"), where the picture follows the head that wears the headset.
- He may change it while the game runs: the app's page Library, the game. The app is told which player it is, also when a controller has joined, has changed places or was made to leave, and offers the others; choosing the same as last time counts as well. What
  it had is given up at once, also while all of its controllers are off. After a lost connection it is as it was, also when somebody at the machine had taken the place back meanwhile.
- With `KYTY_PAD_PLAYERS=all` it is the same, but whoever gives way gets the next free place.
- What is held on a controller comes with it when it gets a place; what is held in the menu counts once it is pressed again.

**A menu of Steam's over the app**, in Gaming Mode: the title is told that the system covers it, as while Kyty's own Home menu is open, and many titles pause by themselves then. Under the same
switch, "Pause in menu" (`KYTY_MENU_PAUSE`), and for whoever plays there, not for one who only watches. Nothing is drawn here. For the title the app's
controllers are at rest and taken by the system, as all are behind the Home menu; those of this machine stay its own. A button that is still held afterwards counts once it is pressed again.
When the app is gone the title hears that nothing covers it any more; when it is lost without a word, after 4 seconds. An app after 0.1.0 says it.

The log says each time that player 1's controller is another one ("pad: controller 3 is player 1 now (chosen at the app), in place of controller 1").

Back to it go vibration, light and trigger effects, and, where the app says that the controller can play them, the haptics of a DualSense as they are and its
speaker. Without that, haptics become vibration, and the speaker is heard with the game. Its microphone is off unless the game listens and the app allows it.

After a lost connection each player has the controller back that it had. A headset's two controllers are always player 1 in a game in VR ([VR.md](VR.md)); in another one, which hangs before the player as a screen, they are who was chosen.

Not carried: the brightness of a DualSense's player lights. While another window than Kyty's has the BC-250's keyboard, presses do nothing, as with a
controller that is plugged in.

## The service

With it the app shows this machine's titles with their own pictures, also when none runs, and starts and closes them. It is a small program of its own, `kyty_emulator --link-service`, which
the same switch brings: a unit of the user's, `kytylink.service`, made and removed by `kytyps5-link.py` beside Kyty. Its process is called `KytyLink`, so that nobody takes it for a title that runs. Who does what, and what the two and the app say to each other, is in the library's
[SERVICE.md](https://github.com/erewego/KytyLink/blob/main/docs/SERVICE.md). Kyty's part is in `src/link_service/` and `src/graphics/presentation/link/atService.h`.

**While the service is there it has the door**, is found, pairs devices and keeps their list. A title that starts finds it before it opens a door of its own, and gets each app from it; a title that runs already
lets go of its door, and the app that is there notices nothing. When the service is gone the title goes on, and has its own door again after ten seconds. Without the service all is as in the rest of this page.
The menu's row says "Not running" with "Service is gone" for these ten seconds, "Switched off", or "Service not ready" when another program has the port.

**The titles** are those of `kytylink.d/titles.json`, which the plugin keeps up to date; without it `--kytylink on` is said again when there are others. **Their pictures** are `icon0`, `pic0`, `pic1` (while the title starts) and
`pic2` (the layer over both) of `sce_sys`, from the folder, the archive or the app overlay: the `.png`, and when there is none the `.dds` of that name, which is all that many titles have. The layer goes whole, and which part of it is a logo
is for the app to say; there is none when nothing can be seen in it. They are made small by the processor, one at a time and never while a title runs; the copies are in `~/.cache/KytyPS5-Native/link-art`, 256 MB
at most, and go when KytyLink is switched off. 100 titles take some 125 MB of that at 1920x1080 for an app that takes JPEG, and six times as much for one that does not: then those that were not asked for longest are made anew. A PNG with more than
8 bits for each colour, a DDS that is not one flat picture in BC7, and any of more than 3840x2160 pixels or 32 MB count as none, and the service's log says why.

**A start** is what the player would do at the TV: the title's Steam entry when Steam is up, else the run script, with the title shown as without Steam. Either runs in a systemd unit of its own. It waits until the title before
is put away and Steam is back, a minute and a half at most, and the screen that tells of a crash gives way to it. "On the screen" and "In the headset" count for that one start, whatever the title's VR setting says.

**HLX DLSS's one-time set-up**, which some starts do first for minutes: to the service it is the title, and loads (`src/graphics/presentation/link/setupThere.h`). So no app asks its player after two minutes whether to end it, and
one that closes the title stops the set-up too. How far it is only the TV shows: the protocol has no words for it.

**Closing** from another device: the TV says "Closing" with the device's name, and two seconds later the title ends as by the menu's Exit game. Nobody there has to agree. A title that does not
answer can be ended from outside; then nothing is shown of it.

**Who may**: every paired device, until "Can start games" is switched off for it in the plugin (`kytylink.d/watch-only`). Such a device still sees and plays, but Exit game and Restart game in Kyty's menu do nothing for its
controllers, nor does the menu's page of linked devices open for them. The code of a new device is not
in its picture: by it its owner could let in a second device, which may. Unpaired and paired again it has not got the right back.

| File | What |
| --- | --- |
| `kytylink.d/title`, `kytylink.d/service.lock` | the socket where titles find the service, and the lock that makes it the only one |
| `~/.local/share/KytyPS5-Native/.running-title`, `data/.ended-<title id>` | the run script's word on which title runs and how one ended (`src/link_service/titleRun.h`) |
| `kytyps5-next-start`, `kytyps5-steam-back`, `kytyps5-stopped` in `$XDG_RUNTIME_DIR` | the same: what the next start is to be, that Steam is being brought back, and which title was ended from outside |

## The entry "Steam"

With it the app's library has one entry more: Gaming Mode as a whole, with Steam's pages, its menu, and the games that are started there. **Off by default**, and a switch of its own, for **every paired device then has all of Steam**: it can start every game there, reach the plugin's
page and with it the rights and the codes of other devices, buy in the shop, write in the chat, switch the machine off, and sees and hears whatever is typed and played. This switch is all that is between a paired device and that.
The switch is **Steam** on the plugin's page **Linked devices**; without the plugin the file `~/.config/KytyPS5-Native/kytylink-steam` with the word `on`. It counts at once, also for whoever is in there: "Switched off". A device that may not start games does not get in
either ("Not allowed"), and is sent out when that right is taken from it. Nor does an app that is not paired and came [by a secret](#without-pairing-for-tests).

It is a program of its own, `kyty_emulator --link-steam` (`src/link_steam/`), which the service begins in the unit `kytylink-steam` when an app wants to see the entry. Its process is called `KytyLinkSteam`.

- **The picture** is gamescope's, by its PipeWire node: in the size of the screen, made smaller for the app here. It is some 25 to 30 ms later than a title's own (measured with one title at 40 pictures a second). In SDR: gamescope offers no HDR there yet. When it does, by a
  format with 10 bits in PQ, it is taken by itself.
- **Its pictures in the library** are Steam's own: its sign, its ground and its name, out of the Steam that is installed on the machine (`~/.steam/root`, `src/link_service/steamArt.cpp`). Kyty brings none of them, and shows the entry without the ones that are not there.
- **The sound** is what the machine's output plays, in two channels. The machine goes on playing it.
- **The PS button** is Steam's there: its menu, and Steam's own combinations. The app's panel opens as always by Share with both shoulder buttons held. In a title of Kyty the PS button is Kyty's menu.
- **Controllers** become Xbox 360 controllers of this machine, made by uinput, four at most, with vibration. Steam uses the layout for that kind. Not carried: gyro, touchpad, trigger effects, and a headset's own controllers.
  Where `/dev/uinput` cannot be opened there are none: the entry ends with "No controllers" as soon as the app has one, and the log says why.
- **A title of Kyty** that is started there takes over: its own stream is the better one. As soon as its run script begins, the controllers above are unplugged, for the title would take them for further players, and the entry ends. The app sees the title starting.
  A title that takes no part in KytyLink (`KYTY_KYTYLINK=0`) runs at the TV alone. The library shows it all the same, whoever has started it, once it is a second old: it cannot be seen there ("TV only", grey), and whoever may close titles closes it as any other.
  It hears no question of KytyLink's, so the service ends it as from outside: the emulator is told to end by the system, has some seconds for it, and the run script puts it away.
- **Whoever sits at the machine is told**: the plugin says "Connected" and "Disconnected" with the device's name, over a game as well. As long as somebody is there its icon has another colour, and its panel and its page have the name. One who is back within a minute is not
  told of again. The entry says it in a file before it makes a controller or takes a picture, and where that file cannot be written nobody gets in ("Not announced"). Without the plugin nothing shows it.
- **Steam has to run**, in Gaming Mode. While a title of Kyty runs Steam is mostly unloaded, and the entry says "Another game runs".

**gamescope can crash when a program that takes its picture goes in the wrong moment** (up to 3.17.4, its [issue 2641](https://github.com/ValveSoftware/gamescope/issues/2641)), and the game goes with it. So nothing is taken while nobody looks, and whatever ends the looking,
the capture first pauses, waits until gamescope has come to rest and has its pictures back, and only then goes. That has no limit in time: with a gamescope that hangs the entry's program stays, paused, with nobody in there, and the entry cannot be
opened again before it has gone ("Still ending"). Only one that has not begun to draw yet is waited for no longer than some six seconds. While another program takes gamescope's picture as well (a recording) it goes at once: that one keeps it running. When something else that the program waits for hangs, and it is to end or is switched off, the app, its controllers and the sound are out at once all the same, the capture is paused, and the program ends some seconds after gamescope has come to rest. If the program is killed there is no help; when the session itself ends that happens after 20 seconds.
All of this is tested with a made-up gamescope; a real one that hangs was not tried.

**A picture that the graphics card is late with** (a game keeps it busy): the app keeps the last whole one, and sound and controllers go on. When the card has had one picture for 3 seconds the entry ends with "No pictures".

**A screen that stands still**: gamescope makes a picture for PipeWire only when a window has changed since the last one, whoever got that. So whoever came back, or came second, would see nothing until something moves. When none comes the entry puts a window of two pixels, that
nobody can see, beside the one in front, and redraws it until there is one (`src/link_steam/stillScreen.h`). With gamescope before 3.17.2 it does the same while Steam's menu is open over a game that stands still, for there a change of the menu alone does not count; that part is a stopgap.

**Its memory**: 768 MB, above which it is slowed down, and 1 GB at the very most. What draws and codes goes first when the looking ends, so that a title that comes has the memory. When gamescope offers other pictures more than three times in half a minute it ends with "No pictures".

**When the machine is busy** with something that nothing may run beside, a measurement for instance, a sign keeps the entry away: somebody holds a lock on the file `kytylink.busy` in `$XDG_RUNTIME_DIR`. `flock $XDG_RUNTIME_DIR/kytylink.busy COMMAND` gives it for as long as the command
runs (not with `-n`). An entry that runs ends with "System busy", and none begins.

**A build without PipeWire's headers** has all of KytyLink but this entry: it is not in the library whatever the switch says, and `--link-steam` says so. The headers are needed only when Kyty is built; PipeWire's library is loaded when the entry begins, and Kyty runs without it.

## The firewall

`kytylink-firewall.sh open`, `close` or `status`, beside Kyty (`tools/kytyps5-native/`), is what all the others call. It knows ufw and firewalld and changes the one that is active, but switches none on or
off. Without an active one nothing is changed, also by `close`: rules that were made before it was switched off stay in its files.

| | Rules |
| --- | --- |
| From | 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, fe80::/10, fc00::/7; nowhere else |
| To | TCP 47800, and UDP 5353 where the firewall does not let multicast DNS in anyway: ufw does, firewalld in zones with the service `mdns` |
| ufw | with the comment `KytyLink` |
| firewalld | rich rules with the priority 4780, by which they are known again, in the zone of each network card that leads out of the house. They come after the zone's own, so what you forbid there stays forbidden. A card that gets another zone later needs `open` again |

They stay after a reboot, and after an update of the system: on SteamOS `/etc/atomic-update.conf.d/kytylink-firewall.conf` says that they are to be kept. `close` removes these alone, not a rule of yours for
the same port. For [another port](#switches-the-games-env-file): `open 50000`. Pictures need no rule. Rules that you made by hand for KytyLink before can go: `sudo ufw delete allow 47800/tcp`, for one.

ufw shows its rules to root only. So `--doctor` and `--kytylink on` can only say that it is on, not whether KytyLink is let in.

## On the performance overlay

While an app is connected Kyty's performance overlay (F2, or Monitoring in the menu) says how the game is seen there. On the TV and in the app, with or without VR. Without an app there
is not a word of it, nor in the view that has the frame rate only. Bar: `Link 16 ms`, and the word of Limit when there is one. Compact: one line. Full: a group of its own.
Developer details (Shift+F2): all of it, with the worst values and what the app dropped by cause. Only what is a fault has a colour.

Times are those in the middle of the last second. "-" is: not known, or nothing of it happened.

| Row | From | To | Without |
| --- | --- | --- | --- |
| Input | the app hears of a press or a stick's move | the game reads its controller | the controller's own delay, and what the game makes of it. A press that comes sooner after another one than a game could notice waits for its turn (at most some 50 ms), and that is not in it. After five seconds without a press: "-" |
| Encode | the graphics card has finished the game's picture | the picture is coded | what the game needed for it |
| Network | the picture's first piece is due | the last one it needs is there, also when it had to be sent again | pictures that never became whole. Pieces are spread over about two thirds of a picture's time on purpose, so at 60 pictures a second some 10 ms of it are no fault of the network |
| Display | the picture is whole in the app | it is handed to the screen or the headset | the screen's own delay, and the time the graphics card draws after that. Pictures with holes |
| Total | as Encode | as Display | the same. The app measures it as one, and it is not the sum of the others |

**Do they add up?** Encode, Network and Display do, to within 1 or 2 ms (measured on one machine). What is left: the middle of a sum is not the sum of the middles; Network and Display leave out pictures with
holes and Total does not; and the two machines' clocks are compared by messages there and back, as if both ways took equally long. Input is not a part of Total: from a press to the picture
that shows it are Input, the game's own time, and Total.

| Row | What |
| --- | --- |
| Bitrate | of pictures, with what was sent twice or again. Without sound and controllers |
| Quality | bytes that a picture may have, of what its size asks for: 100% is one bit a pixel, in HDR a quarter more, in full colour half as much again. It falls when the network is slow, or when there is no memory in the app or here. That a picture looks worse to the eye it does not say |
| Dropped | pictures of the game's in the last second that were not shown. Details have the causes: **not coded** (this machine's graphics card did not get to it before the next one came), **left out** (the network was still busy, or there was no memory), **uneven** (the game handed over several at once, and the next one took its turn), **lost** (on the way, or not enough of it came in time), **late** (whole in the app, but the next one took its place, and a refresh of the screen went by without a new picture) |
| Above its rate | the app's screen shows fewer pictures than the game makes. Not in Dropped, for nothing is wrong. Nor is a picture that the game did not make |
| Damaged | shown with holes in its fine parts. Not in Dropped |
| Longest gap | between two pictures that were shown one after the other: a stutter. It has a colour when it is longer than the game's own longest frame |
| Sound gaps | how often a piece of 2.5 ms was not there in time. Only when there were any. Without what the device's own sound system does |
| Head pose | VR: from asking the headset where the head is to handing it the picture that was drawn for that. The headset turns the picture by what the head did since |
| Headset | VR: pictures that the headset shows, and what the game makes. The headset fills in the difference |
| Limit | what keeps it from being smooth: **Game** (it is slower than its own rate, or this machine is too busy to code), **Network** or **Device** |

**Limit** is counted each second in pictures: for Game those missing from its own rate, not coded and uneven; for Network left out and lost; for Device late. Quality under 95% counts as one more for
whoever is the reason. The one with the most in the last five seconds is the word, from three pictures on; another one needs half as many again to take its place, and it goes after five seconds
in which none has cost anything. A game's own rate is the display's or a half, a third or a quarter of it, the next one above what it makes: so a game that is meant for 60 and
makes steadily 30 is not told from one of 30.

Not told apart: a page or menu of the app's over the game, or its window hidden, for a second or more, is not a gap.

How it gets there: the app tells its part (Display, Total, Dropped, the gaps and VR) once a second in a message of its own, and with each controller's state when it heard of the press. An app or
a Kyty that does not know of either skips it: then these rows have "-", and Dropped has only what is known here. What it costs without the overlay: 8 bytes in each controller's datagram, and
some numbers counted for each picture. How the game reads its controllers is looked at only while the overlay is on.

**Its position in a headset.** While the app in a headset is connected, the row "Performance overlay position" on the menu's first page is the headset's: it is remembered apart from the TV's
(`KYTY_OVERLAY_POSITION_VR`, for every game), and until it is changed there it follows the TV's. So do what it shows and its size (`KYTY_OVERLAY_LEVEL_VR`, `KYTY_OVERLAY_SCALE_VR`): what is chosen
while the headset is connected is the headset's, and the display beside it shows the same until the headset is gone; then it has its own back. The six corners and edges
are those of what you see in a game that is all around you, and not of a panel before you: 36 degrees to the side, 27 up and 32 down, or less in a headset that shows less; in a flat game they are
the picture's. Beside them it has Left hand and Right hand, below that controller, and Left sleeve and
Right sleeve, on that forearm, as with a watch. While that controller is off it is in front of the game.
While this menu is open it can be moved, and is also seen on the sleeve: point at it with the other controller, or hold that one to it, and hold the grip. Where you let go it stays at that hand, for every game;
the app remembers one place for the hand and one for the sleeve, and the other hand has the mirror image. Press that controller's stick while you hold it, and it is back where it was at first.
A game that does not open the VR controllers' ports has them as a pad, or is played with one: it has the corners and edges only. If a hand or a sleeve is chosen, such games have a corner of their own
(`KYTY_OVERLAY_POSITION_VR_PAD`, which the same row sets there), and until then the TV's.
At a hand it hangs below the controller's lower end, upright and turned to you; on a sleeve it lies along the arm. Both are seen only while your head points about that way and they are turned to your eyes. In a headset each style
(`KYTY_OVERLAY_LEVEL`) has one fixed size, and text that is too long for it is cut. `KYTY_OVERLAY_SCALE` says how wide it hangs; at 100 % it is at a hand 12 cm for the frame rate, 15 for the line, 22 for the bar and 24 for
both panels, and at a corner 30 degrees for these. While the game is paused it keeps its last numbers and says "paused". It comes in the same picture as the menu, below it, so that one is 1920x1560 and not
1920x1080 then (4 MB more in Kyty's image and as much in its copy). A KytyLink that is older than this has the corners and edges only: the
row says so, and a hand or a sleeve that was chosen before is where the TV has it until the app is updated. The former overlay (`KYTY_OVERLAY_NEW=0`) has one position.

`performance_overlay_link_tests <folder>` writes pictures of all views there, without a GPU.

## Pairing

1. In the app, choose this machine; it finds it by itself. A code of six digits comes on the TV, over the game and also when the menu is closed. In a headset it is there as well.
2. Type it in the app. From then on that device gets in by itself.

The menu has the rest: Settings, Console, KytyLink opens **Linked devices**.

**New devices** there is "Allowed" or "Blocked". Blocked, no new device can bring up a code, and one that is on the TV goes. Paired devices get in all the same. It is kept, for
all titles. If it cannot be saved the TV says "New devices, Cannot be saved", and it stays as it was.

**After five wrong codes** the device that typed them gets none for a while. It is a minute the first time, then two, four, eight and ten; a right code, or an hour without a wrong one, and
it is a minute again. Its app says how long; the TV says nothing. All other devices can be paired meanwhile, and "New devices" can be changed at any time. A code is good for two minutes and
one try; after a wrong one the app gets the next one.

**After a hundred wrong codes in a row**, however long that took and from whichever devices, without a right one among them, New devices is set to "Blocked" by itself, and the TV or Steam says so, once. It stays until somebody allows them again,
here or in the plugin, also when the machine was switched off meanwhile; and the count before that goes on in the same way. Paired devices notice nothing.

**After twenty wrong codes in all**, from whichever devices, there is one new code a minute at most, until an hour has passed without a wrong one. So nobody can guess by having many
addresses. An app that has to wait asks again by itself.

**The name under the code is what the device calls itself**, and a stranger can call himself anything. So it has a place of its own, away from the digits, with 24 characters and three
digits at most. If it is not your device: the PS button (or Share and Options together, F10; Menu and View in a headset), **Turn away**; in "Linked devices" it is the last row while a code is there, and asks first. That device is then not heard for ten
minutes. New devices stay allowed, and the same one could ask again by another address, which nobody can tell from another device. If it does, choose **Block new devices** there: that turns
it away and sets New devices to Blocked.

**Linked devices** has the one that is connected first, and when each of the others was there last. Cross unpairs one after a question: its connection ends, and it does not get in again
without a new code. A device can unpair this machine from its end, too; then it goes from the list. There is room for 64; then "New devices" says "List full". "Unpair not saved": the file cannot be written now, for
instance because the disk is full. The device does not get in, Kyty tries again, and only if the title ends before that works it is back with the next one. A new device is
not paired then: "Not paired, Cannot be saved" on the TV.

The **Decky plugin** has the same list with Unpair, New devices and Turn away: side panel, **Linked devices**, which is there while KytyLink is on. While no game runs it reads and
changes the files itself. While one runs it asks Kyty.

**The files** are in `~/.config/KytyPS5-Native/kytylink.d`, a folder that only you can read: `key`, by which paired devices know this machine (without it they all have to be paired
again), `devices`, `watch-only` (above), and `new-devices` with the word `allowed` or `blocked` and what Kyty has counted (`link/pairing.h`). Without that file new devices are allowed; with anything else in it they are blocked, and the log
says so. One program at a time writes them, the one that holds a lock on the folder (`flock`): the service, else the running Kyty, else the plugin for a moment. `control` is the
socket at which that one answers the plugin (`link/control.h`). The code is never written to a file or a log, and over that socket it goes only to who has said that he shows it (`watch`): the running title and
the plugin, when the service has the devices.

**Being found**: Kyty answers questions of the home network (multicast DNS, UDP port 5353) with this machine's name, the port and a mark of its key, in the networks where it listens
and nowhere else. It works beside a program that does the same for the system. A router, or a firewall that is not [open for it](#the-firewall), may keep the question away; then the address has to be typed in the app.

### Without pairing, for tests

Who has a copy of a secret gets in as well, but for the entry "Steam". Kyty makes none: it reads the file that `KYTY_KYTYLINK_SECRET` names, else `kytylink.d/secret` if somebody has put one there.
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
| `KYTY_KYTYLINK_SURROUND=1` | the sound in 5.1 or 7.1 for an app whose device has loudspeakers for it, also when the TV is stereo; the title is told of them while the app plays its sound, and a headset that says it has so many is no pair of headphones to it. Off, and for every other app: stereo |
| `KYTY_KYTYLINK_MENU=0` | Kyty's menu and dialogs on the TV only, for the BC-250's own controllers |
| `KYTY_KYTYLINK_EYES=0` | a headset is shown the TV's picture, also in VR |
| `KYTY_KYTYLINK_HDR=0` | an app gets SDR of an HDR title, also when its screen shows HDR |
| `KYTY_KYTYLINK_COLOUR=0` | an app gets 4:2:0 also when its player wants full colour |
| `KYTY_KYTYLINK_PASS=1` | the TV's picture is made ready for the app by a compute pass, and an app no longer sends the TV's pictures over the graphics queue (`KYTY_PRESENT_QUEUE`); without it, and with effects of the Picture tab or a second picture of the title's over the first, they are drawn |
| `KYTY_KYTYLINK_DUE=0` | the app is not told when each of the TV's pictures went to the display here (Frame pacing in its settings), and shows them as they come |
| `KYTY_KYTYLINK_BITS=8` | a headset gets 8 bits a colour, also when the title draws its eyes with 10 and the app can take them |
| `KYTY_KYTYLINK_RATE=0` | the frame rate that an app wants (its screen's, or what is set there) is no limit for the title |
| `KYTY_KYTYLINK_PADS=0` | the app's controllers, a headset's too, do nothing |
| `KYTY_KYTYLINK_SERVICE=0` | the title does not look for the service |
| `KYTY_KYTYLINK_PORT=<port>` | another port, 1024 to 65535; anything else and KytyLink does not run, "Wrong KYTY_KYTYLINK_PORT" |
| `KYTY_KYTYLINK_AT=<address>` | test: listens there and nowhere else, for instance at `127.0.0.1`, and is not to be found |
| `KYTY_KYTYLINK_TELLS_AT=<address:port>` | test: answers there, and nowhere else, those who look for this machine |
| `KYTY_KYTYLINK_BUSY=<file>` | test: another file for the sign that the machine is busy (the service and the entry "Steam") |
| `KYTY_KYTYLINK_SECRET=<file>` | test: who has a copy of this file gets in without being paired, but for the entry "Steam" |

What became of each picture, on the TV and at the app, and which were torn: `KYTY_FKAT=1`, [FKAT.md](FKAT.md).

## Building

The library is the submodule `3rdparty/kytylink`, pinned to a release of KytyLink: `git submodule update --init` brings it. Without it CMake warns,
and Kyty is built without KytyLink, as with `-DKYTY_KYTYLINK=OFF`. It is otherwise the same. Then the plugin's switch is greyed ("Not in this Kyty"), and with `KYTY_KYTYLINK=1` the menu
says "Not running", "Not in this build", and the log as well.
`link_off_tests` are for such a build.
For the entry "Steam" PipeWire's headers and xcb have to be installed (`libpipewire`, 0.3, and `libxcb`); CMake says when they are not found. `link_steam_tests` and `link_steam_entry_tests` have a made-up gamescope and a PipeWire of their own, and are skipped without PipeWire's programs.
`link_tests` need no GPU, and pair a device without one; `link_service_tests` have a program in the place of the emulator, of Steam and of systemd, and the real run script; `menu_headset_tests <folder>` draws the menu's pages and the code there; `virtual_pad_tests` and `headset_gamepad_tests` are about the controllers without the library; `link_host_tests` run on any Vulkan device, also one of software, with a stand-in for PyroWave, whose coder needs a graphics card.
`link_tests`, `link_service_tests` and `link_host_tests` run their cases side by side, each in a process of its own; with the name of a case they run that one, and `list` says the names.
