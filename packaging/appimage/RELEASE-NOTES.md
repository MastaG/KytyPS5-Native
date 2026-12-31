KytyPS5-Native for the **AMD BC-250**, built from the [`bc250` branch](https://github.com/MastaG/KytyPS5-Native/tree/bc250) (`@VERSION@`). A new release is made every time the branch changes. No games, firmware, keys or saves are included: use only game files you obtained legally.

## Download and start

```sh
mkdir -p ~/Applications
mv KytyPS5-Native-x86_64.AppImage ~/Applications/ && chmod +x ~/Applications/KytyPS5-Native-x86_64.AppImage
~/Applications/KytyPS5-Native-x86_64.AppImage --doctor          # checks everything below, changes nothing
~/Applications/KytyPS5-Native-x86_64.AppImage --install-helper  # the GPU helper service, the render group, zswap's shrinker off, KytyLink's port
~/Applications/KytyPS5-Native-x86_64.AppImage --add-shortcuts ~/Games/PS5   # your games in Steam ("KytyPS5")
```

Keep the AppImage at a fixed path: Steam shortcuts point at it. To update, replace the file with the new one under
the same name (or use AppImageUpdate / Gear Lever; the update information is embedded).

## Requirements

| What | Needed | Notes |
| --- | --- | --- |
| AMD BC-250 | yes | This build is made for the BC-250's PS5 APU (GPU `1002:13fe`) and its Zen 2 CPU. |
| **Kernel with Valve's explicit sync** | highly recommended | SteamOS's kernel, or CachyOS with the [linux-cachyos-bc250](https://github.com/MastaG/linux-cachyos-bc250) kernels (explicit sync, the 40 CU unlock, the KFD patches). Without explicit sync every GPU mapping waits for all of the game's GPU work: streaming games stutter. |
| VRAM 256 MB (BIOS); 512 MB without linux-cachyos-bc250 | yes, for large games | UMA Frame Buffer Size 256M, or `sudo ./bc250memcfg UMA_SIZE 256` ([bc250_memcfg](https://github.com/fanoush/bc250_memcfg)) on the stock BIOS. The rest of the 16 GB is RAM the games need. 256 needs `amdgpu.bc250_dynamic_uma=1`; any other kernel needs 512. |
| `ttm.pages_limit=3670016` | yes | 14 GiB of GTT (kernel command line). Without it games over 8 GiB stall while loading. |
| `amdgpu.sched_policy=2 amdgpu.vm_update_mode=0 amdgpu.cwsr_enable=0` | yes | The game's async compute on KFD queues. Without them games heavy on it hang on a black screen. |
| All compute units unlocked | recommended | 40 (36 or 38 on some boards) instead of the fused 24: `amdgpu.bc250_cc_write_mode=3` on linux-cachyos-bc250, [`tools/bc250-amdgpu`](https://github.com/MastaG/KytyPS5-Native/blob/bc250/tools/bc250-amdgpu/README.md) on SteamOS, or a umr-based unlock tool after boot (the driver then still reports the fused count). |
| Group `render` | yes | `/dev/kfd` and the GPU helper's socket. `--install-helper` adds you; log out and back in after. |
| GPU helper `kyty-lodhw` | recommended | A small root service (`--install-helper`): texture LOD statistics, KFD TLB flushes, PS5 GPU register settings, GPU power gating off while a game runs. |
| zswap's shrinker off | recommended, with zswap | `--install-helper` turns it off, so zswap keeps compressed pages in RAM instead of writing them to disk in the background (streaming games stall on that). |
| KytyLink's port | with KytyLink | `--install-helper` lets the home network in at TCP 47800 when ufw or firewalld is active; `--remove-helper` closes it. |
| Mesa RADV | yes | For presentation (the distribution's, or linux-cachyos-bc250's `mesa-git`). |
| GPU clock governor | recommended | [cyan-skillfish-governor](https://github.com/filippor/cyan-skillfish-governor); without one the GPU stays near 1500 MHz. |
| `python3`, `xprop`, systemd user session, FUSE | yes | Present on SteamOS, CachyOS and Bazzite. Pillow (`python3-pillow`) for `.dds` game pictures in Steam. Without FUSE: `--appimage-extract` and run `squashfs-root/AppRun`. |

In Steam, turn **Steam Input off** for each game's shortcut, or the game only sees Steam's virtual pad (no motion,
haptics, adaptive triggers or controller speaker). Full instructions:
[README](https://github.com/MastaG/KytyPS5-Native/blob/bc250/README.md).

Included, as in the [kytyps5-native-git](https://github.com/MastaG/bc250-emulators) package for CachyOS: the HLX
upscaler helper with the official [HelixSR](https://github.com/lonewolf0622/HelixSR) 3.4.1 release (complete and
unmodified, as its licence asks; HLX FSR 4 needs Steam's Proton 11.0 installed), the preinstalled PS Patch System
file ([VI-Patch](https://github.com/ZiZc3/VI-Patch) v1.9.5 for 01.002.001 and 01.002.002, with a port to 01.003.001; every patch off until you turn it on in the
in-game menu), the game's own upscaling and FSR 3 frame generation.
