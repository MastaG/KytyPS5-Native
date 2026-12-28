# Third-party runtime inventory

## Principal project credits

- [Superkeka — KytyPS5-Native](https://github.com/superkeka/KytyPS5-Native): **original main upstream** and core native BC-250 PS5 emulation.
- [Lonewolf — HelixSR](https://github.com/lonewolf0622/HelixSR): **original author of HelixSR**, used through the optional upscaler integration; not developed by this fork.
- [KytyPS5](https://github.com/KytyPS5/KytyPS5): original KytyPS5 emulator code and contributors.

Kyty native emulator: GPL-2.0-only, with original Kyty MIT notices. Source and
build/integration records accompany this beta. Launcher adaptation: GPL-2.0-or-later.

Official .NET runtime (Microsoft, MIT and its bundled THIRD-PARTY-NOTICES):
https://github.com/dotnet/runtime ; exact archive URL/hash in runtime-downloads.json.

Portable CPython 3.14 (PSF and bundled dependency licenses):
https://github.com/astral-sh/python-build-standalone ; archive metadata/hash in
runtime-downloads.json. Its license files are retained in python/.

SDL2 2.26.5 (zlib), Debian bookworm binary: https://www.libsdl.org/ ; Debian package
metadata is recorded in runtime-downloads.json. The host's SDL3 compatibility
library is deliberately not shipped.

GNU binutils (Debian bookworm) and C++ runtime libraries (CachyOS): GNU GPL with
relevant runtime exceptions. Versions/package source locations are recorded in
HOST-PACKAGES.txt. https://www.gnu.org/software/binutils/ and https://gcc.gnu.org/ .

CachyOS Proton/Wine 11.0 runtime: original Proton LICENSE/OFL retained.
https://github.com/CachyOS/proton-cachyos and https://github.com/ValveSoftware/Proton .
No user prefix, registry, Steam identity or shader caches are bundled.

FFmpeg 5.1.x and its runtime libraries: unmodified Debian bookworm packages,
GPL/LGPL and dependency licenses. Package inventory, exact version and notices
are in runtime/ffmpeg-runtime/. https://ffmpeg.org/ and https://sources.debian.org/ .

Avalonia, SkiaSharp, HarfBuzzSharp and ZstdSharp: resolved package/version inventory
in KytyPS5.deps.json; source repository and license notices are retained where
provided by packages. Launcher source references exact NuGet versions.

No Helix generated neural network/shader payloads, Lossless Scaling DLL, games,
console firmware, user saves or personal configuration are distributed here.
The MIT HLX IPC helper source is included separately. Optional MAKO and LSFG
components are imported from the tester's own installation, not bundled.

KytyLink (erewego, MIT), the host's end of it: shows a title on another device in the home
network. It is part of the emulator; the notice is in `licenses/emulator/KytyLink-MIT.txt`.
https://git.positron.app/Etisare/KytyLink

libsodium 1.0.23 (Frank Denis, ISC), which encrypts all that KytyLink sends, is part of the
emulator as well. Its SHA-256 is by Colin Percival (BSD, two clauses). Both notices are in
`licenses/emulator/libsodium.txt`. https://libsodium.org

PyroWave (Hans-Kristian Arntzen, MIT), the codec of KytyLink's pictures: its header is
part of the emulator, `libpyrowave-shared.so.1` is shipped where it was built (docs/VR.md);
the notice is in `licenses/pyrowave/`. https://github.com/Themaister/pyrowave

NVIDIA NGX SDK headers are excluded from the public repository and source
releases. They must be obtained separately under suitable NVIDIA terms to
build any optional helper that depends on them.
