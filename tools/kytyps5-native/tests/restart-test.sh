#!/bin/bash
# Restart game (the Home menu) in kytyps5-run.sh: the script runs a fake kyty_emulator that exits with the statuses of
# a plan, one a start. Checks that status 75 starts the game again in the same process with the env file and the menu
# file read anew, that the lock and the Steam unload are kept across it, that 0, a crash and a stop end the session, and
# the loop guard (at most 3 restarts in 60 s).
# Usage: bash tools/kytyps5-native/tests/restart-test.sh
# Needs bash, python3, flock, ps. Works in a temp dir; systemctl, systemd-run and xprop are stubs (no Steam, display or
# GPU is touched). Exit status 0 when every check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}

# setup <status>...: a fresh temp tree; the fake emulator's starts exit with these statuses in turn.
setup() {
	T=$(mktemp -d /tmp/kyty-restart-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	S=$T/share/KytyPS5-Native
	L=$S/logs/TEST00001.log
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env" "$C/menu"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001", "contentVersion": "01.000.000"}\n' > "$T/game/sce_sys/param.json"
	echo "FOO=first" > "$C/env/TEST00001"
	echo "KYTY_UPSCALE_PRESET=quality" > "$C/menu/TEST00001"
	: > "$T/calls"
	: > "$T/stubs"
	printf '%s\n' "$@" > "$T/plan"
	cat > "$T/bin/kyty_emulator" <<EMU
#!/bin/bash
T=$T C=$C S=$S
EMU
	cat >> "$T/bin/kyty_emulator" <<'EMU'
if [ "${1:-}" = --play-video ]; then echo "video $(basename "$2")" >> "$T/calls"; exit 0; fi
[ "${1:-}" = --zar-cat ] && exit 1
n=$(grep -c '^run ' "$T/calls")
status=$(sed -n "$((n + 1))p" "$T/plan")
script=$(ps -o ppid= -p $PPID | tr -d ' ')
lock=free
flock -n "$S/.running" true || lock=held
echo "run $((n + 1)) status=${status:-0} code=${KYTY_RESTART_EXIT_CODE:-} foo=${FOO:-} preset=${KYTY_UPSCALE_PRESET:-} restarts=${KYTYPS5_RESTARTS// /,} script=$script lock=$lock" >> "$T/calls"
# Choices for the next start, as the menu's (next start) rows and an edit of the env file make them.
echo "KYTY_UPSCALE_PRESET=balanced$((n + 1))" > "$C/menu/TEST00001"
{ echo "FOO=after$((n + 1))"; cat "$T/extra-env" 2> /dev/null; } > "$C/env/TEST00001"
[ -f "$T/sleep" ] && sleep "$(cat "$T/sleep")"
exit "${status:-0}"
EMU
	printf '#!/bin/sh\necho "systemctl $*" >> %s/stubs\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' "$T" > "$T/stub/systemctl"
	printf '#!/bin/sh\necho "systemd-run $*" >> %s/stubs\nexit 0\n' "$T" > "$T/stub/systemd-run"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/xprop"
	printf 'import sys\nopen("%s/stubs", "a").write("decky %%s\\n" %% sys.argv[1])\n' "$T" > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}

# start [NAME=VALUE...]: the script as Steam starts it (relative path, from its folder), in the background; PID in $PID.
start() {
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		KYTYPS5_SCREEN=1920x1080 "$@" ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 ) &
	PID=$!
}
finish() { # wait for the script; its status in $RC
	wait "$PID"
	RC=$?
}
runs() { grep -c '^run ' "$T/calls"; }
field() { sed -n "s/^run $1 .*$2=\([^ ]*\).*/\1/p" "$T/calls"; } # field <run> <name>

echo "== restart, then Exit game"
setup 75 0
touch "$C/boot.webm"
start
finish
check "two starts" '[ "$(runs)" = 2 ]'
check "script status 0" '[ "$RC" = 0 ]'
check "the emulator is told the restart status" '[ "$(field 1 code)" = 75 ] && [ "$(field 2 code)" = 75 ]'
check "same script process both times" '[ "$(field 1 script)" = "$PID" ] && [ "$(field 2 script)" = "$PID" ]'
check "env file read anew" '[ "$(field 1 foo)" = first ] && [ "$(field 2 foo)" = after1 ]'
check "menu file read anew (next start choice applied)" '[ "$(field 1 preset)" = quality ] && [ "$(field 2 preset)" = balanced1 ]'
check "lock held during both starts" '[ "$(field 1 lock)" = held ] && [ "$(field 2 lock)" = held ]'
check "restart counted" '[ -z "$(field 1 restarts)" ] && [ -n "$(field 2 restarts)" ]'
check "boot video once, not on the restart" '[ "$(grep -c "^video boot.webm" "$T/calls")" = 1 ]'
check "log: restart line" 'grep -q "restart from the Home menu (exit 75): starting the game again (1 in the last 60 s)" "$L"'
check "log: exit=75 then exit=0" '[ "$(grep -o "^== exit=[0-9]*" "$L" | tr "\n" " ")" = "== exit=75 == exit=0 " ]'
check "two start lines in the log" '[ "$(grep -c "^== .* $T/game$" "$L")" = 2 ]'
check "lock free after the session" 'flock -n "$S/.running" true'
rm -rf "$T"

echo "== Exit game (0), a crash (139), a fatal error (65): no restart"
for status in 0 139 65; do
	setup "$status" 0
	start
	finish
	check "status $status: one start" '[ "$(runs)" = 1 ]'
	check "status $status: no restart line" '! grep -q "restart from the Home menu\|restart not done\|restart failed" "$L"'
	rm -rf "$T"
done

echo "== loop guard: 4 restarts in a row"
setup 75 75 75 75 0
start
finish
check "four starts, the fourth restart refused" '[ "$(runs)" = 4 ]'
check "log: guard line" 'grep -q "restart not done: 3 restarts in the last 60 s already" "$L"'
check "the fourth start carries the three restart times" '[ "$(field 4 restarts | tr "," " " | wc -w)" = 3 ]'
check "script status 0" '[ "$RC" = 0 ]'
rm -rf "$T"

echo "== KYTYPS5_LOG=0 (Kyty's output dropped): the status still reaches the script"
setup 75 0
echo "KYTYPS5_LOG=0" >> "$C/env/TEST00001"
echo "KYTYPS5_LOG=0" > "$T/extra-env" # kept when the fake emulator rewrites the env file
start
finish
check "two starts" '[ "$(runs)" = 2 ]'
check "log: exit=75 then exit=0" '[ "$(grep -o "^== exit=[0-9]*" "$L" | tr "\n" " ")" = "== exit=75 == exit=0 " ]'
rm -rf "$T"

echo "== Steam unloaded (KYTYPS5_DETACHED=1): restart, then Exit game"
setup 75 0
start KYTYPS5_DETACHED=1
finish
check "two starts" '[ "$(runs)" = 2 ]'
check "Steam stopped once" '[ "$(grep -c "^systemctl --user stop steam-launcher.service" "$T/stubs")" = 1 ]'
check "Decky plugins turned off once" '[ "$(grep -c "^decky disable" "$T/stubs")" = 1 ]'
check "Steam brought back once, at the end" '[ "$(grep -c "^systemd-run" "$T/stubs")" = 1 ] && [ "$(tail -1 "$T/stubs" | cut -d" " -f1)" = systemd-run ]'
rm -rf "$T"

echo "== Steam unloaded: a stop (SIGTERM to the unit) while the game runs, the game then exits with 75"
setup 75 0
echo 4 > "$T/sleep"
start KYTYPS5_DETACHED=1
for _ in $(seq 50); do [ "$(runs)" = 1 ] && break; sleep 0.1; done
SCRIPT=$(field 1 script)
kill -TERM "$SCRIPT"
finish
sleep 5 # the fake emulator outlives the script here (in the unit systemd stops it too) and exits with 75
check "script stopped by the signal (143)" '[ "$RC" = 143 ]'
check "Steam brought back once" '[ "$(grep -c "^systemd-run" "$T/stubs")" = 1 ]'
check "no second start" '[ "$(runs)" = 1 ]'
rm -rf "$T"

echo "== Steam running (no trap): SIGTERM from Steam while the game runs, the game then exits with 75"
setup 75 0
echo 4 > "$T/sleep"
start
for _ in $(seq 50); do [ "$(runs)" = 1 ] && break; sleep 0.1; done
SCRIPT=$(field 1 script)
kill -TERM "$SCRIPT"
finish
sleep 5
check "script ended by the signal" '[ "$RC" = 143 ]'
check "no second start" '[ "$(runs)" = 1 ]'
rm -rf "$T"

echo "== $FAILS failed"
[ "$FAILS" = 0 ]
