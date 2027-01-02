#!/bin/bash
set -euo pipefail
[ $# -eq 4 ] || { echo "usage: $0 <bc250-emulators> <owner/repository> <commit> <out dir>" >&2; exit 2; }
emulators=$(readlink -f "$1") repository=$2 commit=$3
out=$(mkdir -p "$4" && readlink -f "$4")
name=kytyps5-native-anti-lag-xefg-git
recipe=$emulators/packages/kytyps5-native-git/PKGBUILD.in

replace() {
	grep -qF -- "$1" "$recipe" || { echo "not in PKGBUILD.in: $1" >&2; exit 1; }
	python3 - "$recipe" "$1" "$2" <<'PY'
import sys
path, old, new = sys.argv[1:]
with open(path, encoding="utf-8") as f:
    text = f.read()
with open(path, "w", encoding="utf-8") as f:
    f.write(text.replace(old, new))
PY
}

replace '# Maintainer: MastaG' '# Maintainer: Ciphay'
replace 'git+https://github.com/MastaG/KytyPS5-Native.git' "git+https://github.com/$repository.git"
replace 'KYTY_BUILD_REPOSITORY=MastaG/KytyPS5-Native' "KYTY_BUILD_REPOSITORY=$repository"
replace 'url="https://github.com/MastaG/KytyPS5-Native/tree/bc250"' "url=\"https://github.com/$repository\""
replace 'pkgname=kytyps5-native-git' "pkgname=$name"
replace 'provides=("$_name")' 'provides=("$_name" "kytyps5-native-git")'
replace 'conflicts=("$_name")' 'conflicts=("$_name" "kytyps5-native-git")'
replace "(KytyPS5-Native, nightly from the BC-250 beta fork's main)" "(KytyPS5-Native with Anti-Lag and Intel XeFG)"

KYTY_TAG=bc250 KYTY_COMMIT=$commit KYTYPS5_NATIVE_GIT_PKGREL="${PKGREL:-1}" "$emulators/scripts/build-kytyps5-native-git-package.sh"

package=$(ls "$emulators"/out/repo/"$name"-*.pkg.tar.zst)
bsdtar -tf "$package" | grep -qx usr/lib/kytyps5-native/decky/KytyPS5-Native/kytyps5_xefg.py
if bsdtar -tf "$package" | grep -iE 'libxess|xefg-vulkan'; then
	echo "the package holds files of Intel's" >&2
	exit 1
fi
cp "$package" "$out/"
