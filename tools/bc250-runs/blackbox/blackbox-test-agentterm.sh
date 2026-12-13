#!/bin/bash
# blackbox-test-agentterm.sh [threads] [TERM after s]: the agent armed on blackbox-test-dummy.py (hold 3000 ms), and
# `pkill -TERM -f kyty-blackbox.sh` as the user <TERM after s> (0.3) after the trigger appears, while lane P's gdb works
# on many threads. Expected: lane P keeps going to its own limit and sends SIGCONT; the agent waits for it, then
# writes done-<pid>, so the dummy's hold ends early with "done"; no task of the dummy stays stopped. Refuses when
# kyty_emulator runs. Output: /tmp/bbtest/report-agentterm.txt
export LC_ALL=C
pgrep -x kyty_emulator >/dev/null && { echo "kyty_emulator runs: no test"; exit 1; }
NT=${1:-1500}; D=${2:-0.3}
TB=~/.local/share/KytyPS5-Native/logs/blackbox-test; W=/tmp/bbtest; O=$W/report-agentterm.txt
rm -rf "$TB"; mkdir -p "$TB" "$W"; : > $O
states() { cat /proc/$1/task/*/stat 2>/dev/null | awk '{s=$0; sub(/.*\) /,"",s); print substr(s,1,1)}' | sort | uniq -c | tr -s ' \n' ' '; }
KYTY_BLACKBOX_DIR=$TB nohup setsid python3 $W/blackbox-test-dummy.py "$TB" $NT 7.4 > $W/dummy-at.out 2>&1 &
for i in $(seq 1 100); do grep -q "threads, label" $W/dummy-at.out && break; sleep 0.1; done
DP=$(pgrep -f "blackbox-test-dummy.py $TB" | head -1)
[ -n "$DP" ] || { echo "no dummy" >> $O; exit 1; }
sudo -n chrt -a -o -p 0 $DP
KYTY_BLACKBOX_DIR=$TB KYTY_BLACKBOX_TEST_PID=$DP KYTY_BLACKBOX_NO_WAVES=1 nohup setsid ~/.local/bin/kyty-blackbox.sh > $W/agent-at.out 2>&1 &
for i in $(seq 1 1500); do [ -e /dev/shm/kyty-bb/trigger-$DP ] && break; sleep 0.01; done
sleep $D
pkill -TERM -f kyty-blackbox.sh; echo "TERM sent ($D s after the trigger appeared) to: kyty-blackbox.sh processes the user can signal" >> $O
for at in 1 4 8; do
	sleep $(( at == 1 ? 1 : (at == 4 ? 3 : 4) ))
	echo "+$at s: agent $(pgrep -f "^/bin/bash $HOME/.local/bin/kyty-blackbox.sh$" >/dev/null && echo there || echo gone), lanes $(pgrep -f -- '--lane-p' | wc -l), gdb $(pgrep -x gdb | wc -l); dummy task states: $(states $DP); TracerPid $(awk '/TracerPid/{print $2}' /proc/$DP/status)" >> $O
done
EV=$(ls -1d $TB/$DP-1-* | head -1)
{
echo "== dummy"; cat $W/dummy-at.out
echo "== /dev/shm/kyty-bb now: $(ls -A /dev/shm/kyty-bb | tr '\n' ' ')"
echo "== agent.log"; cat $TB/agent.log
echo "== blackbox.log"; cat $EV/blackbox.log
} >> $O
if [ "$(states $DP | grep -c T)" != 0 ]; then echo "STUCK: freeing the dummy with SIGCONT" >> $O; kill -CONT $DP; fi
touch $TB/dummy.stop
for i in $(seq 1 50); do [ -d /proc/$DP ] || break; sleep 0.2; done
echo "== end: dummy $( [ -d /proc/$DP ] && echo STILL RUNNING || echo gone)" >> $O
