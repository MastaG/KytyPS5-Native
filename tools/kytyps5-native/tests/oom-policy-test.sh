#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# kytyps5-run.sh's OOMPolicy on the game's unit: when the kernel ends the upscaler's helper for memory, the game goes on.
# Two small units with a memory limit (64 MiB, no swap): a parent and a child that marks itself first to go and then fills
# the memory. With the script's policy the parent must live; with systemd's default (stop) it must not (the control: else the
# test proves nothing). Needs a systemd user manager with the memory controller; without one it says so and exits 0.
set -u
SRC=${1:-$(cd "$(dirname "$0")/.." && pwd)/kytyps5-run.sh}
POLICY=$(grep -o 'OOMPolicy=[a-z][a-z]*' "$SRC" | tail -1)
grep -qw memory "/sys/fs/cgroup$(systemctl --user show -p ControlGroup --value 2> /dev/null)/cgroup.controllers" 2> /dev/null ||
	{ echo "skip: no systemd user manager with the memory controller"; exit 0; }
FAILS=0
lives() { # <policy>: does the parent outlive its child?
	local t r; t=$(mktemp -d /tmp/oom-policy-test.XXXXXX)
	timeout 60 systemd-run --user --wait --collect --quiet -p MemoryMax=64M -p MemorySwapMax=0 -p "$1" /bin/bash -c '
		( echo 1000 > /proc/self/oom_score_adj; x=x; while :; do x=$x$x; done ) & c=$!
		wait $c; echo $? > "$0/child"; sleep 1; echo lives > "$0/parent"' "$t" > /dev/null 2>&1
	[ "$(cat "$t/parent" 2> /dev/null)" = lives ]; r=$?
	rm -rf "$t"; return $r
}
if [ -n "$POLICY" ] && lives "$POLICY"; then echo "ok   $POLICY: the parent outlives the child the kernel ended"
else echo "FAIL ${POLICY:-no OOMPolicy in $SRC}: the parent went with the child"; FAILS=1; fi
if lives OOMPolicy=stop; then echo "FAIL control: the parent also lives with OOMPolicy=stop, nothing shown"; FAILS=1
else echo "ok   control: with OOMPolicy=stop the parent goes too"; fi
echo "fails: $FAILS"
exit $FAILS
