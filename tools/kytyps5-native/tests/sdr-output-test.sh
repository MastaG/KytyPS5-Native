#!/bin/bash
# The screen in SDR for a title in SDR (KYTY_SDR_OUTPUT): kytyps5-run.sh asks gamescope for it once the emulator has made the file that it was given, and takes
# it back when the game has ended, however.
# Usage: bash tools/kytyps5-native/tests/sdr-output-test.sh
# Works in a temp dir; gamescopectl, systemctl, systemd-run, xprop and python3 are stand-ins (no Steam, display or GPU is touched). Exit status 0: all passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}
run() { # <sdr | hdr: what the game shows> <its status (of each start); or "wait": it is told to end> <screen: 1 in HDR, 0 not> [refuses | no-ctl | old: a gamescope without the setting | slow: to answer | held: of a run before]
	T=$(mktemp -d "${TMPDIR:-/tmp}/kyty-sdr-test.XXXXXX")
	export T
	L=$T/share/KytyPS5-Native/logs/TEST00001.log
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/run" "$T/game/sce_sys" "$T/config/KytyPS5-Native"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001"}\n' > "$T/game/sce_sys/param.json"
	echo 'GAMESCOPE_WAYLAND_DISPLAY=gamescope-7' > "$T/run/gamescope-environment"
	: > "$T/calls"
	echo "$1" > "$T/shows"; printf "%s\n" $2 > "$T/status"; echo "$3" > "$T/screen"
	[ -z "${4:-}" ] || touch "$T/$4"
	[ "${4:-}" != held ] || : > "$T/run/kytyps5-sdr-held"
	cat > "$T/bin/kyty_emulator" <<'EMU'
#!/bin/bash
case ${1:-} in --play-video | --progress-screen | --zar-cat) exit 0 ;; esac
echo "starts" >> "$T/calls"
echo "${KYTY_SDR_OUTPUT_FILE:-none}" > "$T/file"
[ "$(cat "$T/shows")" != sdr ] || [ -z "${KYTY_SDR_OUTPUT_FILE:-}" ] || : > "$KYTY_SDR_OUTPUT_FILE"
status=$(head -1 "$T/status"); sed -i 1d "$T/status"
if [ "$status" = wait ]; then
	trap 'exit 143' TERM
	sleep 0.5; echo $$ > "$T/pid"; touch "$T/up"
	for _ in {1..400}; do sleep 0.05; done
	exit 1
fi
sleep 0.5
exit "${status:-0}"
EMU
	cat > "$T/stub/gamescopectl" <<'X'
#!/bin/bash
[ ! -e "$T/refuses" ] || exit 1
[ ! -e "$T/slow" ] || [ "$2" != 1 ] || sleep 1
echo "$* on $GAMESCOPE_WAYLAND_DISPLAY" >> "$T/calls"
X
	if [ -e "$T/old" ]; then echo "3.16" > "$T/stub/gamescope"; else echo "hdr_content_driven" > "$T/stub/gamescope"; fi
	cat > "$T/stub/xprop" <<'X'
#!/bin/bash
case $* in "-root GAMESCOPE_DISPLAY_HDR_ENABLED") echo "GAMESCOPE_DISPLAY_HDR_ENABLED(CARDINAL) = $(cat "$T/screen")" ;; esac
X
	printf '#!/bin/bash\ncase $* in *show*) echo 0 ;; esac\n' > "$T/stub/systemctl"
	printf '#!/bin/bash\n' > "$T/stub/systemd-run"
	printf '#!/bin/bash\n' > "$T/stub/python3"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
	local path=$T/stub:$PATH
	if [ -e "$T/no-ctl" ]; then
		rm "$T/stub/gamescopectl"
		command -v gamescopectl > /dev/null && { echo "skip (this machine has a gamescopectl of its own)"; SKIPPED=1; return; }
	fi
	( cd "$T/bin" && exec env -i T="$T" HOME="$T/home" PATH="$path" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		XDG_RUNTIME_DIR="$T/run" KYTYPS5_SCREEN=1920x1080 DISPLAY=:1 KYTYPS5_ROOT_DISPLAY=:7 KYTYPS5_DETACHED=1 ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 ) &
	PID=$!
	if [ "$2" = wait ]; then
		for _ in $(seq 1 200); do [ -e "$T/up" ] && break; sleep 0.05; done
		kill -TERM "$(cat "$T/pid")" "$PID" # (a unit that is stopped: both)
	fi
	wait "$PID"; RC=$?
	CALLS=$(tr '\n' ',' < "$T/calls")
}
ON='hdr_content_driven 1 on gamescope-7,' OFF='hdr_content_driven 0 on gamescope-7,'
for status in 0 139 wait; do
	run sdr $status 1
	check "SDR, and the game ended with $status: asked once and taken back" '[ "$CALLS" = "starts,$ON$OFF" ]'
	check "nothing is left" '[ ! -e "$T/run/kytyps5-sdr-held" ] && [ ! -e "$T/run/kytyps5-sdr-shown" ]'
	check "the log says both" 'grep -q "shows SDR: the screen leaves HDR" "$L" && grep -q "the screen is in HDR again" "$L"'
	rm -rf "$T"
done
for status in 0 wait; do
	run sdr $status 1 slow
	for _ in $(seq 1 60); do [ "$CALLS" != "${CALLS%"$OFF"}" ] && break; sleep 0.05; CALLS=$(tr '\n' ',' < "$T/calls"); done
	check "the game ends ($status) while gamescope is being asked: taken back all the same" '[ "$CALLS" != "${CALLS%"$OFF"}" ] && sleep 0.3 && [ ! -e "$T/run/kytyps5-sdr-held" ]'
	rm -rf "$T"
done
run sdr "75 0" 1
check "a restart: not taken back before it" '[ "$CALLS" = "starts,${ON}starts,$ON$OFF" ] && [ ! -e "$T/run/kytyps5-sdr-held" ]'
rm -rf "$T"
run sdr 0 1 old
check "a gamescope without the setting: the emulator gets no file to make" '[ "$CALLS" = "starts," ] && [ "$(cat "$T/file")" = none ]'
rm -rf "$T"
run hdr 0 1
check "HDR: nothing is asked" '[ "$CALLS" = "starts," ] && [ "$(cat "$T/file")" = "$T/run/kytyps5-sdr-shown" ]'
rm -rf "$T"
run sdr 0 0
check "a screen that is not in HDR: the emulator gets no file to make" '[ "$CALLS" = "starts," ] && [ "$(cat "$T/file")" = none ]'
rm -rf "$T"
run hdr 0 1 held
check "left by a run before: taken back before the game starts" '[ "$CALLS" = "${OFF}starts," ] && [ ! -e "$T/run/kytyps5-sdr-held" ]'
rm -rf "$T"
run sdr 0 1 refuses
check "gamescope does not answer: said once, nothing held" '[ "$CALLS" = "starts," ] && [ ! -e "$T/run/kytyps5-sdr-held" ] && [ "$(grep -c "could not be asked" "$L")" = 1 ]'
rm -rf "$T"
SKIPPED=
run sdr 0 1 no-ctl
[ -n "$SKIPPED" ] || check "no gamescopectl: the emulator gets no file to make" '[ "$CALLS" = "starts," ] && [ "$(cat "$T/file")" = none ]'
rm -rf "$T"
[ $FAILS = 0 ] && echo "all checks passed" || echo "$FAILS failed"
[ $FAILS = 0 ]
