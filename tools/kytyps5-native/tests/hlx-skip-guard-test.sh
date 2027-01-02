#!/bin/bash
# HLX FSR 4's skip list in kytyps5-run.sh (hlx_skip_guard): HelixSR's HLX_FSR_skip.txt next to the DLL, a line
# "tier <n> d3d12core <bytes>" each. Runs the real script with a fake kyty_emulator and KYTY_HLX_HOME pointing at a temp
# HLX home whose prefix holds a d3d12core.dll of a known size. Checks: no file (nothing logged), only stale lines, only
# current lines, both (switch on and off), the switch from env-default, the bound on the backups (the last 3 of the
# script's own; a backup of another name stays), a prefix without d3d12core.dll (nothing dropped), lines of another form
# (kept). KYTY_HLX_SKIP_RETRY: a current line seen first is dropped and noted, kept when written again; a tier HLX_FSR.log
# names active loses its note; with the guard in the same second; stale notes and the bound of 32; switch off.
# Usage: bash tools/kytyps5-native/tests/hlx-skip-guard-test.sh
# Needs bash, python3, flock. Works in a temp dir; systemctl, systemd-run and xprop are stubs. Exit status 0 when every
# check passed.
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh
FAILS=0
check() { # <name> <shell condition>
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; FAILS=$((FAILS + 1)); echo "     log:"; grep "skip" "$L" 2> /dev/null | sed 's/^/     /'; fi
}
CUR=4321   # the prefix's d3d12core.dll, bytes
OLD=6533134

# setup [env lines...]: a fresh temp tree, the env file with KYTY_HLX_HOME and the given lines.
setup() {
	T=$(mktemp -d /tmp/kyty-hlxskip-test.XXXXXX)
	C=$T/config/KytyPS5-Native
	S=$T/share/KytyPS5-Native
	L=$S/logs/TEST00001.log
	H=$T/hlx
	K=$H/dlls/hlx/HLX_FSR_skip.txt
	mkdir -p "$T/bin" "$T/stub" "$T/home" "$T/game/sce_sys" "$C/env" "$H/dlls/hlx" "$H/wine-prefix/drive_c/windows/system32"
	head -c $CUR /dev/zero > "$H/wine-prefix/drive_c/windows/system32/d3d12core.dll"
	cp -p "$SRC" "$T/bin/kytyps5-run.sh"
	printf '{"titleId": "TEST00001", "contentVersion": "01.000.000"}\n' > "$T/game/sce_sys/param.json"
	{ echo "KYTY_HLX_HOME=$H"; printf '%s\n' ${RETRY:+"KYTY_HLX_SKIP_RETRY=$RETRY"} "$@"; } > "$C/env/TEST00001"
	printf '#!/bin/bash\n[ "${1:-}" = --zar-cat ] && exit 1\nexit 0\n' > "$T/bin/kyty_emulator"
	printf '#!/bin/sh\ncase "$*" in *show*) echo 0 ;; esac\nexit 0\n' > "$T/stub/systemctl"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/systemd-run"
	printf '#!/bin/sh\nexit 0\n' > "$T/stub/xprop"
	printf 'import sys\n' > "$T/bin/kytyps5-decky.py"
	chmod +x "$T/bin/kyty_emulator" "$T/stub/"*
}
run() {
	( cd "$T/bin" && exec env -i HOME="$T/home" PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/config" XDG_DATA_HOME="$T/share" \
		KYTYPS5_SCREEN=1920x1080 ./kytyps5-run.sh "$T/game" --keep-steam < /dev/null > "$T/out" 2>&1 )
}
skip_file() { printf '%s\n' "$@" > "$K"; cp -p "$K" "$T/orig"; }
baks() { ls "$K".bak-* 2> /dev/null | grep -cE '\.bak-[0-9]{8}-[0-9]{6}$'; }

RETRY=0 # the guard alone; the retry has its cases below
echo "== no skip list"
setup KYTY_HLX_SKIP_GUARD=1
run
check "nothing logged" '! grep -q "skip list\|HLX FSR 4 skips" "$L"'
check "no file made" '[ ! -e "$K" ] && [ "$(baks)" = 0 ]'
rm -rf "$T"

echo "== only stale lines, switch on"
setup KYTY_HLX_SKIP_GUARD=1
skip_file "tier 0 d3d12core $OLD" "tier 8 d3d12core $OLD" "tier 2 d3d12core $OLD"
run
check "file removed" '[ ! -e "$K" ]'
check "one backup, the original" '[ "$(baks)" = 1 ] && cmp -s "$T/orig" "$(ls "$K".bak-* | head -1)"'
check "log: dropped line" 'grep -q "skip list: tier 0, 2, 8 dropped, written for another d3d12core.dll than this one ($CUR bytes)" "$L"'
check "log: no skips line" '! grep -q "HLX FSR 4 skips" "$L"'
rm -rf "$T"

echo "== only current lines, switch on"
setup KYTY_HLX_SKIP_GUARD=1
skip_file "tier 0 d3d12core $CUR" "tier 8 d3d12core $CUR"
run
check "file unchanged" 'cmp -s "$T/orig" "$K"'
check "no backup" '[ "$(baks)" = 0 ]'
check "log: skips tier 0, 8" 'grep -q "HLX FSR 4 skips tier 0, 8 (HLX_FSR_skip.txt; d3d12core $CUR, this one $CUR):" "$L"'
check "log: nothing dropped" '! grep -q "dropped" "$L"'
rm -rf "$T"

echo "== stale and current lines, switch on"
setup KYTY_HLX_SKIP_GUARD=1
skip_file "tier 0 d3d12core $OLD" "tier 1 d3d12core $CUR" "tier 2 d3d12core $OLD"
run
check "only the current line left" '[ "$(cat "$K")" = "tier 1 d3d12core $CUR" ]'
check "one backup, the original" '[ "$(baks)" = 1 ] && cmp -s "$T/orig" "$(ls "$K".bak-* | head -1)"'
check "log: tier 0, 2 dropped" 'grep -q "skip list: tier 0, 2 dropped" "$L"'
check "log: skips tier 1" 'grep -q "HLX FSR 4 skips tier 1 (HLX_FSR_skip.txt; d3d12core $CUR, this one $CUR):" "$L"'
rm -rf "$T"

echo "== stale and current lines, switch off"
setup
skip_file "tier 0 d3d12core $OLD" "tier 1 d3d12core $CUR" "tier 2 d3d12core $OLD"
run
check "file unchanged" 'cmp -s "$T/orig" "$K"'
check "no backup" '[ "$(baks)" = 0 ]'
check "log: skips all three, names the stale ones" 'grep -q "HLX FSR 4 skips tier 0, 1, 2 (HLX_FSR_skip.txt; d3d12core $CUR, $OLD, this one $CUR); tier 0, 2 for another d3d12core.dll (KYTY_HLX_SKIP_GUARD=1 drops those)" "$L"'
check "log: nothing dropped" '! grep -q "dropped" "$L"'
rm -rf "$T"

echo "== switch off by 0"
setup KYTY_HLX_SKIP_GUARD=0
skip_file "tier 0 d3d12core $OLD"
run
check "file unchanged" 'cmp -s "$T/orig" "$K" && [ "$(baks)" = 0 ]'
rm -rf "$T"

echo "== switch on from env-default"
setup
echo "KYTY_HLX_SKIP_GUARD=1" > "$C/env-default"
skip_file "tier 0 d3d12core $OLD" "tier 1 d3d12core $CUR"
run
check "stale line dropped" '[ "$(cat "$K")" = "tier 1 d3d12core $CUR" ] && [ "$(baks)" = 1 ]'
rm -rf "$T"

echo "== the game's env file wins over env-default (0 over 1)"
setup KYTY_HLX_SKIP_GUARD=0
echo "KYTY_HLX_SKIP_GUARD=1" > "$C/env-default"
skip_file "tier 0 d3d12core $OLD"
run
check "file unchanged" 'cmp -s "$T/orig" "$K" && [ "$(baks)" = 0 ]'
rm -rf "$T"

echo "== backups bounded to the last 3 of the script's own"
setup KYTY_HLX_SKIP_GUARD=1
for d in 20261201-000000 20261202-000000 20261203-000000 20261204-000000; do echo old > "$K.bak-$d"; done
echo mine > "$K.bak-removed-1212"
skip_file "tier 0 d3d12core $OLD"
run
check "3 dated backups left" '[ "$(baks)" = 3 ]'
check "the oldest two went" '[ ! -e "$K.bak-20261201-000000" ] && [ ! -e "$K.bak-20261202-000000" ]'
check "the new one is among them, with the original" 'cmp -s "$T/orig" "$(ls "$K".bak-2* | tail -1)" && [ "$(ls "$K".bak-2* | tail -1)" != "$K.bak-20261204-000000" ]'
check "a backup of another name stays" '[ "$(cat "$K.bak-removed-1212")" = mine ]'
rm -rf "$T"

echo "== no d3d12core.dll in the prefix: nothing dropped"
setup KYTY_HLX_SKIP_GUARD=1
rm "$H/wine-prefix/drive_c/windows/system32/d3d12core.dll"
skip_file "tier 0 d3d12core $OLD"
run
check "file unchanged" 'cmp -s "$T/orig" "$K" && [ "$(baks)" = 0 ]'
check "log: this one unknown" 'grep -q "HLX FSR 4 skips tier 0 (HLX_FSR_skip.txt; d3d12core $OLD, this one ?):" "$L"'
rm -rf "$T"

echo "== a line of another form is kept"
setup KYTY_HLX_SKIP_GUARD=1
skip_file "tier 0 d3d12core $OLD" "something else 1"
run
check "only that line left" '[ "$(cat "$K")" = "something else 1" ]'
check "log: skips tier none" 'grep -q "HLX FSR 4 skips tier none" "$L"'
rm -rf "$T"

echo "== no KYTY_HLX_HOME: the guard does not run"
setup KYTY_HLX_SKIP_GUARD=1
sed -i '/^KYTY_HLX_HOME=/d' "$C/env/TEST00001"
skip_file "tier 0 d3d12core $OLD"
run
check "file unchanged, nothing logged" 'cmp -s "$T/orig" "$K" && ! grep -q "HLX FSR 4 skip" "$L"'
rm -rf "$T"

# KYTY_HLX_SKIP_RETRY (hlx_skip_retry): one more try for a line of the current d3d12core.dll.
N=; hlxlog() { printf '[16:44:05.290000] [I] HLX-FSR-4 loaded (build Nov 15 2026 19:28:31)\n[16:44:05.610000] [I] HLX-FSR-4 own runtime active: fast-m-std-k03 (tier %s), output 3840x2160, max render 2560x1440, flags 0x79\n' "$1" > "$H/dlls/hlx/HLX_FSR.log"; }

RETRY=
echo "== retry: current lines seen for the first time (no switch set: on)"
setup
N=$H/dlls/hlx/HLX_FSR_skip.kyty
skip_file "tier 0 d3d12core $CUR" "tier 8 d3d12core $CUR"
run
check "file removed" '[ ! -e "$K" ]'
check "one backup, the original" '[ "$(baks)" = 1 ] && cmp -s "$T/orig" "$(ls "$K".bak-* | head -1)"'
check "both noted" '[ "$(cat "$N")" = "$(printf "tier 0 d3d12core $CUR\ntier 8 d3d12core $CUR")" ]'
check "log: one more try" 'grep -q "skip list: tier 0, 8 given one more try (d3d12core $CUR; KYTY_HLX_SKIP_RETRY)" "$L"'
echo "-- HelixSR writes tier 0 again, the load ran tier 1"
skip_file "tier 0 d3d12core $CUR"; hlxlog 1; : > "$L"
run
check "tier 0 stays" 'cmp -s "$T/orig" "$K" && [ "$(baks)" = 1 ]'
check "log: written again" 'grep -q "skip list: tier 0 written again after one more try, left out (KYTY_HLX_SKIP_RETRY)" "$L"'
check "log: skips tier 0" 'grep -q "HLX FSR 4 skips tier 0 (HLX_FSR_skip.txt" "$L"'
check "notes kept" 'grep -q "^tier 0 d3d12core $CUR$" "$N" && grep -q "^tier 8 d3d12core $CUR$" "$N"'
rm -rf "$T"

echo "== retry: a tier that ran loses its note"
setup KYTY_HLX_SKIP_RETRY=1
N=$H/dlls/hlx/HLX_FSR_skip.kyty
skip_file "tier 0 d3d12core $CUR"
run
check "noted" '[ "$(cat "$N")" = "tier 0 d3d12core $CUR" ] && [ ! -e "$K" ]'
echo "-- the load ran tier 0, no skip list"
hlxlog 0; : > "$L"
run
check "note removed, nothing logged" '[ ! -e "$N" ] && ! grep -q "HLX FSR 4 skip" "$L"'
echo "-- a later line for tier 0 gets one more try again"
skip_file "tier 0 d3d12core $CUR"; : > "$L"
run
check "dropped again" '[ ! -e "$K" ] && grep -q "tier 0 given one more try" "$L"'
rm -rf "$T"

echo "== retry and guard together, same second"
setup KYTY_HLX_SKIP_RETRY=1 KYTY_HLX_SKIP_GUARD=1
skip_file "tier 0 d3d12core $OLD" "tier 1 d3d12core $CUR"
run
check "file removed" '[ ! -e "$K" ]'
check "backups hold the original" 'for b in "$K".bak-2*; do cmp -s "$T/orig" "$b" || exit 1; done'
check "log: both" 'grep -q "tier 1 given one more try" "$L" && grep -q "tier 0 dropped, written for another d3d12core.dll" "$L"'
rm -rf "$T"

echo "== retry: notes for another d3d12core.dll go, at most 32 kept"
setup KYTY_HLX_SKIP_RETRY=1
N=$H/dlls/hlx/HLX_FSR_skip.kyty
{ echo "tier 0 d3d12core $OLD"; for t in $(seq 100 139); do echo "tier $t d3d12core $CUR"; done; } > "$N"
skip_file "tier 5 d3d12core $CUR"
run
check "stale note gone" '! grep -q "d3d12core $OLD" "$N"'
check "32 notes" '[ "$(wc -l < "$N")" = 32 ]'
check "tier 5 dropped and noted" '[ ! -e "$K" ] && grep -q "^tier 5 d3d12core $CUR$" "$N"'
rm -rf "$T"

echo "== retry off: current lines stay, no note"
setup KYTY_HLX_SKIP_RETRY=0
skip_file "tier 0 d3d12core $CUR"
run
check "file unchanged, no note" 'cmp -s "$T/orig" "$K" && [ ! -e "$H/dlls/hlx/HLX_FSR_skip.kyty" ] && [ "$(baks)" = 0 ]'
rm -rf "$T"

echo "== $FAILS failed"
[ "$FAILS" = 0 ]
