# KytyPS5-Native for the BC-250 (`bc250` branch)

PS5 games on the **AMD BC-250**, the board with the PS5's APU, under Linux. This is MastaG's fork of
[Superkeka's KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native) with
[dmorazasanchez's beta](https://github.com/dmorazasanchez/KytyPS5-Native-beta) (upscalers, frame generation) and
Superkeka's `dev` merged in, plus work from UnicronNL, erewego, onlinermm and others on asset streaming, GPU memory
mapping and frame pacing ([what changed](docs/BC250-CHANGES.md)). The game's GPU commands run natively on the
BC-250's GPU after a light translation.

> [!IMPORTANT]
> Unaffiliated with Sony Interactive Entertainment or PlayStation. No games, firmware, keys or saves are included.
> Use only game files you obtained legally.

[Download](#download) · [Requirements](#requirements) · [Set up the system](#set-up-the-system-once) ·
[Play](#play) · [Steam shortcuts](#steam-shortcuts---add-shortcuts) · [The GPU helper](#the-gpu-helper-kyty-lodhw) ·
[Files](#where-things-are) · [Troubleshooting](#troubleshooting)

## Download

Two ways, the same program:

- **AppImage** (any distribution): `KytyPS5-Native-x86_64.AppImage` from [Releases](https://github.com/Ciphay/KytyPS5-Native-Anti-Lag-XEFG/releases/latest).
- **CachyOS package**: `kytyps5-native-anti-lag-xefg-git-*.pkg.tar.zst` from [Releases](https://github.com/Ciphay/KytyPS5-Native-Anti-Lag-XEFG/releases/latest). It takes the place of
  `kytyps5-native-git`, and an update of that one does not replace it. It needs the BC-250 repository of
  [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250) for `helixsr`:

```sh
sudo pacman -U ~/Downloads/kytyps5-native-anti-lag-xefg-git-*.pkg.tar.zst
```

Replacing `kytyps5-native-git` turns the GPU helper off, because pacman removes the old package first. Turn it on again after
the installation:

```sh
sudo systemctl enable --now kyty-lodhw.service
```

Both carry the HLX FSR 4 upscaler helper, the preinstalled PS Patch System files and `kyl4conv`.

```sh
mkdir -p ~/Applications
mv ~/Downloads/KytyPS5-Native-x86_64.AppImage ~/Applications/
chmod +x ~/Applications/KytyPS5-Native-x86_64.AppImage
```

Keep the AppImage at a fixed path: Steam shortcuts and the menu entry point at it. To update, put the new file in
its place under the same name, or let [AppImageUpdate](https://github.com/AppImageCommunity/AppImageUpdate) or
[Gear Lever](https://github.com/mijorus/gearlever) do it (the update information is in the AppImage). If you move or
rename it, run `--add-shortcuts` (and `--install-desktop`) again.

## Requirements

**Supported setup: CachyOS with the [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250) kernel and the
BC-250 repository's Mesa.** This fork's native GPU path, its title defaults and its fixes are developed and tested on
exactly that kernel and Mesa, so it is the only setup we can reproduce problems on. Bug reports from other systems,
kernels or Mesa builds (SteamOS, Bazzite, a stock CachyOS kernel, ...) are closed: we cannot help diagnose them.
Pull requests that fix a problem on another system are welcome. On those systems, use
[Superkeka's KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native). The notes for other systems further down are
kept for reference only.

`--doctor` checks all of this and changes nothing:

```sh
~/Applications/KytyPS5-Native-x86_64.AppImage --doctor
```

| What | Needed | Why |
| --- | --- | --- |
| **AMD BC-250** | yes | The build targets the BC-250's PS5 APU (GPU `1002:13fe`) and its Zen 2 CPU (x86-64-v3). Ordinary PC GPUs do not work. |
| **The [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250) kernel** | yes (supported setup) | It carries Valve's explicit sync (`AMDGPU_VM_EXPLICIT_SYNC`, patches 0030/0031) together with the BC-250 amdgpu patches: the 40 CU unlock, KFD end-of-pipe events and TLB flushes, deferred TLB flushes (0032), partial unmaps that keep the rest of a mapping mapped (0033: fixes GPU page faults on 7.4-rc5, and Kyty then skips its PRT pre-splits), several pages mapped per CPU fault on GPU memory (0034), fast bulk unmaps (0035), page-table updates a running GPU job sees without ending it (0036, which the streaming title defaults use) and opt-in 2 MiB CPU mappings of GPU memory (0037, `amdgpu.bc250_huge_fault=1`). Without explicit sync every change to the game's GPU memory map waits for all of the game's GPU work, and games that stream their assets stutter. The game's log says `this kernel takes no AMDGPU_VM_EXPLICIT_SYNC` when it is missing. |
| **VRAM 512 MB** in the BIOS | yes, for large games | The rest of the 16 GB is RAM: large games use 12-14 GB of it. Modded P3.00 "Chipset Menu" BIOS: *Chipset → GFX Configuration → UMA Frame Buffer Size → 512M*. Stock BIOS, without flashing: `sudo ./bc250memcfg UMA_SIZE 512` with [bc250_memcfg](https://github.com/fanoush/bc250_memcfg). `cat /sys/class/drm/card*/device/mem_info_vram_total` then shows 536870912. |
| **`ttm.pages_limit=3670016`** | yes | 14 GiB of GTT. Without it games over 8 GiB of memory stall while loading. |
| **`amdgpu.sched_policy=2 amdgpu.vm_update_mode=0 amdgpu.cwsr_enable=0`** | yes | Lets Kyty run the game's async compute on KFD queues. Without them games heavy on async compute stop on a black screen or are unplayable. They apply to every program on the board. |
| **`amdgpu.bc250_winmap=1 amdgpu.bc250_winmap_onejob=1`** | recommended | linux-cachyos-bc250 only, off by default there. Games that stream a lot map and unmap memory all the time; with these the kernel takes whole batches at once (`KYTY_AMM_WINMAP`, on by default in Kyty) and writes their GPU page tables in one job. The log then says `[amm-winmap] on`. The Decky plugin's *Kernel config* sets them too. |
| **All compute units unlocked** | recommended | 40 on most boards (36 or 38 on some) instead of the fused 24, about 60% of the GPU. Either `amdgpu.bc250_cc_write_mode=3` on linux-cachyos-bc250 (or the module from [`tools/bc250-amdgpu`](tools/bc250-amdgpu/README.md) on SteamOS), or a tool that unlocks them after boot through umr. After a umr unlock the driver still reports the fused count, so `--doctor` only shows the number. |
| **Member of the group `render`** | yes | `/dev/kfd` and the GPU helper's socket belong to it. `--install-helper` adds you. Log out and back in afterwards. |
| **The GPU helper `kyty-lodhw`** | recommended | A small service running as root: [below](#the-gpu-helper-kyty-lodhw). `--install-helper` installs it. |
| **zswap's shrinker off** | recommended, with zswap | With it on, zswap writes cold pages to the swap device in the background, and the emulator's threads wait on the disk for them while a game streams. `--install-helper` turns it off (`/etc/tmpfiles.d/kytyps5-zswap.conf`, now and at every boot; `--install-helper --remove` takes it away). |
| **[KytyLink](docs/KYTYLINK.md)'s port** | with KytyLink | A firewall (ufw, firewalld) has to let the home network in at TCP 47800. `--install-helper` opens it, and so does the Decky plugin's switch for KytyLink; `--install-helper --remove` closes it. |
| **The BC-250 repository's Mesa** (RADV) | yes (supported setup) | Vulkan for presentation, the upscalers and frame generation, with the BC-250 patches Kyty uses (DCC import of display buffers, FSR 4, DirectMesh). |
| **A GPU clock governor** | recommended | [cyan-skillfish-governor](https://github.com/filippor/cyan-skillfish-governor) (`cyan-skillfish-governor-smu` in the BC-250 repository; on SteamOS through [bc250-steamos](https://github.com/keyboardspecialist/bc250-steamos)). Without one the GPU stays near 1500 MHz. |
| **`python3`, `xprop`, systemd** | yes | The game runner and `--add-shortcuts` are scripts. `xprop` (`xorg-xprop`, `x11-utils`) is needed for games started from Steam. Pillow (`python-pillow`) converts a game's `.dds` pictures for Steam. SteamOS, CachyOS and Bazzite have them. |
| **FUSE** | for the AppImage | SteamOS, CachyOS and Bazzite have it. Without it: `./KytyPS5-Native-x86_64.AppImage --appimage-extract` and run `squashfs-root/AppRun` instead. |
| **Your games** | yes | Decrypted dumps: a folder with `eboot.bin` and `sce_sys/param.json`, a ZArchive (`.zar`), or a plaintext debug/fake PS5 package (`.pkg`/`.fpkg`). No firmware or keys are needed. |

Also good to know:

- **btrfs compression** (CachyOS default `compress=zstd`) makes streaming games read 1.5 times what they ask for.
  Turn it off for the games folder before copying games into it: `mkdir -p ~/Games/PS5 && chattr +m ~/Games/PS5`.
- **Memory**: no zram (`systemd.zram=0`), swap or zswap instead; `vm.max_map_count=1048576` or more. A game started
  from a Steam shortcut can stop Steam while it runs (2-3 GB more RAM). On Bazzite, first install the
  [session wrapper](#bazzite-and-gamescope-session-plus). Use `--keep-steam` in the launch options to keep Steam running.

## Set up the system (once)

The kernel parameters, in one line:

```
ttm.pages_limit=3670016 amdgpu.sched_policy=2 amdgpu.vm_update_mode=0 amdgpu.cwsr_enable=0 amdgpu.bc250_winmap=1 amdgpu.bc250_winmap_onejob=1 amdgpu.bc250_cc_write_mode=3
```

- **CachyOS with Limine** (appends inside the quotes of the `KERNEL_CMDLINE[default]+="…"` line):
  ```sh
  sudo sed -i 's|^\(KERNEL_CMDLINE\[default\]+=".*\)"$|\1 ttm.pages_limit=3670016 amdgpu.sched_policy=2 amdgpu.vm_update_mode=0 amdgpu.cwsr_enable=0 amdgpu.bc250_winmap=1 amdgpu.bc250_winmap_onejob=1 amdgpu.bc250_cc_write_mode=3"|' /etc/default/limine
  sudo limine-mkinitcpio
  ```
- **GRUB** (Arch, SteamOS): add them to `GRUB_CMDLINE_LINUX_DEFAULT` in `/etc/default/grub`, then
  `sudo grub-mkconfig -o /boot/grub/grub.cfg` (SteamOS: `sudo update-grub`).
- **Bazzite / Fedora Atomic**: `rpm-ostree kargs --append-if-missing=ttm.pages_limit=3670016` and the same for each
  of the others.

Leave out `amdgpu.bc250_cc_write_mode=3` on a kernel without the BC-250 patch, or when a umr-based tool unlocks the compute units. Reboot, then:

```sh
~/Applications/KytyPS5-Native-x86_64.AppImage --install-helper   # GPU helper + group render + KytyLink's port (asks for your password)
# log out and back in (or reboot) for the group
~/Applications/KytyPS5-Native-x86_64.AppImage --doctor           # every line "ok"
```

## Play

- **Launcher**: `~/Applications/KytyPS5-Native-x86_64.AppImage` (or `--install-desktop` for a menu entry), then add
  your games folder. A game started there gets the same per-game defaults, patch file and HLX setup as from a Steam
  shortcut (it starts through `kytyps5-run.sh`), with the launcher's own settings; `KYTY_LAUNCHER_DIRECT=1` starts the
  emulator directly, without them.
- **Steam / Gaming Mode**: [`--add-shortcuts`](#steam-shortcuts---add-shortcuts) below. Then turn **Steam Input off**
  in each game shortcut's controller settings: with it on, the game sees only Steam's virtual pad (no motion
  controls, haptics, adaptive triggers or controller speaker).
- **HDR**: off by default from Steam. `mkdir -p ~/.config/KytyPS5-Native && touch ~/.config/KytyPS5-Native/hdr`
  turns it on when gamescope outputs HDR (Steam: Settings → Display).
- **Per-game settings** go in `~/.config/KytyPS5-Native/env/<title id>`, one `NAME=value` per line (see
  [docs/BC250-CHANGES.md](docs/BC250-CHANGES.md) for the switches). Tested games also get defaults of their own
  (`title-defaults`). Every game starts with its own upscaler (TAA) and without frame generation. The in-game menu
  (PS / HOME button) chooses the upscaler (HLX FSR 4 / DLSS only for the tested games, which have a profile), frame
  generation and the frame rate cap (60, 30 or 20 fps, or the game's own; on a 120 Hz screen also Unlocked: up to 120) per game, live; the choice sticks for the next
  start. A new upscaler's render resolution needs a restart of the game.
- **Patches**: PS Patch System `.xml` files go in `~/.config/KytyPS5-Native/patches/<title id>.xml`; turn them on in
  the in-game menu or on the game's page in the plugin. They are applied together with those that come with Kyty and the plugin's collection.
- **A USB DualSense** gets speaker 50% and haptics 90% at every start (`KYTYPS5_DS_SPEAKER=…`,
  `KYTYPS5_DS_HAPTICS=…`, or `off`). While a game runs its touch pad is the game's, not the desktop's mouse, and the
  mouse cursor is hidden (`KYTYPS5_HIDE_CURSOR=0` in the env file keeps it).
- **KytyLink** (off by default): a title on another device in the home network. Played on a Windows PC and a Steam Frame so far: [docs/KYTYLINK.md](docs/KYTYLINK.md).
- **VR**: titles made for the PS VR2 can be played in a headset: [docs/VR.md](docs/VR.md).
- **`.zar` games read faster as KYL4** (LZ4 blocks instead of zstd, about 12% bigger, thanks to Cralant):
  `--kyl4conv <in.zar> <out.zar>` converts one; Kyty reads both kinds.
- **`.pkg` / `.fpkg` games** are read directly, without extracting. Only plaintext debug/fake packages are
  supported (`\x7FFIH` signed byte `0x00` and the `PPRPLAIN-NOAUTH!` outer PFS seed); retail or encrypted
  packages need console keys. The reader needs Rust's `cargo` at build time (`-DKYTY_ENABLE_PKG=OFF`
  disables it; if cargo is missing, CMake disables the reader automatically).

Everything the AppImage can do: `--help`.

## Steam shortcuts: `--add-shortcuts`

```sh
~/Applications/KytyPS5-Native-x86_64.AppImage --add-shortcuts ~/Games/PS5           # add new games
~/Applications/KytyPS5-Native-x86_64.AppImage --add-shortcuts ~/Games/PS5 --prune   # and remove gone ones
```

Every game in the folder (a subfolder with `eboot.bin`, or a `.zar`) gets a Steam shortcut with the game's own name
and pictures (` (PS5)` behind the name), starting `"<the AppImage>" "<game>"`. They all go into the Steam collection
**KytyPS5**, made when it does not exist yet. Running it again adds only new games. `--prune` removes the shortcuts
(and their artwork) of games no longer in the folder; without it you are asked for each. Shortcuts of games in the
folder that start through another runner (the AppImage at its old path, or the CachyOS package's `kytyps5-run`) are
pointed at this AppImage.

Steam reads its shortcuts when it starts, so it is stopped while the list is written and started again (you are
asked; `--yes` does not ask). `--dry-run` and `--list` show what would happen. Add-on content: an `addcont` folder
inside the game folder, or for a `.zar` in a folder named like the archive without `.zar` next to it.

### Bazzite and gamescope-session-plus

On Bazzite, quitting Steam normally closes the display too. To let a shortcut unload Steam while keeping
the game visible, run this once as your usual user while Gaming Mode is active (for example over SSH).

```sh
~/Applications/KytyPS5-Native-x86_64.AppImage --install-session-wrapper
```

Leave Gaming Mode and enter it again. The wrapper runs the session's Steam command and starts it again
when the game ends. Quitting Steam yourself, rebooting and shutting down still end the session. Without
the wrapper running, Steam stays loaded and the game's log says why. Systems with an active
`steam-launcher.service` need no wrapper.

To undo it, run the following in the same Gaming Mode session type and log out and back in again.

```sh
~/Applications/KytyPS5-Native-x86_64.AppImage --remove-session-wrapper
```

Both options also work with `kytyps5-run.sh` directly. They use the active `gamescope-session-plus@<client>.service`
and only manage `~/.config/gamescope-session-plus/sessions.d/<client>` (under `$XDG_CONFIG_HOME` if set).
For example, the file for `ogui-steam` is named `ogui-steam`. Installing again updates an older wrapper; any other file there (an override of your own) is left alone.

## The GPU helper `kyty-lodhw`

On a PS5 the system kernel does a few privileged things for a game. On Linux they need root, so a small helper does
them and the emulator talks to it over the socket `/run/kyty-lodhw.sock` (group `render`):

- the GPU's **texture LOD statistics** (`GET_LOD_STATS`, games that stream textures use them to pick what to load);
- **TLB flushes for the KFD queues** the emulator runs the game's async compute on;
- the **PS5's GPU register settings** that Linux programs differently, restored when the game exits;
- **GPU power gating (GFXOFF) off while a game runs**, as on a PS5 (ASTRO BOT had five times the late frames with it);
- the **DualSense touch pad kept from the desktop while a game runs** (it stays your mouse otherwise), and the page
  cache dropped after a game so the next one starts with free memory;
- ending a hung game's own GPU waves.

It reaches the GPU registers through debugfs, so it cannot run inside the AppImage. `--install-helper` copies it out
and installs it as the system service `kyty-lodhw.service` (to `/usr/local/bin`, `/var/usrlocal/bin` on Bazzite,
`/var/lib/kyty-lodhw` on SteamOS), adds you to `render` and opens [KytyLink's port](docs/KYTYLINK.md#the-firewall) for the home network. Run it again after an update of the AppImage: it
replaces the helper and restarts it. `--remove-helper` removes it and closes the port. Without the helper games start, with the
emulator's own fallbacks. With Secure Boot (kernel lockdown) it cannot reach the registers.

## Where things are

| Path | What |
| --- | --- |
| `~/.local/share/KytyPS5-Native/appimage/` | The program, copied out of the AppImage at the first start of each version (the emulator writes next to itself); the launcher's saves and caches |
| `~/.local/share/KytyPS5-Native/data/` | Saves and caches of games started from Steam |
| `~/.local/share/KytyPS5-Native/logs/<title id>.log` | A game's log |
| `~/.config/KytyPS5-Native/` | `env/`, `patches/`, `addcont/`, `menu/`, `hdr` |
| `~/.config/Kyty/Kyty.ini` | Launcher settings |

## Troubleshooting

| Symptom | Fix |
| --- | --- |
| Large game stops while loading | `ttm.pages_limit=3670016` missing (`--doctor`). |
| Black screen, or the game stops at its first frames | The amdgpu options (`sched_policy=2 vm_update_mode=0 cwsr_enable=0`) are not active. |
| Stutter while the game streams (driving, camera pans) | A kernel without explicit sync: see the game log. |
| `/dev/kfd not accessible` | Not in `render`, or not logged in again after `--install-helper`. |
| Game sees no motion, haptics or adaptive triggers | Steam Input is on for the shortcut. |
| The AppImage does not start | No FUSE: `--appimage-extract`, then `squashfs-root/AppRun`. |

## HLX DLSS

Optional. HelixSR's own setup downloads NVIDIA's DLSS 310.7.0 DLL from NVIDIA (56 MB; the first time also
the tools it builds with) and builds the network from it on your PC, once: about 5 minutes on a BC-250, about 25 with its Vulkan backend. The built files contain
NVIDIA's work: they stay on your PC and must not be shared.

- **Before a game starts:** KytyPS5 does it by itself, on a full screen with the time left. Circle, then Cross stops it; the
  game starts without it. If it was stopped or failed, the next start tries again (a rebuild for Vulkan that failed by itself: a
  day later). `KYTYPS5_HLX_DLSS_AUTO=0` in the environment file: only once you have chosen HLX DLSS.
- **From a running game:** choose HLX DLSS in the Home menu. It offers to restart the game and set it up first. If that does not
  come about, HLX DLSS stays your choice, the upscaler you used before runs, and the row says why.
- **From the Decky plugin:** Setup tab, with no game running.
- **In a terminal**, with HelixSR's questions; when it lists PC games at the end, press **Enter** on an empty line, for KytyPS5
  does not need HelixSR in any PC game:

```sh
~/Applications/KytyPS5-Native-x86_64.AppImage --setup-helix-dlss
```

## Anti-Lag

Lowers the input delay, in the way of AMD Anti-Lag 2: the game is held until just before it reads the controller, so a
frame is made from newer input and does not wait in line for the screen. The hold follows the time the last frames took,
with a margin, so the frame rate stays as it is.

- **From a running game:** "Anti-Lag" in the Home menu, next to frame generation. It changes at once and is kept for the game.
- **In the environment file:** `KYTY_ANTILAG=1`. The menu's choice wins over it. `KYTY_ANTILAG_MARGIN_US` is the margin in
  microseconds (8000).

## Intel XeFG

Frame generation at 2x with Intel XeSS Frame Generation, full screen and in a window. Choose "Intel XeFG (2x)" in the Home
menu's frame generation row, or set `KYTY_FRAMEGEN=xefg`.

Its files (27 MB) are **not included**. The first time you choose it, the menu shows where they come from and their licences;
Cross downloads them, and XeFG can be used at once, without a restart. They come from [Intel's XeSS repository](https://github.com/intel/xess)
and from a release of [MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker), at fixed versions, and each is checked (SHA-256)
before it is used. They are saved in `~/.local/share/KytyPS5-Native/xefg` and stay under Intel's terms.

Files that [PengVIn](https://radicle.network/nodes/iris.radicle.network/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b) has downloaded are used as well.
`KYTY_XEFG_DIR` names another folder; nothing is downloaded then.

## Credits

- **[Superkeka: KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native)**: the native BC-250 emulator, its GPU work and the amdgpu patch.
- **[KytyPS5](https://github.com/KytyPS5/KytyPS5)**: the emulator it descends from.
- **[dmorazasanchez: KytyPS5-Native-beta](https://github.com/dmorazasanchez/KytyPS5-Native-beta)**: upscalers, frame generation and many fixes. Its
  packages, with a desktop launcher, a setup tool and PS5 Minimal Mode of their own, are there; this tree does not carry them.
- **[Lonewolf: HelixSR](https://github.com/lonewolf0622/HelixSR)**: HLX FSR 4 and HLX DLSS. The complete, unmodified release is passed on free of
  charge, as its license allows.
- **[Eugenio Segala: MAKO](https://github.com/eugeniosegala/MAKO)**: frame generation (GPL-3.0-or-later).
- **[PengVIn](https://radicle.network/nodes/iris.radicle.network/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b)**: the XeFG frame generation here is a
  port of its code (GPL-3.0-or-later).
- **[MFG Unlocker](https://github.com/dashdogy/MFG-Unlocker)**: the Vulkan programs XeFG runs with (not included).

The licenses are in [LICENSE](LICENSE) and [LICENSES](LICENSES/THIRD-PARTY.md). Not included: games, firmware, Lossless Scaling, NVIDIA's DLSS (HLX
DLSS is built from it on your PC), and NVIDIA's NGX headers (needed only to rebuild the HLX helper).

<details>
<summary>Original upstream README and build instructions</summary>

# KytyPS5-Native

PS5 games natively on the PS5 chip under Linux.

A fork of [KytyPS5](https://github.com/KytyPS5/KytyPS5) that runs PS5 games GPU work natively on the
AMD BC-250. The BC-250 has the PS5's APU ("Oberon", GPU gfx1013), so the title's command buffers
run on the hardware after a light translation, and its shaders run with small patches. Vulkan is used for
presentation only. It will likely run on a PS5 under Linux too.

> [!IMPORTANT]
> Not affiliated with Sony Interactive Entertainment or PlayStation. No games or system software are
> distributed. Use only game files you obtained legally.

## Install

### SteamOS (recommended), Bazzite, CachyOS Handheld: Decky plugin

1. Install [Decky Loader](https://decky.xyz) and turn on its developer mode
2. Download the latest `KytyPS5-Native-*-Decky.zip` from [Releases](https://github.com/superkeka/KytyPS5-Native/releases)
3. Decky settings > Developer > Install Plugin from ZIP File
4. In the plugin: Kernel config > Apply and reboot, then Install, then pick the games folder

Games show up in the Steam library under Non-Steam as "Game (PS5)". The PS / Xbox button,
Share+Options together or F10 open the in-game menu (resume, monitoring, exit game). The plugin
keeps KytyPS5-Native and itself up to date.

<table align="center">
  <tr>
    <td align="center">
      <a href="docs/screenshots/steam-home.jpg"><img src="docs/screenshots/steam-home.jpg" width="300" alt="PS5 games on the Steam home screen"></a>
    </td>
    <td align="center">
      <a href="docs/screenshots/plugin-game-page.jpg"><img src="docs/screenshots/plugin-game-page.jpg" width="300" alt="A game's page in the plugin"></a>
    </td>
  </tr>
</table>

Each game has a page in the plugin, also opened from the game's menu in the library
(KytyPS5-Native...): its patches (cheats from the
[HEN Cheats Collection](https://github.com/TeeKay87/HEN-Cheats-Collection) made for the game's exact
version, those that come with Kyty and your own file's) and its add-ons, each with a switch, and the game's own settings: its present mode
(Mailbox by default; FIFO suits a game that runs faster than the display) and its audio output
channels (stereo, 5.1 or 7.1; by default the output device's, so SteamOS's setting, which can also
be set for every game in the plugin's Audio tab). The channels are read when the game starts: if the
default output is switched while a game runs (stereo HDMI to a 5.1 sink, say), the game keeps mixing for
the old layout until it is restarted.

### Other systems

Download the latest `KytyPS5-Native-*-Linux-x86_64.tar.gz` from
[Releases](https://github.com/superkeka/KytyPS5-Native/releases) and unpack it.

```bash
sudo ./install-helper.sh   # the root helper as a service (LOD statistics, KFD TLB flushes), and KytyLink's port in the firewall
./kyty_launcher
```

A title's GPU work runs on the PS5's chip only (a BC-250, or a PS5 running Linux); on any other GPU Kyty says so and ends.
`kyty_emulator --game /path/to/game` runs a game without the launcher, `kyty_emulator --help` lists
the options.

## Status

<table align="center">
  <tr>
    <td align="center">
      <strong>Gran Turismo 7</strong> (60 fps in races)<br>
      <img src="docs/screenshots/bc250-gran-turismo-7.jpg" width="300" alt="Gran Turismo 7 running natively on the BC-250">
    </td>
    <td align="center">
      <strong>ASTRO BOT</strong> (levels playable)<br>
      <img src="docs/screenshots/bc250-astro-bot.jpg" width="300" alt="ASTRO BOT running natively on the BC-250">
    </td>
  </tr>
  <tr>
    <td align="center">
      <strong>Stray</strong> (60 fps)<br>
      <img src="docs/screenshots/bc250-stray.jpg" width="300" alt="Stray running natively on the BC-250">
    </td>
    <td align="center">
      <strong>My First Gran Turismo</strong> (60 fps)<br>
      <img src="docs/screenshots/bc250-my-first-gran-turismo.jpg" width="300" alt="My First Gran Turismo running natively on the BC-250">
    </td>
  </tr>
  <tr>
    <td align="center">
      <strong>Dead Cells</strong> (60 fps)<br>
      <img src="docs/screenshots/bc250-dead-cells.jpg" width="300" alt="Dead Cells running natively on the BC-250">
    </td>
    <td align="center">
      <strong>Demon's Souls</strong> (playable)<br>
      <img src="docs/screenshots/bc250-demons-souls.jpg" width="300" alt="Demon's Souls running natively on the BC-250">
    </td>
  </tr>
</table>

## Troubleshooting

- [Ghost of Yōtei: infinite loading spinner and additional-content registrations](docs/ghost-of-yotei-additional-content.md)

## Requirements

- BC-250 with SteamOS (tested), stock or patched amdgpu
- Big games (Gran Turismo 7, Astro Bot): the modded P3.00 "Chipset Menu" BIOS with VRAM 512 MB
  (Chipset > GFX Configuration > UMA Frame Buffer Size). More VRAM takes the RAM games need.
  On the stock BIOS: `sudo ./bc250memcfg UMA_SIZE 512` with [bc250_memcfg](https://github.com/fanoush/bc250_memcfg), no flashing
- GTT 14 GiB (`ttm.pages_limit=3670016`). Without it games over 8 GiB of guest memory stall loading
- Recommended: `options amdgpu sched_policy=2 vm_update_mode=0 cwsr_enable=0`, or the patched amdgpu

The plugin sets the last two. Kernel modes and how to set them by hand: [`tools/bc250-amdgpu`](tools/bc250-amdgpu/README.md).

## Build

On SteamOS inside a [Distrobox](https://distrobox.it/) container with Clang, CMake, Ninja,
glslang and the SDL3 development libraries:

```bash
git submodule update --init --recursive
cmake -S . -B _Build/linux-no-qt -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DKYTY_BUILD_LAUNCHER=OFF
cmake --build _Build/linux-no-qt --target kyty_emulator --parallel
```

The helper `kyty-lodhw` is built with the emulator.

The `.pkg`/`.fpkg` archive reader is enabled by default and builds its `kyty_kraken` helper from
`3rdparty/kyty_kraken/wrapper` with Rust's `cargo`. Without `cargo`, CMake disables the reader and the build
continues without `.pkg`/`.fpkg` support; pass `-DKYTY_ENABLE_PKG=OFF` to disable it explicitly.
The code that handles the game's GPU commands and pictures is compiled by a profile of real runs (`tools/pgo/kyty.profdata`):

| Option | |
|---|---|
| `-DKYTY_PGO=USE` | the default: with the profile |
| `-DKYTY_PGO=OFF` | without it: the same emulator, somewhat slower |
| `-DKYTY_PGO=COUNT` | an emulator that counts, to make a new profile ([`tools/pgo/kyty-pgo`](tools/pgo/kyty-pgo)); slow, not one to use, and it says so at its start and in the Home menu |

The profile was written by clang 23. Clang 21 cannot read it ("unsupported instrumentation profile format version"): with that, as with any other compiler, CMake says
so and builds without the profile. That goes for the releases that this repository's CI builds, for its workflow takes the clang of Ubuntu 24.04.

## Native backend

Code: [`src/graphics/native_gpu`](src/graphics/native_gpu).

- [Streamed DCBs](docs/native-gpu-streamed-dcbs.md): the GPU starts while the translation goes on
- [Debugging GPU hangs](docs/native-gpu-hang-debugging.md)
- [PS5 legacy GCN mode](docs/ps5-legacy-gcn-mode.md)
- [`tools/bc250-native-probe`](tools/bc250-native-probe/README.md): hardware probes
- [`tools/bc250-frame-diff`](tools/bc250-frame-diff/README.md): reads the frames Kyty dumps

## License

[GNU General Public License version 2](LICENSE) (`GPL-2.0-only`). Based on
[Kyty](https://github.com/InoriRus/Kyty) (MIT, notice in [`LICENSES/Kyty-MIT.txt`](LICENSES/Kyty-MIT.txt)).
Third-party components keep their own licenses.

## Thanks

- [KytyPS5](https://github.com/KytyPS5/KytyPS5): the translation layer this fork builds on
- [InoriRus/Kyty](https://github.com/InoriRus/Kyty): the original Kyty
- [shadps4-emu/shadPS4](https://github.com/shadps4-emu/shadPS4): PS4 memory, GPU aliasing, cache
  coherency and AVPlayer reference

</details>
