#!/bin/bash
# kytyps5-run.sh: the console language (--console-language) from ~/.config/KytyPS5-Native/language/<title id>, then
# language-default, then Steam's language in the launch options. Runs the real script with a fake kyty_emulator that
# keeps its arguments. Checks: no file with and without the launch option (as before), the game's file, the global
# file, the game's file over the global one and both over the launch option, a word that is no console language (not
# used, logged, the next source decides), the first and the last language of Kyty's list, another game's file.
# Usage: bash tools/kytyps5-native/tests/language-test.sh [kytyps5-run.sh]   (default: the one beside tests/)
# Needs bash, python3, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every
# check passed.
set -u
SRC=${1:-$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh}
FAILS=0
ID=TEST00001
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); echo "     args:"; sed 's/^/     /' "$T/emu-args" 2> /dev/null; grep -rh "console language" "$T/out" "$T/share" 2> /dev/null | sed 's/^/     log: /'; fi
}
# The argument after --console-language ("" when there is none); the option must be there once at most.
lang() { awk 'f {print; exit} $0 == "--console-language" {f = 1}' "$T/emu-args" 2> /dev/null; }
once() { [ "$(grep -cx -- --console-language "$T/emu-args")" = "$1" ]; }
logged() { grep -rhq "$1" "$T/out" "$T/share" 2> /dev/null; }

setup() {
	T=$(mktemp -d /tmp/kyty-language-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env" "$C/language"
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
run() { # [launch options...]
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T" GAMESCOPE_WAYLAND_DISPLAY=gamescope-test KYTYPS5_SCREEN=1920x1080 \
		./kytyps5-run.sh "$T/game" --keep-steam "$@" < /dev/null > "$T/out" 2>&1 )
}

echo "== no file, no launch option: as before"
setup; run
check "started" '[ -s "$T/emu-args" ]'
check "no --console-language" 'once 0'
check "nothing logged" '! logged "console language"'
rm -rf "$T"

echo "== no file, Steam's language: as before"
setup; run --console-language=4
check "Steam's" '[ "$(lang)" = 4 ] && once 1'
check "nothing logged" '! logged "console language"'
rm -rf "$T"

echo "== the game's file"
setup; printf 'uk-UA\n' > "$C/language/$ID"; run --console-language=4
check "the game's (30, the last)" '[ "$(lang)" = 30 ] && once 1'
check "logged" 'logged "console language: uk-UA (30) from .*/language/$ID"'
rm -rf "$T"

echo "== the global file"
setup; printf ' ja-JP \r\n' > "$C/language-default"; run --console-language=4
check "the global one (0, the first)" '[ "$(lang)" = 0 ] && once 1'
rm -rf "$T"

echo "== the game's file over the global one"
setup; printf 'pt-BR\n' > "$C/language/$ID"; printf 'ja-JP\n' > "$C/language-default"; run
check "the game's (17)" '[ "$(lang)" = 17 ] && once 1'
rm -rf "$T"

echo "== zh-Hant and es-419 (codes without a country)"
setup; printf 'zh-Hant\n' > "$C/language/$ID"; run
check "zh-Hant (10)" '[ "$(lang)" = 10 ]'
rm -rf "$T"
setup; printf 'es-419\n' > "$C/language/$ID"; run
check "es-419 (20)" '[ "$(lang)" = 20 ]'
rm -rf "$T"

echo "== a word that is no console language: the next source"
setup; printf 'klingon\n' > "$C/language/$ID"; printf 'de-DE\n' > "$C/language-default"; run --console-language=1
check "the global one (4)" '[ "$(lang)" = 4 ] && once 1'
check "said so" "logged \"language/\$ID holds 'klingon', not a console language: not used\""
rm -rf "$T"
setup; printf 'en\n' > "$C/language/$ID"; printf '31\n' > "$C/language-default"; run --console-language=8
check "Steam's (8)" '[ "$(lang)" = 8 ] && once 1'
check "both said" "logged \"holds 'en', not\" && logged \"holds '31', not\""
rm -rf "$T"
setup; : > "$C/language/$ID"; run
check "an empty file: none" 'once 0'
rm -rf "$T"

echo "== another game's file"
setup; printf 'uk-UA\n' > "$C/language/OTHER0001"; run --console-language=2
check "not this game's: Steam's (2)" '[ "$(lang)" = 2 ] && once 1'
rm -rf "$T"

[ "$FAILS" = 0 ] && echo "all passed" || echo "$FAILS failed"
exit "$FAILS"
