#!/bin/bash
# blackbox-dryrun.sh [runs]: black box dry run (BC250/blackbox-design.md, "what must be measured", point 3).
# Saros from an empty save, env + KYTY_BLACKBOX=1 + KYTY_BLACKBOX_COREFILTER=1, agent kyty-blackbox.sh armed,
# wolv-hangwatch stopped (it would halt waves inside a hold). At 30 s after the emulator starts: kyty-snap by hand,
# with MemAvailable/Dirty/Writeback sampled every 100 ms. Then the run continues to 100 s with Cross presses as in
# stall-series8 so flips can be compared before/after. The user's save is backed up and set aside first and
# restored at the end; env backup env/PPSA07631.bak-blackbox. Progress in /tmp/bbdry.out.
RUNS=${1:-3}; FIRST=${2:-1}
E=~/.config/KytyPS5-Native/env/PPSA07631; O=/tmp/bbdry.out; L=~/.local/share/KytyPS5-Native/logs
D=~/.local/share/KytyPS5-Native/data/_SaveData; S=$D/PPSA07631; T=$L/PPSA07631.log
BK=~/.local/share/KytyPS5-Native/save-backups; TS=$(date +%Y%m%d-%H%M)
pgrep -x kyty_emulator >/dev/null && { echo "running, nothing changed" > $O; exit 1; }
: > $O
if [ -n "$(ls -A $S)" ]; then
  cp -a $S $BK/PPSA07631-$TS-user-before-bbdry || { echo "save backup failed, nothing changed" >> $O; exit 1; }
  mv $S $S.user-aside-$TS && mkdir $S
  echo "user save backed up to $BK/PPSA07631-$TS-user-before-bbdry and set aside as $S.user-aside-$TS" >> $O
fi
cp -p $E $E.bak-blackbox
grep -v "^KYTY_BLACKBOX" $E.bak-blackbox > /tmp/bbdry-base.env
rm -f /dev/shm/kyty-bb/agent.stop
nohup setsid ~/.local/bin/kyty-blackbox.sh > /tmp/bbdry-agent.out 2>&1 &
~/.local/bin/series-steam.sh down >> $O
for i in $(seq $FIRST $((FIRST + RUNS - 1))); do
  tag=bbdry$i
  cp /tmp/bbdry-base.env $E; printf 'KYTY_BLACKBOX=1\nKYTY_BLACKBOX_COREFILTER=1\n' >> $E
  [ -n "$(ls -A $S)" ] && mv $S /tmp/saros-testsave-$tag-$TS && mkdir $S
  echo "$(date +%T) $tag" >> $O
  A=$L/avlines-saros-$tag.txt; : > $A
  nohup setsid bash -c "tail -n0 -F $T 2>/dev/null | grep --line-buffered -aE 'AvPlayer video started|native watch: amdgpu|gfx stall|exit=|black box|blackbox' | while IFS= read -r l; do echo \"\$(cut -d' ' -f1 /proc/uptime) \$l\"; done >> $A" >/dev/null 2>&1 &
  avw=$!
  HOLD_X=0 SERIES_STEAM_DOWN=1 ~/.local/bin/saros-memtest.sh $tag 100 >> /tmp/bbdry.log 2>&1 &
  mt=$!
  P=
  for k in $(seq 1 120); do P=$(pgrep -x kyty_emulator | head -1); [ -n "$P" ] && break; sleep 1; done
  sleep 3; pkill -f wolv-hangwatch.sh && echo "  wolv-hangwatch stopped" >> $O
  for k in $(seq 1 60); do [ -n "$P" ] && [ -d /proc/$P ] && [ $(( $(date +%s) - $(stat -c %Y /proc/$P) )) -ge 30 ] && break; sleep 1; done
  echo "  pid $P armed: $(ls /dev/shm/kyty-bb/ 2>/dev/null | grep -c "armed-$P") coredump_filter $(cat /proc/$P/coredump_filter 2>/dev/null)" >> $O
  M=$L/bbdry-mem-$tag.txt; : > $M
  ( while :; do echo "$(cut -d' ' -f1 /proc/uptime) $(grep -E '^(MemAvailable|Dirty|Writeback):' /proc/meminfo | awk '{printf "%s %s ", $1, $2}')" >> $M; sleep 0.1; done ) &
  smp=$!
  u0=$(cut -d' ' -f1 /proc/uptime); echo "  snap start uptime $u0" >> $O
  t0=$(date +%s%N)
  EV=$(~/.local/bin/kyty-snap $P 2>>$O | tail -1)
  t1=$(date +%s%N)
  sleep 1; kill $smp
  echo "  snap $(( (t1 - t0) / 1000000 )) ms -> $EV" >> $O
  echo "  after snap: tasks in T $(cat /proc/$P/task/*/stat 2>/dev/null | awk '{print $3}' | grep -c T), $(grep -E '^(State|SigPnd|ShdPnd|TracerPid)' /proc/$P/status | tr '\n' ' ')" >> $O
  [ -n "$EV" ] && [ -d "$EV" ] && echo "  event dir $(du -sh --apparent-size $EV | cut -f1) apparent, $(du -sh $EV | cut -f1) on disk; core $(ls -la $EV/core* 2>/dev/null | awk '{print $5}')" >> $O
  if ! grep -aq "AvPlayer video started" $A; then
    for p in 1 2 3 4; do
      starts=$(grep -ac "AvPlayer video started" $A)
      sudo python3 ~/.local/bin/kyty-hold-x.py 2.5 0.5 1 >/dev/null 2>&1
      echo "  $(date +%T) cross $p" >> $O
      for k in $(seq 1 7); do [ $(grep -ac "AvPlayer video started" $A) -gt $starts ] && break; sleep 2; done
      [ $(grep -ac "AvPlayer video started" $A) -gt $starts ] && break
      grep -aqE "gfx stall: oldest|exit=" $A && break
    done
  fi
  wait $mt
  kill -- -$avw 2>/dev/null; pkill -f "tail -n0 -F $T" 2>/dev/null
  tail -2 $L/memtest-$tag.txt | head -1 >> $O
  grep -aE "gfx stall: oldest|exit=|black box: (held|no agent)" $A | cut -c1-300 >> $O
  if grep -aq "gfx stall: oldest" $A; then echo "STALL in $tag (pid $P): series stopped" >> $O; break; fi
  grep -q "STOPPED\|not in" $L/memtest-$tag.txt && { echo "series stopped after $tag" >> $O; break; }
  for k in $(seq 1 60); do pgrep -x kyty_emulator >/dev/null || break; sleep 2; done
done
for k in $(seq 1 30); do pgrep -x kyty_emulator >/dev/null || break; sleep 2; done
touch /dev/shm/kyty-bb/agent.stop
if ! pgrep -x kyty_emulator >/dev/null; then
  cp -p $E.bak-blackbox $E; echo "env restored" >> $O
  [ -n "$(ls -A $S)" ] && mv $S /tmp/saros-testsave-last-$TS && mkdir $S
  A2=$(ls -d $S.user-aside-$TS 2>/dev/null)
  if [ -n "$A2" ] && [ -z "$(ls -A $S)" ]; then rmdir $S && mv $A2 $S && echo "user save restored" >> $O; fi
else
  echo "emulator still running: env and save NOT restored (env backup $E.bak-blackbox, save $S.user-aside-$TS)" >> $O
fi
~/.local/bin/series-steam.sh up >> $O
echo finished >> $O
