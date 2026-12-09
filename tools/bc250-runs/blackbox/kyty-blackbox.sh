#!/bin/bash
# kyty-blackbox.sh: the stall black box's agent (BC250/blackbox-design.md, step 1, B2). With KYTY_BLACKBOX=1 the emulator
# holds for up to hold_ms at a gfx stall, after its hang dump, if this agent has armed it. Inside the hold the agent
# captures the process (lane P: /proc per task, then one gdb batch) and the GPU (lane G: debugfs, ring pointers, the
# manifest's labels; no wave halt, no render or KFD fd), sends SIGCONT, releases the hold with done-<pid> by its end,
# then runs a post-release pass (lane G again, the wolv-hangwatch steps, dmesg of the run, the hang dump).
#
# Protocol (/dev/shm/kyty-bb, mode 0700): armed-<pid> while the agent watches that pid; the emulator writes its event
# dir's path into trigger-<pid>; the agent writes done-<pid>. End of the agent's capture, absolute:
#   min(trigger seen + hold_ms - 300 ms, gpu_deadline_mono - 3500 ms, hold_end_mono - 300 ms when the manifest has it).
# An event whose trigger the 20 ms poll never saw (hold_ms 0 or a few ms, or no trigger written) is found by its
# manifest in the emulator's event dir (from the emulator's environment) and gets the post-release pass only.
# Lane P ignores TERM, INT and HUP (its gdb is bounded by timeout -s KILL) and always ends with SIGCONT; the agent,
# when stopped during a hold, waits for lane P (at most 6 s), sends SIGCONT and writes done-<pid>.
#
# Start like the other loggers (it moves itself to SCHED_OTHER; SSH starts it in SCHED_IDLE):
#   nohup setsid ~/.local/bin/kyty-blackbox.sh >/dev/null 2>&1 &
# Stop: touch /dev/shm/kyty-bb/agent.stop (it removes its armed files, so no emulator holds after that).
# Agent log: <blackbox dir>/agent.log (1 MiB, one .old). Event log: <event dir>/blackbox.log (ms since the trigger).
# Test without a game: KYTY_BLACKBOX_TEST_PID=<pid> arms that pid instead of kyty_emulator and exits when it is gone;
# KYTY_BLACKBOX_NO_WAVES=1 leaves out the post pass's wave halt (umr halt_waves), e.g. while the desktop uses the GPU.
# Internal, as root through sudo -n: --lane-p, --lane-g, --post; --retention (also used by kyty-snap).
# Bounds: at most 5 event dirs and 10 GB under the blackbox dir, oldest removed first (after each event and at start;
# only dirs named <pid>-<n|snap>-<date>-<time>), and the same in the dir an event was written to when the emulator's
# KYTY_BLACKBOX_DIR differs from the agent's (a warning in agent.log); every capture step under timeout -s KILL within
# the time left; the agent waits for the hold lanes at most until their end + 10 s; run.log at most 64 MiB (the run's
# first 8 MiB and last 56 MiB when longer); /dev/shm/kyty-bb files of dead pids removed; per pass at most 32
# labels; 64 KiB per thread stack; a core only with >= 8 GB free, >= 1.2 s left and a coredump_filter without
# shared mappings (0x31, KYTY_BLACKBOX_COREFILTER=1; otherwise the guest memfd would be pulled in).
export LC_ALL=C
SELF=$(readlink -f "$0")
R=/dev/shm/kyty-bb
BB=${KYTY_BLACKBOX_DIR:-${XDG_DATA_HOME:-$HOME/.local/share}/KytyPS5-Native/logs/blackbox}
KEEP_DIRS=5; KEEP_BYTES=$((10 * 1000 * 1000 * 1000)); MAX_LABELS=32
enable -f /usr/lib/bash/sleep sleep 2>/dev/null   # builtin sleep: no fork per 20 ms poll

# Realtime in microseconds (bash builtin, no fork).
nowus() { local t=$EPOCHREALTIME; NOW=$(( 10#${t%.*} * 1000000 + 10#${t#*.} )); }
# "s.ns" (manifest) to microseconds.
sns_us() { local v=$1 s f; s=${v%%.*}; f=0; [[ $v == *.* ]] && { f=${v#*.}000000; f=${f:0:6}; }; echo $(( 10#$s * 1000000 + 10#$f )); }
us_s() { printf '%d.%06d' $(( $1 / 1000000 )) $(( $1 % 1000000 )); }
# Event log line: ms since the trigger was seen (T0, realtime us).
elog() { nowus; local d=$(( NOW - T0 )); printf '%7d.%d ms  %s\n' $(( d / 1000 )) $(( (d % 1000) / 100 )) "$*" >> "$EL"; }
alog() {
	local ts; printf -v ts '%(%F %T)T' -1; echo "$ts $*" >> "$AL"
	[ "$(stat -c %s "$AL" 2>/dev/null || echo 0)" -gt 1048576 ] && mv -f "$AL" "$AL.old"
}
# tmo <max s>: TMO = min(max, time left before END - 0.1 s), in seconds; fails when less than 50 ms are left.
tmo() { nowus; local l=$(( END - NOW - 100000 )) m=$(( $1 * 1000000 )); (( l < m )) && m=$l; (( m < 50000 )) && return 1; TMO=$(us_s $m); }
dri_dir() { local d; for d in /sys/kernel/debug/dri/[0-9]*; do [ -e "$d/amdgpu_ring_gfx_0.0.0" ] && { echo "$d"; return; }; done; echo /sys/kernel/debug/dri/1; }
stopped() { cat /proc/$1/task/*/stat 2>/dev/null | awk '{s = $0; sub(/.*\) /, "", s); if (s ~ /^[Tt]/) n++} END {print n + 0}'; }
# alive <pid>: running and not a zombie (reads /proc as any user, also for root's sudo; no fork).
alive() { local s; [ -n "$1" ] && read -r s < /proc/$1/stat 2>/dev/null || return 1; s=${s##*) }; [[ ${s:0:1} != Z ]]; }
own() { [ -n "$SUDO_UID" ] && chown -R "$SUDO_UID:$SUDO_GID" "$@" 2>/dev/null; }

# ---------------------------------------------------------------------------------------------------- lane P (root)
# --lane-p <event dir> <pid> <end us> <T0 us> [gdb limit us]
lane_p() {
	local ev=$1 p=$2 lim=${5:-0} f t left rc files=()
	END=$3; T0=$4; EL=$ev/blackbox.log
	# A TERM, INT or HUP (sudo relays them; pkill -f kyty-blackbox.sh reaches the sudo wrappers) must not end this
	# shell while gdb runs: gdb sits in timeout's own process group and would be killed later, with the tasks it had
	# stopped left in T and no SIGCONT after it. Ignored here; timeout -s KILL still bounds gdb, and the SIGCONT below
	# always runs after it. Only SIGKILL ends lane P early (the EXIT trap then cannot run either).
	trap '' TERM INT HUP
	trap 'kill -CONT '"$p"' 2>/dev/null' EXIT
	elog "lane P: start"
	# 1. no ptrace: per task comm, stat, wchan, syscall and kernel stack (one grep, file:line), then process files. Each
	# under timeout -s KILL within the time left (maps and smaps_rollup take mmap_lock).
	for t in /proc/$p/task/*; do files+=("$t/comm" "$t/stat" "$t/wchan" "$t/syscall" "$t/stack"); done
	tmo 1 && timeout -s KILL "$TMO" grep -H '' "${files[@]}" > "$ev/tasks.txt" 2> "$ev/tasks.err"
	[ -s "$ev/tasks.err" ] || rm -f "$ev/tasks.err"
	tmo 1 && timeout -s KILL "$TMO" cat /proc/$p/maps > "$ev/maps.txt" 2>&1
	tmo 1 && timeout -s KILL "$TMO" cat /proc/$p/smaps_rollup > "$ev/smaps_rollup.txt" 2>&1
	tmo 1 && timeout -s KILL "$TMO" cat /proc/$p/status > "$ev/status.txt" 2>&1
	if tmo 1; then
		timeout -s KILL "$TMO" ls -l /proc/$p/fd > "$ev/.fds.tmp" 2>&1
		{ echo "fd count $(grep -c '^l' "$ev/.fds.tmp")"; tail -n +2 "$ev/.fds.tmp"; } > "$ev/fds.txt"; rm -f "$ev/.fds.tmp"
	fi
	elog "lane P: /proc done, ${#files[@]} files for $(( ${#files[@]} / 5 )) tasks, maps $( [ -f "$ev/maps.txt" ] && wc -l < "$ev/maps.txt" || echo 'left out (time)') lines"
	# 2. one gdb batch, killed at END - 250 ms (or the caller's limit) at the latest.
	nowus; left=$(( END - NOW - 250000 )); (( lim > 0 && lim < left )) && left=$lim
	if (( left >= 500000 )); then
		cat > "$ev/.blackbox-gdb.py" <<'PY'
import gdb, os, time
ev = os.environ['BB_EV']; pid = int(os.environ['BB_PID'])
end = int(os.environ['BB_END']) / 1e6; t0 = int(os.environ['BB_T0']) / 1e6


def log(s):
    d = (time.time() - t0) * 1000
    with open(ev + '/blackbox.log', 'a') as f:
        f.write('%9.1f ms  lane P gdb: %s\n' % (d, s))


def left():
    return end - time.time()


def save(name, cmd):
    s = gdb.execute(cmd, to_string=True)
    with open(ev + '/' + name, 'w') as f:
        f.write(s)
    return len(s)


inf = gdb.selected_inferior()
threads = sorted(inf.threads(), key=lambda t: t.num)
log('attached, %d threads, %.0f ms left' % (len(threads), left() * 1000))
try:
    log('bt: %d bytes' % save('bt.txt', 'thread apply all bt 64'))
except Exception as e:
    log('bt failed: %s' % e)
if left() > 0.3:
    try:
        log('registers: %d bytes' % save('regs-cpu.txt', 'thread apply all info registers'))
    except Exception as e:
        log('registers failed: %s' % e)
maps = []
try:
    for l in open('/proc/%d/maps' % pid):
        a, b = l.split()[0].split('-')
        maps.append((int(a, 16), int(b, 16)))
except Exception:
    pass
idx, total, late, files = [], 0, 0, 0
for th in threads:
    if left() < 0.3:
        late += 1
        continue
    lwp = th.ptid[1]
    try:
        th.switch()
        sp = int(gdb.parse_and_eval('$sp')) & 0xffffffffffffffff
        top = next((b for a, b in maps if a <= sp < b), None)
        if top is None:
            idx.append('%d 0x%x not mapped' % (lwp, sp))
            continue
        # page by page up to 64 KiB or the end of the mapping, stopping at the first page that cannot be read (glibc's
        # MADV_GUARD_INSTALL guard of the next thread's stack lies inside the same mapping)
        buf, a, lim = bytearray(), sp, min(sp + 65536, top)
        while a < lim:
            n = min(lim, (a & ~0xfff) + 0x1000) - a
            try:
                buf += inf.read_memory(a, n).tobytes()
            except Exception:
                break
            a += n
        if not buf:
            idx.append('%d 0x%x not readable' % (lwp, sp))
            continue
        with open('%s/stack-%d.bin' % (ev, lwp), 'wb') as f:
            f.write(buf)
        idx.append('%d 0x%x %d' % (lwp, sp, len(buf)))
        total += len(buf)
        files += 1
    except Exception as e:
        idx.append('%d failed: %s' % (lwp, e))
with open(ev + '/stacks.txt', 'w') as f:
    f.write('# lwp sp bytes (stack-<lwp>.bin holds the bytes from sp up)\n' + '\n'.join(idx) + '\n')
log('stacks: %d files, %d bytes, %d threads left out for time' % (files, total, late))
st = os.statvfs(ev)
free = st.f_bavail * st.f_frsize
try:
    filt = int(open('/proc/%d/coredump_filter' % pid).read(), 16)
except Exception:
    filt = -1
# gdb follows the process's coredump_filter. Shared memory (bits 1, 3, 6) would pull in Kyty's guest memfd (up to
# about 12 GiB, faulted in): a core only when they are clear, i.e. with KYTY_BLACKBOX_COREFILTER=1 (0x31).
if filt < 0 or filt & 0x4a:
    log('core: left out, coredump_filter %s has shared mappings in it (KYTY_BLACKBOX_COREFILTER=1 sets 0x31)'
        % ('unreadable' if filt < 0 else '0x%x' % filt))
elif free >= 8e9 and left() >= 1.2:
    log('core: start, %.0f ms left, %.1f GB free' % (left() * 1000, free / 1e9))
    try:
        gdb.execute('generate-core-file %s/core' % ev, to_string=True)
        log('core: %d bytes, %.0f ms left' % (os.path.getsize(ev + '/core'), left() * 1000))
    except Exception as e:
        log('core failed: %s' % e)
else:
    log('core: left out (%.0f ms left, %.1f GB free; needs 1200 ms and 8 GB)' % (left() * 1000, free / 1e9))
gdb.execute('detach')
log('detached')
PY
		elog "lane P: gdb start, limit $(( left / 1000 )) ms"
		BB_EV=$ev BB_PID=$p BB_END=$(( NOW + left )) BB_T0=$T0 timeout -s KILL "$(us_s $left)" \
			gdb -nx -batch -iex 'set debuginfod enabled off' -iex 'set pagination off' -iex 'set confirm off' -iex 'set width 0' \
			-ex 'handle SIGSEGV SIGTRAP SIGBUS SIGUSR1 SIGUSR2 nostop noprint pass' -p "$p" -x "$ev/.blackbox-gdb.py" > "$ev/gdb.out" 2>&1
		rc=$?
		elog "lane P: gdb exit $rc$( [ $rc = 137 ] && echo ' (killed at its time limit)')"
		rm -f "$ev/.blackbox-gdb.py"
	else
		elog "lane P: gdb left out, $(( left / 1000 )) ms left (needs 500)"
	fi
	elog "lane P: before SIGCONT: stopped tasks $(stopped "$p")"
	kill -CONT "$p" 2>/dev/null
	elog "lane P: SIGCONT sent; $(grep -m1 '^State' /proc/$p/status 2>/dev/null | tr -s '\t ' ' '), stopped tasks $(stopped "$p")"
	own "$ev"
	: > "$ev/.laneP.end"
}

# ---------------------------------------------------------------------------------------------------- lane G (root)
# --lane-g <event dir> <pid> <end us> <T0 us> <pass name>: no wave halt, no render or KFD fd; reads only.
rr() {   # CP registers through amdgpu_regs, as kyty-hang-extern.sh reads them; each read within the time left (tmo, END)
	local r D=$1
	for r in GRBM_STATUS:2004 GRBM_STATUS2:2002 CP_STAT:21a0 CP_BUSY_STAT:219f CP_STALLED_STAT1:219d CP_STALLED_STAT2:219e CP_STALLED_STAT3:219c CP_CPF_STALLED_STAT1:2089 CP_RB0_RPTR:21c0 CP_IB1_BASE_LO:c0cc CP_IB1_BASE_HI:c0cd CP_IB1_BUFSZ:c0ce CP_IB2_BASE_LO:c0cf CP_IB2_BASE_HI:c0d0 CP_IB2_BUFSZ:c0d1 CP_ME_HEADER_DUMP:21a1 CP_ME_HEADER_DUMP:21a1 CP_ME_HEADER_DUMP:21a1 CP_ME_HEADER_DUMP:21a1 CP_PFP_HEADER_DUMP:21a2 CP_PFP_HEADER_DUMP:21a2 CP_PFP_HEADER_DUMP:21a2 CP_PFP_HEADER_DUMP:21a2; do
		tmo 1 || { echo "(the rest left out: no time left)"; break; }
		echo "${r%:*}$(timeout -s KILL "$TMO" dd if=$D/amdgpu_regs bs=4 skip=$((0x${r#*:})) count=1 2>/dev/null | od -An -tx4)"
	done
}
lane_g() {
	local ev=$1 p=$2 pass=$5 D r n=0 late=0 a ex cu what v tmp line
	END=$3; T0=$4; EL=$ev/blackbox.log; local s=-$pass
	D=$(dri_dir); tmp=$ev/.umr$s.tmp
	elog "lane G $pass: start"
	tmo 3 && timeout -s KILL "$TMO" cat /sys/kernel/debug/kfd/hqds > "$ev/hqds$s.txt" 2>&1
	tmo 3 && timeout -s KILL "$TMO" cat /sys/kernel/debug/kfd/mqds > "$ev/mqds$s.txt" 2>&1
	tmo 2 && timeout -s KILL "$TMO" cat "$D/amdgpu_fence_info" > "$ev/fence$s.txt" 2>&1
	elog "lane G $pass: hqds, mqds, fences"
	if tmo 2; then
		for r in "$D"/amdgpu_ring_gfx_0.0.0 "$D"/amdgpu_ring_comp_*; do
			tmo 1 || { echo "(the rest left out: no time left)"; break; }
			[ -e "$r" ] && echo "${r##*/amdgpu_ring_} rptr wptr wptr(driver):$(timeout -s KILL "$TMO" head -c 12 "$r" 2>/dev/null | od -An -tx4)"
		done > "$ev/rings$s.txt"
		{ date +%T.%N; rr "$D"; } > "$ev/regs$s.txt" 2>&1
		elog "lane G $pass: ring pointers, CP registers"
	fi
	# Each label= line of the manifest: the 4 bytes the CPU sees (/proc/<pid>/mem), the 4 bytes the GPU would read
	# through VMID 8 (KFD) and VMID 1 (gfx), and the VMID 8 page-table walk (kyty-stall-labels.py's reads).
	while IFS= read -r line; do
		[[ $line == label=* ]] || continue
		n=$(( n + 1 )); (( n > MAX_LABELS )) && { late=$(( late + 1 )); continue; }
		read -r a ex cu what <<< "${line#label=}"; a=${a#0x}
		[[ $a =~ ^[0-9a-fA-F]{1,16}$ ]] || { echo "== bad label line: $line"; continue; }
		tmo 1 || { late=$(( late + 1 )); continue; }
		echo "== label 0x$a expected $ex, emulator read $cu ($what)"
		v=$(timeout -s KILL "$TMO" dd if=/proc/$p/mem bs=4 iflag=skip_bytes,count_bytes skip=$((16#$a)) count=4 2>/dev/null | od -An -tx4)
		echo "  CPU:        ${v:- not readable}"
		for v in 8 1; do
			tmo 1 || break
			timeout -s KILL "$TMO" umr -vr "$v@$a" 4 > "$tmp" 2>/dev/null
			if [ "$(stat -c %s "$tmp")" -lt 4 ] || [ "$(head -c 1 "$tmp")" = "[" ]; then
				echo "  GPU vmid $v: no value ($(head -c 100 "$tmp" | tr -d '\n' | tr -c '[:print:]' '.'))"
			else
				echo "  GPU vmid $v:$(od -An -tx4 -N4 "$tmp")"
			fi
		done
		tmo 1 && timeout -s KILL "$TMO" umr -vm "8@$a" 1 2>&1 | grep -E 'PTE|PDE' | tail -n 2 | sed 's/^/  vmid 8 walk: /' | cut -c1-200
	done < "$ev/manifest.txt" > "$ev/labels$s.txt" 2>&1
	rm -f "$tmp"
	elog "lane G $pass: labels: $(( n - late )) read, $late left out (time or the limit of $MAX_LABELS)"
	own "$ev"
	: > "$ev/.laneG$s.end"
}

# ---------------------------------------------------------------------------------------------- post-release (root)
# --post <event dir> <pid> <start ticks> <title log> <T0 us> [nowaves]
post() {
	local ev=$1 p=$2 st=$3 tlog=$4 hd ww k v D n pc a f i=0 since
	T0=$5; EL=$ev/blackbox.log
	while IFS='=' read -r k v; do case $k in hang_dump) hd=$v ;; wwatch) ww=$v ;; esac; done < "$ev/manifest.txt"
	elog "post: start, emulator $( [ -d /proc/$p ] && echo "still there ($(grep -m1 '^State' /proc/$p/status | tr -s '\t ' ' '))" || echo gone)"
	nowus; ( lane_g "$ev" "$p" $(( NOW + 20000000 )) "$T0" post )
	# wolv-hangwatch.sh's steps, into this event dir
	if [ "$6" = nowaves ]; then
		: > "$ev/waves.txt"; elog "post: waves left out (KYTY_BLACKBOX_NO_WAVES=1)"
	else
		timeout 30 umr -O bits,halt_waves,no_disasm -wa gfx_0.0.0 > "$ev/waves.txt" 2>&1
		elog "post: waves read (umr -wa, halt_waves)"
	fi
	for r in mmGRBM_STATUS mmGRBM_STATUS2 mmGRBM_STATUS_SE0 mmGRBM_STATUS_SE1 mmCP_STAT mmCP_BUSY_STAT mmCP_STALLED_STAT1 mmCP_STALLED_STAT2 mmCP_STALLED_STAT3; do
		timeout 5 umr -r "*.*.$r" 2>&1 | head -1
	done > "$ev/regs-umr.txt"
	paste -d' ' <(grep -ao "ixSQ_WAVE_PC_HI: [0-9a-f]\{8\}" "$ev/waves.txt" | awk '{print $2}') <(grep -ao "ixSQ_WAVE_PC_LO: [0-9a-f]\{8\}" "$ev/waves.txt" | awk '{print $2}') \
		<(grep -ao "ixSQ_WAVE_STATUS: [0-9a-f]\{8\}" "$ev/waves.txt" | awk '{print $2}') <(grep -ao "ixSQ_WAVE_INST_DW0: [0-9a-f]\{8\}" "$ev/waves.txt" | awk '{print $2}') \
		<(grep -ao "ixSQ_WAVE_EXEC_LO: [0-9a-f]\{8\}" "$ev/waves.txt" | awk '{print $2}') > "$ev/waves.tsv"
	awk 'NF{print $1 $2}' "$ev/waves.tsv" | sort | uniq -c | sort -rn > "$ev/pcs.txt"
	if [ -d /proc/$p ]; then
		for pc in $(awk '{print $2}' "$ev/pcs.txt" | head -24); do a=$(( (16#$pc & ~3) - 4096 ))
			timeout 2 dd if=/proc/$p/mem of="$ev/code-$pc.bin" bs=4 skip=$((a / 4)) count=1280 2>/dev/null; done
	fi
	elog "post: CP registers (umr), $(wc -l < "$ev/pcs.txt") distinct wave PCs"
	for f in /sys/class/drm/card*/device/devcoredump/data /sys/class/devcoredump/devcd*/data; do
		[ -e "$f" ] || continue; i=$(( i + 1 )); timeout 10 head -c 67108864 "$f" > "$ev/devcoredump-$i.txt" 2>/dev/null
	done
	# dmesg since the run's start (the emulator's start time - 1 s), UFW lines dropped; KFD lines kept.
	since=$(( st / 100 - 1 ))
	dmesg 2>/dev/null | awk -v s="$since" '{t = substr($0, 2, index($0, "]") - 2) + 0} t >= s' | grep -av '\[UFW ' > "$ev/dmesg.txt"
	elog "post: devcoredump files $i, dmesg since uptime $since: $(wc -l < "$ev/dmesg.txt") lines, $(grep -ac 'Failed to create signal event notification slot' "$ev/dmesg.txt") 'Failed to create signal event notification slot'"
	if [ -n "$hd" ] && [ -d "$hd" ]; then cp -r "$hd" "$ev/dump" 2>/dev/null; elog "post: hang dump $hd copied ($(du -sh "$ev/dump" 2>/dev/null | cut -f1))"; fi
	[ -n "$ww" ] && [ -f "$ww" ] && cp -p "$ww" "$ev/" 2>/dev/null
	# run.log: the title log from its last "== " header (this run). The stall, the hang dump's lines and the exit are at
	# its end, so a run over 64 MiB keeps its first 8 MiB and its last 56 MiB, with a marker line between them.
	if [ -n "$tlog" ] && [ -f "$tlog" ]; then
		local off sz len
		off=$(timeout -s KILL 60 grep -ab '^== ' "$tlog" | tail -1 | cut -d: -f1); [[ $off =~ ^[0-9]+$ ]] || off=0
		sz=$(stat -c %s "$tlog"); len=$(( sz - off ))
		if (( len <= 67108864 )); then
			tail -c +$(( off + 1 )) "$tlog" | head -c 67108864 > "$ev/run.log"
		else
			{ tail -c +$(( off + 1 )) "$tlog" | head -c 8388608
			  printf '\n-- kyty-blackbox: %d bytes of this run left out here (run.log keeps its first 8 MiB and its last 56 MiB) --\n' $(( len - 67108864 ))
			  tail -c 58720256 "$tlog"; } > "$ev/run.log"
		fi
	fi
	elog "post: end, event dir $(du -sh "$ev" | cut -f1)"
	own "$ev"
}

# --------------------------------------------------------------------------------------------------- agent (user)
retention() {   # [dir]: the event dirs in dir ($BB by default)
	local d dirs=() total top=${1:-$BB}
	[[ $top == /?* ]] || return
	for d in $(ls -1dtr "$top"/*/ 2>/dev/null); do
		d=${d%/}; [[ ${d##*/} =~ ^[0-9]+-([0-9]+|snap)-[0-9]{8}-[0-9]{6}$ ]] && dirs+=("$d")
	done
	while (( ${#dirs[@]} > 1 )); do
		total=$(du -sc --block-size=1 "${dirs[@]}" 2>/dev/null | tail -1 | cut -f1)   # disk use (cores are sparse)
		(( ${#dirs[@]} <= KEEP_DIRS && total <= KEEP_BYTES )) && break
		[ "${dirs[0]}" = "$CUR" ] && break
		sudo -n rm -rf -- "${dirs[0]}" && [ -n "$AL" ] && alog "retention: removed ${dirs[0]}"
		dirs=("${dirs[@]:1}")
	done
}
cleanup_shm() {   # files of dead pids: armed-, trigger-, done- and temp names ending in -<pid>[.ext]
	local f b
	for f in "$R"/* "$R"/.[!.]*; do
		[ -e "$f" ] || continue; b=${f##*/}
		[[ $b =~ -([0-9]+)(\.[A-Za-z0-9]+)*$ ]] || continue
		[ -d /proc/${BASH_REMATCH[1]} ] || { rm -f -- "$f"; alog "removed stale $b"; }
	done
}
get_off() {   # OFF = realtime - CLOCK_MONOTONIC, in us (one python call, both clocks read together)
	OFF=$(python3 -c 'import time; print(time.time_ns() // 1000 - time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000)'); nowus; OFF_AT=$NOW
}
# The emulator's event dir, from its environment as nativeBlackbox.cpp computes it: KYTY_BLACKBOX_DIR, else
# XDG_DATA_HOME (or HOME/.local/share) + /KytyPS5-Native/logs/blackbox; trailing slashes dropped. Builtins only.
emu_dir() {
	local k v d= x= h=
	while IFS='=' read -r -d '' k v; do
		case $k in KYTY_BLACKBOX_DIR) d=$v ;; XDG_DATA_HOME) x=$v ;; HOME) h=$v ;; esac
	done < /proc/$1/environ 2>/dev/null
	[ -n "$d" ] || d=${x:-${h:-.}/.local/share}/KytyPS5-Native/logs/blackbox
	while [[ ${#d} -gt 1 && $d == */ ]]; do d=${d%/}; done
	EMUDIR=$d
}
arm() {
	local p=$1 s l
	: > "$R/armed-$p"; ARMED[$p]=1
	read -r s < /proc/$p/stat; s=${s##*) }; set -- $s; START[$p]=${20}
	l=$(readlink /proc/$p/fd/1 2>/dev/null); [[ $l == *.log ]] && TLOG[$p]=$l || TLOG[$p]=
	emu_dir "$p"; EVDIR[$p]=$EMUDIR
	alog "armed $p ($(tr -d '\0' < /proc/$p/comm 2>/dev/null)), start ticks ${START[$p]}, log ${TLOG[$p]:-none}, event dir ${EVDIR[$p]}, env: $(tr '\0' '\n' < /proc/$p/environ 2>/dev/null | grep -E '^KYTY_(BLACKBOX|NATIVE_GPU_WATCH_HOOK|NATIVE_GPU_WWATCH)' | tr '\n' ' ')"
	[ "${EVDIR[$p]}" != "$BB" ] && alog "warning: pid $p writes its events to ${EVDIR[$p]}, not to the agent's $BB (KYTY_BLACKBOX_DIR differs); retention runs there too after each of its events"
	pgrep -f wolv-hangwatch.sh >/dev/null && alog "warning: wolv-hangwatch.sh runs; it halts waves at the stall line, which falls inside the hold"
}
unarm() {
	scan_missed "$1" 1                              # an event of its last moments whose trigger was never seen
	rm -f -- "$R/armed-$1" "$R/trigger-$1" "$R/done-$1"; unset "ARMED[$1]" "EVDIR[$1]"; alog "disarmed $1 (gone)"
}
# The post-release pass, retention (the agent's dir and the dir the event is in) and the end of an event.
finish_event() {
	local p=$1 ev=$2
	sudo -n "$SELF" --post "$ev" "$p" "${START[$p]:-0}" "${TLOG[$p]}" "$T0" "$( [ "$KYTY_BLACKBOX_NO_WAVES" = 1 ] && echo nowaves)"
	rm -f "$ev/.laneG-post.end"
	[ -e "$R/trigger-$p" ] || rm -f "$R/done-$p"   # a done the emulator never consumed must not release a later event
	retention
	[ "${ev%/*}" != "$BB" ] && retention "${ev%/*}"
	alog "event $ev finished ($(du -sh "$ev" | cut -f1))"
	CUR=; CURP=
}
# An event dir <pid>-<n>-<date>-<time> with a manifest but no blackbox.log was never handled: its trigger came and
# went inside one 20 ms poll (hold_ms 0 or a few ms) or was never written. While the pid lives, it counts as missed
# once no trigger-<pid> is there and it has been seen for 1 s (the emulator writes the manifest before the trigger);
# once the pid is gone ($2 = 1), at once. Missed events get the post-release pass only. SEEN holds at most the
# emulator's 4 events per armed pid; entries go when handled.
scan_missed() {
	local p=$1 gone=${2:-0} m d
	[ -n "${EVDIR[$p]}" ] || return
	for m in "${EVDIR[$p]}/$p"-[0-9]*-*/manifest.txt; do
		[ -f "$m" ] || continue
		d=${m%/manifest.txt}
		{ [ -e "$d/blackbox.log" ] || [ "$d" = "${LAST[$p]}" ]; } && { unset "SEEN[$d]"; continue; }
		if [ "$gone" != 1 ]; then
			[ -e "$R/trigger-$p" ] && continue
			nowus; [ -n "${SEEN[$d]}" ] || { SEEN[$d]=$NOW; continue; }
			(( NOW - SEEN[$d] >= 1000000 )) || continue
		fi
		unset "SEEN[$d]"
		missed "$p" "$d"
	done
}
missed() {
	local p=$1 ev=$2 k v hold=? dl=?
	nowus; T0=$NOW; LAST[$p]=$ev; CUR=$ev; CURP=$p; EL=$ev/blackbox.log
	while IFS='=' read -r k v; do case $k in hold_ms) hold=$v ;; gpu_deadline_mono) dl=$v ;; esac; done < "$ev/manifest.txt"
	elog "event found without its trigger (hold_ms $hold, gpu_deadline_mono $dl): the hold ended before the agent's 20 ms poll saw trigger-$p, or no trigger was written; no hold lanes, post-release pass only; process $( [ -d /proc/$p ] && echo there || echo gone)"
	alog "missed trigger $p -> $ev (hold_ms $hold): post-release pass only"
	finish_event "$p" "$ev"
}
capture() {
	local p=$1 ev k v hold=0 dl= he= why= mono0= ms e2 st
	nowus; T0=$NOW
	read -r ev < "$R/trigger-$p" || [ -n "$ev" ] || return
	[ "$ev" = "${LAST[$p]}" ] && return            # this trigger was handled; the emulator has not removed it yet
	LAST[$p]=$ev
	if [ ! -f "$ev/manifest.txt" ] || [[ $ev != /* ]]; then
		alog "trigger-$p names '$ev' with no manifest: released at once"; : > "$R/done-$p"; return
	fi
	CUR=$ev; CURP=$p; EL=$ev/blackbox.log
	while IFS='=' read -r k v; do
		case $k in hold_ms) hold=$v ;; gpu_deadline_mono) dl=$v ;; hold_end_mono) he=$v ;; reason) why=$v ;; mono) mono0=$v ;; esac
	done < "$ev/manifest.txt"
	[[ $hold =~ ^[0-9]+$ ]] || hold=0
	ms=$(( T0 - OFF ))                               # CLOCK_MONOTONIC when the trigger was seen
	END=$(( ms + hold * 1000 - 300000 ))
	if [[ $dl =~ ^[0-9]+(\.[0-9]+)?$ ]]; then e2=$(( $(sns_us "$dl") - 3500000 )); (( e2 < END )) && END=$e2; fi
	# hold_end_mono (newer emulators): when the emulator stops waiting; the writes before the trigger came out of the hold
	if [[ $he =~ ^[0-9]+(\.[0-9]+)?$ ]]; then e2=$(( $(sns_us "$he") - 300000 )); (( e2 < END )) && END=$e2; fi
	END=$(( END + OFF ))                             # back to realtime
	elog "trigger seen for pid $p: reason '$why', hold_ms $hold, gpu_deadline_mono $dl, hold_end_mono ${he:-none}, manifest written $( [[ $mono0 =~ ^[0-9]+(\.[0-9]+)?$ ]] && echo $(( (ms - $(sns_us "$mono0")) / 1000 )) || echo ?) ms before; end in $(( (END - T0) / 1000 )) ms"
	alog "trigger $p -> $ev (hold_ms $hold, end in $(( (END - T0) / 1000 )) ms)"
	[ "${ev%/*}" != "$BB" ] && alog "warning: event dir ${ev%/*} is not the agent's $BB (the emulator's KYTY_BLACKBOX_DIR differs); retention runs there too"
	nowus
	LP=; LG=
	if (( END - NOW >= 300000 )) && [ -d /proc/$p ]; then
		ATTACHED=$p
		sudo -n "$SELF" --lane-p "$ev" "$p" "$END" "$T0" & LP=$!
		sudo -n "$SELF" --lane-g "$ev" "$p" "$END" "$T0" hold & LG=$!
		while :; do
			nowus; (( NOW >= END )) && break
			[ -e "$ev/.laneP.end" ] && [ -e "$ev/.laneG-hold.end" ] && break
			sleep 0.01
		done
		elog "lanes: P $( [ -e "$ev/.laneP.end" ] && echo finished || echo 'still running at the end') , G $( [ -e "$ev/.laneG-hold.end" ] && echo finished || echo 'still running at the end')"
	else
		elog "hold lanes left out: $(( (END - NOW) / 1000 )) ms left (needs 300), process $( [ -d /proc/$p ] && echo there || echo gone)"
	fi
	kill -CONT "$p" 2>/dev/null
	st=$(grep -m1 '^State' /proc/$p/status 2>/dev/null | tr -s '\t ' ' ')
	read -r v < "$R/trigger-$p" 2>/dev/null
	nowus
	if [ "$v" = "$ev" ]; then
		: > "$R/done-$p"; elog "done-$p written, $(( (END - NOW) / 1000 )) ms before the end; ${st:-process gone}"
	else
		elog "trigger-$p gone before done (the emulator stopped holding); done not written; ${st:-process gone}"
	fi
	ATTACHED=
	# The lanes, waited for at most until END + 10 s (a read stuck in D state must not stop the agent: no post pass, no
	# arming); a lane still running then is logged and left (lane P sends its own SIGCONT when its gdb ends).
	while alive "$LP" || alive "$LG"; do
		nowus; (( NOW >= END + 10000000 )) && break
		sleep 0.02
	done
	if alive "$LP" || alive "$LG"; then
		elog "lanes still running 10 s after the end, left running: $(alive "$LP" && echo "P (sudo pid $LP)") $(alive "$LG" && echo "G (sudo pid $LG)")"
		alog "warning: event $ev: hold lanes still running 10 s after their end: $(alive "$LP" && echo P) $(alive "$LG" && echo G)"
		kill -CONT "$p" 2>/dev/null
	else
		wait $LP $LG 2>/dev/null
	fi
	LP=; LG=
	rm -f "$ev/.laneP.end" "$ev/.laneG-hold.end"
	finish_event "$p" "$ev"
}
on_exit() {
	local p v
	# Stopped during a hold: lane P ignores the TERM and ends its gdb by its own limit, then sends SIGCONT; wait for
	# it (at most 6 s: its limit is the hold, 4 s at most), so the SIGCONT here comes after gdb, not before.
	if alive "$LP"; then
		nowus; local until=$(( NOW + 6000000 ))
		while alive "$LP"; do nowus; (( NOW >= until )) && break; sleep 0.02; done
	fi
	[ -n "$ATTACHED" ] && { kill -CONT "$ATTACHED" 2>/dev/null || sudo -n kill -CONT "$ATTACHED"; }
	# Release the hold now instead of letting the emulator wait out hold_ms.
	if [ -n "$CUR" ] && [ -n "$CURP" ] && read -r v < "$R/trigger-$CURP" 2>/dev/null && [ "$v" = "$CUR" ]; then
		: > "$R/done-$CURP"; alog "agent stopped during event $CUR: done-$CURP written"
	fi
	for p in "${!ARMED[@]}"; do rm -f -- "$R/armed-$p"; done
	alog "agent $$ stopped"
}
agent() {
	local i=0 p pids
	chrt -o -p 0 $$ 2>/dev/null || sudo -n chrt -o -p 0 $$ 2>/dev/null
	mkdir -p "$R" "$BB" || exit 1; chmod 0700 "$R"
	[ -O "$R" ] || { echo "$R is not owned by $(id -un)" >&2; exit 1; }
	AL=$BB/agent.log
	exec 8> "$R/agent.lock"; flock -n 8 || { echo "another kyty-blackbox.sh agent runs" >&2; exit 1; }
	rm -f "$R/agent.stop"
	declare -gA ARMED=() START=() TLOG=() LAST=() EVDIR=() SEEN=()
	ATTACHED=; CUR=; CURP=; LP=; LG=
	trap on_exit EXIT; trap 'exit 1' INT TERM HUP
	alog "agent $$ started ($(chrt -p $$ | head -1 | sed 's/.*: //')), dir $BB${KYTY_BLACKBOX_TEST_PID:+, test pid $KYTY_BLACKBOX_TEST_PID}"
	cleanup_shm; retention; get_off
	while [ ! -e "$R/agent.stop" ]; do
		if (( i % 25 == 0 )); then                  # every 0.5 s: new and gone emulators
			if [ -n "$KYTY_BLACKBOX_TEST_PID" ]; then pids=$KYTY_BLACKBOX_TEST_PID; [ -d /proc/$pids ] || pids=
			else pids=$(pgrep -x kyty_emulator); fi
			for p in $pids; do [ -n "${ARMED[$p]}" ] || arm "$p"; done
			for p in "${!ARMED[@]}"; do if [ -d /proc/$p ]; then scan_missed "$p"; else unarm "$p"; fi; done
			[ -n "$KYTY_BLACKBOX_TEST_PID" ] && [ -z "$pids" ] && break
			nowus; (( NOW - OFF_AT > 10000000 )) && get_off
		fi
		for p in "${!ARMED[@]}"; do [ -e "$R/trigger-$p" ] && capture "$p"; done
		i=$(( i + 1 )); sleep 0.02
	done
}

case "$1" in
--lane-p) shift; lane_p "$@" ;;
--lane-g) shift; lane_g "$@" ;;
--post) shift; post "$@" ;;
--retention) retention ;;
"") agent ;;
*) echo "usage: kyty-blackbox.sh (agent; see the header)" >&2; exit 2 ;;
esac
