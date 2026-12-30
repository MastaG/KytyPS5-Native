#!/usr/bin/env python3
"""The time left of HLX DLSS's set-up (kytyps5-setup-progress.py) against made-up runs: one as on a BC-250, a slow PC, a sudden change of speed, a compiler that
hangs, downloads that are fast, slow and stalled. What counts: the words are near the truth, change seldom and hardly ever back, and are left out rather than wrong.
Usage: python3 tools/kytyps5-native/tests/helix-setup-time-test.py [-v] [SetupTime.<test>]"""
import importlib.util
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

FILE = Path(__file__).resolve().parents[1] / "kytyps5-setup-progress.py"
spec = importlib.util.spec_from_file_location("progress", FILE)
P = importlib.util.module_from_spec(spec)
spec.loader.exec_module(P)


def shaders(speed=lambda t: 1.0, table=P.SHADERS, label="shaders", start=15, name="starting the shader compiler"):
    """Lines of a run as HelixSR prints them (every 5 s), its work done at `speed(t)` times the table's time. [(second, line)], and its end."""
    of, t, done, out = table[-1][0], start, 0.0, []
    if name:
        out.append((start, name))
    while done < table[-1][1]:
        t += 1
        done += 1 / speed(t)
        if t % 5 == 0:
            n = max(k for k in range(of + 1) if P.at(table, k / of) <= done)
            out.append((t, "%s %d/%d" % (label, min(n, of - 1), of)))
    return out, t


BEFORE = [(0, "weights"), (1, "reading the network kernels"), (4, "fragment tables 3/9"), (9, "preparing shaders")]


class Run:
    """Plays lines against the clock; what was shown: [(second, words)], the bar and the numbers behind them."""

    def __init__(self, lines, end, vulkan=False):
        self.time, self.shown, self.percent, self.raw = P.Progress(None, "", "", vulkan, 0), [], [], {}
        lines = sorted(lines, key=lambda x: x[0])
        for now in range(end + 1):
            while lines and lines[0][0] <= now:
                line = lines.pop(0)[1]
                self.time.line(line if line.startswith(" ") else "[helixsr-setup] [##--]   10%%  0:00  %s" % line, now)
            self.raw[now] = self.time.time.left(now)
            before = self.time.left
            self.time.tick(now)
            if self.time.left != before:
                self.shown.append((now, self.time.left))
            self.percent.append(self.time.percent)
        self.end = end

    def at(self, now):
        return ([""] + [w for t, w in self.shown if t <= now])[-1]


def minutes(words):
    if words == "less than a minute left":
        return 0.5
    m = re.match(r"about (\d+) minutes? left$", words)
    return int(m[1]) if m else {"about an hour left": 60, "more than an hour left": 90}.get(words)


class SetupTime(unittest.TestCase):
    def near(self, run, since, until, by, minute=1.0):
        """The words are off by at most `by` (a share) and a `minute` from `since` to `until`."""
        for now in range(since, until):
            m = minutes(run.at(now))
            self.assertIsNotNone(m, "%d s: %r" % (now, run.at(now)))
            true = (run.end - now) / 60
            self.assertLessEqual(abs(m - true), minute + by * true, "%d s: %r, true %.1f min" % (now, run.at(now), true))

    def ups(self, run):
        said = [minutes(w) for _, w in run.shown if minutes(w) is not None]
        return sum(b > a for a, b in zip(said, said[1:]))

    def test_words(self):
        say = {30: "less than a minute left", 65: "about 1 minute left", 230: "about 4 minutes left", 700: "about 10 minutes left", 800: "about 15 minutes left",
               3400: "about 55 minutes left", 3700: "about an hour left", 9000: "more than an hour left"}
        for s, words in say.items():
            self.assertEqual(P.Words().say(s, 0), words)
        self.assertEqual((P.Words().say(P.SOON, 0), P.Words().say(P.NOTHING, 0)), ("a few more minutes", ""))

    def test_steady(self):
        lines, end = shaders()
        r = Run(BEFORE + lines, end)
        self.assertEqual(r.at(5), "a few more minutes")
        self.near(r, 70, end, 0)
        self.assertEqual(self.ups(r), 0)
        self.assertLessEqual(len(r.shown), 7)  # (one a minute)
        # the bar goes with the time
        for now in range(20, end, 10):
            self.assertLessEqual(abs(r.percent[now] - 100 * now / end), 8, now)
        self.assertEqual(r.percent, sorted(r.percent))

    def test_a_slow_pc(self):
        lines, end = shaders(lambda t: 3.0)
        r = Run(BEFORE + lines, end)
        self.near(r, 150, end, 0.15)
        self.assertLessEqual(self.ups(r), 1)

    def test_uneven_speed_stays_calm(self):
        lines, end = shaders(lambda t: 1.6 if t // 20 % 2 else 0.7)
        r = Run(BEFORE + lines, end)
        self.assertLessEqual(self.ups(r), 1)
        self.near(r, 120, end, 0.25)
        gaps = [b[0] - a[0] for a, b in zip(r.shown[1:], r.shown[2:])]
        self.assertGreaterEqual(min(gaps), 15, r.shown)

    def test_a_sudden_change(self):
        lines, end = shaders(lambda t: 1.0 if t < 100 else 4.0)
        r = Run(BEFORE + lines, end)
        self.near(r, 260, end, 0.35)  # (it has noticed)
        self.assertLessEqual(self.ups(r), 4, r.shown)
        ups = [b[0] for a, b in zip(r.shown, r.shown[1:]) if (minutes(b[1]) or 0) > (minutes(a[1]) or 99)]
        self.assertTrue(all(b - a >= 60 for a, b in zip(ups, ups[1:])), r.shown)

    def test_a_compiler_that_hangs(self):
        lines, end = shaders()
        lines = [(t, l) if t <= 120 else (t + 300, l) for t, l in lines]
        lines += [(t, [l for u, l in lines if u <= 120][-1]) for t in range(125, 420, 5)]  # (the same count again and again)
        r = Run(BEFORE + lines, end + 300)
        self.assertIsNotNone(minutes(r.at(120)))
        for now in range(200, 420):
            self.assertEqual(r.at(now), "", now)
        self.assertNotIn("a few more minutes", [w for t, w in r.shown if t > 60])
        self.near(r, 500, end + 300, 0.3)

    def test_vulkan_in_either_order(self):
        first, end = shaders()
        for table in (P.VULKAN_FAST, P.VULKAN_SLOW):
            more, last = shaders(table=table, label="Vulkan shaders", start=end, name=None)
            r = Run(BEFORE + first + more, last, vulkan=True)
            self.assertEqual(r.at(20), "")  # (not "a few more minutes")
            self.near(r, 100, last, 0.2, 1.5)
            self.assertEqual(self.ups(r), 0, r.shown)
            self.assertEqual(r.percent, sorted(r.percent))

    def test_vulkan_slower_than_any_order(self):
        first, end = shaders()
        lines = first + [(end + t, "Vulkan shaders %d/232" % (t // 300)) for t in range(0, 1200, 5)]
        r = Run(BEFORE + lines, end + 1200, vulkan=True)
        self.assertEqual(r.at(end + 1190), "")

    def test_download(self):
        down = lambda speed, until=56: [(int(mb / speed), "download %d/56 MB" % mb) for mb in range(1, until + 1)]
        r = Run(down(20), 5)
        self.assertEqual(r.at(5), "a few more minutes")
        r = Run(down(0.25), 224)  # 224 s, and the shaders after it
        for now in (60, 120, 200):
            true = (224 - now + 270) / 60
            self.assertLessEqual(abs(minutes(r.at(now)) - true), 1, now)
        self.assertEqual(self.ups(r), 0)
        r = Run(down(1, 30), 200)  # it stops at 30 MB
        self.assertIsNotNone(minutes(r.at(30)))
        self.assertEqual({r.at(t) for t in range(70, 200)}, {""})

    def test_the_tools_download(self):
        meter = lambda t, got: (t, " %d 67.0M   %d %.1fM    0     0  1000k      0  0:01:00  0:00:01 --:--:-- 1000k" % (got * 100 // 67, got * 100 // 67, got))
        self.assertEqual(Run([meter(t, t * 2) for t in range(1, 30)], 30).at(30), "a few more minutes")
        self.assertEqual(Run([meter(t, t * 0.1) for t in range(1, 100)], 100).at(99), "")  # (ten minutes for this file alone)

    def test_the_last_time_on_this_pc(self):
        with tempfile.TemporaryDirectory() as d:
            times = d + "/times"
            words = lambda: subprocess.run([sys.executable, str(FILE), "--words", times], stdout=subprocess.PIPE, text=True, check=True).stdout.strip().split("|")
            self.assertEqual(words(), ["about 5 minutes", "about 25 minutes"])
            P.keep_time(times, False, 560)
            self.assertEqual(words(), ["about 10 minutes", "about 50 minutes"])  # (as slow with Vulkan, until that was measured)
            P.keep_time(times, True, 1435)
            self.assertEqual(words(), ["about 10 minutes", "about 25 minutes"])
            for rubbish in ("", "x\n", "shaders\n", "shaders x\n", "shaders 0\n"):
                Path(times).write_text(rubbish)
                self.assertEqual(words(), ["about 5 minutes", "about 25 minutes"], rubbish)

    def test_the_time_that_is_kept(self):
        lines, end = shaders(lambda t: 2.0)
        r = Run(BEFORE + lines + [(end + 1, "done")], end + 5)
        self.assertAlmostEqual(r.time.time.built, end + 1, delta=1)
        self.assertIsNone(Run(BEFORE + lines, end).time.time.built)  # (not through)
        self.assertIsNone(Run([(1, "done")], 3).time.time.built)  # (an earlier build reused)

    def test_as_a_program(self):
        """Every line goes on to the log, and the status file is whole."""
        with tempfile.TemporaryDirectory() as d:
            text = b"[helixsr-setup] system: test\n[helixsr-setup] [#---]    5%  0:00  download 3/56 MB\r[helixsr-setup] [#---]   14%  0:17  starting the shader compiler\nlast"
            out = subprocess.run([sys.executable, str(FILE)], input=text, stdout=subprocess.PIPE, check=True,
                                 env={**os.environ, "STATUS": d + "/s", "TITLE": "a title", "NOTE": "a note", "VULKAN": "0"}).stdout
            self.assertTrue(out.startswith(text), out)
            self.assertIn(b"[time left] after 0 s: a few more minutes (", out)
            self.assertEqual(Path(d, "s").read_text(),
                             "title=a title\nstate=running\npercent=5\ntext=starting the shader compiler\nleft=a few more minutes\nnote=a note\n")


if __name__ == "__main__":
    unittest.main()
