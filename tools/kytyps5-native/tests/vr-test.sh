#!/bin/bash
# kytyps5-run.sh: the game's VR headset setting (~/.config/KytyPS5-Native/vr/<title id>, automatic or off; on is read as
# automatic) and KytyLink (~/.config/KytyPS5-Native/kytylink, network or nothing; on is a word of before and counts as off). Runs the real script with a fake kyty_emulator
# that keeps its arguments and its environment's KYTY_VR_*, KYTY_OPENXR and KYTY_KYTYLINK. Checks, with KytyLink on and off alike: no file (--vr-auto:
# Kyty looks whether the game supports VR), off (the menu's mark alone), automatic (--vr and the mark, and no question to a headset on this PC), --vr in the
# launcher's arguments with off, a link of the env file's own, a word that is neither, another game's file, a start from the launcher, off and automatic chosen
# and Restart game.
# Usage: bash tools/kytyps5-native/tests/vr-test.sh [kytyps5-run.sh]   (default: the one beside tests/)
# Needs bash, python3, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every
# check passed.
set -u
SRC=${1:-$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh}
FAILS=0
ID=TEST00001
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); echo "     args:"; sed 's/^/     /' "$T/emu-args" 2> /dev/null; grep -rh "VR headset" "$T/out" "$T/share" 2> /dev/null | sed 's/^/     log: /'; fi
}
vr() { [ "$(grep -cx -- --vr "$T/emu-args")" = "$1" ] && [ "$(grep -cx -- --vr-auto "$T/emu-args")" = "${2:-0}" ]; } # <--vr> [<--vr-auto>]
link() { [ "$(cat "$T/emu-link" 2> /dev/null)" = "$1" ]; } # ("unset": not in the environment)
launcher() { [ "$(cat "$T/emu-launcher" 2> /dev/null)" = "$1" ]; } # KYTY_VR_LAUNCHER, the same
nothing() { ! grep -q "KYTY_VR\|KYTYLINK\|KYTY_OPENXR" "$T/emu-env"; } # no word of VR or KytyLink in the environment
here() { if [ "$1" = unset ]; then ! grep -q "^KYTY_OPENXR=" "$T/emu-env"; else grep -qx "KYTY_OPENXR=$1" "$T/emu-env"; fi; } # a headset on this PC
old() { grep -qx "KYTY_VR_LINK=$1" "$T/emu-env"; } # the headset app before KytyLink
marked() { [ "$(cat "$T/emu-setting" 2> /dev/null)" = "$1" ]; } # KYTY_VR_SETTING, the same
logged() { grep -rhq "$1" "$T/out" "$T/share" 2> /dev/null; }

setup() {
	T=$(mktemp -d /tmp/kyty-vr-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env" "$C/vr"
	printf 'network\n' > "$C/kytylink"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "%s", "contentVersion": "01.000.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
	printf 'EBOOT' > "$T/game/eboot.bin"
	printf '#!/bin/bash\n[ "${1:-}" = --zar-cat ] && exit 1\nfor a; do [ "$a" = --game ] && printf "%%s\\n" "$@" > %q && echo "${KYTY_KYTYLINK-unset}" > %q && echo "${KYTY_VR_SETTING-unset}" > %q && echo "${KYTY_VR_LAUNCHER-unset}" > %q && env > %q; done\nexit 0\n' "$T/emu-args" "$T/emu-link" "$T/emu-setting" "$T/emu-launcher" "$T/emu-env" > "$T/bin/kyty_emulator"
	printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
	printf '#!/bin/sh\necho "GAMESCOPE_DISPLAY_HDR_ENABLED(CARDINAL) = 0"\n' > "$T/stub/xprop"
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}
run() { # [launch options...]
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T" GAMESCOPE_WAYLAND_DISPLAY=gamescope-test KYTYPS5_SCREEN=1920x1080 \
		./kytyps5-run.sh "$T/game" --keep-steam "$@" < /dev/null > "$T/out" 2>&1 )
}

echo "== no file, KytyLink off: Kyty looks"
setup; rm "$C/kytylink"; run
check "started" '[ -s "$T/emu-args" ]'
check "--vr-auto, no link, no mark" 'vr 0 1 && nothing'
check "nothing logged" '! logged "VR headset"'
rm -rf "$T"

echo "== no file, and KytyLink on: the same"
setup; run
check "--vr-auto once, the usual link, no mark" 'vr 0 1 && link 1 && marked unset && here unset'
check "nothing logged" '! logged "VR headset"'
rm -rf "$T"
setup; run --launcher -- --game "$T/game"
check "from the launcher, too" 'vr 0 1 && link 1'
rm -rf "$T"

for link_word in network on off none; do
	echo "== off, KytyLink: $link_word"
	setup; printf 'off\n' > "$C/vr/$ID"; printf '%s\n' "$link_word" > "$C/kytylink"
	[ $link_word = none ] && rm "$C/kytylink"
	run
	check "no --vr, only the mark" 'vr 0 && marked off && here unset'
	check "KytyLink as it was" 'link $([ $link_word = network ] && echo 1 || echo unset)'
	check "nothing logged" '! logged "VR headset"'
	rm -rf "$T"
	for word in automatic on; do
		echo "== $word, KytyLink: $link_word"
		setup; printf ' %s \r\n' "$word" > "$C/vr/$ID"; printf '%s\n' "$link_word" > "$C/kytylink"
		[ $link_word = none ] && rm "$C/kytylink"
		run
		check "--vr once, the mark, nobody asked on this PC" 'vr 1 && marked automatic && here 0'
		check "KytyLink as it was" 'link $([ $link_word = network ] && echo 1 || echo unset)'
		check "logged" 'logged "VR headset automatic (from .*/vr/$ID)"'
		rm -rf "$T"
	done
done

echo "== automatic, and the env file asks for a headset on this PC"
setup; printf 'automatic\n' > "$C/vr/$ID"; printf 'KYTY_OPENXR=1\n' > "$C/env/$ID"; run
check "it stays" 'vr 1 && here 1'
rm -rf "$T"

echo "== off, with --vr in the launcher's arguments"
setup; printf 'off\n' > "$C/vr/$ID"; run --launcher -- --game "$T/game" --vr
check "theirs" 'vr 1 && link 1 && marked off && launcher 1'
rm "$C/kytylink"; run --launcher -- --game "$T/game" --vr
check "KytyLink off: the same" 'vr 1 && link unset && marked off && launcher 1 && here unset'
rm -rf "$T"

echo "== --vr in the launcher's arguments, KytyLink on"
setup; run --launcher -- --game "$T/game" --vr
check "no file: said to the menu" 'vr 1 1 && link 1 && marked unset && launcher 1'
printf 'automatic\n' > "$C/vr/$ID"; run --launcher -- --game "$T/game" --vr
check "automatic: said to the menu" 'vr 2 && link 1 && marked automatic && launcher 1 && here unset'
run --launcher -- --game "$T/game"
check "without theirs" 'vr 1 && launcher unset'
rm -rf "$T"

for change in "automatic off" "none off" "off automatic"; do
	from=${change% *} to=${change#* }
	echo "== $from, then $to and Restart game"
	setup; [ $from = none ] || printf '%s\n' $from > "$C/vr/$ID"
	sed -i '$d' "$T/bin/kyty_emulator" # (its exit 0)
	printf 'echo "${KYTY_VR_SETTING-unset} ${KYTY_KYTYLINK-unset}" >> %q\n[ -e %q ] && exit 0\n: > %q\nprintf "%s\\n" > %q\nexit "$KYTY_RESTART_EXIT_CODE"\n' \
		"$T/settings" "$T/once" "$T/once" $to "$C/vr/$ID" >> "$T/bin/kyty_emulator"
	run
	case $change in
	"automatic off") check "the second start has no headset" 'vr 0 && [ "$(tr "\n" , < "$T/settings")" = "automatic 1,off 1," ]' ;;
	"none off") check "the second start has no headset" 'vr 0 && [ "$(tr "\n" , < "$T/settings")" = "unset 1,off 1," ]' ;;
	"off automatic") check "the second start has one" 'vr 1 && [ "$(tr "\n" , < "$T/settings")" = "off 1,automatic 1," ]' ;;
	esac
	rm -rf "$T"
done

echo "== automatic, with a link of the env file's own, whatever KytyLink says"
for link_word in network on off; do
	for port in 41234 0; do # (0: none)
		setup; printf 'automatic\n' > "$C/vr/$ID"; printf 'KYTY_VR_LINK=%s\n' $port > "$C/env/$ID"; printf '%s\n' $link_word > "$C/kytylink"; run
		check "KytyLink $link_word: $port" 'vr 1 && old $port && marked automatic && link $([ $link_word = network ] && echo 1 || echo unset)'
		rm -rf "$T"
	done
done

echo "== no file or off, with a link of the env file's own, KytyLink off"
setup; printf 'KYTY_VR_LINK=41234\n' > "$C/env/$ID"; rm "$C/kytylink"; run
check "no file: Kyty looks" 'vr 0 1 && old 41234 && link unset && marked unset'
printf 'off\n' > "$C/vr/$ID"; run
check "off: no --vr" 'vr 0 && marked off'
rm -rf "$T"

echo "== the switch's word of before: no port in the home network, and said once"
setup; printf 'on\n' > "$C/kytylink"; run
check "off" 'vr 0 1 && nothing'
check "one line" '[ "$(cat "$T/out" $(find "$T/share" -type f 2> /dev/null) 2> /dev/null | grep -c "KytyLink is off: .on. in .*/kytylink is from before")" = 1 ]'
printf 'KYTY_KYTYLINK=1\n' > "$C/env/$ID"; find "$T/share" -name '*.log' -delete; run
check "the env file's own word: on, and nothing said" 'link 1 && ! logged "KytyLink is off"'
rm -rf "$T"
setup; run
check "network: nothing said" 'link 1 && ! logged "KytyLink is off"'
rm -rf "$T"

echo "== the env file's own word for KytyLink"
setup; printf 'KYTY_KYTYLINK=0\n' > "$C/env/$ID"; run
check "off for this game" 'vr 0 1 && link 0 && marked unset'
rm "$C/kytylink"; printf 'KYTY_KYTYLINK=1\n' > "$C/env/$ID"; run
check "on for this game" 'vr 0 1 && link 1'
rm -rf "$T"

echo "== a word that is neither: as without a file"
setup; printf 'yes\n' > "$C/vr/$ID"; run
check "--vr-auto and the link" 'vr 0 1 && link 1 && marked unset'
check "said so" "logged \"vr/\$ID is 'yes', not automatic or off: left out\""
rm -rf "$T"

echo "== another game's file"
setup; printf 'automatic\n' > "$C/vr/OTHER0001"; run
check "not this game's" 'vr 0 1 && marked unset'
rm -rf "$T"

echo "== a start from the launcher"
setup; printf 'automatic\n' > "$C/vr/$ID"; run --launcher -- --game "$T/game"
check "--vr and the link" 'vr 1 && link 1'
rm -rf "$T"

[ "$FAILS" = 0 ] && echo "all passed" || echo "$FAILS failed"
exit "$FAILS"
