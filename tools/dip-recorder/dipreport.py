#!/usr/bin/env python3
"""Reads the files of KYTY_DIP_RECORDER=1 (src/common/dipRecorder.h): for each dip, what was different from the calm
frames of the same recording.

  dipreport.py FILE...            one report per file
  dipreport.py --events A B FILE  every event of that stretch, in ms from the trigger (e.g. -200 50)
"""
import collections
import struct
import sys

KINDS = {1: "Flip", 2: "GemWait", 3: "GemHold", 4: "Block", 5: "GuestWait", 6: "Piece", 7: "Submission", 8: "ReadWait",
         9: "Scan", 10: "Rewind", 11: "FlipAhead", 12: "Cs", 13: "Flush", 14: "Winmap", 15: "Sound", 16: "Pad",
         17: "Thread", 18: "System", 19: "Counter", 20: "GpuBusy", 21: "ListWait"}
REC = struct.Struct("<QIIQQQQ")
Event = collections.namedtuple("Event", "end dur tid kind a b c")  # end: ns, dur: us
SIGNED = 1 << 63


class Dip:
    def __init__(self, path):
        self.path, self.names, self.threads = path, {}, {}
        self.trigger = self.start = self.stop = 0
        with open(path, "rb") as f:
            if f.readline() != b"KYTYDIP1\n":
                raise ValueError(f"{path}: not a dip recording")
            while True:
                line = f.readline()
                if not line:
                    raise ValueError(f"{path}: cut off")
                word, _, rest = line.decode(errors="replace").rstrip("\n").partition(" ")
                if word == "NAME":
                    p, _, name = rest.partition(" ")
                    self.names[int(p)] = name.strip()
                elif word == "THREAD":
                    tid, policy, prio, nice, mask, name = (rest.split(" ", 5) + ["?"])[:6]
                    self.threads[int(tid)] = (name, int(policy), int(prio), int(nice), int(mask, 16))
                elif word == "TRIGGER":
                    self.trigger = int(rest)
                elif word == "FROM":
                    self.start = int(rest)
                elif word == "TO":
                    self.stop = int(rest)
                elif word == "RECORDS":
                    count = int(rest)
                    break
            data = f.read(count * REC.size)
        data = data[:len(data) // REC.size * REC.size]
        self.events = sorted((Event(e, d, t, KINDS.get(k & 0xffff, "?"), a, b, c) for e, d, t, k, a, b, c in REC.iter_unpack(data)),
                             key=lambda e: e.end)

    def name(self, pointer):
        return self.names.get(pointer, hex(pointer))

    def thread(self, tid):
        if tid not in self.threads:
            return str(tid)
        name, _, _, _, mask = self.threads[tid]
        cpus = [i for i in range(64) if mask >> i & 1]
        where = f"{cpus[0]}-{cpus[-1]}" if len(cpus) > 1 else str(cpus[0]) if cpus else "?"
        return f"{name}/{tid}@{where}"

    def of(self, kind):
        return [e for e in self.events if e.kind == kind]


def median(values):
    values = sorted(values)
    return values[len(values) // 2] if values else 0.0


def split(dip):
    """The stretches of time of slow and of calm frames: lists of (from, to) in ns."""
    flips = [e for e in dip.of("Flip") if e.dur <= 1000000]
    slow, calm = [], []
    for i, e in enumerate(flips):
        near = flips[max(0, i - 3):i + 4]
        average = sum(n.dur for n in near) / len(near)
        (slow if e.dur > 45000 or average > 35500 else calm).append((e.end - e.dur * 1000, e.end))
    return flips, slow, calm


def share(events, spans, value):
    """Sum of value(e) for the events ending in the spans, and by key."""
    total, i = collections.Counter(), 0
    for e in events:
        while i < len(spans) and spans[i][1] < e.end:
            i += 1
        if i == len(spans):
            break
        if e.end > spans[i][0]:
            for key, v in value(e):
                total[key] += v
    return total


def report(path):
    dip = Dip(path)
    flips, slow, calm = split(dip)
    print(f"== {path}")
    if not flips:
        print("no frames")
        return
    durs = [e.dur / 1000 for e in flips]
    print(f"{len(flips)} frames in {(dip.stop - dip.start) / 1e9:.1f} s: median {median(durs):.1f} ms, longest {max(durs):.1f} ms, "
          f"{sum(d > 45 for d in durs)} over 45 ms; {len(slow)} in the slow stretches, {len(calm)} calm")
    if not slow or not calm:
        print("nothing to compare: " + ("no slow frame" if not slow else "no calm frame") + "; totals are per second")
        slow = slow or [(dip.start, dip.stop)]
        calm = calm or [(dip.start, dip.start + 1)]
    seconds = {"slow": sum(b - a for a, b in slow) / 1e9, "calm": sum(b - a for a, b in calm) / 1e9}

    def table(title, events, value, unit, least=0.0, rows=12):
        a, b = share(events, slow, value), share(events, calm, value)
        lines = []
        for key in set(a) | set(b):
            x, y = a[key] / seconds["slow"], b[key] / seconds["calm"] if len(calm) > 0 and seconds["calm"] > 0.01 else 0.0
            if max(x, y) >= least:
                lines.append((x - y, key, x, y))
        if lines:
            print(f"\n{title} ({unit}): slow / calm")
            for diff, key, x, y in sorted(lines, reverse=True, key=lambda l: (l[0], str(l[1])))[:rows]:
                print(f"  {x:10.1f} {y:10.1f}  {key}")

    ev = {k: dip.of(k) for k in KINDS.values()}
    table("Waits for the backing lock over 0.5 ms", ev["GemWait"],
          lambda e: [(f"{dip.name(e.a)} behind {dip.name(e.b)} on {dip.thread(e.tid)}", e.dur / 1000)], "ms per second")
    table("Backing lock held over 1 ms", ev["GemHold"], lambda e: [(f"{dip.name(e.a)} on {dip.thread(e.tid)}", e.dur / 1000)], "ms per second")
    table("Buffer closes that waited over 0.5 ms for a submission", ev["ListWait"],
          lambda e: [(f"{dip.name(e.a)} on {dip.thread(e.tid)}", e.dur / 1000)], "ms per second")
    table("Work", [e for k in ("Block", "GpuBusy", "Scan", "Rewind", "FlipAhead", "Cs", "Flush", "Winmap", "Sound", "Pad", "ReadWait", "Piece")
                   for e in ev[k]] and sorted((e for k in ("Block", "GpuBusy", "Scan", "Rewind", "FlipAhead", "Cs", "Flush", "Winmap", "Sound", "Pad",
                                                           "ReadWait", "Piece") for e in ev[k]), key=lambda e: e.end),
          lambda e: [(e.kind, e.dur / 1000)], "ms per second")
    table("Command scan", ev["Scan"], lambda e: [("dwords / 1000", e.a / 1000), ("not on a CPU, ms", max(0, e.dur - e.c / 1000) / 1000 if e.c else 0)],
          "per second")
    table("File pieces", ev["Piece"],
          lambda e: [("pieces", 1), ("MB", e.a / 1e6), ("ms waiting in the queue", e.b / 1000), ("ms on a CPU", e.c / 1e6),
                     ("ms waiting for the drive or a CPU", max(0.0, e.dur / 1000 - e.c / 1e6))], "per second")
    table("Read submissions", ev["Submission"], lambda e: [("AMM" if e.a else "APR", 1), (("AMM" if e.a else "APR") + " over 50 ms", e.dur > 50000)],
          "per second")
    table("Threads: ran", ev["Thread"], lambda e: [(dip.thread(e.tid), e.dur / 10000)], "% of a CPU", 5.0, 14)
    table("Threads: stood in line for a CPU", ev["Thread"], lambda e: [(dip.thread(e.tid), e.a / 10000)], "% of the time", 3.0, 14)
    table("Counters", ev["Counter"], lambda e: [(dip.name(e.a), e.b)], "per second", rows=20)
    # A wait that ends in a slow frame and is much longer or more frequent there than in calm ones.
    table("Guest waits over 1 ms", ev["GuestWait"],
          lambda e: [(f"{dip.name(e.a)} {e.b:#x} on {dip.thread(e.tid)}" + (f" woken by {dip.thread(e.c >> 32)}" if e.c else ""), e.dur / 1000)],
          "ms per second", 5.0, 20)
    system = ev["System"]
    for label, spans in (("slow", slow), ("calm", calm)):
        inside = [e for e in system if any(a < e.end <= b for a, b in spans)]
        if inside:
            print(f"\n{label}: GPU {min(e.a for e in inside)}-{max(e.a for e in inside)} MHz (median {median([e.a for e in inside])}), "
                  f"free {min(e.b for e in inside)} MiB at least, available {min(e.c for e in inside)}, "
                  f"sampler late by {max(e.dur for e in inside) / 1000:.1f} ms at most")
    print("\nLongest single events (ms, ms from the trigger)")
    for kind in ("Flip", "GemWait", "GemHold", "ListWait", "Block", "Flush", "Cs", "Winmap", "Scan", "Rewind", "FlipAhead", "ReadWait", "Sound", "Pad", "Piece"):
        top = sorted(ev[kind], key=lambda e: -e.dur)[:3]
        if top:
            print(f"  {kind:10s} " + ", ".join(f"{e.dur / 1000:.1f} at {(e.end - dip.trigger) / 1e6:.0f}" for e in top))
    print()


def events(first, last, path):
    dip = Dip(path)
    for e in dip.events:
        at = (e.end - dip.trigger) / 1e6
        if first <= at <= last and e.kind not in ("Thread", "Counter"):
            named = {"GemWait": f"{dip.name(e.a)} behind {dip.name(e.b)}", "GemHold": dip.name(e.a), "ListWait": dip.name(e.a), "Pad": dip.name(e.a),
                     "GuestWait": f"{dip.name(e.a)} {e.b:#x}" + (f" woken by {dip.thread(e.c >> 32)}" if e.c else "")}
            print(f"{at:9.2f} {e.dur / 1000:8.2f} ms {e.kind:10s} {dip.thread(e.tid):34s} {named.get(e.kind, f'{e.a} {e.b} {e.c}')}")


def main():
    args = sys.argv[1:]
    if len(args) == 4 and args[0] == "--events":
        events(float(args[1]), float(args[2]), args[3])
    elif args and not args[0].startswith("-"):
        for path in args:
            try:
                report(path)
            except ValueError as error:
                print(error, file=sys.stderr)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
