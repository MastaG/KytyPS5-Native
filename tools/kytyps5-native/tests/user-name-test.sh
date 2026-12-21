#!/bin/bash
# kytyps5-run.sh: the PS5 user name (--user-name) from ~/.config/KytyPS5-Native/user-name, or the Steam name with
# user-name-steam. Runs the real script with a fake kyty_emulator that keeps its arguments. Checks: no file (no
# argument, as before), a typed name, one longer than 16 bytes (cut), one cut inside a multi-byte character, control
# characters, an empty or blank file, the Steam name of the account last signed in (of two), the typed name over the
# Steam flag, the Steam flag without Steam's file (no argument, a log line), and that the log never holds the name.
# Usage: bash tools/kytyps5-native/tests/user-name-test.sh [kytyps5-run.sh]   (default: the one beside tests/)
# Needs bash, python3, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every
# check passed.
set -u
SRC=${1:-$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh}
FAILS=0
ID=TEST00001
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); echo "     args:"; sed 's/^/     /' "$T/emu-args" 2> /dev/null; grep -rh "user name" "$T/out" "$T/share" 2> /dev/null | sed 's/^/     log: /'; fi
}
# The argument after --user-name ("" when there is none).
name() { awk 'f {print; exit} $0 == "--user-name" {f = 1}' "$T/emu-args" 2> /dev/null; }
logged() { grep -rhq "$1" "$T/out" "$T/share" 2> /dev/null; }

setup() {
	T=$(mktemp -d /tmp/kyty-username-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "%s", "contentVersion": "01.000.000"}\n' "$ID" > "$T/game/sce_sys/param.json"
	printf 'EBOOT' > "$T/game/eboot.bin"
	printf '#!/bin/bash\n[ "${1:-}" = --zar-cat ] && exit 1\nfor a; do [ "$a" = --game ] && printf "%%s\\n" "$@" > %q; done\nexit 0\n' "$T/emu-args" > "$T/bin/kyty_emulator"
	printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
	printf '#!/bin/sh\necho "GAMESCOPE_DISPLAY_HDR_ENABLED(CARDINAL) = 0"\n' > "$T/stub/xprop"
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}
steam() { # the Steam file with two accounts; the second signed in last
	mkdir -p "$T/home/.local/share/Steam/config"
	cat > "$T/home/.local/share/Steam/config/loginusers.vdf" << 'VDF'
"users"
{
	"76561190000000001"
	{
		"AccountName"		"first_account"
		"PersonaName"		"Older One"
		"MostRecent"		"0"
	}
	"76561190000000002"
	{
		"AccountName"		"second_account"
		"PersonaName"		"Vad \"the\" Player 123456"
		"RememberPassword"		"1"
		"MostRecent"		"1"
	}
}
VDF
}
run() {
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T" GAMESCOPE_WAYLAND_DISPLAY=gamescope-test KYTYPS5_SCREEN=1920x1080 \
		./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 )
}

echo "== no file: as before"
setup; steam; run
check "started" '[ -s "$T/emu-args" ]'
check "no --user-name" '! grep -qx -- --user-name "$T/emu-args"'
check "nothing logged" '! logged "user name"'
rm -rf "$T"

echo "== a typed name"
setup; printf 'Etisare\nsecond line\n' > "$C/user-name"; run
check "the name" '[ "$(name)" = Etisare ]'
check "source logged, 7 bytes" 'logged "user name: from the user-name file, 7 bytes$"'
check "the name is not in the log" '! logged Etisare'
rm -rf "$T"

echo "== longer than 16 bytes"
setup; printf 'abcdefghijklmnopqrstuvwxyz\n' > "$C/user-name"; run
check "cut to 16 bytes" '[ "$(name)" = abcdefghijklmnop ]'
check "cut logged" 'logged "16 bytes, cut from 26 bytes"'
rm -rf "$T"

echo "== cut inside a two-byte character"
setup; printf 'abcdefghijklmno\xd1\x97\xd1\x97\n' > "$C/user-name"; run
check "whole characters only (15 bytes)" '[ "$(name)" = abcdefghijklmno ]'
rm -rf "$T"

echo "== multi-byte name that fits"
setup; printf '\xd0\x92\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xbc\n' > "$C/user-name"; run
check "kept (10 bytes)" '[ "$(name | wc -c)" = 11 ] && logged "10 bytes$"'
rm -rf "$T"

echo "== control characters and blanks"
setup; printf '  Na\tme\x01 \r\n' > "$C/user-name"; run
check "dropped" '[ "$(name)" = Name ]'
rm -rf "$T"

echo "== a blank file"
setup; printf '   \n' > "$C/user-name"; run
check "no --user-name" '! grep -qx -- --user-name "$T/emu-args"'
check "said so" 'logged "holds no usable name"'
rm -rf "$T"

echo "== the Steam name"
setup; steam; : > "$C/user-name-steam"; run
check "of the account last signed in, cut" '[ "$(name)" = "Vad \"the\" Player" ]'
check "source logged" 'logged "user name: from the Steam name, 16 bytes, cut from 23 bytes"'
rm -rf "$T"

echo "== a typed name wins over the Steam flag"
setup; steam; : > "$C/user-name-steam"; printf 'Typed\n' > "$C/user-name"; run
check "the typed name" '[ "$(name)" = Typed ]'
rm -rf "$T"

echo "== a blank typed file with the Steam flag: the Steam name"
setup; steam; : > "$C/user-name-steam"; printf '\n' > "$C/user-name"; run
check "the Steam name" '[ "$(name)" = "Vad \"the\" Player" ]'
rm -rf "$T"

echo "== the Steam flag without Steam's file"
setup; : > "$C/user-name-steam"; run
check "started" '[ -s "$T/emu-args" ]'
check "no --user-name" '! grep -qx -- --user-name "$T/emu-args"'
check "said so" 'logged "asked for the Steam name, none found"'
rm -rf "$T"

echo "== a name that looks like an option"
setup; printf -- '--hdr\n' > "$C/user-name"; run
check "passed as the name" '[ "$(name)" = --hdr ]'
rm -rf "$T"

[ "$FAILS" = 0 ] && echo "all passed" || echo "$FAILS failed"
exit "$FAILS"
