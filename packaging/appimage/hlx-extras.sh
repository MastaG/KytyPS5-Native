#!/bin/bash
# Fetches and builds what the kytyps5-native-git package ships beside the emulator, for the AppImage:
#   <out>/hlx/hlx_server.exe.so    the HLX upscaler helper (beta/hlx-helper, 64-bit Winelib, built with wineg++ against
#                                  NVIDIA's public NGX SDK headers; only their declarations are compiled in)
#   <out>/helixsr/HelixSR-*.zip    the official HelixSR release, complete and unmodified (its licence allows
#                                  redistribution only so, free of charge); kytyps5-run unpacks its FSR 4 DLL per user
#   <out>/patches/<title id>.xml   ZiZc3's VI-Patch v1.9.5 (01.002.001, 01.002.002) with its port to 01.003.001
#                                  (beta/patches), and beta/patches/*.xml; copied per game; every patch is
#                                  off but those in <title id>.xml.enabled
#   <out>/hlx/spirv/               spirv-opt and spirv-val with their two libraries, from Arch's spirv-tools: for
#                                  HelixSR's Vulkan kernels (kytyps5-dxc-vk), where the system has none
#   <out>/licenses/                HelixSR's LICENSE and THIRD_PARTY_NOTICES.md, SPIRV-Tools' LICENSE
# Needs curl, bsdtar or unzip, wineg++ and spirv-tools (CI: the archlinux container's wine and spirv-tools). Every
# download is pinned by checksum, with the same versions as the package (MastaG/bc250-emulators
# packages/{helixsr,kytyps5-native-git}).
#
#   packaging/appimage/hlx-extras.sh <out dir>
set -euo pipefail
[ $# -eq 1 ] || { sed -n '2,16p' "$0"; exit 2; }
src=$(cd "$(dirname "$0")/../.." && pwd)
out=$(mkdir -p "$1" && readlink -f "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fetch() { # url sha256 dest
	curl -fsSL --retry 3 -o "$3" "$1"
	echo "$2  $3" | sha256sum -c --quiet -
}
unpack() { # zip member dest
	if command -v bsdtar >/dev/null; then bsdtar -xOf "$1" "$2" > "$3"; else unzip -p "$1" "$2" > "$3"; fi
}

helixsr=3.4.1
mkdir -p "$out/helixsr" "$out/licenses" "$out/patches" "$out/hlx"
fetch "https://github.com/lonewolf0622/HelixSR/releases/download/v$helixsr/HelixSR-$helixsr.zip" \
	31ab3fcee0aa385712c123c6717dc579c60aeaeff40f705dbe91753f96ac46da "$out/helixsr/HelixSR-$helixsr.zip"
unpack "$out/helixsr/HelixSR-$helixsr.zip" "HelixSR-$helixsr/LICENSE" "$out/licenses/HelixSR-LICENSE"
unpack "$out/helixsr/HelixSR-$helixsr.zip" "HelixSR-$helixsr/THIRD_PARTY_NOTICES.md" "$out/licenses/HelixSR-THIRD_PARTY_NOTICES.md"

fetch https://github.com/ZiZc3/VI-Patch/releases/download/v1.9.5/PPSA38500-XML.zip \
	7800d8e89d6d1b92023f719580eb9c8ae842d76f32fed8d4dc4d3ffb15734529 "$work/vi-patch.zip"
for v in 01.002.001 01.002.002; do unpack "$work/vi-patch.zip" $v/PPSA38500.xml "$work/vi-$v.xml"; done
python3 "$src/beta/patches/merge.py" "$src/beta/patches/PPSA38500-01.003.001.json" "$out/patches/PPSA38500.xml" \
	"$work/vi-01.002.001.xml" "$work/vi-01.002.002.xml"
# The patch files kept here whole: Gran Turismo 7, Rayman Legends Retold and PPSA05754, and the lists of
# those that are on from the start.
cp "$src"/beta/patches/*.xml "$src"/beta/patches/*.xml.enabled "$out/patches/"
cp "$src/beta/patches/LICENSE-GT7Patcher" "$out/licenses/"

# NVIDIA's NGX SDK headers (DLSS SDK 310.9.x, 2026-10-16), the package's pin.
ngx=https://raw.githubusercontent.com/NVIDIA/DLSS/9981c6350dc58c0ce21f024fd65e31e851c31689/include
hlx=$work/hlx-helper
cp -r "$src/beta/hlx-helper" "$hlx"
mkdir -p "$hlx/deps/nvngx_dlss_sdk"
fetch $ngx/nvsdk_ngx.h dc38e7467cf415379c9d12ae1b6e4a494c453ed92720fb53e92aecb523e7b848 "$hlx/deps/nvngx_dlss_sdk/nvsdk_ngx.h"
fetch $ngx/nvsdk_ngx_defs.h ea23f33497cd274860d1c25a97644fce807dcb0037c594547203343103fad03e "$hlx/deps/nvngx_dlss_sdk/nvsdk_ngx_defs.h"
fetch $ngx/nvsdk_ngx_params.h 943bc8cc5cdae03b6303016fbad3183636f2335ae27a2d18776798c3b4efabbc "$hlx/deps/nvngx_dlss_sdk/nvsdk_ngx_params.h"
fetch $ngx/nvsdk_ngx_helpers.h 5bcbadfe7478b802cf6d3aca4dc5ddd7d0889b99726e69c63f9e9bd555f44471 "$hlx/deps/nvngx_dlss_sdk/nvsdk_ngx_helpers.h"
(unset CFLAGS CXXFLAGS LDFLAGS; KYTY_SRC="$src" bash "$hlx/build.sh")
install -m755 "$hlx/hlx_server.exe.so" "$out/hlx/hlx_server.exe.so"
mkdir -p "$out/hlx/spirv"
for f in /usr/bin/spirv-opt /usr/bin/spirv-val /usr/lib/libSPIRV-Tools.so /usr/lib/libSPIRV-Tools-opt.so; do
	install -m755 "$(readlink -f "$f")" "$out/hlx/spirv/$(basename "$f")"
done
# Arch ships no copy of SPIRV-Tools' licence (Apache-2.0, from the licenses package of the base image)
{ echo "SPIRV-Tools ($(spirv-opt --version 2>&1 | head -1)), https://github.com/KhronosGroup/SPIRV-Tools: Apache License 2.0"; echo; cat /usr/share/licenses/spdx/Apache-2.0.txt; } > "$out/licenses/SPIRV-Tools-LICENSE"
ls -l "$out"/*/
