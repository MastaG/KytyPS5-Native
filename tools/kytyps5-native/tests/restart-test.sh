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
if [ "${1:-}" = --play-video ]; then echo "video $(basename "$2")" >> "$T/calls"; [ -f "$T/video" ] && sleep "$(cat "$T/video")" && echo "video over" >> "$T/calls"; exit 0; fi
if [ "${1:-}" = --progress-screen ]; then echo "notice $(sed -n 's/^text=//p' "$2")" >> "$T/calls"; cp "$2" "$T/notice-shown"; sed -n 's/^log=/log /p; s/^note=/why /p' "$2" >> "$T/calls"
	n=$(grep -c '^notice ' "$T/calls"); exit "$(sed -n "${n}p" "$T/answers" 2>/dev/null || echo 0)"; fi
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
[ -f "$T/prints" ] && cat "$T/prints"
[ -f "$T/notice" ] && [ "${status:-0}" = 72 ] && printf 'title=t\nstate=ended\ntext=%s\nnote=n\n' "$(cat "$T/notice")" > "$KYTY_END_NOTICE"
[ -f "$T/leaves" ] && touch "$KYTY_EXIT_MARKER" && sleep 0.5
[ -f "$T/sleep" ] && sleep "$(cat "$T/sleep")"
date +%s%N > "$T/ended"
exit "${status:-0}"
EMU
	printf '#!/bin/sh\necho "systemctl $*" >> %s/stubs\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' "$T" > "$T/stub/systemctl"
	# The restore command spans two lines. Keep one log line per call so the last call can be checked.
	printf '#!/bin/bash\necho "systemd-run ${*@Q}" >> %s/stubs\nexit 0\n' "$T" > "$T/stub/systemd-run"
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

echo "== the game's end is seen at once"
setup 0
echo 2.2 > "$T/sleep"
start; finish; late=$(( ($(date +%s%N) - $(cat "$T/ended")) / 1000000 ))
check "the script is over $late ms after the game" '[ $RC = 0 ] && [ $late -lt 1000 ]'
check "and the lock is free" 'flock -n "$S/.running" true'
rm -rf "$T"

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
check "log: restart line" 'grep -q "restart from the Home menu or the end screen (status 75): starting the game again (1 in the last 60 s)" "$L"'
check "log: exit=75 then exit=0" '[ "$(grep -o "^== exit=[0-9]*" "$L" | tr "\n" " ")" = "== exit=75 == exit=0 " ]'
check "two start lines in the log" '[ "$(grep -c "^== .* $T/game$" "$L")" = 2 ]'
check "lock free after the session" 'flock -n "$S/.running" true'
rm -rf "$T"

echo "== Exit game (0), a crash (139), a fatal error (65): no restart"
for status in 0 139 65; do
	setup "$status" 0
	[ "$status" = 65 ] && printf -- '--- Error ---\nsomething is wrong in /a/b/file.cpp:12\n' > "$T/prints" # (Kyty's own asserts: no line break)
	start
	finish
	check "status $status: one start" '[ "$(runs)" = 1 ]'
	case $status in 0) want= ;; 139) want='It crashed (SIGSEGV)' ;; 65) want='Kyty stopped: something is wrong' ;; esac
	check "status $status: the reason on screen: ${want:-none}" '[ "$(sed -n "s/^notice //p" "$T/calls")" = "$want" ]'
	check "status $status: log: not Kyty's own end" '[ -z "$want" ] || { grep -qF "ended unexpectedly: $want" "$L" && ! grep -q "ended by Kyty" "$L"; }'
	check "status $status: the reason names the game and its log" '[ -z "$want" ] || { grep -qxF "log Log: $L" "$T/calls" && grep -qx "game_id=TEST00001" "$T/notice-shown" && grep -qx "game_version=01.000.000" "$T/notice-shown"; }'
	check "status $status: the lock is free once the script has ended" 'flock -n "$S/.running" true'
	check "status $status: no restart line" '! grep -q "restart from the Home menu\|restart not done\|restart failed" "$L"'
	rm -rf "$T"
done

echo "== test runs: no end screen, the reason is in the log all the same"
for how in KYTYPS5_END_SCREEN=0 KYTYPS5_SERIES_STEAM_DOWN=1; do
	setup 139 0
	start "$how"
	finish
	check "$how: no screen" '! grep -q "^notice" "$T/calls"'
	check "$how: the reason is logged" 'grep -qF "ended unexpectedly: It crashed (SIGSEGV)" "$L" && grep -q "end screen not shown" "$L"'
	check "$how: one start, and nothing left behind" '[ "$(runs)" = 1 ] && [ -z "$(ls "$S"/data/.end-notice-* 2>/dev/null)" ]'
	rm -rf "$T"
done
setup 139 0
start KYTYPS5_SERIES_STEAM_DOWN=1 KYTYPS5_END_SCREEN=1
finish
check "a series that asks for the screen gets it" 'grep -q "^notice It crashed" "$T/calls"'
rm -rf "$T"

echo "== Kyty ends the game itself (72) and says why; without a reason nothing is shown"
setup 72 0
echo "no access to a node" > "$T/notice"
start
finish
check "the reason is shown once" '[ "$(grep -c "^notice no access to a node$" "$T/calls")" = 1 ]'
check "log: the reason" 'grep -q "ended by Kyty: no access to a node" "$L"'
check "the reason's file is gone" '[ -z "$(ls "$S"/data/.end-notice-* 2>/dev/null)" ]'
check "one start" '[ "$(runs)" = 1 ]'
rm -rf "$T"
setup 0
start
finish
check "Exit game: no notice" '! grep -q "^notice" "$T/calls"'
check "KytyLink: status 0 without the menu is nobody's quit" 'grep -qx "why=unknown" "$S/data/.ended-TEST00001"'
rm -rf "$T"
setup 0
touch "$T/leaves"
start
finish
check "KytyLink: left from the menu is a quit, without a word" 'grep -qx "why=quit" "$S/data/.ended-TEST00001" && grep -qx "text=" "$S/data/.ended-TEST00001"'
rm -rf "$T"

echo "== no reason on screen: a hung GPU (70), a stop (143), a crash after the player left from the menu"
for status in 70 143 139; do
	setup "$status" 0
	[ "$status" = 139 ] && touch "$T/leaves"
	start
	finish
	check "status $status: no notice" '! grep -q "^notice" "$T/calls"'
	check "status $status: one start" '[ "$(runs)" = 1 ]'
	[ "$status" = 139 ] && check "KytyLink: a crash after the menu is a quit, and is told" 'grep -qx "why=quit" "$S/data/.ended-TEST00001" && grep -qx "text=It crashed (SIGSEGV)" "$S/data/.ended-TEST00001"'
	rm -rf "$T"
done
echo "== told to end when the game has just ended and the script does not know it yet"
# It sees the end at once: so it is held from the start of the game until the game has ended and the word has come.
told_too_late() {
	for _ in $(seq 100); do grep -q "^run 1 " "$T/calls" && break; sleep 0.05; done
	kill -STOP "$PID"
	for _ in $(seq 100); do grep -qs "^== exit=" "$L" && break; sleep 0.05; done
	kill -TERM "$PID"
	kill -CONT "$PID"
	finish
}
for status in 139 0; do
	setup "$status" 0
	touch "$T/leaves"
	start
	told_too_late
	check "status $status after the player left from the menu: a quit" '[ "$RC" = 143 ] && grep -qx why=quit "$S/data/.ended-TEST00001"'
	rm -rf "$T"
done
setup 0
echo 1 > "$T/sleep"
start
told_too_late
check "status 0 without the menu: nobody knows, as without the stop" '[ "$RC" = 143 ] && grep -qx why=unknown "$S/data/.ended-TEST00001"'
rm -rf "$T"
echo "== the player leaves from the menu, the game crashes, and the exit video is long"
for stop in no yes; do
	setup 139 0
	touch "$T/leaves" "$C/exit.webm"
	echo 9 > "$T/video"
	start
	for _ in $(seq 100); do grep -qs "^== exit=" "$L" && break; sleep 0.05; done
	from=$EPOCHREALTIME
	[ $stop = no ] || kill -TERM "$PID"
	for _ in $(seq 100); do [ -e "$S/data/.ended-TEST00001" ] && break; sleep 0.05; done
	took=$(((${EPOCHREALTIME/./} - ${from/./}) / 1000))
	check "stopped then: $stop: a quit, said while it plays, in less than 3 s ($took ms)" 'grep -qx why=quit "$S/data/.ended-TEST00001" && ! grep -q "^video over" "$T/calls" && [ $took -lt 3000 ]'
	finish
	[ $stop = yes ] || check "and the video is played to its end" 'grep -q "^video over" "$T/calls" && [ "$(runs)" = 1 ]'
	rm -rf "$T"
done
echo "== the player leaves from the menu, and the game is ended from outside then"
setup 143 0
touch "$T/leaves"
start
finish
check "a quit, with the words" 'grep -qx why=quit "$S/data/.ended-TEST00001" && grep -qx "text=Ended from outside (status 143)" "$S/data/.ended-TEST00001"'
rm -rf "$T"
echo "== KytyLink's service ends the game just when it restarts, and says so right behind the script's own look"
setup 75 0
mkdir "$T/run"
printf '#!/bin/bash\n/usr/bin/cat "$@"; rc=$?\nif [ "$1" = %s/run/kytyps5-stopped ] && grep -q "^run 1" %s/calls && [ ! -e %s/late ]; then touch %s/late; echo TEST00001 > "$1"; fi\nexit $rc\n' "$T" "$T" "$T" "$T" > "$T/stub/cat"
chmod +x "$T/stub/cat"
start XDG_RUNTIME_DIR="$T/run"
finish
check "it does not come back" '[ -e "$T/late" ] && [ "$(runs)" = 1 ] && [ "$RC" = 143 ]'
check "stopped, and the word is gone" 'grep -qx why=stopped "$S/data/.ended-TEST00001" && [ ! -e "$T/run/kytyps5-stopped" ]'
rm -rf "$T"
echo "== ended from outside (137) and an odd status (3): the reason on screen"
for status in 137 3; do
	setup "$status" 0
	start
	finish
	check "status $status: a notice" '[ "$(grep -c "^notice " "$T/calls")" = 1 ]'
	rm -rf "$T"
done
echo "== a game that never started (1): it is there, it is gone; a home the data lie in; logging off"
setup 1 0
printf 'Archive does not contain eboot.bin: /run/media/x/A Name T7/g.zar\nRelease, clang, ver = 1, git = 2, date = 3\nkyty_emulator --game <dir|elf|zar> [options]\n' > "$T/prints"
start
finish
check "status 1, refused: why" 'grep -qx "notice Archive does not contain eboot.bin: .../g.zar" "$T/calls" && grep -q "^title=The game did not start" "$T/notice-shown" && grep -qx "report=Refused: Archive does not contain eboot.bin: .../g.zar" "$T/notice-shown" && grep -q "^why Its files look incomplete" "$T/calls"'
rm -rf "$T"
setup 65 0
printf -- "--- Error ---\nCan't open /a/b c/eboot.bin\n in /a/elf.cpp:539\n" > "$T/prints"
start
finish
check "a game without its program: did not start" 'grep -qx "notice Can.t open .../eboot.bin" "$T/calls" && grep -q "^title=The game did not start" "$T/notice-shown" && grep -q "^why Its files look incomplete" "$T/calls" && grep -q "^report=Error: Can.t open .../eboot.bin in elf.cpp:539" "$T/notice-shown"'
rm -rf "$T"
setup 65 0
printf -- '--- Error ---\nGuest abort()\n in /a/libC.cpp:361\n' > "$T/prints"
sed -i '1i Guest abort: called from 0x00000009033a78f9 (eboot.bin+0x33a78f9), thread 45' "$T/prints"
start
finish
check "the game's own abort: not Kyty's" 'grep -qx "notice The game stopped itself at eboot+0x33a78f9" "$T/calls"'
rm -rf "$T"
setup 1 0
echo "a game that ran" > "$T/prints"
start
finish
check "status 1 of a game that ran" 'grep -qx "notice It ended with the error status 1" "$T/calls" && grep -q "^title=Your game" "$T/notice-shown"'
rm -rf "$T"
setup 1 0
rm -rf "$T/game"
start KYTYPS5_TITLE=TEST00001
finish
check "the game is gone: says so" 'grep -q "^why Is its drive connected" "$T/calls" && grep -qx "again=Try again" "$T/notice-shown" && grep -qx "face=missing" "$T/notice-shown" '
rm -rf "$T"
setup 139 0
start XDG_DATA_HOME="$T/home/.local/share"
finish
check "a log under the home is shown with ~" 'grep -qx "log Log: ~/.local/share/KytyPS5-Native/logs/TEST00001.log" "$T/calls"'
rm -rf "$T"
setup 139 0
echo "KYTYPS5_LOG=0" >> "$C/env/TEST00001"
start
finish
check "logging off: says so instead" 'grep -q "^log Logging is off" "$T/calls"'
rm -rf "$T"

echo "== the end screen: Cross starts the game again, the same crash twice, the report"
setup 65 65 0
printf 'home=%s\ncall stack (4):\n  [ 0] 000000090052e709 eboot+0x52e709\n  [ 1] 000000090052ba64 eboot+0x52ba64\n       rbx=1 r14=2\n  [ 2] 00000009100cf2f9 libc.prx+0x62f9\n  [ 3] 00000009001d4b83 eboot+0x1d4b83 (a guess)\n--- Error ---\nUnhandled host exception: type=1 code=11 pc=0x000000090052e709 (eboot+0x52e709) access=1 address=0x0\n in /a/runtimeLinker.cpp:1364\n' "$T/home" > "$T/prints"
printf '10\n10\n' > "$T/answers"
printf 'KYTY_USER_NAME=Somebody\nKYTY_PATH=%s/x\nKYTY_DRIVE=/run/media/some_body/Some Body T7/y\nKYTY_ONE=1\nKYTYPS5_PIN=KYTY_ONE\n' "$T/home" > "$T/extra-env"
cat "$T/extra-env" >> "$C/env/TEST00001"
printf '{"titleId": "TEST00001", "contentVersion": "01.000.000", "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": "A Test: The Game"}}}\n' > "$T/game/sce_sys/param.json"
start USER=somebody
finish
check "Cross: started again twice" '[ "$(runs)" = 3 ] && [ "$(field 3 script)" = "$PID" ]'
check "the place of the crash" '[ "$(grep -c "^notice It crashed at eboot+0x52e709 (SIGSEGV)$" "$T/calls")" = 2 ]'
check "the second time it asks for the report" '[ "$(grep "^why " "$T/calls" | sed -n 1p | grep -c "^why Anything you hadn")" = 1 ] && [ "$(grep "^why " "$T/calls" | sed -n 2p | grep -c "^why Same as last time")" = 1 ]'
check "the game's name" 'grep -qx "game=A Test: The Game" "$T/notice-shown" && grep -q "^report=A Test: The Game, TEST00001, 01.000.000$" "$T/notice-shown"'
check "where from, and the switches" 'grep -q "^report=Called from: 0x52ba64 libc.prx+0x62f9 0x1d4b83?$" "$T/notice-shown" && grep -qx "flag=ONE=1" "$T/notice-shown" && grep -qx "flag=PATH=~/x" "$T/notice-shown" && grep -qx "flag=DRIVE=.../y" "$T/notice-shown"'
check "no user name, no folder or drive" '! grep -qi "somebody\|some.body\|media" "$T/notice-shown" && ! grep -qF "$T/home" "$T/notice-shown"'
check "the log has the report too" 'grep -q "^   Flags (without KYTY_): .*ONE=1" "$L"'
rm -rf "$T"

echo "== Cross is never refused; a clean end between two crashes; Kyty's own reason in the report"
setup 1 1 1 1 1 0
printf '10\n10\n10\n10\n10\n' > "$T/answers"
start
finish
check "Cross five times: six starts" '[ "$(runs)" = 6 ] && ! grep -q "restart not done" "$L"'
rm -rf "$T"
setup 65 0 65
printf -- '--- Error ---\nsomething is wrong in /a/b/file.cpp:12\n' > "$T/prints"
start; finish; start; finish; start; finish
check "a clean end in between: not the same as last time" '[ "$(runs)" = 3 ] && ! grep -q "^why Same as last time" "$T/calls"'
rm -rf "$T"
setup 72 0
echo "no access to /dev/dri/renderD128: Permission denied" > "$T/notice"
start; finish
check "Kyty's reason is in the report" 'grep -qx "report=Reason: no access to .../renderD128: Permission denied" "$T/notice-shown"'
rm -rf "$T"

echo "== Cross on the end screen with Steam unloaded: a restart, not a first start"
setup 139 0
touch "$C/boot.webm"
echo 10 > "$T/answers"
start KYTYPS5_DETACHED=1
finish
check "started again, script status 0" '[ "$(runs)" = 2 ] && [ "$RC" = 0 ]'
check "Steam unloaded and Decky plugins turned off once" '[ "$(grep -c "stop.*steam-launcher.service" "$T/stubs")" = 1 ] && [ "$(grep -c "^decky disable" "$T/stubs")" = 1 ]'
check "boot video once" '[ "$(grep -c "^video boot.webm" "$T/calls")" = 1 ]'
rm -rf "$T"

echo "== loop guard: 4 restarts in a row"
setup 75 75 75 75 0
start
finish
check "four starts, the fourth restart refused" '[ "$(runs)" = 4 ]'
check "log: guard line" 'grep -q "restart not done: 3 restarts in the last 60 s already" "$L"'
check "KytyLink hears that it did not start again" 'grep -qx "why=not-started" "$S/data/.ended-TEST00001" && grep -qx "text=Not restarted" "$S/data/.ended-TEST00001"'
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

echo "== Steam running: SIGTERM from Steam while the game runs, the game then exits with 75"
setup 75 0
echo 4 > "$T/sleep"
start
for _ in $(seq 50); do [ "$(runs)" = 1 ] && break; sleep 0.1; done
SCRIPT=$(field 1 script)
kill -TERM "$SCRIPT"
finish
sleep 5
check "script ended by the signal" '[ "$RC" = 143 ]'
check "which it says" 'grep -qx why=stopped "$S/data/.ended-TEST00001"'
check "no second start" '[ "$(runs)" = 1 ]'
rm -rf "$T"

echo "== $FAILS failed"
[ "$FAILS" = 0 ]
