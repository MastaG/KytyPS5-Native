#!/bin/bash
# Run the installed gamescope-session-plus client and the launcher together. The client returning
# would end the display. Only the fake Steam should exit while a game runs.
# Usage: bash tools/kytyps5-native/tests/session-test.sh
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/kyty-session.XXXXXX") || exit 1
export T HOME=$T/home XDG_CONFIG_HOME=$T/config XDG_DATA_HOME=$T/share XDG_RUNTIME_DIR=$T/run
export PATH=$T/stub:$PATH KYTYPS5_SCREEN=1920x1080
export STEAMOS_STEAM_SHUTDOWN_SENTINEL=$T/shutdown STEAMOS_STEAM_REBOOT_SENTINEL=$T/reboot
unset KYTYPS5_DETACHED KYTYPS5_SESSION KYTYPS5_RESTARTS KYTYPS5_SERIES_STEAM_DOWN
RUN=$T/bin/kytyps5-run.sh
FILE=$T/config/gamescope-session-plus/sessions.d/ogui-steam
STATE=$T/run/kytyps5-ogui-steam.steam
FLAG=$STATE.pause
LOG=$T/share/KytyPS5-Native/logs/TEST00001.log
mkdir -p "$T/bin" "$T/stub" "$HOME" "$T/run" "$T/TEST00001"
cp "$SRC"/kytyps5-{run,session}.sh "$T/bin/"
FAILS=0
check() {
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}
until_true() {
	local i
	for ((i=0; i<150; i++)); do
		eval "$1" && return 0
		/bin/sleep 0.05
	done
	echo "Timed out waiting for $1" >&2
	cat "$T/calls" "$T/out" >&2
	exit 1
}
cleanup() {
	touch "$T/end"
	[ -z "${game:-}" ] || kill "$game" 2>/dev/null
	if [ -n "${session:-}" ]; then
		touch "$T/quit" "$T/shutdown"
		wait "$session" 2>/dev/null
	fi
	rm -rf "$T"
}
trap cleanup EXIT

cat > "$T/stub/systemctl" <<'EOF'
#!/bin/bash
echo "systemctl $*" >> "$T/calls"
case $2 in
list-units) [ -e "$T/active" ] && echo "gamescope-session-plus@ogui-steam.service loaded active running Gamescope Session Plus" ;;
is-active) [ "$3" = -q ] && [ "$4" = gamescope-mangoapp.service ] ;;
cat) [ -e "$T/launcher-unit" ] ;;
esac
EOF
cat > "$T/stub/systemd-run" <<'EOF'
#!/bin/bash
# The user manager has no copy of the socket name on gamescope-session-plus.
unset GAMESCOPE_WAYLAND_DISPLAY ENABLE_GAMESCOPE_WSI
echo "systemd-run $*" >> "$T/calls"
while [[ $1 = -* ]]; do
	case $1 in
	-E) export "$2"; shift ;;
	-p) shift ;;
	esac
	shift
done
exec "$@"
EOF
cat > "$T/stub/opengamepadui" <<'EOF'
#!/bin/bash
echo "overlay $*" >> "$T/calls"
while [ "$#" -gt 0 ] && [ "$1" != -- ]; do shift; done
shift
exec "$@"
EOF
cat > "$T/stub/steam" <<'EOF'
#!/bin/bash
if [ "$1" = -shutdown ]; then
	echo shutdown >> "$T/calls"
	[ -e "$T/stuck" ] || touch "$T/quit"
	exit 0
fi
echo "steam $*" >> "$T/calls"
if [ -e "$T/slow" ]; then
	trap 'echo TERM >> "$T/calls"' TERM
else
	trap 'echo TERM >> "$T/calls"; exit 0' TERM
fi
while [ ! -e "$T/quit" ]; do /bin/sleep 0.05; done
rm "$T/quit"
exit 17
EOF
cat > "$T/stub/cat" <<'EOF'
#!/bin/bash
if [ "$1" = /proc/sys/kernel/random/boot_id ]; then echo test-boot; else exec /bin/cat "$@"; fi
EOF
cat > "$T/stub/sleep" <<'EOF'
#!/bin/bash
case $1 in
1 | 2 | 0.1) ;;
*) echo "guard $1" >> "$T/calls" ;;
esac
exec /bin/sleep 0.05
EOF
cat > "$T/stub/python3" <<'EOF'
#!/bin/bash
case $1 in *kytyps5-decky.py) echo "decky $2" >> "$T/calls" ;; esac
EOF
printf '#!/bin/sh\nexit 0\n' > "$T/stub/flock"
cat > "$T/stub/xprop" <<'EOF'
#!/bin/bash
[[ $* = "-root GAMESCOPE_DISPLAY_HDR_ENABLED" ]] && echo "GAMESCOPE_DISPLAY_HDR_ENABLED = 1"
[[ $* = "-root GAMESCOPE_FPS_LIMIT" ]] && echo "GAMESCOPE_FPS_LIMIT(CARDINAL) = 60"
[[ $* = *"-set GAMESCOPE_FPS_LIMIT "* ]] && echo "limit ${*: -1} $([ -e "$XDG_RUNTIME_DIR/kytyps5-ogui-steam.steam" ] && echo up || echo down)" >> "$T/calls"
exit 0
EOF
cat > "$T/bin/kyty_emulator" <<'EOF'
#!/bin/bash
echo "${GAMESCOPE_WAYLAND_DISPLAY:-} ${ENABLE_GAMESCOPE_WSI:-} $*" > "$T/hdr"
if [ "${1:-}" = --progress-screen ]; then echo "notice ${KYTY_GAMESCOPE_APPID:-}" >> "$T/calls"; exit 0; fi
echo "game ${KYTY_GAMESCOPE_APPID:-}" >> "$T/calls"
case $(cat "$T/plan") in
restart) echo 0 > "$T/plan"; exit 75 ;;
wait) echo "$$" > "$T/emu"; while [ ! -e "$T/end" ]; do /bin/sleep 0.05; done ;;
*) exit "$(cat "$T/plan")" ;;
esac
EOF
chmod +x "$T/stub/"* "$RUN" "$T/bin/kyty_emulator"

start_session() {
	# Match the reference script's source order, exported settings and unquoted command expansion.
	(
		set -a
		CLIENTCMD="opengamepadui --overlay-mode --steam-input -- steam -gamepadui"
		STEAMCMD=${1:-}
		. "$FILE"
		set +a
		[ -z "$STEAMCMD" ] || CLIENTCMD=$STEAMCMD
		exec $CLIENTCMD
	) >> "$T/out" 2>&1 &
	session=$!
	until_true '[ -s "$STATE" ] && grep -q "^steam " "$T/calls"'
}
end_session() {
	touch "$T/quit"
	until_true '! kill -0 "$session" 2>/dev/null'
	wait "$session"
	status=$?
	session=
}
launch() {
	"$RUN" "$T/TEST00001" "$@" >> "$T/out" 2>&1 &
	game=$!
}
finish() {
	wait "$game" 2>/dev/null
	game=
}

echo "== opt in"
echo 0 > "$T/plan"
check "install requires an active unit" '! "$RUN" --install-session-wrapper >> "$T/out" 2>&1 && [ ! -e "$FILE" ]'
touch "$T/active"
launch; finish
check "missing wrapper explained in the log, game runs with Steam" 'grep -q "Steam stays loaded. No session wrapper.*--install-session-wrapper" "$LOG" && grep -q "^game " "$T/calls" && ! grep -q "^systemd-run" "$T/calls"'
touch "$T/launcher-unit"
launch; finish
check "an inactive steam-launcher.service is named instead of the wrapper" 'grep "Steam stays loaded" "$LOG" | tail -n 1 | grep -q "steam-launcher.service is not active\.$"'
rm "$T/launcher-unit"
check "remove with nothing installed says so" '"$RUN" --remove-session-wrapper 2>&1 | grep -q "No KytyPS5-Native session wrapper is installed"'
mv "$T/bin/kytyps5-session.sh" "$T/session.bak"
check "install without the wrapper file explains it" '! "$RUN" --install-session-wrapper > "$T/msg" 2>&1 && grep -q "kytyps5-session.sh is missing.*reinstall" "$T/msg"'
check "and installs nothing" '[ ! -e "$FILE" ]'
mv "$T/session.bak" "$T/bin/kytyps5-session.sh"
"$RUN" --install-session-wrapper >> "$T/out" || exit 1
launch; finish
check "install alone cannot unload Steam before the next login" '! grep -q "^systemd-run" "$T/calls" && grep "Steam stays loaded" "$LOG" | tail -n 1 | grep -q "installed but does not run this Steam yet"'
echo "old-boot $$ $EPOCHSECONDS 1 kytyps5-TEST00001" > "$FLAG"
start_session "steam -override -gamepadui"
check "new session discards a flag left at reboot" '[ ! -e "$FLAG" ]'
check "STEAMCMD wins with its arguments" 'grep -qx "steam -override -gamepadui" "$T/calls"'
# A state file whose PIDs are other processes (reused in the same boot) does not count.
cp "$STATE" "$T/state.real"
cp "$T/calls" "$T/calls.real"
/bin/sleep 30 & other=$!
read -r boot wrapper child started < "$STATE"
echo "$boot $other $child $started" > "$STATE"
: > "$T/calls"; launch; finish
check "reused wrapper PID is not this session" '! grep -q "^systemd-run" "$T/calls"'
echo "$boot $wrapper $other $started" > "$STATE"
: > "$T/calls"; launch; finish
check "reused Steam PID is not this session" '! grep -q "^systemd-run" "$T/calls"'
kill "$other"; wait "$other" 2>/dev/null
cp "$T/state.real" "$STATE"
cp "$T/calls.real" "$T/calls"
rm "$T/active"
launch; finish
touch "$T/active"
launch --keep-steam; finish
launch --launcher -- --game "$T/TEST00001"; finish
check "inactive session, --keep-steam and --launcher skip the detach" '! grep -q "^systemd-run" "$T/calls"'
end_session
check "ordinary quit returns the client status without restarting" '[ "$status" = 17 ] && [ "$(grep -c "^steam " "$T/calls")" = 1 ]'

mkdir -p "$T/config/KytyPS5-Native"
echo 120 > "$T/config/KytyPS5-Native/steam-frame-limit"
export GAMESCOPE_WAYLAND_DISPLAY=gamescope-7
for plan in 0 139 overlay term killed restart; do
	echo "== $plan"
	rm -f "$T/hdr"
	: > "$T/calls"
	rm -f "$T/emu" "$T/end" "$T/stuck"
	case $plan in
	overlay | term | killed) echo wait > "$T/plan" ;;
	*) echo "$plan" > "$T/plan" ;;
	esac
	[ "$plan" = 139 ] && touch "$T/stuck"
	start_session
	launch
	if [ "$(cat "$T/plan")" = wait ]; then
		until_true '[ -s "$T/emu" ]'
		check "display held with Steam down and a live owner" 'kill -0 "$session" && [ ! -e "$STATE" ] && grep -q "^test-boot $game [0-9]* [0-9]* kytyps5-TEST00001$" "$FLAG"'
		case $plan in
		overlay) kill -KILL "$(cat "$T/emu")" ;;
		term) kill -TERM "$game" ;;
		killed) kill -KILL "$game" ;;
		esac
	fi
	finish
	until_true '[ -s "$STATE" ] && [ "$(grep -c "^steam " "$T/calls")" = 2 ] && grep -q "start gamescope-mangoapp" "$T/calls"'
	# Here the stub runs only the launcher. systemd would also clean up its surviving game processes.
	touch "$T/end"
	if [ -f "$T/emu" ]; then
		until_true '! kill -0 "$(cat "$T/emu")" 2>/dev/null'
	fi
	check "Steam returns once, flag cleared" '[ ! -e "$FLAG" ] && [ "$(grep -c "^steam -gamepadui$" "$T/calls")" = 2 ]'
	check "OpenGamepadUI keeps its options and runs once" '[ "$(grep -c "^overlay --overlay-mode --steam-input -- /bin/bash " "$T/calls")" = 1 ]'
	if [ "$plan" = 0 ]; then
		check "detached HDR launch uses Steam's gamescope socket without an environment file" 'grep -q "^gamescope-7 1 .* --hdr " "$T/hdr"'
	fi
	check "user unit, swap limit and no steam-launcher stop" '
		grep -q "^systemd-run --user .*--unit=kytyps5-TEST00001 -p MemorySwapMax=0 -p OOMPolicy=continue " "$T/calls" &&
		! grep -q "mask\|stop steam-launcher" "$T/calls"'
	check "Steam's frame limit is set once, with Steam down" '[ "$(grep "^limit " "$T/calls")" = "limit 120 down" ]'
	check "one guarded shutdown and one mangoapp stop" '
		[ "$(grep -c "^shutdown" "$T/calls")" = 1 ] && grep -q "^guard " "$T/calls" &&
		[ "$(grep -c "stop gamescope-mangoapp" "$T/calls")" = 1 ]'
	order=$(grep -E "^steam |^decky |^game |^notice |start gamescope-mangoapp" "$T/calls" | uniq | tr '\n' ' ')
	check "Decky disabled for the game and enabled before Steam returns" '
		[[ $order = "steam -gamepadui decky disable game 424242 "*"decky enable "* && $order != *"game "*"game "* ]] &&
		[[ $order = *"steam -gamepadui "* && $order = *"start gamescope-mangoapp.service "* ]]'
	[ "$plan" != 139 ] || check "a crash says so before Steam returns" '[[ $order = *" game 424242 notice 424243 decky enable steam "* ]]'
	[ "$plan" != 139 ] || check "unanswered shutdown falls back to TERM" 'grep -q "^TERM" "$T/calls" && grep -q "^== exit=139" "$LOG"'
	[ "$plan" != restart ] || check "Home restart keeps Steam down for both starts" '[ "$(grep -c "^game 424242" "$T/calls")" = 2 ]'
	end_session
done

echo "== recovery and power requests"
for reason in timeout previous-boot shutdown reboot; do
	: > "$T/calls"
	start_session
	read -r boot wrapper child started < "$STATE"
	case $reason in
	timeout) started=$((EPOCHSECONDS - 86401)) ;;
	previous-boot) boot=old-boot ;;
	*) touch "$T/$reason" ;;
	esac
	echo "$boot $$ $started $child kytyps5-TEST00001" > "$FLAG"
	if [ "$reason" = timeout ]; then
		touch "$T/quit"
		until_true '[ "$(grep -c "^steam " "$T/calls")" = 2 ]'
		check "expired request releases Steam despite live PID" '[ ! -e "$FLAG" ]'
		end_session
	else
		end_session
		check "$reason cannot hold or restart the session" '[ "$status" = 17 ] && [ "$(grep -c "^steam " "$T/calls")" = 1 ]'
		rm -f "$FLAG" "$T/$reason"
	fi
done

echo "== Steam slow to quit"
: > "$T/calls"
rm -f "$T/emu" "$T/end"
echo 0 > "$T/plan"
touch "$T/stuck" "$T/slow"
start_session
launch; finish
check "launcher gives up but keeps its request" 'grep -q "did not stop within a minute" "$LOG" && [ -e "$FLAG" ] && kill -0 "$session" && ! grep -q "^game " "$T/calls"'
rm -f "$T/stuck" "$T/slow"
touch "$T/quit"
until_true '[ -s "$STATE" ] && [ "$(grep -c "^steam " "$T/calls")" = 2 ]'
check "a late Steam exit brings Steam back, the session stays" 'kill -0 "$session" && [ ! -e "$FLAG" ]'
end_session
: > "$T/calls"
start_session
read -r boot wrapper child started < "$STATE"
/bin/sleep 0 & gone=$!; wait "$gone"
echo "$boot $gone $((EPOCHSECONDS - 301)) $child kytyps5-TEST00001" > "$FLAG"
end_session
check "an old request without its owner is an ordinary quit" '[ "$status" = 17 ] && [ "$(grep -c "^steam " "$T/calls")" = 1 ] && [ ! -e "$FLAG" ]'

echo "== other version"
echo "# older release" >> "$FILE"
: > "$T/calls"
echo 0 > "$T/plan"
start_session
launch; finish
until_true '[ -s "$STATE" ] && [ "$(grep -c "^steam " "$T/calls")" = 2 ]'
check "an older installed wrapper still works and the log asks to reinstall" 'grep -q "^game " "$T/calls" && grep -q "from another KytyPS5-Native version" "$LOG"'
end_session
cp "$SRC/kytyps5-session.sh" "$FILE"

echo "== removal"
"$RUN" --remove-session-wrapper >> "$T/out"
check "removes our file" '[ ! -e "$FILE" ]'
# An override from an older release (ours by its marker, other bytes): install updates it, remove removes it.
cp "$SRC/kytyps5-session.sh" "$FILE"
echo "# older release" >> "$FILE"
"$RUN" --install-session-wrapper >> "$T/out"
check "install updates an older wrapper" 'cmp -s "$FILE" "$SRC/kytyps5-session.sh"'
echo "# older release" >> "$FILE"
"$RUN" --remove-session-wrapper >> "$T/out"
check "remove takes an older wrapper" '[ ! -e "$FILE" ]'
# Someone else's override (no marker) stays as it is.
grep -vxF "# KytyPS5-Native session wrapper: remove with kytyps5-run.sh --remove-session-wrapper" "$SRC/kytyps5-session.sh" > "$FILE"
cp "$FILE" "$T/original"
for action in install remove; do
	check "$action refuses a foreign override" '! "$RUN" "--$action-session-wrapper" >> "$T/out" 2>&1 && cmp -s "$FILE" "$T/original"'
done
echo "== $FAILS failed"
[ "$FAILS" = 0 ]
