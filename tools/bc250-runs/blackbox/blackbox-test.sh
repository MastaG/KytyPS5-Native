#!/bin/bash
# blackbox-test.sh [deadline s] [threads]: tests kyty-blackbox.sh and kyty-snap without a game, against blackbox-test-dummy.py (80 futex
# threads, fake protocol: gpu_deadline_mono = now + 7.4 s, hold_ms 3000, one label in the dummy's memory). Refuses
# when kyty_emulator runs. Test dir: logs/blackbox-test (removed by the caller after the report). Leaves the wave halt
# out (KYTY_BLACKBOX_NO_WAVES=1): the desktop uses the GPU. Output: /tmp/bbtest/report.txt
export LC_ALL=C
pgrep -x kyty_emulator >/dev/null && { echo "kyty_emulator runs: no test"; exit 1; }
TB=~/.local/share/KytyPS5-Native/logs/blackbox-test; W=/tmp/bbtest; O=$W/report.txt
rm -rf "$TB"; mkdir -p "$TB" "$W"; : > $O
DL=${1:-7.4}; NT=${2:-80}
KYTY_BLACKBOX_DIR=$TB nohup setsid python3 $W/blackbox-test-dummy.py "$TB" $NT $DL > $W/dummy.out 2>&1 &   # the env as the emulator would have it (the agent reads the event dir from it)
sleep 1; DP=$(pgrep -f "blackbox-test-dummy.py $TB" | head -1)
[ -n "$DP" ] || { echo "no dummy" >> $O; exit 1; }
sudo -n chrt -a -o -p 0 $DP   # SSH starts it SCHED_IDLE; the emulator runs SCHED_OTHER
echo "dummy pid $DP, threads $(ls /proc/$DP/task | wc -l), policy $(chrt -p $DP | head -1 | sed 's/.*: //')" >> $O
KYTY_BLACKBOX_DIR=$TB KYTY_BLACKBOX_TEST_PID=$DP KYTY_BLACKBOX_NO_WAVES=1 nohup setsid ~/.local/bin/kyty-blackbox.sh > $W/agent.out 2>&1 &
sleep 0.5; AP=$(pgrep -f "^/bin/bash $HOME/.local/bin/kyty-blackbox.sh" | head -1)
echo "agent pid ${AP:-?}, policy $(chrt -p ${AP:-1} 2>/dev/null | head -1 | sed 's/.*: //')" >> $O
for i in $(seq 1 300); do grep -q "held" $W/dummy.out && break; sleep 0.1; done
for i in $(seq 1 600); do grep -q "event .* finished" $TB/agent.log 2>/dev/null && break; sleep 0.1; done
EV=$(ls -1d $TB/$DP-1-* | head -1)
{
echo "== dummy"; cat $W/dummy.out
echo "== dummy after the capture: $(grep -m1 State /proc/$DP/status | tr -s '\t ' ' '); task states: $(cat /proc/$DP/task/*/stat | awk '{s=$0; sub(/.*\) /,"",s); print substr(s,1,1)}' | sort | uniq -c | tr -s ' \n' ' ')"
echo "== /dev/shm/kyty-bb now: $(ls -A /dev/shm/kyty-bb | tr '\n' ' ')"
echo "== agent.log"; cat $TB/agent.log
echo "== event $EV: blackbox.log"; cat $EV/blackbox.log
echo "== files"; ls -la $EV | awk '{print $5, $9}' | grep -v 'stack-' ; echo "stack files: $(ls $EV/stack-*.bin 2>/dev/null | wc -l), $(cat $EV/stack-*.bin 2>/dev/null | wc -c) bytes"; du -sh $EV
echo "== stacks.txt"; head -4 $EV/stacks.txt; echo "not readable/failed: $(grep -c "failed\|not " $EV/stacks.txt)"
echo "== labels-hold.txt"; cat $EV/labels-hold.txt
echo "== labels-post.txt"; cat $EV/labels-post.txt
echo "== rings-hold.txt"; cat $EV/rings-hold.txt
echo "== bt.txt (head)"; head -12 $EV/bt.txt; echo "threads in bt: $(grep -c '^Thread ' $EV/bt.txt)"
echo "== gdb.out"; head -20 $EV/gdb.out
echo "== tasks.txt (first task)"; head -8 $EV/tasks.txt | cut -c1-200
echo "== dmesg.txt: $(wc -l < $EV/dmesg.txt) lines, UFW lines $(grep -c UFW $EV/dmesg.txt)"
echo "== owner of files not $(id -un): $(find $EV ! -user $(id -un) | wc -l)"
} >> $O
# kyty-snap on the same dummy
SN=$(KYTY_BLACKBOX_DIR=$TB ~/.local/bin/kyty-snap $DP $(grep -o 'label at 0x[0-9a-f]*' $W/dummy.out | awk '{print $3}') 2>> $O)
{
echo "== kyty-snap -> $SN"; cat $SN/blackbox.log
echo "== snap files"; ls -la $SN | awk '{print $5, $9}' | grep -v 'stack-'; echo "stack files: $(ls $SN/stack-*.bin 2>/dev/null | wc -l)"; du -sh $SN
echo "== snap labels"; cat $SN/labels-snap.txt
echo "== snap manifest"; cat $SN/manifest.txt
echo "== dummy after snap: $(grep -m1 State /proc/$DP/status | tr -s '\t ' ' '); task states: $(cat /proc/$DP/task/*/stat | awk '{s=$0; sub(/.*\) /,"",s); print substr(s,1,1)}' | sort | uniq -c | tr -s ' \n' ' ')"
} >> $O
# end: the dummy exits, the agent follows (test mode)
touch $TB/dummy.stop
for i in $(seq 1 50); do [ -d /proc/$DP ] || break; sleep 0.2; done
for i in $(seq 1 50); do pgrep -f "^/bin/bash $HOME/.local/bin/kyty-blackbox.sh" >/dev/null || break; sleep 0.2; done
echo "== end: dummy $( [ -d /proc/$DP ] && echo STILL RUNNING || echo gone), agent $(pgrep -f "^/bin/bash $HOME/.local/bin/kyty-blackbox.sh" >/dev/null && echo STILL RUNNING || echo gone), /dev/shm/kyty-bb: $(ls -A /dev/shm/kyty-bb | tr '\n' ' ')" >> $O
tail -3 $TB/agent.log >> $O
