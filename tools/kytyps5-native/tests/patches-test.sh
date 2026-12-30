#!/bin/bash
# kytyps5-run.sh: a shipped patch file and the list of its patches that are on from the start (patches/<title id>.xml and .xml.enabled beside the script). Runs the
# real script with a fake kyty_emulator that keeps its arguments. Checks: both are put in place at the first start and given to Kyty; what the player turned off
# stays off, also when the shipped file changes; the Decky plugin's file for the
# game or the player's own goes first, and the log and Kyty (KYTY_PATCH_UNUSED) are told of the one that is not used.
# Usage: bash tools/kytyps5-native/tests/patches-test.sh [kytyps5-run.sh]   (default: the one beside tests/)
# Needs bash, python3, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every
# check passed.
set -u
SRC=${1:-$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh}
FAILS=0
ID=TEST00001
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); sed 's/^/     /' "$T/emu-args" "$T/out" 2> /dev/null; fi
}
given() { grep -qx -- --game-patch "$T/emu-args" && grep -qx "$1" "$T/emu-args"; }
T=$(mktemp -d /tmp/kyty-patches-test.XXXXXX)
trap 'rm -rf "$T"' EXIT
C=$T/config/KytyPS5-Native
mkdir -p "$T/bin/patches" "$T/stub" "$T/home" "$T/game/sce_sys" "$C"
cp -p "$SRC" "$T/bin/kytyps5-run.sh"
printf '{"titleId": "%s", "contentVersion": "01.000.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
printf 'EBOOT' > "$T/game/eboot.bin"
printf '#!/bin/bash\n[ "${1:-}" = --zar-cat ] && exit 1\nfor a; do [ "$a" = --game ] && printf "%%s\\n" "$@" "unused=${KYTY_PATCH_UNUSED-}" > %q; done\nexit 0\n' "$T/emu-args" > "$T/bin/kyty_emulator"
printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
printf '#!/bin/sh\necho "GAMESCOPE_DISPLAY_HDR_ENABLED(CARDINAL) = 0"\n' > "$T/stub/xprop"
printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
ship() { printf '<Patch><TitleID><ID>%s</ID></TitleID><!-- %s --></Patch>\n' "$ID" "$1" > "$T/bin/patches/$ID.xml"; }
run() {
	rm -f "$T/emu-args"
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T" GAMESCOPE_WAYLAND_DISPLAY=gamescope-test KYTYPS5_SCREEN=1920x1080 \
		./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 )
}
mine=$C/patches/$ID.xml
ship one
printf '# on\nOne\n' > "$T/bin/patches/$ID.xml.enabled"
run
check "first start: the file, on, given to Kyty" 'cmp -s "$T/bin/patches/$ID.xml" "$mine" && grep -qx One "$mine.enabled" && given "$mine"'
printf '# patches that are on\n' > "$mine.enabled" # as the menu writes it when the last one is turned off
run
check "off stays off" '! grep -qx One "$mine.enabled" && given "$mine"'
ship two
run
check "off stays off with a new shipped file" 'cmp -s "$T/bin/patches/$ID.xml" "$mine" && ! grep -qx One "$mine.enabled" && given "$mine"'
check "nothing said of a file that is not used" '! grep -rhq "not used" "$T/out" "$T/share" && grep -qx "unused=" "$T/emu-args"'
printf '<!-- mine -->\n' >> "$mine"
run
check "the player's own file goes first and stays; the log and Kyty are told" 'grep -q mine "$mine" && given "$mine" && grep -rhq "$ID.xml not used" "$T/out" "$T/share" && grep -qx "unused=.*/bin/patches/$ID.xml" "$T/emu-args"'
rm -rf "$T/share" "$T/out"
printf '{"id": "%s", "version": "01.000.000", "process": "eboot.bin", "mods": []}\n' "$ID" > "$C/patches/$ID.json"
run
check "the Decky plugin's file goes first, and the log says so" 'given "$C/patches/$ID.json" && ! grep -qx "$mine" "$T/emu-args" && grep -rhq "$ID.xml not used" "$T/out" "$T/share" && grep -qx "unused=.*/bin/patches/$ID.xml" "$T/emu-args"'
printf '{"id": "%s", "version": "02.000.000", "process": "eboot.bin", "mods": []}\n' "$ID" > "$C/patches/$ID.json"
run
check "the Decky plugin's file for another version: no patch file is given, and Kyty is told of the shipped one" '! grep -qx -- --game-patch "$T/emu-args" && grep -qx "unused=.*/bin/patches/$ID.xml" "$T/emu-args"'
echo "$FAILS failed"
exit $((FAILS > 0))
