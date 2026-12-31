#!/bin/bash
# kytyps5-run.sh: a shipped patch file and the list of its patches that are on from the start (patches/<title id>.xml and .xml.enabled beside the script). Runs the
# real script with a fake kyty_emulator that keeps its arguments. Checks: both are put in place at the first start and given to Kyty; what the player turned off
# stays off, also when the shipped file changes; the Decky plugin's file for the game and the player's own are given behind it; the copy that the script made
# at another place before is taken over with what was on.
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
T=$(mktemp -d /tmp/kyty-patches-test.XXXXXX)
trap 'rm -rf "$T"' EXIT
C=$T/config/KytyPS5-Native
mkdir -p "$T/bin/patches" "$T/stub" "$T/home" "$T/game/sce_sys" "$C"
cp -p "$SRC" "$T/bin/kytyps5-run.sh"
printf '{"titleId": "%s", "contentVersion": "01.000.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
printf 'EBOOT' > "$T/game/eboot.bin"
emulator() { # [what it says of --game-patch]
	printf '#!/bin/bash\n# %s\n[ "${1:-}" = --zar-cat ] && exit 1\nfor a; do [ "$a" = --game ] && printf "%%s\\n" "$@" > %q; done\nexit 0\n' "${1-}" "$T/emu-args" > "$T/bin/kyty_emulator"
	chmod +x "$T/bin/kyty_emulator"
}
emulator "More than once: applied in this order"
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
kytys=$C/patches/kyty/$ID.xml
mine=$C/patches/$ID.xml
json=$C/patches/$ID.json
all() { # <file>...: exactly these are given, in this order
	[ "$(grep -A1 -x -- --game-patch "$T/emu-args" | grep -vx -- '--game-patch\|--')" = "$(printf '%s\n' "$@")" ]
}
said() { grep -rhq "$1" "$T/out" "$T/share"; }
ship one
printf '# on\nOne\n' > "$T/bin/patches/$ID.xml.enabled"
run
check "first start: the file, on, given to Kyty" 'cmp -s "$T/bin/patches/$ID.xml" "$kytys" && grep -qx One "$kytys.enabled" && all "$kytys"'
printf '# patches that are on\n' > "$kytys.enabled" # as the menu writes it when the last one is turned off
run
check "off stays off" '! grep -qx One "$kytys.enabled" && all "$kytys"'
ship two
run
check "off stays off with a new shipped file" 'cmp -s "$T/bin/patches/$ID.xml" "$kytys" && ! grep -qx One "$kytys.enabled" && all "$kytys"'
printf '<!-- mine -->\n' > "$mine"
run
check "the player's own file is given behind Kyty's and stays" 'grep -q mine "$mine" && all "$kytys" "$mine"'
printf '{"id": "%s", "version": "01.000.000", "process": "eboot.bin", "mods": []}\n' "$ID" > "$json"
run
check "all three, the Decky plugin's between them" 'all "$kytys" "$json" "$mine" && ! said "left out"'
printf '{"id": "%s", "version": "02.000.000", "process": "eboot.bin", "mods": []}\n' "$ID" > "$json"
run
check "the Decky plugin's file for another version is left out alone, and the log says so" 'all "$kytys" "$mine" && said "left out"'
emulator # one from before, that stops at a second file
run
check "an emulator of before gets one file: the player's" 'all "$mine" && said "takes one patch file"'
printf '{"id": "%s", "version": "01.000.000", "process": "eboot.bin", "mods": []}\n' "$ID" > "$json"
run
check "or the Decky plugin's" 'all "$json"'
emulator "More than once: applied in this order"
rm -f "$json" "$mine"
# The copy that the script made at <title id>.xml until 2026-12-31.
before() { rm -rf "$C/patches"; mkdir -p "$C/patches"; cp "$T/bin/patches/$ID.xml" "$mine"; sha256sum < "$mine" | cut -d' ' -f1 > "$C/patches/.$ID.xml.shipped"; printf '# mine\nTwo\n' > "$mine.enabled"; }
before
ship three
run
check "a copy of before is Kyty's file, with what was on" 'all "$kytys" && grep -qx Two "$kytys.enabled" && ! grep -qx One "$kytys.enabled" && [ ! -e "$mine" ] && [ ! -e "$mine.enabled" ] && [ ! -e "$C/patches/.$ID.xml.shipped" ]'
before
printf '# Kytys\nThree\n' > "$T/keep"; mkdir -p "$C/patches/kyty"; cp "$T/keep" "$kytys.enabled" # (the Decky plugin chose before the first start)
run
check "a newer choice is not written over by the one of before" 'cmp -s "$T/keep" "$kytys.enabled" && [ ! -e "$mine" ]'
before
printf '<!-- changed -->\n' >> "$mine"
run
check "a copy of before that the player changed is theirs" 'all "$kytys" "$mine" && grep -q changed "$mine" && grep -qx Two "$mine.enabled" && grep -qx One "$kytys.enabled"'
before
ship four
cp "$T/bin/patches/$ID.xml" "$mine" # (by a deploy; the sum is an older one's)
run
check "Kyty's present file at the place of before is no file of the player's" 'all "$kytys" && grep -qx Two "$kytys.enabled" && [ ! -e "$mine" ]'
before
rm "$mine"
run
check "what was on is kept also where the copy is gone" 'all "$kytys" && grep -qx Two "$kytys.enabled"'
before
mkdir -p "$kytys.enabled.new" # (what was on cannot be copied)
run
check "nothing is removed that could not be taken over" 'grep -qx Two "$mine.enabled" && [ -f "$mine" ] && all "$kytys" "$mine"'
rm -r "$kytys.enabled.new"
run
check "and the next start takes it over" 'all "$kytys" && grep -qx Two "$kytys.enabled" && ! grep -qx One "$kytys.enabled" && [ ! -e "$mine" ]'
before
ship five
cp "$T/bin/patches/$ID.xml" "$mine" # (by a deploy, and the next one came before a start)
cp "$T/bin/patches/$ID.xml" "$T/bin/patches/$ID.xml.pre-six"
ship six
run
check "nor is an earlier one of Kyty's that a deploy kept" 'all "$kytys" && grep -qx Two "$kytys.enabled" && [ ! -e "$mine" ]'
launcher() {
	rm -f "$T/emu-args"
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" XDG_RUNTIME_DIR="$T" \
		KYTYPS5_SCREEN=1920x1080 ./kytyps5-run.sh "$T/game" --launcher -- --game "$T/game" --game-patch "$T/cheats.json" < /dev/null > "$T/out" 2>&1 )
}
launcher
check "the launcher's own file is given behind Kyty's" 'all "$kytys" "$T/cheats.json"'
emulator
launcher
check "and alone to an emulator of before" 'all "$T/cheats.json"'
emulator "More than once: applied in this order"
before
rm "$T/bin/patches/"*
run
check "a copy of before without a shipped file is kept and given" 'all "$kytys" && grep -qx Two "$kytys.enabled" && [ ! -e "$mine" ]'
rm -r "$C/patches"
run
check "a game without any patch file" '! grep -qx -- --game-patch "$T/emu-args"'
echo "$FAILS failed"
exit $((FAILS > 0))
