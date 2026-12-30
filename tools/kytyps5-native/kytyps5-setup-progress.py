#!/usr/bin/env python3
"""The progress of HLX DLSS's one-time set-up, for people: HelixSR's setup prints into this program, which passes every line on (the log) and writes
the status file of the full-screen progress window and the Decky plugin (kytyps5-setup-helix-dlss.sh runs it, with STATUS, TITLE, NOTE, VULKAN, TIMES).
With --words <times file> it prints how long the whole set-up takes, in words, without and with the Vulkan shaders ("about 5 minutes|about 25 minutes"): for everybody who says so
before it runs. The times file holds what it took on this PC the last time ("shaders 270", "vulkan 1430", in seconds); without it a BC-250's count.

How much time is left. HelixSR's own percentage is not linear in time: on a BC-250 it stands at 84 % after a third of it, because it counts the shaders by what
they cost its author's PC. Nor is their number: 160 of 389 are done after 67 s, the next 30 take 48. So the work done is read from a table: how many seconds a
BC-250 with nothing else to do needs for the first n shaders (six runs, 2026-12-11). This PC's speed is what it took for the shaders of the last minute and
a half or more, against the table. Time left = the table's rest x that speed. What the player reads changes calmly (class Words).

The same reading has other causes, and what is done about them:
- no new shader for long: a compiler that hangs, a drive that does not answer, a PC that swaps, or one large shader. Then no time is shown, until the count has
  moved on for a while again.
- a slow count: a slower PC, or something else that runs beside it. Both are measured as speed, and the time follows upwards.
- the Vulkan shaders come in an order that depends on the free memory (HelixSR's setup_vk_shaders.py), so their count says little: between 2 and 780 s of
  work lie behind the first 31. There the clock counts, at the speed measured before, and the count only corrects it where no known order explains it.
- a download that stalls or crawls: its bytes are measured; while none come, no time is shown."""
import os
import re
import select
import sys
import time
from collections import deque

# Seconds a BC-250 needs for the first n of 389 shaders, from "starting the shader compiler" on: medians of six runs.
SHADERS = ((0, 0), (1, 8), (3, 12), (10, 33), (20, 42), (36, 47), (60, 52), (100, 57), (130, 60), (160, 67), (170, 83), (180, 93), (190, 115), (200, 130),
           (210, 138), (225, 142), (240, 145), (260, 149), (280, 165), (300, 193), (315, 203), (330, 214), (345, 225), (360, 230), (380, 239), (389, 255))
# The same for the first n of 232 Vulkan shaders, the fastest and the slowest of three runs: what kind of shader came first differed.
VULKAN_FAST = ((0, 0), (20, 0), (30, 20), (40, 65), (50, 96), (66, 124), (84, 159), (94, 188), (104, 248), (118, 339), (145, 392), (157, 444), (167, 488),
               (181, 515), (191, 540), (195, 620), (199, 810), (204, 946), (208, 1034), (212, 1061), (222, 1091), (232, 1106))
VULKAN_SLOW = ((0, 0), (5, 25), (10, 101), (20, 182), (30, 442), (40, 847), (50, 1056), (66, 1100), (104, 1116), (145, 1131), (191, 1152), (232, 1168))
BEFORE = 15          # what comes before the shaders: weights, tables, sources
AHEAD = 30           # the downloads and what is done before HelixSR builds, with a fast connection
VULKAN = 1165        # all Vulkan shaders, the two runs with kytyps5-dxc-vk
WINDOW = 90          # the speed is that of the last so many seconds, or of the last third where a PC is slow
ENOUGH = 20          # and of so many of the table's seconds at least
SOON, NOTHING = "soon", None  # answers of TimeLeft.left beside a number of seconds: not measured yet; better not said


def at(table, share):
    """The table's seconds at `share` (0..1) of its shaders."""
    n = share * table[-1][0]
    for (n0, s0), (n1, s1) in zip(table, table[1:]):
        if n <= n1:
            return s0 + (s1 - s0) * max(0.0, n - n0) / (n1 - n0)
    return float(table[-1][1])


def built_in(vulkan):
    """The seconds HelixSR builds for on a BC-250."""
    return BEFORE + SHADERS[-1][1] + (VULKAN if vulkan else 0)


def last_speed(times, vulkan):
    """What this PC took the last time, times a BC-250's: of the same kind of set-up, else of the other; 1 when there was none."""
    took = {}
    try:
        with open(times) as f:
            took = {k: float(v) for k, v in (line.split() for line in f)}
    except (OSError, ValueError, TypeError):
        pass
    for kind in (vulkan, not vulkan):
        seconds = took.get("vulkan" if kind else "shaders", 0)
        if seconds > 0:
            return min(20.0, max(0.2, seconds / built_in(kind)))
    return 1.0


def keep_time(times, vulkan, seconds):
    kept = {}
    try:
        with open(times) as f:
            kept = dict(line.split() for line in f)
    except (OSError, ValueError):
        pass
    kept["vulkan" if vulkan else "shaders"] = "%d" % seconds
    with open(times + ".new", "w") as f:
        f.writelines("%s %s\n" % x for x in sorted(kept.items()))
    os.replace(times + ".new", times)


class TimeLeft:
    """What is left, in seconds, from HelixSR's lines and the time they came at. `speed`: last_speed, for what is not measured yet."""

    def __init__(self, vulkan, now, speed=1.0):
        self.vulkan, self.begin = vulkan, now
        self.stage, self.since = "", now       # "download", "tool" (a download of the setup's own), "before", "shaders", "vulkan", "end"
        self.n, self.of = 0, 1
        self.moved = now                       # when the count last changed
        self.seen = deque()                    # (time, work done) at each change of it, in the table's seconds
        self.stalled = False
        self.last_time = speed
        self.speed, self.all_shaders = speed, speed  # times the table's time: now, and over all of the DirectX shaders
        self.building = self.built = None      # when HelixSR began to build, and was through
        self.bytes = deque()                   # (time, MB so far) of the download
        self.size = 0.0
        self.basis = ""                        # what the last answer rests on, for the log

    def total(self):
        return built_in(self.vulkan)

    def _enter(self, stage, now):
        if stage == self.stage:
            return
        if self.stage == "shaders":
            self.all_shaders = max(0.2, (now - self.since) / SHADERS[-1][1])
        if stage == "before":
            self.building = now
        elif stage == "end" and self.stage in ("shaders", "vulkan") and self.building is not None:
            self.built = now - self.building
        self.stage, self.since, self.moved, self.n, self.of, self.stalled = stage, now, now, 0, 1, False
        self.seen.clear()
        self.seen.append((now, 0.0))
        self.bytes.clear()

    def line(self, text, now):
        """One progress label: "shaders 37/389", "download 17/56 MB", "preparing shaders" ..."""
        m = re.match(r"download (\d+)/(\d+) MB", text)
        if m:
            self._download("download", float(m[1]), float(m[2]), now)
            return
        m = re.match(r"(Vulkan )?shaders (\d+)/(\d+)$", text)
        if m:
            self._enter("vulkan" if m[1] else "shaders", now)
            n, of = int(m[2]), max(1, int(m[3]))
            if n > self.n or of != self.of:
                if self.stalled:  # (it goes on: measured anew)
                    self.stalled = False
                    self.seen.clear()
                self.n, self.of, self.moved = n, of, now
                self.seen.append((now, at(SHADERS, n / of)))
        elif text == "starting the shader compiler":
            self._enter("shaders", now)
        elif text in ("done", "Vulkan shaders done"):
            self._enter("end", now)
        elif self.stage in ("", "download", "tool"):
            self._enter("before", now)

    def tool(self, text, now):
        """A line of curl's meter, which HelixSR's setup shows for the tools it gets."""
        m = re.match(r"\s*\d+\s+([\d.]+)([kMG]?)\s+\d+\s+([\d.]+)([kMG]?)\s", text)
        if not m:
            return False
        size, got = (float(m[a]) * {"": 1e-6, "k": 1 / 1024, "M": 1, "G": 1024}[m[a + 1]] for a in (1, 3))
        if size > 0 and self.stage in ("", "before", "tool", "download"):
            self._download("tool", got, size, now)
        return True

    def _download(self, stage, got, size, now):
        if stage != self.stage or size != self.size or (self.bytes and got < self.bytes[-1][1]):
            self.stage = ""  # (the next file)
            self._enter(stage, now)
            self.size = size
        if not self.bytes or got > self.bytes[-1][1]:
            self.bytes.append((now, got))
            self.moved = now
            while len(self.bytes) > 2 and now - self.bytes[1][0] > 30:
                self.bytes.popleft()

    def left(self, now):
        unknown = SOON if self.total() * self.last_time < 600 and now - self.begin < 240 else NOTHING  # ("a few more minutes" is no answer for half an hour)
        self.basis = "nothing measured yet"
        if self.stage in ("download", "tool"):
            return self._left_of_download(now, unknown)
        if self.stage == "shaders":
            return self._left_of_shaders(now, unknown)
        if self.stage == "vulkan":
            return self._left_of_vulkan(now)
        if self.stage == "end":
            self.basis = "all shaders are done"
            return 5 if now - self.since < 60 else NOTHING
        return unknown

    def _left_of_download(self, now, unknown):
        (t0, first), (t1, last) = self.bytes[0], self.bytes[-1]
        pause = max(30.0, 3 * (t1 - t0) / max(1, len(self.bytes) - 1))
        if now - self.moved > pause:
            self.basis = "no byte for %.0f s at %.0f of %.0f MB" % (now - self.moved, last, self.size)
            return NOTHING
        if t1 - t0 < 10 or last <= first:
            return unknown
        speed = (last - first) / max(t1 - t0, now - t0 - pause)
        rest = (self.size - last) / speed
        self.basis = "%.0f of %.0f MB, %.2f MB/s" % (last, self.size, speed)
        if self.stage == "tool":  # (more files may follow: their sizes are not known)
            return unknown if rest < 120 else NOTHING
        self.basis += "; the shaders after it %.2f x the time of a BC-250, as the last time" % self.last_time
        return rest + self.total() * self.last_time

    def _left_of_shaders(self, now, unknown):
        done, following = at(SHADERS, self.n / self.of), at(SHADERS, min(1.0, (self.n + 1) / self.of))
        while len(self.seen) > 2 and self.moved - self.seen[1][0] >= max(WINDOW, (now - self.since) / 3) and done - self.seen[1][1] >= ENOUGH:
            self.seen.popleft()
        t0, from_ = self.seen[0]
        if done - from_ < ENOUGH or self.moved - t0 < 40:
            if now - self.moved > 120:
                return self._stall(now)
            self.basis = "%d of %d shaders: too few to measure by" % (self.n, self.of)
            return NOTHING if self.stalled or from_ > 0 else unknown  # (after a pause: nothing until it is measured again)
        speed = (self.moved - t0) / (done - from_)
        waited = now - self.moved
        if waited > max(60.0, 30 * speed):
            return self._stall(now)
        if waited > (following - done) * speed:  # the next shader takes longer than the table says
            speed, done = (now - t0) / (following - from_), following
        else:
            done += waited / speed
        self.speed = speed
        self.basis = "%d of %d shaders, %.2f x the time of a BC-250" % (self.n, self.of, speed)
        return (SHADERS[-1][1] - done + (VULKAN if self.vulkan else 0)) * speed

    def _left_of_vulkan(self, now):
        waited, gone = now - self.moved, now - self.since
        if waited > 240 * max(1.0, self.all_shaders):
            return self._stall(now)
        speed = self.all_shaders
        fast, slow = at(VULKAN_FAST, self.n / self.of), at(VULKAN_SLOW, min(1.0, (self.n + 1) / self.of))
        done = gone / speed
        if done > slow:
            done, speed = slow, gone / slow
        elif done < fast:
            done, speed = fast, (gone / fast if fast >= 60 else speed)
        self.basis = "%d of %d Vulkan shaders, %.2f x the time of a BC-250 (the shaders before: %.2f)" % (self.n, self.of, speed, self.all_shaders)
        if speed > 2.5 * self.all_shaders:  # (no order known explains so few)
            return NOTHING
        self.speed = speed
        # Towards the end the two orders agree: no more than the longer of them has left behind this count.
        most = max(table[-1][1] - at(table, self.n / self.of) for table in (VULKAN_FAST, VULKAN_SLOW))
        return min(max(0.0, VULKAN - done), most) * speed

    def _stall(self, now):
        self.stalled = True
        self.basis = "no new shader for %.0f s at %d of %d" % (now - self.moved, self.n, self.of)
        return NOTHING

    def percent(self, now):
        """The share of the whole work that is done, linear in time as far as the table is."""
        if self.stage == "shaders":
            work = BEFORE + at(SHADERS, self.n / self.of)
        elif self.stage == "vulkan":
            work = BEFORE + SHADERS[-1][1] + min(max((now - self.since) / self.all_shaders, at(VULKAN_FAST, self.n / self.of)),
                                                 at(VULKAN_SLOW, min(1.0, (self.n + 1) / self.of)))
        elif self.stage == "end":
            work = self.total()
        else:
            work = min(BEFORE, now - self.since) if self.stage == "before" else 0
        return min(99, int(100 * work / self.total()))


class Words:
    """The time left as a person says it, changing calmly: down when it has been less for a few seconds, up only when it has been clearly more for half a minute, and
    not again within a minute. Above ten minutes in steps of five."""
    STEPS = tuple(range(11)) + tuple(range(15, 60, 5)) + (60, 90)

    def __init__(self):
        self.shown = None   # a step, SOON, or NOTHING
        self.changed = self.wants_since = 0.0
        self.wants = None

    @classmethod
    def step(cls, seconds):
        if seconds < 50:
            return 0
        return min(cls.STEPS[1:], key=lambda s: abs(s - seconds / 60))

    @staticmethod
    def text(step):
        if step is NOTHING:
            return ""
        if step == SOON:
            return "a few more minutes"
        if step == 0:
            return "less than a minute left"
        if step == 1:
            return "about 1 minute left"
        return {60: "about an hour left", 90: "more than an hour left"}.get(step, "about %d minutes left" % step)

    def say(self, left, now):
        """`left`: TimeLeft.left's answer. Returns the text to show."""
        if isinstance(left, str) or left is NOTHING:
            if left != self.shown:
                self.shown, self.changed, self.wants = left, now, None
            return self.text(self.shown)
        want = self.step(left)
        if not isinstance(self.shown, int):
            self.shown, self.changed, self.wants = want, now, None
        elif want < self.shown:
            self._after(want, "down", 5 if self.STEPS.index(self.shown) - self.STEPS.index(want) == 1 else 20, 15, now)
        elif left > 60 * self.shown + max(60, 15 * self.shown) and want > self.shown:
            self._after(want, "up", 30, 60, now)
        else:
            self.wants = None
        return self.text(self.shown)

    def _after(self, step, way, held, apart, now):
        if self.wants != way:
            self.wants, self.wants_since = way, now
        if now - self.wants_since >= held and now - self.changed >= apart:
            self.shown, self.changed, self.wants = step, now, None


class Progress:
    """HelixSR's output in, the status file and the log's lines about the time out."""
    BAR = re.compile(r"\[[#-]+\]\s+\d+%\s+\S+\s+(.*)$")

    def __init__(self, status, title, note, vulkan, now, speed=1.0):
        self.status, self.title, self.note = status, title, note
        self.time, self.words = TimeLeft(vulkan, now, speed), Words()
        self.percent, self.step, self.begin = 0, "Downloading and building...", now
        self.left, self.written = "", None

    def line(self, raw, now):
        line = raw.strip().removeprefix("[helixsr-setup]").strip()
        m = self.BAR.search(line)
        if m:
            self.step = m[1].strip()[:90] or "Building..."
            self.time.line(m[1].strip(), now)
        elif not self.time.tool(raw, now) and line.startswith(("downloading", "using", "shader compiler", "python", "done")):
            self.step = line[:90]

    def tick(self, now):
        """Brings the status file up to date. Returns a line for the log when the time shown has changed."""
        left = self.words.say(self.time.left(now), now)
        self.percent = max(self.percent, self.time.percent(now))
        told = None
        if left != self.left:
            told = "[time left] after %.0f s: %s (%s)" % (now - self.begin, left or "not shown", self.time.basis)
            self.left = left
        text = "title=%s\nstate=running\npercent=%d\ntext=%s\nleft=%s\nnote=%s\n" % (self.title, self.percent, self.step, left, self.note)
        if self.status and text != self.written:
            with open(self.status + ".tmp", "w") as f:
                f.write(text)
            os.replace(self.status + ".tmp", self.status)
            self.written = text
        return told


def whole(times, vulkan):
    """How long the whole set-up takes, in words."""
    words = Words.text(max(1, Words.step((built_in(vulkan)) * last_speed(times, vulkan) + AHEAD)))
    return words.removesuffix(" left")


def main():
    if sys.argv[1:2] == ["--words"]:
        print(whole(sys.argv[2], False) + "|" + whole(sys.argv[2], True))
        return
    env = os.environ
    vulkan, times = env.get("VULKAN") == "1", env.get("TIMES")
    p = Progress(env.get("STATUS"), env.get("TITLE", ""), env.get("NOTE", ""), vulkan, time.monotonic(), last_speed(times, vulkan))
    rest = b""
    while True:
        if select.select([sys.stdin], [], [], 1.0)[0]:
            chunk = os.read(sys.stdin.fileno(), 4096)
            if not chunk:
                break
            sys.stdout.buffer.write(chunk)
            sys.stdout.buffer.flush()
            *lines, rest = re.split(rb"[\r\n]", rest + chunk)
            for line in lines:
                p.line(line.decode("utf-8", "replace"), time.monotonic())
        told = p.tick(time.monotonic())
        if told:
            print(told, flush=True)
    if times and p.time.built:
        keep_time(times, vulkan, p.time.built)


if __name__ == "__main__":
    main()
