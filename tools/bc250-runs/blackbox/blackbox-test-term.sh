#!/bin/bash
# blackbox-test-term.sh [threads] [gdb limit ms] [TERM after s ...]: lane P alone (as blackbox-test-kill.sh) against a dummy
# with many threads, and a TERM sent as the user to lane P's sudo wrapper while gdb attaches, once per delay given.
# Checks that no task of the dummy stays stopped afterwards (review finding: lane P's shell died on the relayed TERM
# and gdb was killed later with every task left in T). Refuses when kyty_emulator runs. Output: /tmp/bbtest/report-term.txt
export LC_ALL=C
pgrep -x kyty_emulator >/dev/null && { echo "kyty_emulator runs: no test"; exit 1; }
NT=${1:-1500}; LIM=${2:-600}; shift 2 2>/dev/null; DELAYS=${*:-0.12 0.3 0.4}
TB=~/.local/share/KytyPS5-Native/logs/blackbox-test; W=/tmp/bbtest; O=$W/report-term.txt
mkdir -p "$TB"; : > $O
states() { cat /proc/$1/task/*/stat 2>/dev/null | awk '{s=$0; sub(/.*\) /,"",s); print substr(s,1,1)}' | sort | uniq -c | tr -s ' \n' ' '; }
for D in $DELAYS; do
	nohup setsid python3 $W/blackbox-test-dummy.py "$TB/term" $NT > $W/dummy-term.out 2>&1 &
	for i in $(seq 1 100); do grep -q "threads, label" $W/dummy-term.out && break; sleep 0.1; done
	DP=$(pgrep -f "blackbox-test-dummy.py $TB/term" | head -1)
	[ -n "$DP" ] || { echo "no dummy" >> $O; exit 1; }
	sudo -n chrt -a -o -p 0 $DP
	EV=$TB/$DP-snap-$(date +%Y%m%d-%H%M%S); mkdir -p $EV; printf 'version=1\nreason=term test\nhold_ms=0\n' > $EV/manifest.txt
	t=$EPOCHREALTIME; T0=$(( 10#${t%.*} * 1000000 + 10#${t#*.} ))
	echo "      0.0 ms  term test, dummy $DP with $(ls /proc/$DP/task | wc -l) tasks, gdb limit $LIM ms, TERM to sudo at $D s" > $EV/blackbox.log
	sudo -n ~/.local/bin/kyty-blackbox.sh --lane-p $EV $DP $(( T0 + 10000000 )) $T0 $(( LIM * 1000 )) & SP=$!
	sleep $D; kill -TERM $SP 2>/dev/null; TR=$?
	t=$EPOCHREALTIME; TT=$(( 10#${t%.*} * 1000000 + 10#${t#*.} ))
	{
	echo "=== TERM at $D s (kill exit $TR), dummy $DP, $NT threads, gdb limit $LIM ms"
	for at in 0.6 2.6 4.6; do
		t=$EPOCHREALTIME; now=$(( 10#${t%.*} * 1000000 + 10#${t#*.} )); w=$(( ${at/./} * 100000 - (now - TT) ))
		(( w > 0 )) && sleep $(printf '%d.%06d' $(( w / 1000000 )) $(( w % 1000000 )))
		echo "  +$at s after TERM: sudo $( [ -d /proc/$SP ] && echo there || echo gone), lane-P bash $(pgrep -f -- "--lane-p $EV" >/dev/null && echo there || echo gone), gdb $(pgrep -x gdb | wc -l); dummy task states: $(states $DP); TracerPid $(awk '/TracerPid/{print $2}' /proc/$DP/status)"
	done
	sed 's/^/  /' $EV/blackbox.log
	} >> $O
	wait $SP 2>/dev/null
	if [ "$(states $DP | grep -c T)" != 0 ]; then echo "  STUCK: freeing the dummy with SIGCONT" >> $O; kill -CONT $DP; fi
	kill $DP
	for i in $(seq 1 50); do [ -d /proc/$DP ] || break; sleep 0.2; done
	echo "  end: dummy $( [ -d /proc/$DP ] && echo STILL RUNNING || echo gone)" >> $O
	rm -rf "$EV"
done
