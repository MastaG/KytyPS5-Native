#!/bin/bash
# Builds KytyPS5-Native-x86_64.AppImage from a `cmake --install` tree (CI: .github/workflows/build.yml, job
# appimage; locally the same with your own paths):
#
#   packaging/appimage/build-appimage.sh <install dir> <version> <kytyps5-steam-sync> <out.AppImage>
#
# <kytyps5-steam-sync> is the Steam shortcut syncer of MastaG/bc250-emulators
# (packages/kytyps5-native-git/kytyps5-steam-sync); the AppImage runs it for --add-shortcuts.
# appimagetool 1.9.1 and the type2 runtime 20251108 are downloaded (checksums pinned) unless APPIMAGETOOL /
# APPIMAGE_RUNTIME name local copies. UPDATE_INFO (optional) is embedded for AppImageUpdate / Gear Lever.
# HLX_EXTRAS (optional) is the output of packaging/appimage/hlx-extras.sh: the HLX helper, the HelixSR release and
# the PS Patch System files, as the kytyps5-native-git package ships them.
# libpyrowave-shared.so.1 (KytyLink, docs/VR.md) is taken along when the install tree has it; without it Decky greys KytyLink.
set -euo pipefail
[ $# -eq 4 ] || { sed -n '2,10p' "$0"; exit 2; }
install_dir=$(readlink -f "$1") version=$2 sync=$(readlink -f "$3") out=$(readlink -f "$4")
src=$(cd "$(dirname "$0")/../.." && pwd)
here=$src/packaging/appimage
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
app=$work/KytyPS5-Native.AppDir

fetch() { # url sha256 dest
	curl -fsSL --retry 3 -o "$3" "$1"
	echo "$2  $3" | sha256sum -c --quiet -
	chmod +x "$3"
}
tool=${APPIMAGETOOL:-}
if [ -z "$tool" ]; then
	tool=$work/appimagetool
	fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
		ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 "$tool"
fi
runtime=${APPIMAGE_RUNTIME:-}
if [ -z "$runtime" ]; then
	runtime=$work/runtime-x86_64
	fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
		2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d "$runtime"
fi

# The program: what the emulator's own install rules put out, minus what runs as root or updates itself.
mkdir -p "$app/program" "$app/helper"
cp -a "$install_dir/." "$app/program/"
rm -f "$app/program/kyty-lodhw" "$app/program/kyty-gpu-right" "$app/program/kyty-gpu-right.sh" "$app/program/install-helper.sh" "$app/program/kyty-lodhw.service" \
	"$app/program/kyty_updater"
for f in kyty_launcher kyty_emulator kytyps5-run.sh kyl4conv; do
	test -x "$app/program/$f" || { echo "missing $f in $install_dir" >&2; exit 1; }
done
[ -e "$app/program/libpyrowave-shared.so.1" ] || echo "without KytyLink: no libpyrowave-shared.so.1 in $install_dir"
# kytyps5-run.sh looks for these next to itself: per-game defaults and tested upscaler profiles. The emulator reads
# the controller defaults in title-defaults next to itself (libs/padProfiles.h), and in qssr which builds of the QSSR library it knows.
cp -r "$src/beta/title-defaults" "$src/beta/title-profiles" "$src/beta/astro-templates" "$src/beta/qssr" "$app/program/"
# The upscaler scanner (also the ZArchive reader the syncer reads a .zar's name and pictures with).
mkdir -p "$app/program/tools"
cp -r "$src/tools/upscaler-scan" "$app/program/tools/"
rm -rf "$app/program/tools/upscaler-scan/tests"
# The Decky plugin Kyty ships, which the Home menu (Settings > System) installs into Decky: DECKY_BUNDLE=<folder
# holding KytyPS5-Native/>, made by tools/kytyps5-native/kytyps5-decky-bundle.sh. Without it the tab does not show.
if [ -n "${DECKY_BUNDLE:-}" ]; then
	test -f "$DECKY_BUNDLE/KytyPS5-Native/plugin.json" || { echo "missing KytyPS5-Native in $DECKY_BUNDLE" >&2; exit 1; }
	mkdir -p "$app/program/decky"
	cp -r "$DECKY_BUNDLE/KytyPS5-Native" "$app/program/decky/"
fi
find "$app/program" -name __pycache__ -prune -exec rm -rf {} +
install -m755 "$sync" "$app/program/kytyps5-steam-sync"
install -m644 "$src/tools/kytyps5-native/kytyps5-session.sh" "$app/program/"
install -m644 "$src/LICENSE" "$app/program/LICENSE"
# HLX and the patch files, next to kytyps5-run.sh where it looks for them (hlx/, helixsr/, patches/).
if [ -n "${HLX_EXTRAS:-}" ]; then
	for d in hlx helixsr patches licenses; do
		test -d "$HLX_EXTRAS/$d" || { echo "missing $d in $HLX_EXTRAS" >&2; exit 1; }
	done
	cp -r "$HLX_EXTRAS/hlx" "$HLX_EXTRAS/helixsr" "$HLX_EXTRAS/patches" "$HLX_EXTRAS/licenses" "$app/program/"
fi

# The GPU helper: installed out of the AppImage as a system service (--install-helper).
install -m755 "$install_dir/kyty-lodhw" "$app/helper/kyty-lodhw"
# (The one the plugin brings, where it is in here: of two built ones that differ each installer would replace the other's.)
right=$install_dir/kyty-gpu-right
[ -z "${DECKY_BUNDLE:-}" ] || right=$DECKY_BUNDLE/KytyPS5-Native/kyty-gpu-right
install -m755 "$right" "$app/helper/kyty-gpu-right"
install -m755 "$src/tools/bc250-gpu-right/kyty-gpu-right.sh" "$app/helper/kyty-gpu-right.sh"
install -m755 "$here/install-helper.sh" "$app/helper/install-helper.sh"
install -m644 "$here/kyty-lodhw.service" "$app/helper/kyty-lodhw.service"
install -m755 "$src/tools/kytyps5-native/kytylink-firewall.sh" "$app/helper/kytylink-firewall.sh"

install -m755 "$here/AppRun" "$app/AppRun"
install -m755 "$here/doctor.sh" "$app/doctor.sh"
install -m644 "$here/kytyps5-native.desktop" "$app/kytyps5-native.desktop"
install -m644 "$src/docs/logo.svg" "$app/kytyps5-native.svg"
ln -s kytyps5-native.svg "$app/.DirIcon"
printf '%s\n' "$version" > "$app/VERSION"

sh -n "$app/AppRun" "$app/doctor.sh" "$app/helper/install-helper.sh" "$app/helper/kytylink-firewall.sh"
args=(--no-appstream --runtime-file "$runtime")
[ -n "${UPDATE_INFO:-}" ] && args+=(--updateinformation "$UPDATE_INFO")
# appimagetool is itself an AppImage: no FUSE needed this way (CI containers have none). It writes the .zsync
# (with UPDATE_INFO) into the current folder: run it in the output's.
mkdir -p "$(dirname "$out")"
(cd "$(dirname "$out")" && ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$tool" "${args[@]}" "$app" "$out")
ls -l "$out"*
