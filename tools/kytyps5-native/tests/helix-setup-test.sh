#!/bin/bash
# HLX DLSS's one-time set-up: kytyps5-setup-helix-dlss.sh with a stand-in for HelixSR, alone and through kytyps5-run.sh with a stand-in for
# kyty_emulator. Checks a run to its end, a stop (nothing it started is left, whatever session that is in; what is half made is gone, what
# is complete stays; the next run works), a failure, a kill, two at once, and the start of the game after each: what runs, that the
# player's choice stays, and the words for it.
# Usage: bash tools/kytyps5-native/tests/helix-setup-test.sh
# Needs bash, python3, setsid, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); fi
}
until_true() { # <seconds> <shell condition>
	local i
	for ((i = 0; i < $1 * 10; i++)); do eval "$2" && return 0; sleep 0.1; done
	return 1
}
key() { sed -n "s/^$1=//p" "$ST" 2>/dev/null; } # a line of the status file

# setup <how HelixSR runs>: a fresh temp tree. ok: to its end; waits: until it is stopped; fails: no network; refuses: by itself; over: by itself, after a
# network error that it got over
setup() {
	T=$(mktemp -d /tmp/kyty-helix-test.XXXXXX)
	S=$T/share/KytyPS5-Native
	H=$T/share/HelixSR
	ST=$T/status
	DLL=$S/hlx/dlls/hlx-dlss/helixsr.dll
	mkdir -p "$T/bin/helixsr" "$T/stub" "$T/home" "$T/tmp" "$T/proton/bin" "$T/game/sce_sys" "$T/rel/HelixSR-9.9.9/"{HelixSR,setup} "$S/hlx/helper" "$S/logs"
	cp -p "$SRC"/kytyps5-{run.sh,setup-helix-dlss.sh,setup-progress.py} "$T/bin/"
	echo "$1" > "$T/how"
	printf '#!/bin/sh\nexit 0\n' > "$T/proton/bin/wine"
	chmod +x "$T/proton/bin/wine"
	touch "$S/hlx/helper/hlx_server.exe.so"
	cat > "$T/rel/HelixSR-9.9.9/helixsr-setup.sh" <<HELIX
#!/bin/bash
T=$T H=$H
HELIX
	cat >> "$T/rel/HelixSR-9.9.9/helixsr-setup.sh" <<'HELIX'
echo "run $*" >> "$T/runs"
say() { echo "[helixsr-setup] $*"; }
[ -e "$H/wineprefix" ] && { say "could not load kernel32.dll"; exit 1; }
[ -x "$H/dxc-win/dxc.exe" ] && [ ! -s "$H/dxc-win/dxcompiler.dll" ] && { say "half a compiler"; exit 1; }
[ "$(cat "$T/how")" = refuses ] && { say "a shader does not compile"; exit 1; }
[ "$(cat "$T/how")" = over ] && { say "failed to connect"; say "[###-----------------]   15%  0:20  shaders 1/389"; say "a shader does not compile"; exit 1; }
[ "$(cat "$T/how")" = fails ] && { say "failed to connect"; exit 1; }
mkdir -p "$H/wineprefix" "$H/python" "$H/dxc-win" "$H/build-cache/network/k.tmp"
echo whole > "$H/python/whole"
touch "$H/dxc-win.zip" "$H/dxc-win/dxc.exe" "${TMPDIR:?}/nvngx_dlss.dll"
chmod +x "$H/dxc-win/dxc.exe"
echo "$TMPDIR" > "$T/tmpdir"
say "[--------------------]    0%  0:00  weights"
say "[##------------------]   14%  0:17  starting the shader compiler"
say "[###-----------------]   15%  0:20  shaders 1/389"
if [ "$(cat "$T/how")" = waits ]; then
	# a compiler, and a server that leaves the session and has no parent, as Wine's
	(trap '' TERM; sleep 300) &
	setsid bash -c 'sleep 301 & sleep 302' > /dev/null 2>&1 &
	(setsid sleep 303 > /dev/null 2>&1 &)
	touch "$T/deep"
	wait
fi
echo x > "$H/dxc-win/dxcompiler.dll"
rm -rf "$H/dxc-win.zip" "$H/wineprefix" "$H/build-cache/network/k.tmp"
head -c 20000001 /dev/zero > "$(dirname "$0")/HelixSR/helixsr.dll"
case " $* " in *" --vulkan "*) echo '{"vulkan": true}' ;; *) echo '{"vulkan": false}' ;; esac > "$(dirname "$0")/helixsr_setup.json"
sleep 1
say "[####################]  100%  0:20  done"
say "done: built"
HELIX
	printf '#!/bin/sh\n' > "$T/rel/HelixSR-9.9.9/helixsr-uninstall.sh"
	echo small > "$T/rel/HelixSR-9.9.9/HelixSR/helixsr.dll"
	echo ini > "$T/rel/HelixSR-9.9.9/HelixSR/helixsr.ini"
	echo x > "$T/rel/HelixSR-9.9.9/setup/launch_synth"
	(cd "$T/rel" && python3 -c 'import shutil; shutil.make_archive("../bin/helixsr/HelixSR-9.9.9", "zip", ".", "HelixSR-9.9.9")')
	ENV=(HOME="$T/home" PATH="$T/stub:$PATH" XDG_DATA_HOME="$T/share" XDG_CONFIG_HOME="$T/config" XDG_CACHE_HOME="$T/cache" TMPDIR="$T/tmp" KYTY_HLX_PROTON="$T/proton")
}
begin() { env -i "${ENV[@]}" "$T/bin/kytyps5-setup-helix-dlss.sh" --auto --status "$ST" "$@" & JOB=$!; }
ends() { RC=0; wait "$JOB" 2> /dev/null || RC=$?; }
left_over() { grep -lzs "^XDG_DATA_HOME=$T/share$" /proc/[0-9]*/environ | tr '\n' ' '; } # every process of this tree
runs_left() { ls -dA "$S"/helixsr-release/.run.* 2> /dev/null; } # the folder of a run
HLOG() { cat "$S/hlx/logs/helix-dlss-setup.log"; }

echo "== to its end"
setup ok
begin
ends
check "exit 0, state done" '[ $RC = 0 ] && [ "$(key state)" = done ]'
check "the DLL and what it holds are in place" '[ "$(stat -c %s "$DLL")" = 20000001 ] && grep -q vulkan "$(dirname "$DLL")/helixsr_setup.json"'
check "how long it took is kept" 'grep -qx "shaders [0-9]*" "$S/hlx/dlss-setup-times"'
check "HelixSR's lines and the time left are in the log" 'HLOG | grep -q "shaders 1/389" && HLOG | grep -q "^\[time left\] after 0 s: a few more minutes ("'
check "its temporary files and the pid file are gone, and nothing runs" '[ -z "$(ls -A "$T/tmp")" ] && [ -z "$(runs_left)" ] && [ ! -e "$ST.pid" ] && [ -z "$(left_over)" ]'
rm -rf "$T"

echo "== a stop, and the next run"
setup waits
begin
check "it runs" 'until_true 10 "[ -e $T/deep ] && [ \"\$(key text)\" = \"shaders 1/389\" ]"'
check "the time left is in the status file" '[ "$(key left)" = "a few more minutes" ]'
check "its temporary files are in its own folder" 'case "$(cat "$T/tmpdir")" in "$S"/helixsr-release/.run.*/tmp) ;; *) false ;; esac'
check "(the check for leftovers sees them)" '[ "$(left_over | wc -w)" -ge 6 ]'
at=$(date +%s)
kill "$(cat "$ST.pid")"
ends
check "exit 3 within 5 s" '[ $RC = 3 ] && [ $(($(date +%s) - at)) -le 5 ]'
check "nothing it started is left" '[ -z "$(left_over)" ]'
check "state cancelled, and the words" '[ "$(key state)" = cancelled ] && [ "$(key text)" = "Stopped. It is tried again at the next game start." ] && [ "$(key note)" = "The game starts now without it." ]'
check "what is half made is gone" '[ ! -e "$H/wineprefix" ] && [ ! -e "$H/dxc-win" ] && [ ! -e "$H/dxc-win.zip" ] && [ ! -e "$H/build-cache/network/k.tmp" ] && [ -z "$(runs_left)" ] && [ ! -e "$ST.pid" ]'
check "what is complete stays" '[ "$(cat "$H/python/whole")" = whole ] && [ -x "$S/helixsr-release/HelixSR-9.9.9/helixsr-setup.sh" ]'
check "no DLL" '[ ! -e "$DLL" ]'
check "log: stopped, not failed" 'HLOG | grep -q "set-up stopped on request" && ! HLOG | grep -q "was not built"'
echo ok > "$T/how"
begin
ends
check "the next run works" '[ $RC = 0 ] && [ "$(key state)" = done ] && [ -e "$DLL" ]'
rm -rf "$T"

echo "== a stop while HelixSR is unpacked"
setup ok
printf '#!/bin/bash\n[ "$1" = -c ] && [[ $2 = *zipfile* ]] && { mkdir -p "$4/HelixSR-9.9.9"; touch %q; sleep 30; }\nexec %q "$@"\n' "$T/deep" "$(command -v python3)" > "$T/stub/python3"
chmod +x "$T/stub/python3"
begin
until_true 10 '[ -e "$T/deep" ]'
kill "$JOB"
ends
check "exit 3, nothing left, nothing half unpacked" '[ $RC = 3 ] && [ -z "$(left_over)" ] && [ -z "$(ls -A "$S/helixsr-release")" ]'
rm "$T/stub/python3"
begin
ends
check "the next run works" '[ $RC = 0 ] && [ -e "$DLL" ]'
rm -rf "$T"

echo "== a failure; the work killed from outside; power off"
setup fails
begin
ends
check "exit 1, state failed, why" '[ $RC = 1 ] && [ "$(key state)" = failed ] && [ "$(key text)" = "Could not set up HLX DLSS: no connection to a download." ] && [ "$(key reason)" = "no connection to a download" ] && [ "$(key retry)" = start ]'
for how in refuses over; do
	echo $how > "$T/how"
	begin
	ends
	check "($how) another reason is not taken for the network, nor is an error that was got over" '[ "$(key reason)" = "HelixSR stopped with an error" ]'
done
echo waits > "$T/how"
begin
until_true 10 '[ -e "$T/deep" ]'
kill -KILL "$(pgrep -P "$JOB" | head -1)"
ends
check "the work killed: exit 1, state failed, nothing left" '[ $RC = 1 ] && [ "$(key state)" = failed ] && [ "$(key reason)" = "it was ended from outside" ] && [ -z "$(left_over)" ]'
rm -f "$T/deep"
begin
until_true 10 '[ -e "$T/deep" ]'
kill -KILL "$JOB"
ends
check "(the watching process alone killed: the work goes on)" '[ "$(left_over | wc -w)" -ge 5 ]'
echo ok > "$T/how"
begin
ends
check "the next run ends it, and works" '[ $RC = 0 ] && [ -e "$DLL" ] && [ -z "$(left_over)" ] && HLOG | grep -q "a set-up is left whose watching process"'
rm -f "$T/deep" "$DLL"
echo waits > "$T/how"
begin
until_true 10 '[ -e "$T/deep" ]'
kill -KILL "$JOB" $(pgrep -f "$T/") 2> /dev/null
for p in $(left_over); do kill -KILL "$(tr -dc 0-9 <<< "$p")" 2> /dev/null; done
ends
echo ok > "$T/how"
begin
ends
check "after a kill of everything the next run works" '[ $RC = 0 ] && [ -e "$DLL" ]'
rm -rf "$T"

echo "== two at once"
setup waits
begin
until_true 10 '[ -e "$T/deep" ]'
mine=$JOB n=$(left_over | wc -w)
env -i "${ENV[@]}" "$T/bin/kytyps5-setup-helix-dlss.sh" --auto --status "$T/other"
rc=$?
env -i "${ENV[@]}" "$T/bin/kytyps5-setup-helix-dlss.sh" < /dev/null > "$T/by-hand" 2>&1
hand=$?
check "a second one, by itself or by hand, goes and says why" '[ $rc = 4 ] && [ $hand = 4 ] && grep -qx "reason=another set-up of it runs" "$T/other" && grep -q "being set up already" "$T/by-hand"'
check "and touches nothing of the first" '[ "$(key state)" = running ] && [ -d "$H/wineprefix" ] && [ -e "$H/dxc-win.zip" ] && [ -d "$(cat "$T/tmpdir")" ] && [ "$(left_over | wc -w)" = "$n" ] && [ "$(cat "$ST.pid")" = "$mine" ]'
JOB=$mine
kill "$JOB"
ends
check "which is stopped as ever" '[ $RC = 3 ] && [ -z "$(left_over)" ]'
rm -rf "$T"

echo "== a stop in the last moment"
setup ok
printf '#!/bin/bash\ntouch %q\nsleep 30\n' "$T/deep" > "$T/stub/sync"
chmod +x "$T/stub/sync"
begin
until_true 10 '[ -e "$T/deep" ]'
kill "$JOB"
ends
check "before the DLL is in place: stopped, no DLL" '[ $RC = 3 ] && [ ! -e "$DLL" ] && [ ! -e "$DLL.new" ]'
rm "$T/stub/sync" "$T/deep"
printf '#!/bin/bash\n/usr/bin/mv "$@"\n[[ "$*" = *helixsr.dll ]] && touch %q && sleep 30\nexit 0\n' "$T/deep" > "$T/stub/mv"
chmod +x "$T/stub/mv"
begin
until_true 10 '[ -e "$T/deep" ]'
rm "$T/stub/mv"
kill "$JOB"
ends
check "after it: done, with what it holds" '[ $RC = 0 ] && [ "$(key state)" = done ] && [ -e "$DLL" ] && grep -q vulkan "$(dirname "$DLL")/helixsr_setup.json" && [ -z "$(left_over)" ]'
rm -rf "$T"

echo "== a rebuild for Vulkan that fails leaves the DLL of before, which is not taken for a new one"
setup ok
begin
ends
echo refuses > "$T/how"
at=$(stat -c %Y.%y "$DLL")
begin --rebuild --vulkan
ends
check "failed, to be tried again in a day" '[ $RC = 1 ] && [ "$(key state)" = failed ] && [ "$(key retry)" = day ] && [ "$(stat -c %Y.%y "$DLL")" = "$at" ]'
echo fails > "$T/how"
begin --rebuild --vulkan
ends
check "without a network: at the next start" '[ $RC = 1 ] && [ "$(key retry)" = start ] && [ "$(key note)" = "The game starts now without it. The next start tries again." ]'
echo ok > "$T/how"
begin --rebuild --vulkan
ends
check "and built" '[ $RC = 0 ] && grep -q "\"vulkan\": true" "$(dirname "$DLL")/helixsr_setup.json"'
rm -rf "$T"

# Through kytyps5-run.sh: the fake emulator's progress screen stops the set-up when $T/press says so, and closes as the real one does.
game() { # <how HelixSR runs> [NAME=VALUE...]
	setup "$1"
	shift
	printf '{"titleId": "TEST00001", "contentVersion": "01.000.000"}\n' > "$T/game/sce_sys/param.json"
	printf '#!/bin/bash\nT=%q\n' "$T" > "$T/bin/kyty_emulator"
	cat >> "$T/bin/kyty_emulator" <<'EMU'
if [ "${1:-}" = --progress-screen ]; then
	echo "$KYTY_SETUP_TITLE $KYTY_KYTYLINK" > "$T/screen-env"
	parent=$PPID
	while [ -e "$2" ] && [ -e "/proc/$parent" ]; do
		cp "$2" "$T/screen" 2> /dev/null
		[ -e "$T/press" ] && [ -e "$T/deep" ] && rm "$T/press" && touch "$2.stop"
		grep -qx 'state=done\|state=failed\|state=cancelled' "$T/screen" && break
		sleep 0.1
	done
	exit 0
fi
[ "${1:-}" = --zar-cat ] && exit 1
env > "$T/emu-env"
EMU
	for stub in systemctl systemd-run xprop; do printf '#!/bin/sh\nexit 0\n' > "$T/stub/$stub"; done
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
	ST=$T/screen
	again "$@"
}
# A start of the game in the tree that is there. As from a terminal: SIGINT is not ignored.
again() { # [NAME=VALUE...]
	rm -f "$T/emu-env" "$T/deep"
	(cd "$T/bin" && exec env -i "${ENV[@]}" KYTYPS5_SCREEN=1920x1080 "$@" python3 -c 'import os, signal, sys; signal.signal(signal.SIGINT, signal.SIG_DFL); os.execv(sys.argv[1], sys.argv[1:])' \
		./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1) &
	JOB=$!
}
press() { until_true 10 '[ -e "$T/deep" ]'; touch "$T/press"; ends; } # the player stops it
envv() { sed -n "s/^$1=//p" "$T/emu-env" 2> /dev/null; }
L() { cat "$S/logs/TEST00001.log"; }

DLSS='HLX DLSS (Model E)'
echo "== the game's start: the player stops it"
game waits KYTY_UPSCALER=hlx_dlss_e
until_true 10 '[ -e "$T/deep" ]'
sleep 1
check "without a stop it goes on" '[ "$(key state)" = running ] && [ ! -e "$T/emu-env" ]'
check "the screen knows the title" '[ "$(cat "$T/screen-env")" = "TEST00001 " ]'
press
check "the screen saw the last word" '[ "$(key state)" = cancelled ]'
check "the game started, and knows why there is no HLX DLSS" '[ $RC = 0 ] && [ "$(envv KYTY_UPSCALER)" = game ] && [ "$(envv KYTY_FALLBACKS)" = "upscaler|$DLSS|Game|its set-up was stopped. Kyty tries again at the next game start|paused|game|set_up_stopped" ] && [ "$(envv KYTY_NOTICE_TITLE)" = Upscaler ]'
check "nothing is left of the set-up" '[ -z "$(left_over)" ] && [ -z "$(ls -A "$S" | grep helix-dlss-status)" ] && [ -z "$(envv KYTYPS5_DLSS_SETUP)" ]'
check "log: stopped" 'L | grep -q "HLX DLSS: set_up_stopped (exit 3), tried again at the next game start"'
rm -rf "$T"
game waits
press
check "nobody has chosen it: the game says nothing of it" '[ $RC = 0 ] && [ -e "$T/emu-env" ] && [ -z "$(envv KYTY_FALLBACKS)" ] && [ -z "$(envv KYTY_NOTICE_TITLE)" ]'
rm -rf "$T"

echo "== the game's start: built, failed, a stop of the script"
game ok KYTY_UPSCALER=hlx_dlss_e
ends
check "built: the game starts with it, no word of a stop" '[ $RC = 0 ] && [ -e "$DLL" ] && [ "$(envv KYTY_UPSCALER)" = hlx_dlss_e ] && [ -z "$(envv KYTY_FALLBACKS)" ] && L | grep -q "HLX DLSS setup: ready"'
rm -rf "$T"
game fails KYTY_UPSCALER=hlx_dlss_e
ends
check "failed: the game starts, and the reason is told" '[ $RC = 0 ] && envv KYTY_FALLBACKS | grep -qF "|its set-up failed: no connection to a download. Kyty tries again at the next game start|paused|game|set_up_failed" && L | grep -q "HLX DLSS: set_up_failed: no connection to a download (exit 1)"'
rm -rf "$T"
for sig in TERM INT HUP; do
	game waits
	until_true 10 '[ -e "$T/deep" ]'
	kill -$sig "$JOB"
	ends
	check "SIG$sig to the script ends the set-up, puts it away, and no game starts" '[ $RC != 0 ] && until_true 3 "[ -z \"\$(left_over)\" ]" && [ ! -e "$H/wineprefix" ] && [ ! -e "$T/emu-env" ]'
	rm -rf "$T"
done
game waits
until_true 10 '[ -e "$T/deep" ]'
kill -KILL "$JOB"
ends
until_true 5 '! pgrep -f "$T/bin/kyty_emulator --progress-screen" > /dev/null'
until_true 5 'flock -n "$S/.running" true' # (its last sleep has the lock of the running game still)
check "(the script killed: the set-up goes on)" '[ "$(left_over | wc -w)" -ge 5 ]'
again KYTY_UPSCALER=hlx_dlss_e
until_true 10 'L | grep -q "a set-up runs already"'
touch "$T/deep"
press
check "the next start shows that one, and it can be stopped there" '[ -e "$T/emu-env" ] && [ -z "$(left_over)" ] && [ "$(wc -l < "$T/runs")" = 1 ] && envv KYTY_FALLBACKS | grep -q "its set-up was stopped"'
rm -rf "$T"

# with <commands>: run in the fresh tree before the script starts.
with() { PRE=$1; shift; "$@"; PRE=:; }
PRE=:
eval "$(declare -f game | sed 's/printf .{"titleId"/eval "$PRE"; &/')"
MENU='mkdir -p "$T/config/KytyPS5-Native/menu"; M=$T/config/KytyPS5-Native/menu/TEST00001'
BUILT='mkdir -p "$S/hlx/dlls/hlx-dlss"; echo old > "$DLL"; echo "{\"vulkan\": false}" > "$(dirname "$DLL")/helixsr_setup.json"'

VULKAN="$BUILT; $MENU; printf 'KYTY_HLX_BACKEND=vulkan\n' > \"\$M\""
FAILED='printf "HelixSR stopped with an error\n" > "$S/hlx/.vulkan-build-failed"'
on_d3d12() { # <code> <what is said>
	 [ "$(envv KYTY_HLX_BACKEND)" = d3d12 ] && [ "$(envv KYTY_FALLBACKS)" = "hlx_backend|Vulkan|D3D12|$2|paused|d3d12|$1" ] && grep -qx KYTY_HLX_BACKEND=vulkan "$M"
}
echo "== the Vulkan kernels, built once more: a stop leaves the DLL and the choice, and does not wait a day"
with "$VULKAN" game waits
press
check "asked for with --vulkan" 'grep -q -- "--rebuild --vulkan" "$T/runs"'
check "the DLL is as before, no day of waiting" '[ "$(cat "$DLL")" = old ] && [ ! -e "$S/hlx/.vulkan-build-failed" ]'
check "said" '[ "$(key title)" = "HLX DLSS for Vulkan is not set up" ] && on_d3d12 set_up_stopped "its set-up was stopped. Kyty tries again at the next game start"'
rm -rf "$T"

echo "== the Vulkan kernels: a failure keeps the choice; one by itself waits a day, but not when the menu asked"
with "$VULKAN" game refuses
ends
check "failed" '[ "$(cat "$S/hlx/.vulkan-build-failed")" = "HelixSR stopped with an error" ] && on_d3d12 set_up_failed "its set-up failed: HelixSR stopped with an error. Kyty tries again in a day"'
again
ends
check "a day of waiting, and still said" '[ "$(wc -l < "$T/runs")" = 1 ] && on_d3d12 set_up_failed "its set-up failed: HelixSR stopped with an error. Kyty tries again a day after that"'
echo ok > "$T/how"
printf 'KYTY_DLSS_SETUP_ASKED=1\nKYTY_SHARPEN=3\n' >> "$M"
again
ends
check "asked for: built, and the order is done" '[ "$(wc -l < "$T/runs")" = 2 ] && [ ! -e "$S/hlx/.vulkan-build-failed" ] && [ "$(cat "$M")" = "KYTY_HLX_BACKEND=vulkan
KYTY_SHARPEN=3" ] && [ "$(envv KYTY_HLX_BACKEND)" = vulkan ] && [ -z "$(envv KYTY_FALLBACKS)" ]'
rm -rf "$T"
with "$VULKAN" game fails
ends
check "without a network it does not wait a day" '[ ! -e "$S/hlx/.vulkan-build-failed" ] && on_d3d12 set_up_failed "its set-up failed: no connection to a download. Kyty tries again at the next game start"'
rm -rf "$T"

echo "== chosen in the menu"
CHOSEN="$MENU; printf 'KYTY_UPSCALER=hlx_dlss_e\nKYTY_UPSCALER_BEFORE=fsr3\nKYTY_DLSS_SETUP_ASKED=1\n' > \"\$M\""
STAYS='KYTY_UPSCALER=hlx_dlss_e
KYTY_UPSCALER_BEFORE=fsr3'
with "$CHOSEN" game ok KYTYPS5_HLX_DLSS_AUTO=0
ends
check "built also where it does not come by itself, and it runs" '[ -e "$DLL" ] && [ "$(cat "$M")" = KYTY_UPSCALER=hlx_dlss_e ] && [ "$(envv KYTY_UPSCALER)" = hlx_dlss_e ] && [ -z "$(envv KYTY_FALLBACKS)" ]'
rm -rf "$T"
with ':' game ok KYTYPS5_HLX_DLSS_AUTO=0
ends
check "(not chosen: not built)" '[ ! -e "$DLL" ] && [ ! -e "$T/runs" ] && [ -e "$T/emu-env" ]'
rm -rf "$T"
with ':' game ok KYTYPS5_HLX_DLSS_AUTO=0 KYTY_UPSCALER=hlx_dlss_e
ends
check "(the env file's: not built, and no promise)" '[ ! -e "$T/runs" ] && envv KYTY_FALLBACKS | grep -qF "|it is not set up, and KYTYPS5_HLX_DLSS_AUTO=0 is set|paused|"'
rm -rf "$T"
with "$MENU; printf 'KYTY_UPSCALER=hlx_fsr4\nKYTY_DLSS_SETUP_ASKED=1\n' > \"\$M\"" game ok KYTYPS5_HLX_DLSS_AUTO=0
ends
check "asked for, and another one chosen since (Decky): not built" '[ ! -e "$T/runs" ] && [ "$(cat "$M")" = KYTY_UPSCALER=hlx_fsr4 ] && [ "$(envv KYTY_UPSCALER)" = hlx_fsr4 ]'
rm -rf "$T"
for how in fails waits; do
	why='its set-up failed: no connection to a download' code=set_up_failed
	[ $how = fails ] || why='its set-up was stopped' code=set_up_stopped
	with "$CHOSEN" game $how KYTYPS5_HLX_DLSS_AUTO=0
	if [ $how = waits ]; then press; else ends; fi
	check "$how: the upscaler of before runs, the choice stays" '[ $RC = 0 ] && [ "$(wc -l < "$T/runs")" = 1 ] && [ "$(envv KYTY_UPSCALER)" = fsr3 ] && [ "$(cat "$M")" = "$STAYS" ]'
	check "$how: why" '[ "$(envv KYTY_FALLBACKS)" = "upscaler|$DLSS|FSR 3.1.6 (Kyty)|$why. Kyty tries again at the next game start|paused|fsr3|$code" ] && [ -z "$(left_over)" ]'
	again KYTYPS5_HLX_DLSS_AUTO=0
	if [ $how = waits ]; then press; else ends; fi
	check "$how: the next start tries again, for it is still the choice" '[ "$(wc -l < "$T/runs")" = 2 ] && [ "$(envv KYTY_UPSCALER)" = fsr3 ] && [ "$(cat "$M")" = "$STAYS" ]'
	echo ok > "$T/how"
	again KYTYPS5_HLX_DLSS_AUTO=0
	ends
	check "$how: and once it is built it runs" '[ "$(envv KYTY_UPSCALER)" = hlx_dlss_e ] && [ "$(cat "$M")" = KYTY_UPSCALER=hlx_dlss_e ] && [ -z "$(envv KYTY_FALLBACKS)" ]'
	rm -rf "$T"
done
with "$MENU; printf 'KYTY_UPSCALER=hlx_dlss_e\n' > \"\$M\"" game fails
ends
check "nothing known of before: the game's own runs, the choice stays" '[ "$(cat "$M")" = KYTY_UPSCALER=hlx_dlss_e ] && [ "$(envv KYTY_UPSCALER)" = game ]'
rm -rf "$T"

echo "== what the menu is told"
with ':' game fails
ends
check "how long, and that it comes by itself" '[ "$(envv KYTY_MENU_DLSS_SETUP)" = "about 5 minutes|about 25 minutes|auto" ]'
rm -rf "$T"
with 'mkdir -p "$S/hlx"; echo "shaders 560" > "$S/hlx/dlss-setup-times"' game fails KYTYPS5_HLX_DLSS_AUTO=0
ends
check "the last time on this PC" '[ "$(envv KYTY_MENU_DLSS_SETUP)" = "about 10 minutes|about 50 minutes" ]'
rm -rf "$T"
with 'rm "$T/bin/kytyps5-setup-helix-dlss.sh"' game ok
ends
check "no set-up in this Kyty" '[ -e /usr/lib/kytyps5-native/kytyps5-setup-helix-dlss.sh ] || [ "$(envv KYTY_MENU_DLSS_SETUP)" = missing:dlss_setup ]'
rm -rf "$T"
with "$BUILT" game ok
ends
check "all built: nothing" 'grep -qx KYTY_MENU_DLSS_SETUP= "$T/emu-env" && [ ! -e "$T/runs" ]'
rm -rf "$T"

echo "== the game waits for the set-up that the Decky plugin runs"
with ':' game waits KYTYPS5_HLX_DLSS_AUTO=0
ends
PLUGIN=$S/hlx-dlss-setup.status
env -i "${ENV[@]}" "$T/bin/kytyps5-setup-helix-dlss.sh" --auto --status "$PLUGIN" & setup=$!
until_true 10 '[ -e "$T/deep" ] && [ -e "$PLUGIN.pid" ]'
mkdir -p "$T/config/KytyPS5-Native"
echo network > "$T/config/KytyPS5-Native/kytylink"
again KYTY_UPSCALER=hlx_dlss_e
until_true 10 '[ "$(key state)" = running ]'
touch "$T/deep"
sleep 1
check "the screen shows it, no game beside it" '[ "$(key text)" = "shaders 1/389" ] && [ ! -e "$T/emu-env" ]'
touch "$T/press"
ends
wait $setup 2> /dev/null
check "with KytyLink on the screen is told so" '[ "$(cat "$T/screen-env")" = "TEST00001 1" ]'
check "Cancel there stops it, and the game starts" '[ -e "$T/emu-env" ] && envv KYTY_FALLBACKS | grep -q "its set-up was stopped" && [ "$(sed -n "s/^state=//p" "$PLUGIN")" = cancelled ] && [ -z "$(left_over)" ] && [ "$(wc -l < "$T/runs")" = 1 ]'
rm -rf "$T"

echo "$FAILS failed"
[ "$FAILS" = 0 ]
