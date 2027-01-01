#!/bin/bash
# VRR after a game that had the screen leave it (Kyty's mark behind the 0 of GAMESCOPE_VRR_ENABLED) and did not put it back: kytyps5-run.sh switches it on again
# when the game has ended, however, and touches nothing without the mark.
# Usage: bash tools/kytyps5-native/tests/vrr-back-test.sh
# Works in a temp dir; systemctl, systemd-run, xprop and python3 are stand-ins (no Steam, display or GPU is touched). Exit status 0 when every check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}
run() { # <the property as the game leaves it, or "none"> <its status; or "wait": it is told to end and leaves the property then> [refuses|no-xprop]
	T=$(mktemp -d "${TMPDIR:-/tmp}/kyty-vrr-test.XXXXXX")
	export T
	L=$T/share/KytyPS5-Native/logs/TEST00001.log
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/run" "$T/game/sce_sys" "$T/config/KytyPS5-Native"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001"}\n' > "$T/game/sce_sys/param.json"
	: > "$T/calls"
	echo "$1" > "$T/does"
	echo "$2" > "$T/status"
	[ -z "${3:-}" ] || touch "$T/$3"
	cat > "$T/bin/kyty_emulator" <<'EMU'
#!/bin/bash
case ${1:-} in --play-video | --progress-screen | --zar-cat) exit 0 ;; esac
leave() { [ "$(cat "$T/does")" = none ] || cp "$T/does" "$T/is"; }
status=$(head -1 "$T/status"); sed -i 1d "$T/status"
if [ "$status" = wait ]; then
	trap 'sleep 0.3; leave; exit 143' TERM
	touch "$T/up"; echo $$ > "$T/pid"
	for _ in {1..400}; do sleep 0.05; done
	exit 1
fi
leave
exit "${status:-0}"
EMU
	cat > "$T/stub/xprop" <<'X'
#!/bin/bash
case $* in
"-root GAMESCOPE_VRR_ENABLED") if [ -e "$T/is" ]; then echo "GAMESCOPE_VRR_ENABLED(CARDINAL) = $(cat "$T/is")"; else echo "GAMESCOPE_VRR_ENABLED:  no such atom on any window."; fi ;;
"-root -f GAMESCOPE_VRR_ENABLED 32c -set GAMESCOPE_VRR_ENABLED "*) [ ! -e "$T/refuses" ] || exit 1; echo "vrr ${*: -1} on $DISPLAY" >> "$T/calls"; echo "${*: -1}" > "$T/is" ;;
*VRR*) echo "odd $*" >> "$T/calls" ;;
esac
X
	printf '#!/bin/bash\ncase $* in *show*) echo 0 ;; esac\n' > "$T/stub/systemctl"
	printf '#!/bin/bash\n' > "$T/stub/systemd-run"
	printf '#!/bin/bash\n' > "$T/stub/python3"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
	[ ! -e "$T/no-xprop" ] || printf '#!/bin/bash\nexit 127\n' > "$T/stub/xprop"
	( cd "$T/bin" && exec env -i T="$T" HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T/run" KYTYPS5_SCREEN=1920x1080 DISPLAY=:1 KYTYPS5_ROOT_DISPLAY=:7 KYTYPS5_DETACHED=1 ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 ) &
	PID=$!
	if [ "$2" = wait ]; then
		for _ in $(seq 1 200); do [ -e "$T/up" ] && break; sleep 0.05; done
		kill -TERM "$(cat "$T/pid")" "$PID" # (a unit that is stopped: both)
	fi
	wait "$PID"; RC=$?
	CALLS=$(tr '\n' ',' < "$T/calls")
}
HELD='0, 1266242642'
for status in 0 139; do
	run "$HELD" $status
	check "the game ended with $status: VRR on again, once, on the root display" '[ "$CALLS" = "vrr 1 on :7," ]'
	check "one line in the log" '[ "$(grep -c "VRR is on again" "$L")" = 1 ]'
	rm -rf "$T"
done
run "$HELD" wait
check "told to end, and the mark comes after that: VRR on again" '[ "$CALLS" = "vrr 1 on :7," ] && [ "$RC" = 143 ]'
rm -rf "$T"
run "$HELD" 75
check "a restart: VRR on again after it" '[ "${CALLS%%,*}" = "vrr 1 on :7" ] && [ "$(cat "$T/is")" = 1 ]'
rm -rf "$T"
for is in none 0 1 "0, 5"; do
	run "$is" 139
	check "the property is $is, not Kyty's: nothing is touched, nothing is said" '[ -z "$CALLS" ] && ! grep -q "VRR is on again\|VRR could not" "$L"'
	rm -rf "$T"
done
run "$HELD" 0 refuses
check "the display refuses: the mark stays for the next start, and the log says so" '[ -z "$CALLS" ] && [ "$(cat "$T/is")" = "$HELD" ] && grep -q "VRR could not be switched on again" "$L"'
rm -rf "$T"
run "$HELD" 0 no-xprop
check "no xprop: the game ends as ever" '[ -z "$CALLS" ] && [ "$RC" = 0 ]'
rm -rf "$T"
[ $FAILS = 0 ] && echo "all checks passed" || echo "$FAILS failed"
[ $FAILS = 0 ]
