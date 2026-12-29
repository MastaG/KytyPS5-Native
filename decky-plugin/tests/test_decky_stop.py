"""kytyps5-decky.py ends what Decky's service leaves behind when it is stopped (KillMode=process)."""
import importlib.util
import os
import signal
import subprocess
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "..", "..", "tools", "kytyps5-native", "kytyps5-decky.py")


def load():
    spec = importlib.util.spec_from_file_location("kytyps5_decky", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class Game(unittest.TestCase):
    def test_what_is_a_game(self):
        """KytyLink's service is the same program and there all the time: the plugin is installed beside it."""
        d = load()
        self.assertIn(d.game_running(), (True, False))  # (this machine's own: other work on it may be a Kyty)
        with tempfile.TemporaryDirectory() as d.PROC:
            self.assertIs(d.game_running(), False)
        with tempfile.TemporaryDirectory() as d.PROC:
            def process(pid, name, *words):
                os.makedirs(os.path.join(d.PROC, pid), exist_ok=True)
                for file, text in (("comm", name + "\n"), ("cmdline", "\0".join(("/k/kyty_emulator", *words, "")))):
                    with open(os.path.join(d.PROC, pid, file), "w") as f:
                        f.write(text)
            os.mkdir(os.path.join(d.PROC, "8"))  # it has just ended
            process("9", "bash", "--game", "x")
            for pid, words in (("10", ["--link-service"]), ("11", ["--zar-cat", "a", "b"]), ("12", ["--supports-vr", "a"])):
                process(pid, "kyty_emulator", *words)
            self.assertFalse(d.game_running())
            process("13", "kyty_emulator", "--game", "x")
            self.assertTrue(d.game_running())


class Left(unittest.TestCase):
    """The unit's group is a file of this test's own, its systemctl kill sends the signal to what is in it."""

    def setUp(self):
        self.d = load()
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.children, self.said, self.signals = [], [], []
        self.d.CGROUPS = self.dir.name
        self.group = os.path.join(self.dir.name, "system.slice", self.d.UNIT)
        os.makedirs(self.group)
        self.d.say = self.said.append
        self.d.loader_do = self.do
        real = subprocess.run
        self.d.subprocess = type("P", (), {"run": staticmethod(self.show), "TimeoutExpired": subprocess.TimeoutExpired,
                                           "DEVNULL": subprocess.DEVNULL, "real": staticmethod(real)})
        self.addCleanup(lambda: [(c.kill(), c.wait()) for c in self.children])

    def show(self, *_, **__):
        self.write()
        return subprocess.CompletedProcess([], 0, "\n", "")

    def write(self):
        with open(os.path.join(self.group, "cgroup.procs"), "w") as f:
            f.writelines(f"{c.pid}\n" for c in self.children if c.poll() is None)

    def do(self, verb, *options):
        self.assertEqual((verb, options[0]), ("kill", "--kill-whom=all"))
        name = options[1].removeprefix("--signal=")
        self.signals.append(name)
        for c in self.children:
            if c.poll() is None:
                c.send_signal(getattr(signal, name))
        return ""

    def child(self, code):
        c = subprocess.Popen(["python3", "-c", code + "\nprint(1, flush=True)\nimport time; time.sleep(60)"],
                             stdout=subprocess.PIPE)
        c.stdout.read(1)
        self.addCleanup(c.stdout.close)
        self.children.append(c)

    def test_nothing_left(self):
        self.d.end_left()
        self.assertEqual((self.said, self.signals), ([], []))

    def test_ends_when_asked(self):
        self.child("")
        self.child("")
        self.d.end_left()
        self.assertEqual(self.signals, ["SIGTERM"])
        self.assertTrue(all(c.poll() is not None for c in self.children))
        self.assertEqual(len(self.said), 1)
        self.assertEqual(self.said[0].count("MiB"), 2)

    def test_killed_when_it_does_not_listen(self):
        self.child("import signal; signal.signal(signal.SIGTERM, signal.SIG_IGN)")
        start = time.monotonic()
        self.d.end_left()
        self.assertEqual(self.signals, ["SIGTERM", "SIGKILL"])
        self.assertIsNotNone(self.children[0].poll())
        self.assertLess(time.monotonic() - start, 4)

    def test_says_when_it_may_not(self):
        self.child("")
        self.d.loader_do = lambda *_: "Access denied"
        self.d.end_left()
        self.assertIn("could not be ended", self.said[-1])
        self.assertIn("Access denied", self.said[-1])


if __name__ == "__main__":
    unittest.main()
