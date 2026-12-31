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

- **AppImage** (any distribution): `KytyPS5-Native-x86_64.AppImage` from
  [Releases](https://github.com/MastaG/KytyPS5-Native/releases/latest). A new release is built every time this
  branch changes.
- **CachyOS package** `kytyps5-native-git` from the BC-250 repository of
  [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250) (`sudo pacman -S kytyps5-native-git`, details
  in [bc250-emulators](https://github.com/MastaG/bc250-emulators#kytyps5-native-kytyps5-native-git)).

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
  the in-game menu.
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

<details>
<summary>The beta fork's README (dmorazasanchez's packages, which have their own installer)</summary>

# KytyPS5-Native BC-250 — plug-and-play beta

A ready-to-play package of this community **GitHub fork of [Superkeka's KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native)** (not a separate emulator, not an official Sony project) for the
**AMD BC-250** on **CachyOS** with the [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250) kernel and
the BC-250 repository's Mesa. That is the only supported setup: on **SteamOS**, **Bazzite** or another system, use
[Superkeka's KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native) instead. Download one file, prepare your system once, add **your own games**, and play. Every fix, per-game
setting, cheat list and upscaler this fork uses is already inside the package.

The only things you provide:

- **Your games** (PS5 games you own, as extracted folders, `.zar` archives, or plaintext debug/fake `.pkg`/`.fpkg` packages).
- **Optionally, your Lossless Scaling** (from Steam), only if you want Lossless Scaling frame generation. Everything
  else, including HLX FSR 4 upscaling and native FSR 3.1.6 frame generation, works without it.

> [!IMPORTANT]
> Unaffiliated with Sony Interactive Entertainment or PlayStation. No games, firmware, keys or saves are included.
> Use only game files you obtained legally.

[Downloads](#downloads) · [1. Prepare the system](#1-prepare-the-system-once) · [2. Install](#2-install-kytyps5) ·
[3. Add games](#3-add-your-games) · [4. PS5 Minimal Mode](#4-ps5-minimal-mode-optional-recommended) ·
[Upscaling and frame generation](#upscaling-and-frame-generation) · [Tested games](#tested-games) ·
[Troubleshooting](#troubleshooting) · [Credits](#credits-and-licenses)

## Downloads

**Beta 11 targets CachyOS on AMD BC-250.** The new open-world backend was built with CachyOS glibc 2.44 and tested on the patched CachyOS BC-250 kernel and RADV driver. SteamOS users can still download Beta 10 from the releases page.

From [Releases](https://github.com/dmorazasanchez/KytyPS5-Native-beta/releases), pick **one** of the first three:

| File | What it is |
| --- | --- |
| `KytyPS5-BC250-<version>-x86_64.AppImage` | The whole emulator in one file. Recommended. |
| `KytyPS5-BC250-<version>-x86_64.tar.gz` | The same program as a folder (no FUSE needed). Extract, then use `./AppRun`. |
| `KytyPS5-BC250-<version>-x86_64.zip` | The same folder as a ZIP. |
| `KytyPS5-BC250-<version>-PS5-Minimal-Mode.tar.gz` | Optional separate installer for PS5 Minimal Mode, the low-RAM game session. |
| `KytyPS5-BC250-<version>-source.tar.gz` | Source of the launcher and packaging. |
| `SHA256SUMS` | Checksums: `sha256sum -c SHA256SUMS`. |

Keep the AppImage or the extracted folder in a permanent place (for example `~/Applications`). The menu entry,
Steam shortcut and Minimal Mode all point to it. If you move it, run `--install-desktop` again (and the Minimal Mode
installer, if you use it).

**HDR10 when available** defaults to **Automatic** for new profiles. In Steam Gaming Mode it follows Gamescope’s HDR output and the Decky HDR toggle. In PS5 Minimal Mode it allows HDR on compatible Labwc displays during play and returns the dashboard to SDR. Select **Off** or **On** in a game’s Screen & video settings to override the automatic choice. Existing per-game settings carry over.

## What you need

| | Requirement |
| --- | --- |
| Hardware | AMD BC-250 (GPU `1002:13fe`). Ordinary PC GPUs are not supported. |
| BIOS | **512 MB UMA / VRAM.** On the modded P3.00 "Chipset Menu" BIOS: *Chipset → GFX Configuration → UMA Frame Buffer Size → 512M*. On the stock BIOS, set it without flashing with [bc250_memcfg](https://github.com/fanoush/bc250_memcfg): `sudo ./bc250memcfg UMA_SIZE 512`. More VRAM takes RAM that games need. |
| System | CachyOS with the linux-cachyos-bc250 kernel and the BC-250 repository's Mesa (the supported setup; SteamOS, Bazzite and others: [Superkeka's KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native)). |
| GPU driver | **The patched BC-250 amdgpu with its compute units unlocked: 36 or more active** (40 on most boards, 36 or 38 on some; the stock driver leaves 24, about 60% of the GPU). See [Patched amdgpu](#required-patched-amdgpu-all-compute-units). `--doctor` checks it. |
| RAM | 16 GB (the BC-250's). Large games use about 13–14 GB of it; see [Memory](#memory-why-the-session-matters). |
| Disk | About 2.5 GB for KytyPS5, plus your games. |

## 1. Prepare the system (once)

Do this in **Desktop Mode**, in a terminal (SteamOS: *Konsole*). It needs your password (on SteamOS, set one first
with `passwd` if you never did).

```sh
chmod +x KytyPS5-BC250-*-x86_64.AppImage
./KytyPS5-BC250-*-x86_64.AppImage --prepare-system
```

Then **reboot**, and check:

```sh
./KytyPS5-BC250-*-x86_64.AppImage --prepare-system --status
```

Every line should say `OK`. `--prepare-system` detects your system and adds only what is missing:

| Setting | Why | SteamOS | CachyOS / Arch with Limine | Arch with GRUB | Bazzite / rpm-ostree |
| --- | --- | --- | --- | --- | --- |
| `amdgpu sched_policy=2 vm_update_mode=0 cwsr_enable=0` | KytyPS5's GPU queues (KFD). **Without them games stall on a black screen**: SteamOS's defaults (0 / −1 / 1) make Ghost of Yōtei stop at its first frames. | `/etc/modprobe.d/kytyps5-native.conf` | `KERNEL_CMDLINE` lines in `/etc/default/limine` | `/etc/default/grub` | kernel arguments |
| `ttm.pages_limit=3670016` (14 GiB GTT) | Games with more than 8 GiB of memory stall while loading without it. | `/etc/default/grub.d/kytyps5-native.cfg` + `update-grub` | same Limine lines + `limine-update` | `/etc/default/grub` + `grub-mkconfig` | kernel argument |
| `kyty-lodhw` GPU helper | Sets the PS5 GPU registers the games expect. | systemd service | systemd service | systemd service | systemd service |

- A value you already set yourself is never overwritten; `--status` shows it as `CONFLICT` so you can decide.
- `--prepare-system --dry-run` shows the exact changes first. `--prepare-system --revert` removes exactly what it
  added (then reboot). Everything it added is recorded in `/var/lib/kyty-beta-system/prepare-system.json`.
- On SteamOS these files live in `/etc` and `/var`, which SteamOS keeps across updates; the read-only `/usr` is only
  unlocked for the moment `update-grub` runs. A SteamOS update that changes the kernel keeps them.
- It does not touch the BIOS, the kernel package, the GPU driver module or the clocks.

### Recommended: GPU clock governor

Without a governor the BC-250's GPU stays near **1500 MHz**. Games run, but upscaling costs more time per frame
(measured with Ghost of Yōtei: HLX FSR 4 took **5.5 ms** a frame at the default clock and **4.4 ms** with the governor).
Install [cyan-skillfish-governor](https://github.com/filippor/cyan-skillfish-governor) (SMU branch):

- **CachyOS:** `cyan-skillfish-governor-smu` from the `bc250-cachyos` repository of
  [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250).
- **SteamOS:** through [bc250-steamos](https://github.com/keyboardspecialist/bc250-steamos) (*Power and thermals*).

Pick a clock range your cooling can hold; the setup above does not change clocks. `--doctor` warns when no governor
runs.

### Required: patched amdgpu (all compute units)

The packages are tested on, and their per-game settings tuned for, Superkeka's BC-250 amdgpu patch. It enables the
compute units the stock driver leaves off (`amdgpu.bc250_cc_write_mode=3`: **40** active on most boards, 36 or 38 on
some; stock: 24), maps the game's shared memory the way the PS5 does, and routes the GPU's interrupts to the emulator
(`amdgpu.bc250_gfx_eop_events=2`). On the stock driver games start, but run on about 60% of the GPU, and heavy games
need about **400 MiB more GPU memory**, which keeps native frame generation paused in Ghost of Yōtei.

- **CachyOS:** the `linux-cachyos-bc250` kernel from [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250)
  includes it.
- **SteamOS:** build it for your kernel with [`tools/bc250-amdgpu`](tools/bc250-amdgpu/README.md). This replaces the
  GPU driver module; read that README first, keep its rollback, and rebuild after a SteamOS kernel update.

`--prepare-system` sets the module's options (including the two above) when the patched module is loaded; reboot
afterwards and check that `--doctor` reports **Compute units >= 36**.

## 2. Install KytyPS5

```sh
./KytyPS5-BC250-*-x86_64.AppImage --install-desktop     # adds "KytyPS5 Beta" to the application menu
./KytyPS5-BC250-*-x86_64.AppImage --doctor              # checks everything; changes nothing
```

Start **KytyPS5 Beta** from the menu. The launcher works with a controller (DualSense, DualShock 4, Xbox) or a
keyboard and mouse.

**Steam Game Mode (SteamOS):** in Desktop Mode, Steam → *Add a Game* → *Add a Non-Steam Game* → pick
**KytyPS5 Beta**. Then in its *Properties → Compatibility*, leave *Force the use of a specific Steam Play compatibility
tool* **off**: KytyPS5 is a Linux program, not a Windows one.

**Without FUSE** (some minimal systems): use the `.tar.gz`, or run the AppImage with `--appimage-extract` and start
`squashfs-root/AppRun`. If a ZIP extractor dropped the executable bits:
`chmod +x AppRun bin/* runtime/run-elf *.sh emulator/kyty_* framegen/mako/lib/*`.

## 3. Add your games

In the launcher: **Settings → Game folders → Add**, and pick the folder that holds your games. KytyPS5 finds:

- **Extracted games:** a folder with `eboot.bin` and `sce_sys/param.json`.
- **`.zar` archives:** played directly, without extracting.
- **`.pkg` / `.fpkg` debug packages:** played directly, without extracting. Only plaintext/no-auth debug
  packages (`\x7FFIH` signed byte `0x00`, `PPRPLAIN-NOAUTH!` outer PFS seed) are supported; retail or encrypted
  packages are not. Building `.pkg` support needs `cargo` (`-DKYTY_ENABLE_PKG=OFF` disables it).
- **Updates and DLC:** keep them merged into the game (the usual patched dumps). For Ghost of Yōtei, the
  Complete Edition's add-on licences are registered automatically.

External drives work. Keep the drive mounted under the same path; after you move games, add the new folder again.

## 4. PS5 Minimal Mode (optional, recommended)

PS5 Minimal Mode is a separate game session: it closes the desktop (KDE, Steam and their background services) and
starts only a small compositor (labwc), audio and the KytyPS5 launcher, the way a console boots into its game. That
leaves the most RAM for games, which upscaling and frame generation need. You return to your desktop without
rebooting.

Download `KytyPS5-BC250-<version>-PS5-Minimal-Mode.tar.gz`, and with KytyPS5 already installed (step 2):

```sh
tar -xf KytyPS5-BC250-*-PS5-Minimal-Mode.tar.gz
cd KytyPS5-BC250-*-PS5-Minimal-Mode
./install.sh --check     # shows what it will install on this system
./install.sh             # installs (asks for your password)
```

On an HDR-capable display, the session can follow **Game settings → Screen & video → HDR10 when available**.
This requires Labwc 0.20 or later with its Vulkan renderer and the host's Wayland HDR support.
The installer’s bundled Labwc runs in SDR. The PS-button Control centre also has **Shut down**.

The installer detects the system and uses the matching setup:

| | SteamOS | CachyOS / Arch |
| --- | --- | --- |
| Compositor | labwc bundled with the installer (SteamOS has none), with the host's Wayland client library so it matches SteamOS's Mesa | the system's `labwc` (`sudo pacman -S labwc` if missing; the bundled one is used otherwise) |
| Login | `systemd-userdbd` kept running during the switch (SteamOS otherwise fails the session login) | same, where the unit exists |
| Return | back to SteamOS Desktop Mode | back to your display manager's session |
| Needs | nothing else | `xorg-xwayland dbus pipewire pipewire-pulse wireplumber polkit` (the installer names any that are missing) |

**Use it:** start **KytyPS5 PS5 Minimal Mode** from the application menu, or add that entry to Steam as a non-Steam
game to start it from Game Mode. **Save your work first:** entering closes your desktop apps and turns off networking
until you return.

**Leave it:** in the launcher, *Control centre → Return to Desktop Mode*, or press **Super+Shift+E**. If the screen
ever stays black: **Ctrl+Alt+F4**, log in, and run `sudo /var/lib/kyty-beta-system/session/ps5-minimal-control desktop`.

The AppImage can install the same session with `--install-gaming-mode`. Remove it with `./install.sh --uninstall`
(or the AppImage's `--uninstall-system`); this also removes the GPU helper, so run `--prepare-system` again if you
keep using KytyPS5. Saves and settings stay.

## Upscaling and frame generation

Set these per game in the launcher (**game → Settings → Upscaling / Frame generation**), or globally in Settings.
The [tested games](#tested-games) start with their tested choice.

| Option | What it does | Needs |
| --- | --- | --- |
| **Upscaler → HLX FSR 4** | [HelixSR](https://github.com/lonewolf0622/HelixSR)'s FSR 4-class upscaler, run in place of the game's own FSR 3. | Nothing: included and set up automatically. |
| **Upscaler → HLX DLSS** | HelixSR's DLSS Model E upscaler. | Built once on your PC, before a game starts (below). Until then the upscaler you used before runs. |
| **Upscaler → Auto** | HLX FSR 4 once KytyPS5 has verified the game's upscaler inputs; the game's own otherwise. | Nothing. |
| **Upscaler → Game** | The game's own upscaler. | Nothing. |
| **Render preset** | Render resolution the upscaler starts from: DLAA, Ultra Quality, **Quality** (2560×1440 for 4K), Balanced, Performance, or Dynamic (the game's own). | |
| **Native frame generation → FSR 3.1.6 FG** | KytyPS5's own FSR 3.1.6 frame generation (AMD FidelityFX, with Kyty's fixes) from the game's depth and motion vectors. **Auto** turns it on below 50 FPS. | Free RAM (it pauses itself rather than run the game out of memory). |
| **Lossless Scaling FG → Fixed 2× / Adaptive 60 FPS** | Lossless Scaling frame generation through the bundled [MAKO Renderer](https://github.com/eugeniosegala/MAKO) 4.6.0. Replaces native frame generation for that launch. | **Your** Lossless Scaling. |

Only one game upscaler interface is replaced; titles KytyPS5 has no verified route for keep their own upscaler, and
the options above have no effect there.

**HLX DLSS (optional):** HelixSR's own setup downloads NVIDIA's DLSS 310.7.0 DLL from NVIDIA (56 MB; the first time also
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
./KytyPS5-BC250-*-x86_64.AppImage --setup-helix-dlss
```

**Lossless Scaling frame generation:** KytyPS5 finds `Lossless.dll` by itself when Lossless Scaling is installed
through Steam (any Steam library, also on an SD card or second drive). Otherwise point it at your copy once:

```sh
./KytyPS5-BC250-*-x86_64.AppImage --setup-lossless /path/to/Lossless.dll
```

If the DLL is not found, the game still starts, with Lossless Scaling off (the reason is in the game's log).

### Memory: why the session matters

On the BC-250 the GPU's memory *is* the system's RAM. Ghost of Yōtei uses about 13.5 GB of the 16 GB, so whatever else
runs takes memory from upscaling and frame generation:

- **Native frame generation** needs about 320 MB free and pauses itself below that (`"why":"memory"` in the log),
  resuming when memory is available again.
- **Upscaling** (HLX and FSR 3.1) gives its memory back when the system runs short, and does not start where there is too little.
  The game goes on with its own upscaler, the menu says "paused" and "Needs memory", and Kyty's starts
  as soon as there has been room for it for some seconds: 10 at first, longer after each time that it did not last.

So for the best results play in **PS5 Minimal Mode** (or Steam Game Mode), not in a desktop with other apps open.
With the stock amdgpu, frame generation can still stay paused in the heaviest scenes; the
[patched amdgpu](#required-patched-amdgpu-all-compute-units) gives it the extra room.

### The streaming open-world title on CachyOS

**Helix Performance + FSR 3.1.6 frame generation is the best-performing preset for that title on BC-250.** It renders at 1080p, upscales to 4K with Helix FSR 4, and interpolates using a 1440p working image. The CachyOS gameplay test measured about **30 rendered FPS and 60 displayed FPS** with FIFO and VRR. **Balanced and Quality have performance issues with frame generation enabled.** Balanced dipped to about 25–28 rendered FPS in the FIFO and VRR test. For either higher-resolution preset, turn off frame generation if you prefer steadier rendering.

KytyPS5 automatically applies the tested profile for its version **01.002.001** when the executable matches. The frame generation fix captures depth and motion vectors during the game's TAA pass, before later passes reuse those buffers. Helix FSR 4 is bundled and sets itself up on first run. VRR depends on the active compositor and display.

## Tested games

The figures below are from play on AMD BC-250. With frame generation enabled, displayed FPS includes interpolated frames.

| Game | My gameplay results |
| --- | --- |
| <a href="https://www.playstation.com/en-us/games/astro-bot/"><img src="https://image.api.playstation.com/vulcan/ap/rnd/202406/0500/8f15268257b878597757fcc5f2c9545840867bc71fc863b1.png?w=400" width="96" height="96" alt="ASTRO BOT cover"></a><br>**ASTRO BOT** | 60 FPS. Helix improved image quality in my test. |
| <a href="https://www.playstation.com/en-us/games/demons-souls/"><img src="https://image.api.playstation.com/vulcan/img/rnd/202011/1717/GemRaOZaCMhGxQ9dRhnQQyT5.png?w=400" width="96" height="96" alt="Demon’s Souls cover"></a><br>**Demon’s Souls** | Performance ran at 60 FPS. Cinematic ran at 30 FPS, or 60 FPS with frame generation. Helix improved image quality in my test. |
| <a href="https://www.playstation.com/en-us/games/ghost-of-yotei/"><img src="https://image.api.playstation.com/vulcan/ap/rnd/202607/2723/890df32c227f619c5bd80e9f34ba2be53d0fea4b1615adee.png?w=400" width="96" height="96" alt="Ghost of Yōtei cover"></a><br>**Ghost of Yōtei** | Performance ran at 60 FPS. Quality and Ray Tracing each ran at 30 FPS, or 60 FPS with frame generation. |
| <a href="https://www.playstation.com/en-us/games/marvels-wolverine/"><img src="https://image.api.playstation.com/vulcan/ap/rnd/202605/2215/a69481c5fa50fe19f42896d84fb7cbf37ab8646801a93322.png?w=400" width="96" height="96" alt="Marvel’s Wolverine cover"></a><br>**Marvel’s Wolverine** | Performance ran at 60 FPS. Fidelity ran at 30 FPS, or 60 FPS with frame generation. I played past the spot that previously crashed. |

### Tested versions and package defaults

What this package was tested with on BC-250 hardware. Other games and versions may work; KytyPS5 applies
version-specific fixes only to the exact versions listed.

| Game | Title ID | Version | Starts with | Notes |
| --- | --- | --- | --- | --- |
| **Ghost of Yōtei** (Complete Edition) | PPSA26344 | 02.002.000 | the game's own TAA; HLX FSR 4 (Quality, 4K output) in the menu | Plays on SteamOS and CachyOS. Complete Edition add-on licences registered automatically (fixes the endless loading screen); VideoDec2 frame-size fix for its videos; ray tracing mode uses the reserved graphics VMID fix (verified in a bounded test, not long sessions). Cheats available. |
| **Demon's Souls** (Deluxe Edition) | PPSA01341 | 01.007.000 | Scream assertion recovery on | Tested on CachyOS. Recovery skips the in-game "Scream" assertion that otherwise stops the game; turn it off in the game's settings if you do not need it. The optional HDR-pass skip only applies to 01.004.000 / 01.007.000. Cheats available. |
| **Demon's Souls** (EU) | PPSA01342 | 01.007.000 | the game's own TAA; Demon's Souls' upscaler settings | The upscaler profile is shipped for this ID without a check on an EU copy (marked "Not checked on this game yet" in the menu); Kyty refuses it if the executable differs. Memory setting measured on this copy. |
| **ASTRO BOT** (EU) | PPSA21567 | 01.018.000 | the game's own TAA; HLX FSR 4 or FSR 3.1 (Performance preset) in the menu | Upscaler profile and render presets by David from his EU copy (c300ac2bc), shipped without a check on an EU copy here (marked "Not checked on this game yet" in the menu). Kyty refuses the profile for a different executable and applies a render preset only to an executable holding its original bytes. |
| **Marvel's Wolverine** | PPSA03671 | 01.001.005 | the game's own TAA; HLX FSR 4 (Balanced preset) in the menu | Tested on CachyOS. Runs at its PS5 frame rates (Fidelity 30, Performance ~60) after fixing the emulator's TSC rate and leaving out the game's GPU frame pacer; the shader scanner handles split shaders, and the emulator restores each compute queue’s active shader when the next command buffer starts. A player confirmed that this build passed the previous opening-area crash. HLX and frame generation use a profile tested with this exact executable; every render preset works in both graphics modes (Fidelity upscales to 4K, Performance to 1440p, which the game stretches to 4K). With frame generation on, Fidelity renders at most 1920x1080: larger sizes leave its 30 fps no room for frame generation and drop to 20-28. For the sharpest Fidelity image, turn frame generation off and use Quality (a steady 30). |

**Cheats:** *game → Settings → Cheats* lists the included cheats for Ghost of Yōtei 02.002.000 (infinite health,
one-hit kill, max resources, uncapped FPS) and Demon's Souls 01.007.000 (infinite health, infinite stamina, 9,999,999
souls). They start **off**; turn on the ones you want. You can also import your own patch JSON there.

**Settings you choose always win:** the per-game starting values above only apply until you change that game's
settings. The global defaults are HLX/automatic upscaling, Quality preset, automatic native frame generation and
4K output.

## Data, updates and removal

| Data | Location |
| --- | --- |
| Settings and per-game choices | `~/.config/KytyPS5-Beta` |
| **Saves** | `~/.local/share/KytyPS5-Beta/runtime/_SaveData/<TITLE ID>` |
| Shader caches, trophies | `~/.local/share/KytyPS5-Beta/runtime` |
| Upscalers, Lossless DLL copy, logs | `~/.local/share/KytyPS5-Beta/upscalers`, `lossless`, `logs` |
| Game logs | `~/.config/KytyPS5-Beta/logs` |

**Update:** download the new AppImage, replace the old one at the same path (or run `--install-desktop` from the new
location). Saves and settings are kept. Earlier betas' untouched global defaults (upscaling and frame generation off)
are upgraded to the new defaults once; settings you changed are left alone.

**Back up saves:** copy `~/.local/share/KytyPS5-Beta/runtime/_SaveData`.

**Remove:** `--uninstall-system` (helper and Minimal Mode), `--prepare-system --revert` (driver options; reboot),
`--install-desktop --remove` (menu entries), then delete the AppImage. Delete the two data folders above to remove
saves and settings too.

## Troubleshooting

Start with `--doctor`: every warning names its fix.

| Symptom | Cause and fix |
| --- | --- |
| Black screen or endless loading, Ghost of Yōtei log shows `refused, unknown packet op 0x22` | The amdgpu options are not active. `--prepare-system`, reboot, `--prepare-system --status`. |
| Large game stops while loading | GTT below 14 GiB: same fix. |
| `GPU helper socket` FAIL in `--doctor` | `--prepare-system` (it installs the helper), or `systemctl status kyty-lodhw.service`. |
| `Compute units >= 36` or `Patched BC-250 amdgpu` FAIL in `--doctor` | Install the [patched amdgpu](#required-patched-amdgpu-all-compute-units), run `--prepare-system`, reboot. |
| Frame generation never turns on | Not enough free RAM. Play in PS5 Minimal Mode, close other apps, use the Quality preset (not Dynamic), and check `--doctor` for the patched amdgpu. |
| The upscaler has "too little memory. It starts by itself" | Same as above. It starts by itself when there is enough. A smaller "Upscale to" or Render resolution needs less: the menu says which would fit. |
| Upscaling costs more ms than expected | No GPU governor; the GPU stays near 1500 MHz. |
| Lossless Scaling does nothing | `Lossless.dll` not found: install Lossless Scaling from Steam or use `--setup-lossless`. |
| Minimal Mode screen stays black | Ctrl+Alt+F4, log in, `sudo /var/lib/kyty-beta-system/session/ps5-minimal-control desktop`. |
| The AppImage does not start | FUSE missing: use the `.tar.gz`. glibc older than 2.38: update the system. |

**Reporting a problem:** run `--collect-report`. It saves a local report (system, GPU options, recent logs) for you to
review; nothing is uploaded. Open an issue with it, your system and version, the game and its version, the upscaler
and frame-generation choices, and whether it also happens with frame generation off. Never attach games, keys or
save files.

## Credits and licenses

> **This is a community fork, not an independent reimplementation.**
>
> - **[Superkeka — KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native)** is the main upstream project: the
>   native BC-250 emulator, its GPU work and the amdgpu patch belong to Superkeka and the upstream contributors.
> - **[KytyPS5](https://github.com/KytyPS5/KytyPS5)** is the original emulator it descends from.
> - **[Lonewolf — HelixSR](https://github.com/lonewolf0622/HelixSR)** created HelixSR (HLX FSR 4 and HLX DLSS). This
>   package redistributes the complete, unmodified official HelixSR 3.4.1 release free of charge, as its license
>   allows; this fork does not claim authorship of it.
> - **[Eugenio Segala — MAKO](https://github.com/eugeniosegala/MAKO)**: MAKO Renderer 4.6.0 (GPL-3.0-or-later),
>   bundled unmodified for Lossless Scaling frame generation. It contains no Lossless Scaling.
> - The controller-first launcher is based on the SharpEmu frontend.

This fork adds the packaging, launcher integration, system preparation, Minimal Mode session and BC-250 fixes. The
emulator is GPL-2.0 ([LICENSE](LICENSE)); [Kyty MIT notice](LICENSES/Kyty-MIT.txt). Bundled third-party licenses are
in the package's `licenses/` folder ([THIRD-PARTY](beta/packaging/THIRD-PARTY.md), [source notes](beta/SOURCE.md)).
Not included: games, firmware, Lossless Scaling, NVIDIA's DLSS (HLX DLSS is built from it on your PC), and NVIDIA NGX
SDK headers (needed only to rebuild the HLX helper).

</details>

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
version) and its add-ons, each with a switch, and the game's own settings: its present mode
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
