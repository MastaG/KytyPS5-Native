#!/bin/bash
# The frame limit in kytyps5-run.sh: a game that runs with Steam unloaded gets the one that is set in Steam (the file the Decky plugin
# writes), on gamescope's root window; what is there stays without that file, without a display, and where the script has not unloaded Steam.
# Usage: bash tools/kytyps5-native/tests/frame-limit-test.sh
# Works in a temp dir; systemctl, systemd-run, xprop and python3 are stand-ins (no Steam, display or GPU is touched). Exit status 0
# when every check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}
# setup <the property, or "none", or "broken"> <the file's text, or "none">
setup() {
	T=$(mktemp -d "${TMPDIR:-/tmp}/kyty-limit-test.XXXXXX")
	export T
	C=$T/config/KytyPS5-Native
	L=$T/share/KytyPS5-Native/logs/TEST00001.log
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/run" "$T/game/sce_sys" "$C"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001"}\n' > "$T/game/sce_sys/param.json"
	: > "$T/calls"
	[ "$1" = none ] || echo "$1" > "$T/limit"
	[ "$2" = none ] || printf '%s\n' "$2" > "$C/steam-frame-limit"
	echo 0 > "$T/plan"
	cat > "$T/bin/kyty_emulator" <<'EMU'
#!/bin/bash
case ${1:-} in --play-video | --progress-screen | --zar-cat) exit 0 ;; esac
echo "game limit=$(cat "$T/limit" 2>/dev/null)" >> "$T/calls"
status=$(head -1 "$T/plan"); sed -i 1d "$T/plan"
[ "$status" != wait ] || { touch "$T/up"; while [ -d "$T" ] && [ ! -e "$T/end" ]; do sleep 0.05; done; }
exit "${status:-0}"
EMU
	cat > "$T/stub/xprop" <<'X'
#!/bin/bash
[[ $* = *GAMESCOPE_FPS_LIMIT* ]] || exit 0
[ "$(cat "$T/limit" 2>/dev/null)" != broken ] || { echo "xprop:  unable to open display ''" >&2; exit 1; }
case $* in
"-root GAMESCOPE_FPS_LIMIT")
	if [ -e "$T/limit" ]; then echo "GAMESCOPE_FPS_LIMIT(CARDINAL) = $(cat "$T/limit")"; else echo "GAMESCOPE_FPS_LIMIT:  not found."; fi ;;
"-root -f GAMESCOPE_FPS_LIMIT 32c -set GAMESCOPE_FPS_LIMIT "*)
	echo "set ${*: -1} on $DISPLAY" >> "$T/calls"
	[ ! -e "$T/refuses" ] || exit 1
	echo "${*: -1}" > "$T/limit" ;;
*) echo "odd $*" >> "$T/calls" ;;
esac
X
	cat > "$T/stub/systemctl" <<'S'
#!/bin/bash
case $* in
*show*) echo 0 ;;
*" stop steam-launcher.service") echo "steam stopped" >> "$T/calls" ;;
esac
S
	# The unit that brings Steam back; the property is written anew after that.
	printf '#!/bin/bash\necho "steam back" >> "$T/calls"; echo 60 > "$T/limit"\n' > "$T/stub/systemd-run"
	cat > "$T/stub/python3" <<'P'
#!/bin/bash
case ${1:-} in *kytyps5-decky.py) echo "decky $2" >> "$T/calls" ;; esac
P
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}
start() { # [NAME=VALUE...]
	( cd "$T/bin" && exec env -i T="$T" HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T/run" KYTYPS5_SCREEN=1920x1080 DISPLAY=:1 KYTYPS5_ROOT_DISPLAY=:7 "$@" ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 ) &
	PID=$!
}
finish() { wait "$PID"; RC=$?; }
calls() { grep -v "^decky enable" "$T/calls" | tr '\n' ','; }
line() { sed -n 's/^== .* frame limit: //p' "$L"; }

echo "== Steam unloaded: 60 there, 120 set in Steam"
setup 60 120
start KYTYPS5_DETACHED=1; finish
check "set once Steam is stopped, before the game, on the root display; not touched afterwards" \
	'[ "$(calls)" = "steam stopped,decky disable,set 120 on :7,game limit=120,steam back," ]'
check "one line in the log, from what to what" '[ "$(line)" = "from 60 to 120, as set in Steam (0: none)" ]'
rm -rf "$T"

echo "== other values"
while read -r is want set; do
	setup "$is" "$want"
	start KYTYPS5_DETACHED=1; finish
	check "there $is, in the file $want: ${set/-/left alone}" \
		'[ "$(sed -n "s/^set \([^ ]*\).*/\1/p" "$T/calls")" = "${set#-}" ] && [ "$(line | wc -l)" = "$([ "$set" = - ] && echo 0 || echo 1)" ] && grep -q "^game" "$T/calls" && [ "$RC" = 0 ]'
	rm -rf "$T"
done <<'CASES'
120 120 -
60 0 0
0 120 120
0 0 -
none 120 120
none 0 -
60 none -
broken 120 -
60 off -
60 -5 -
60 08 -
60 99999 -
CASES

echo "== it cannot be set"
setup 60 120
touch "$T/refuses"
start KYTYPS5_DETACHED=1; finish
check "the log says so, the game runs" '[ "$(line)" = "left at 60, 120 as set in Steam could not be set" ] && grep -q "^game limit=60" "$T/calls"'
rm -rf "$T"

echo "== no xprop"
setup 60 120
printf '#!/bin/sh\nexit 127\n' > "$T/stub/xprop"
start KYTYPS5_DETACHED=1; finish
check "the game runs" '[ "$RC" = 0 ] && grep -q "^game limit=60" "$T/calls" && [ -z "$(line)" ]'
rm -rf "$T"

echo "== Steam not unloaded by the script"
for how in KEPT=1 "KYTYPS5_DETACHED=1 KYTYPS5_SERIES_STEAM_DOWN=1"; do
	setup 60 120
	start $how; finish
	check "$how: left alone" '[ "$(calls)" = "game limit=60," ] && [ -z "$(line)" ]'
	rm -rf "$T"
done

echo "== restart from the Home menu"
setup 60 120
printf '75\n0\n' > "$T/plan"
start KYTYPS5_DETACHED=1; finish
check "set once, both starts have it" '[ "$(calls)" = "steam stopped,decky disable,set 120 on :7,game limit=120,game limit=120,steam back," ]'
rm -rf "$T"

echo "== stopped by a signal"
setup 60 120
echo wait > "$T/plan"
start KYTYPS5_DETACHED=1
for _ in $(seq 100); do [ -e "$T/up" ] && break; sleep 0.05; done
kill -TERM "$PID"; finish
touch "$T/end"
check "Steam comes back, nothing is set after it" '[ "$RC" = 143 ] && [ "$(calls)" = "steam stopped,decky disable,set 120 on :7,game limit=120,steam back," ]'
rm -rf "$T"

echo "== $FAILS failed"
[ "$FAILS" = 0 ]
