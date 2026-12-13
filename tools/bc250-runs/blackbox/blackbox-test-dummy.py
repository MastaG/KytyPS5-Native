#!/usr/bin/env python3
# blackbox-test-dummy.py <blackbox dir> [threads] [deadline s]: stands in for kyty_emulator to test kyty-blackbox.sh and
# kyty-snap without a game. <threads> threads (80) block in futex waits (threading.Event.wait). Once
# /dev/shm/kyty-bb/armed-<pid> appears, the main thread plays the emulator's side of the protocol: event dir
# <pid>-1-<date>-<time>, manifest.txt (gpu_deadline_mono = now + <deadline s> (7.4), hold_ms = min(3000, 4000,
# deadline - now - 3500 ms), one label at a word of this process that holds 0x12345678), trigger-<pid> through a temp
# name and rename, done-<pid> polled every 10 ms for at most hold_ms, then trigger and done removed and one line
# printed. Sets its coredump_filter to 0x31 as the emulator does with KYTY_BLACKBOX_COREFILTER=1 (DUMMY_COREFILTER=0:
# leaves it). Then it stays alive (for kyty-snap) until <blackbox dir>/dummy.stop exists or 600 s pass.
import ctypes, os, sys, threading, time

bb = sys.argv[1]
nthr = int(sys.argv[2]) if len(sys.argv) > 2 else 80
deadline_s = float(sys.argv[3]) if len(sys.argv) > 3 else 7.4
R = '/dev/shm/kyty-bb'
pid = os.getpid()


def sns(v):
    return '%d.%09d' % (v // 10**9, v % 10**9)


def out(s):
    print('%s dummy %d: %s' % (time.strftime('%H:%M:%S'), pid, s), flush=True)


if os.environ.get('DUMMY_COREFILTER', '1') == '1':   # as the emulator with KYTY_BLACKBOX_COREFILTER=1
    with open('/proc/self/coredump_filter', 'w') as f:
        f.write('0x31')
evs = [threading.Event() for _ in range(nthr)]
for i, e in enumerate(evs):
    threading.Thread(target=e.wait, name='futex%d' % i, daemon=True).start()
label = (ctypes.c_uint32 * 16)()
label[0] = 0x12345678
addr = ctypes.addressof(label)
out('%d threads, label at 0x%x' % (nthr, addr))
t_end = time.monotonic() + 600
while not os.path.exists('%s/armed-%d' % (R, pid)):
    if time.monotonic() > t_end:
        sys.exit(1)
    time.sleep(0.05)
out('armed')
time.sleep(0.5)
mono = time.clock_gettime_ns(time.CLOCK_MONOTONIC)
boot = time.clock_gettime_ns(time.CLOCK_BOOTTIME)
deadline = mono + int(deadline_s * 1e9)
hold_ms = max(0, min(3000, 4000, (deadline - mono) // 10**6 - 3500))
ev = '%s/%d-1-%s' % (bb, pid, time.strftime('%Y%m%d-%H%M%S'))
os.makedirs(ev, exist_ok=True)
exe = os.readlink('/proc/self/exe')
lo = hi = None
for l in open('/proc/self/maps'):
    f = l.split()
    if len(f) >= 6 and f[5] == exe:
        a, b = (int(x, 16) for x in f[0].split('-'))
        lo = a if lo is None else min(lo, a)
        hi = b if hi is None else max(hi, b)
m = ['version=1', 'reason=test (blackbox-test-dummy.py)', 'pid=%d' % pid, 'mono=' + sns(mono), 'boottime=' + sns(boot),
     'build_id=0', 'exe_base=%x' % lo, 'title_code=0-0', 'module=python3 %x %x' % (lo, hi - lo),
     'label=%x 1 %x test label in the dummy' % (addr, label[0]), 'hang_dump=', 'wwatch=',
     'gpu_deadline_mono=' + sns(deadline), 'hold_end_mono=' + sns(mono + hold_ms * 10**6), 'hold_ms=%d' % hold_ms]
with open(ev + '/manifest.txt', 'w') as f:
    f.write('\n'.join(m) + '\n')
tmp = '%s/.trigger-%d.tmp' % (R, pid)
with open(tmp, 'w') as f:
    f.write(ev + '\n')
os.rename(tmp, '%s/trigger-%d' % (R, pid))
t0 = time.monotonic()
done = False
while (time.monotonic() - t0) * 1000 < hold_ms:
    if os.path.exists('%s/done-%d' % (R, pid)):
        done = True
        break
    time.sleep(0.01)
held = (time.monotonic() - t0) * 1000
for f in ('%s/trigger-%d' % (R, pid), '%s/done-%d' % (R, pid)):
    try:
        os.unlink(f)
    except FileNotFoundError:
        pass
out('held %.0f ms of %d, %s; deadline was %.0f ms after the trigger; event %s'
    % (held, hold_ms, 'done' if done else 'timed out', (deadline - mono) / 1e6, ev))
while time.monotonic() < t_end and not os.path.exists(bb + '/dummy.stop'):
    time.sleep(0.2)
out('exit')
