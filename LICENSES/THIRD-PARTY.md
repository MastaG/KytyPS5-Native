# Third-party parts of the emulator

KytyLink (erewego, MIT), the host's end of it: shows a title on another device in the home
network. It is part of the emulator; the notice is in `LICENSES/KytyLink-MIT.txt`.
https://github.com/erewego/KytyLink

libsodium 1.0.23 (Frank Denis, ISC), which encrypts all that KytyLink sends, is part of the
emulator as well. Its SHA-256 is by Colin Percival (BSD, two clauses). Both notices are in
`LICENSES/libsodium.txt`. https://libsodium.org

PyroWave (Hans-Kristian Arntzen, MIT), the codec of KytyLink's pictures: its header is
part of the emulator, `libpyrowave-shared.so.1` is shipped where it was built (docs/VR.md);
the notice is in `licenses/pyrowave/`. https://github.com/Themaister/pyrowave

The Vanilla+ tone curve is by Musa Haji, for RenoDX (Carlos Lopez Jr. and
contributors, MIT). Kyty has the maths of the curve in its own code
(`src/graphics/picture/adapters/tone/toneCurve.cpp`); the notice is in
`LICENSES/RenoDX-MIT.txt`. https://github.com/clshortfuse/renodx

The XeFG frame generation (`src/graphics/picture/framegen/xefg/`) is a C++ port of the one in
PengVIn (GPL-3.0-or-later).
https://radicle.network/nodes/iris.radicle.network/rad:z2K8fticzSEZb5PF9YDFk2GHY3V3b

Intel's XeSS Frame Generation library (`libxess_fg.dll`) and the Vulkan programs made from it
(`xefg-vulkan.bin`, from MFG Unlocker by Michael Robles) are not part of this repository. They
remain subject to Intel's terms.

NVIDIA NGX SDK headers are excluded from the public repository and source
releases. They must be obtained separately under suitable NVIDIA terms to
build any optional helper that depends on them.
