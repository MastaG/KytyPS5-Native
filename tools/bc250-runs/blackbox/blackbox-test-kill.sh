#!/bin/bash
# blackbox-test-kill.sh [threads] [gdb limit ms]: lane P alone against a dummy with many threads and a gdb limit too short
# for them, so gdb is killed while attached; checks that no task of the dummy stays stopped afterwards. No agent, no
# protocol (the dummy just waits). Refuses when kyty_emulator runs. Output: /tmp/bbtest/report-kill.txt
export LC_ALL=C
pgrep -x kyty_emulator >/dev/null && { echo "kyty_emulator runs: no test"; exit 1; }
NT=${1:-1500}; LIM=${2:-400}
TB=~/.local/share/KytyPS5-Native/logs/blackbox-test; W=/tmp/bbtest; O=$W/report-kill.txt
mkdir -p "$TB"; : > $O
nohup setsid python3 $W/blackbox-test-dummy.py "$TB/kill" $NT > $W/dummy-kill.out 2>&1 &
for i in $(seq 1 100); do grep -q "threads, label" $W/dummy-kill.out && break; sleep 0.1; done
DP=$(pgrep -f "blackbox-test-dummy.py $TB/kill" | head -1)
[ -n "$DP" ] || { echo "no dummy" >> $O; exit 1; }
sudo -n chrt -a -o -p 0 $DP
EV=$TB/$DP-snap-$(date +%Y%m%d-%H%M%S); mkdir -p $EV; printf 'version=1\nreason=kill test\nhold_ms=0\n' > $EV/manifest.txt
t=$EPOCHREALTIME; T0=$(( 10#${t%.*} * 1000000 + 10#${t#*.} ))
echo "      0.0 ms  kill test, dummy $DP with $(ls /proc/$DP/task | wc -l) tasks, gdb limit $LIM ms" > $EV/blackbox.log
sudo -n ~/.local/bin/kyty-blackbox.sh --lane-p $EV $DP $(( T0 + 10000000 )) $T0 $(( LIM * 1000 ))
{
cat $EV/blackbox.log
echo "== right after lane P: $(grep -m1 State /proc/$DP/status | tr -s '\t ' ' '); task states: $(cat /proc/$DP/task/*/stat | awk '{s=$0; sub(/.*\) /,"",s); print substr(s,1,1)}' | sort | uniq -c | tr -s ' \n' ' '); TracerPid $(awk '/TracerPid/{print $2}' /proc/$DP/status)"
sleep 1
echo "== 1 s later: $(grep -m1 State /proc/$DP/status | tr -s '\t ' ' '); task states: $(cat /proc/$DP/task/*/stat | awk '{s=$0; sub(/.*\) /,"",s); print substr(s,1,1)}' | sort | uniq -c | tr -s ' \n' ' '); gdb processes: $(pgrep -x gdb | wc -l)"
echo "== gdb.out tail"; tail -3 $EV/gdb.out
} >> $O
kill $DP   # the dummy waits for an armed file that never comes
for i in $(seq 1 50); do [ -d /proc/$DP ] || break; sleep 0.2; done
echo "== end: dummy $( [ -d /proc/$DP ] && echo STILL RUNNING || echo gone)" >> $O
