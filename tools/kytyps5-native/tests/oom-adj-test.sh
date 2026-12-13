#!/bin/bash
# KYTYPS5_OOM_ADJ in kytyps5-run.sh (oom_adj): Kyty and what it starts get the OOM killer's oom_score_adj from the env
# file or env-default. Runs the real script with a fake kyty_emulator that records its own oom_score_adj, a child's and
# the run script's. Checks: unset (no line, nothing changed), a value above the current one (set without sudo, for Kyty
# and its child only), the env file over env-default, env-default alone, leading zeros, values out of range or not a
# number (refused, nothing changed), a value below the current one with sudo refused (logged, nothing changed) and with a
# sudo that grants it (stub: runs choom as root only when the test runs as root, else the refusal path again).
# Usage: bash tools/kytyps5-native/tests/oom-adj-test.sh
# Needs bash, python3, flock, choom (util-linux). Works in a temp dir; systemctl, systemd-run, xprop and sudo are stubs.
# Exit status 0 when every check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0
BASE=$(cat /proc/self/oom_score_adj)
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); echo "     log:"; grep "oom_score_adj" "$L" 2> /dev/null | sed 's/^/     /'; echo "     seen: $(cat "$T/adj" 2> /dev/null)"; fi
}

# setup [env lines...]: a fresh temp tree and the env file with the given lines.
setup() {
	T=$(mktemp -d /tmp/kyty-oomadj-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	S=$T/share/KytyPS5-Native
	L=$S/logs/TEST00001.log
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001", "contentVersion": "01.000.000"}\n' > "$T/game/sce_sys/param.json"
	printf '%s\n' "$@" > "$C/env/TEST00001"
	# The emulator: its own value, a child's, and the run script's (its parent's parent: the subshell's parent).
	cat > "$T/bin/kyty_emulator" << EOF
#!/bin/bash
[ "\${1:-}" = --zar-cat ] && exit 1
sleep 5 & child=\$!
sub=\$PPID; script=\$(awk '/^PPid:/ {print \$2}' /proc/\$sub/status)
echo "emu=\$(cat /proc/self/oom_score_adj) child=\$(cat /proc/\$child/oom_score_adj) script=\$(cat /proc/\$script/oom_score_adj)" > "$T/adj"
kill \$child
exit 0
EOF
	printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/xprop"
	printf '#!/bin/sh\necho "$*" >> "%s/sudo-calls"\nexit 1\n' "$T" > "$T/stub/sudo"   # refuses
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}
sudo_grants() { # a sudo that runs the command (as root only when the test runs as root)
	printf '#!/bin/sh\necho "$*" >> "%s/sudo-calls"\n[ "$1" = -n ] && shift\nexec "$@"\n' "$T" > "$T/stub/sudo"
}
fake() { # <name>: a process with that name (a script's process is named after the script file)
	printf '#!/bin/bash\nsleep 60\n' > "$T/stub/$1"; chmod +x "$T/stub/$1"
}
run() {
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		KYTYPS5_SCREEN=1920x1080 ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 )
}
UP=$((BASE + 100))
[ $UP -gt 1000 ] && UP=1000
DOWN=$((BASE - 100))

echo "== unset (current $BASE)"
setup
run
check "no line" '! grep -q "oom_score_adj" "$L"'
check "nothing changed" 'grep -qx "emu=$BASE child=$BASE script=$BASE" "$T/adj"'
check "no sudo" '[ ! -e "$T/sudo-calls" ]'
rm -rf "$T"

echo "== $UP from the env file"
setup KYTYPS5_OOM_ADJ=$UP
run
check "log: set" 'grep -q "^oom_score_adj $UP for Kyty and what it starts (KYTYPS5_OOM_ADJ; was $BASE)" "$L"'
check "Kyty and its child, not the script" 'grep -qx "emu=$UP child=$UP script=$BASE" "$T/adj"'
check "no sudo (raising needs none)" '[ ! -e "$T/sudo-calls" ]'
check "logged after the start line" '[ "$(grep -n "^== .* $T/game" "$L" | head -1 | cut -d: -f1)" -lt "$(grep -n "^oom_score_adj" "$L" | cut -d: -f1)" ]'
rm -rf "$T"

echo "== gamescope and Xwayland: lowered to $UP when above it, never raised"
setup KYTYPS5_OOM_ADJ=$UP
fake Xwayland; fake gamescope-wl
"$T/stub/Xwayland" & XW=$!
"$T/stub/gamescope-wl" & GS=$!
sleep 0.2
echo $((UP + 200)) > /proc/$XW/oom_score_adj   # raising needs no privilege
run
check "Xwayland lowered" '[ "$(cat /proc/$XW/oom_score_adj)" = $UP ] && grep -q "^oom_score_adj: Xwayland $XW $UP (was $((UP + 200)))" "$L"'
check "gamescope below: left" '[ "$(cat /proc/$GS/oom_score_adj)" = $BASE ] && grep -q "^oom_score_adj: gamescope-wl $GS left at $BASE (not above $UP)" "$L"'
check "Kyty set too" 'grep -qx "emu=$UP child=$UP script=$BASE" "$T/adj"'
pkill -P $XW; pkill -P $GS; wait $XW $GS 2> /dev/null
rm -rf "$T"
setup
fake Xwayland; "$T/stub/Xwayland" & XW=$!
sleep 0.2; echo $((UP + 200)) > /proc/$XW/oom_score_adj
run
check "unset: Xwayland untouched" '[ "$(cat /proc/$XW/oom_score_adj)" = $((UP + 200)) ] && ! grep -q "oom_score_adj" "$L"'
pkill -P $XW; wait $XW 2> /dev/null
rm -rf "$T"

echo "== env-default alone, and the env file over it"
setup
echo "KYTYPS5_OOM_ADJ=$UP" > "$C/env-default"
run
check "env-default: set" 'grep -qx "emu=$UP child=$UP script=$BASE" "$T/adj"'
rm -rf "$T"
setup "KYTYPS5_OOM_ADJ=$BASE"
echo "KYTYPS5_OOM_ADJ=$UP" > "$C/env-default"
run
check "the env file wins" 'grep -qx "emu=$BASE child=$BASE script=$BASE" "$T/adj"'
rm -rf "$T"

if [ $UP -lt 1000 ] && [ $UP -ge 10 ]; then
	echo "== leading zeros (0$UP)"
	setup "KYTYPS5_OOM_ADJ=0$UP"
	run
	check "decimal, not octal" 'grep -qx "emu=$UP child=$UP script=$BASE" "$T/adj"'
	rm -rf "$T"
fi

for bad in -1000 1001 abc -- 1e3 123456 "5 6"; do
	echo "== refused: '$bad'"
	setup "KYTYPS5_OOM_ADJ=$bad"
	run
	check "log: not -999 to 1000" 'grep -qF "oom_score_adj: KYTYPS5_OOM_ADJ='"'$bad'"' is not -999 to 1000: left at $BASE" "$L"'
	check "nothing changed" 'grep -qx "emu=$BASE child=$BASE script=$BASE" "$T/adj"'
	rm -rf "$T"
done

if [ "$(id -u)" != 0 ]; then
	echo "== $DOWN, sudo refuses"
	setup KYTYPS5_OOM_ADJ=$DOWN
	run
	check "sudo -n tried with choom" 'grep -qE "^-n /.*choom -n $DOWN -p [0-9]+$" "$T/sudo-calls"'
	check "log: not set" 'grep -q "^oom_score_adj: $DOWN not set (KYTYPS5_OOM_ADJ; below $BASE it needs sudo -n .*choom): left at $BASE" "$L"'
	check "nothing changed" 'grep -qx "emu=$BASE child=$BASE script=$BASE" "$T/adj"'
	check "the game started anyway" 'grep -q "^== exit=0" "$L"'
	rm -rf "$T"
fi

echo "== $DOWN, sudo grants (as root: set; else refused again)"
setup KYTYPS5_OOM_ADJ=$DOWN
sudo_grants
run
if [ "$(id -u)" = 0 ]; then
	check "set" 'grep -qx "emu=$DOWN child=$DOWN script=$BASE" "$T/adj"'
else
	check "not root: left at $BASE" 'grep -qx "emu=$BASE child=$BASE script=$BASE" "$T/adj"'
fi
rm -rf "$T"

echo "== $FAILS failed"
[ "$FAILS" = 0 ]
