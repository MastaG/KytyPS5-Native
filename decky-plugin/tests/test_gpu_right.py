"""kyty-gpu-right: its installer (tools/bc250-gpu-right/kyty-gpu-right.sh) with made-up root tools, which keep owner, mode and capability in a folder, and the plugin,
which runs it when the player asks for it (KYTY_PRESENT_QUEUE_HIGH). Nothing of this machine's is changed.

    python3 -m unittest discover -s decky-plugin/tests"""
import os
import re
import shutil
import subprocess
import tempfile
import unittest

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(REPO, "tools", "bc250-gpu-right", "kyty-gpu-right.sh")
TOOLS = ("sh", "install", "cat", "cmp", "cut", "dirname", "grep", "mkdir", "mktemp", "mv", "readlink", "rm", "chmod", "sed", "sort", "tr", "wc")
# The facts of a file are kept by its inode, which a move keeps.
FAKE = {
    "chown": 'echo "$1" > "$STATE/$(REAL_STAT -c %i "$2").own"',
    "stat": 'i=$(REAL_STAT -c %i "$3"); o=$(cat "$STATE/$i.own" 2>/dev/null || echo 1000:1000); echo "$o:$(REAL_STAT -c %a "$3")"',
    "setcap": '[ ! -e "$STATE/nocaps" ] || exit 1; echo "$1" > "$STATE/$(REAL_STAT -c %i "$2").cap"',
    "getcap": 'c=$(cat "$STATE/$(REAL_STAT -c %i "$1").cap" 2>/dev/null) && echo "$1 $c"',
    "getent": '[ "$1" != passwd ] || { echo "root:x:0:0::/:"; echo "player:x:1000:1000::/:"; cat "$STATE/more" 2>/dev/null; exit 0; }; '
              '[ "$2" != nobody-has-it ] || exit 2; [ "$2" != 0 ] || { echo "root:x:0:"; exit; }; echo "player:x:1000:$(cat "$STATE/listed" 2>/dev/null)"',
    "setpriv": 'if [ -e "$STATE/withheld" ]; then echo "CapEff:	0000000000000000"; else echo "CapEff:	0000000000800000"; fi',
}


class Installer(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.d)
        for name in ("tools", "state", "bin", "plugin"):
            os.mkdir(os.path.join(self.d, name))
        for t in TOOLS:
            os.symlink(shutil.which(t), os.path.join(self.d, "tools", t))
        for name, body in FAKE.items():
            self.tool(name, body)
        shutil.copy(SCRIPT, os.path.join(self.d, "plugin"))
        self.brought = os.path.join(self.d, "plugin", "kyty-gpu-right")
        self.there = os.path.join(self.d, "bin", "kyty-gpu-right")
        with open(self.brought, "w") as f:
            f.write("the program")

    def tool(self, name, body):
        path = os.path.join(self.d, "tools", name)
        with open(path, "w") as f:
            f.write("#!/bin/sh\n" + body.replace("REAL_STAT", shutil.which("stat")) + "\n")
        os.chmod(path, 0o755)

    def run_it(self, *args):
        env = {"PATH": os.path.join(self.d, "tools"), "STATE": os.path.join(self.d, "state"), "KYTY_GPU_RIGHT_BIN": os.path.join(self.d, "bin")}
        p = subprocess.run([shutil.which("sh"), os.path.join(self.d, "plugin", "kyty-gpu-right.sh"), *args], env=env, capture_output=True, text=True)
        return p.returncode, p.stdout + p.stderr

    def fact(self, what):
        try:
            with open(os.path.join(self.d, "state", f"{os.stat(self.there).st_ino}.{what}")) as f:
                return f.read().strip()
        except OSError:
            return ""

    def right(self):
        with open(self.there) as f:
            same = f.read() == "the program"
        return same and self.fact("own") == "0:1000" and self.fact("cap") == "cap_sys_nice=p" and os.stat(self.there).st_mode & 0o777 == 0o750

    def test_installed_and_left_alone(self):
        self.assertEqual(self.run_it("install", "1000")[0], 0)
        self.assertTrue(self.right())
        before = os.stat(self.there).st_ino
        self.assertEqual(self.run_it("install", "1000"), (0, ""))
        self.assertEqual(os.stat(self.there).st_ino, before)

    def test_said_after_a_look(self):
        self.assertIn("kyty-gpu-right installed: ", self.run_it("install", "1000")[1])
        self.run_it("remove")
        with open(os.path.join(self.d, "state", "withheld"), "w"):
            pass
        code, said = self.run_it("install", "1000")
        self.assertEqual(code, 3)
        self.assertIn("normal GPU priority", said)
        before = os.stat(self.there).st_ino
        self.assertEqual(self.run_it("install", "1000"), (3, said))  # (said each time, not only when it was put there)
        self.assertEqual(self.run_it("check", "1000"), (3, said))
        self.assertEqual(os.stat(self.there).st_ino, before)
        os.remove(os.path.join(self.d, "state", "withheld"))
        self.assertEqual(self.run_it("install", "1000"), (0, ""))
        self.assertEqual(self.run_it("check", "1000"), (0, ""))

    def test_check_changes_nothing(self):
        self.assertEqual(self.run_it("check", "1000"), (3, "kyty-gpu-right: not installed\n"))
        self.assertFalse(os.path.exists(self.there))
        self.run_it("install", "1000")
        with open(self.there, "a") as f:
            f.write("!")
        self.assertEqual(self.run_it("check", "1000")[0], 0)  # (an older one works, too)
        self.assertFalse(self.right())
        os.remove(os.path.join(self.d, "tools", "setpriv"))
        self.assertEqual(self.run_it("check", "1000"), (0, ""))

    def test_not_checked(self):
        os.remove(os.path.join(self.d, "tools", "setpriv"))
        code, said = self.run_it("install", "1000")
        self.assertEqual((code, os.path.exists(self.there)), (0, True))
        self.assertIn("not checked", said)

    def test_for_the_player_alone(self):
        for file, text, others in (("more", "guest:x:1001:1000::/:", True), ("listed", "guest", True), ("listed", "player", False), ("more", "guest:x:1001:10001::/:", False)):
            with self.subTest(file=file, text=text):
                self.run_it("install", "1000")
                path = os.path.join(self.d, "state", file)
                with open(path, "w") as f:
                    f.write(text + "\n")
                code, said = self.run_it("install", "1000", self.there)
                os.remove(path)
                self.assertEqual((code, os.path.exists(self.there)), (3 if others else 0, not others))
                self.assertEqual("others are in the group" in said, others)

    def refusals(self):
        """Why there may be none, each with what makes it so; the state is put back after it."""
        state = lambda name: os.path.join(self.d, "state", name)
        with open(state("listed"), "w") as f:
            f.write("guest\n")
        yield "others are in the group"
        os.remove(state("listed"))
        with open(state("nocaps"), "w"):
            pass
        os.chmod(self.there, 0o755)  # (so that it is looked at again)
        yield "takes no capabilities"
        os.remove(state("nocaps"))
        os.remove(os.path.join(self.d, "tools", "getcap"))
        yield "no setcap here"
        self.tool("getcap", FAKE["getcap"])

    def test_refused_and_somebody_elses_is_left(self):
        self.run_it("install", "1000")
        before = os.stat(self.there).st_ino
        for why in self.refusals():
            with self.subTest(why):
                code, said = self.run_it("install", "1000")
                self.assertEqual(code, 0)
                self.assertIn(why, said)
                self.assertIn("works and is left: " + self.there, said)
                self.assertNotIn("normal GPU priority", said)  # (Kyty is started by the one that is left)
                with open(os.path.join(self.d, "state", "withheld"), "w"):
                    pass
                code, said = self.run_it("install", "1000", "/somewhere/else/kyty-gpu-right")
                os.remove(os.path.join(self.d, "state", "withheld"))
                self.assertEqual(code, 3)
                self.assertIn("does not work and is left, " + self.there, said)
                self.assertEqual((os.stat(self.there).st_ino, os.listdir(os.path.join(self.d, "bin"))), (before, ["kyty-gpu-right"]))

    def test_refused_and_the_callers_goes(self):
        self.run_it("install", "1000")
        for why in self.refusals():
            with self.subTest(why):
                code, said = self.run_it("install", "1000", self.there)
                self.assertEqual(code, 3)
                self.assertIn(why, said)
                self.assertTrue(said.endswith(": Kyty runs at normal GPU priority\n"))
                self.assertEqual(os.listdir(os.path.join(self.d, "bin")), [])
            with open(self.there, "w") as f:
                f.write("the program")

    def test_remove(self):
        other = os.path.join(self.d, "other", "kyty-gpu-right")
        os.mkdir(os.path.dirname(other))
        for path in (self.there, other):
            with open(path, "w"):
                pass
        self.assertEqual(self.run_it("remove", other), (0, f"kyty-gpu-right removed: {other}\n"))
        self.assertEqual((os.path.exists(other), os.path.exists(self.there)), (False, True))
        self.assertEqual(self.run_it("remove", other), (0, ""))
        self.assertEqual(self.run_it("remove", self.brought + ".sh")[0], 1)
        self.assertTrue(os.path.exists(self.brought + ".sh"))
        self.assertEqual(self.run_it("remove"), (0, f"kyty-gpu-right removed: {self.there}\n"))
        self.assertFalse(os.path.exists(self.there))

    def test_put_right(self):
        def no_cap():
            os.remove(os.path.join(self.d, "state", f"{os.stat(self.there).st_ino}.cap"))

        def other():
            with open(self.there, "a") as f:
                f.write("!")

        def open_to_all():
            os.chmod(self.there, 0o755)

        def a_link():
            os.remove(self.there)
            os.symlink(self.brought, self.there)
        for wrong in (no_cap, other, open_to_all, a_link):
            with self.subTest(wrong.__name__):
                self.run_it("install", "1000")
                wrong()
                self.assertEqual(self.run_it("install", "1000")[0], 0)
                self.assertFalse(os.path.islink(self.there))
                self.assertTrue(self.right())

    def test_without_capabilities(self):
        self.run_it("install", "1000")
        os.chmod(self.there, 0o755)  # (so that it is looked at again)
        with open(os.path.join(self.d, "state", "nocaps"), "w"):
            pass
        self.assertEqual(self.run_it("install", "1000", self.there)[0], 3)
        self.assertEqual(os.listdir(os.path.join(self.d, "bin")), [])

    def test_without_setcap(self):
        os.remove(os.path.join(self.d, "tools", "setcap"))
        self.assertEqual(self.run_it("install", "1000")[0], 3)
        self.assertEqual(os.listdir(os.path.join(self.d, "bin")), [])

    def test_nothing_beside_it(self):
        os.remove(self.brought)
        code, said = self.run_it("install", "1000")
        self.assertEqual(code, 3)
        self.assertIn("nothing installed", said)
        self.assertEqual(os.listdir(os.path.join(self.d, "bin")), [])

    def test_more_than_the_right_is_wrong(self):
        self.run_it("install", "1000")
        with open(os.path.join(self.d, "state", f"{os.stat(self.there).st_ino}.cap"), "w") as f:
            f.write("cap_chown,cap_sys_nice=p")
        self.run_it("install", "1000")
        self.assertTrue(self.right())

    def test_a_folder_in_its_place(self):
        os.mkdir(self.there)
        self.assertNotEqual(self.run_it("install", "1000")[0], 0)
        self.assertEqual(os.listdir(self.there), [])

    def test_not_for_root(self):
        self.assertEqual(self.run_it("install", "0")[0], 3)
        self.assertEqual(os.listdir(os.path.join(self.d, "bin")), [])

    def test_removed(self):
        self.run_it("install", "1000")
        self.assertEqual(self.run_it("remove")[0], 0)
        self.assertFalse(os.path.exists(self.there))

    def test_no_such_group(self):
        self.assertNotEqual(self.run_it("install", "nobody-has-it")[0], 0)
        self.assertEqual(os.listdir(os.path.join(self.d, "bin")), [])


class Sources(unittest.TestCase):
    """As root only what the plugin brought itself is run, and only what lies beside the script is installed."""

    def test_only_the_own_copy(self):
        with open(os.path.join(REPO, "decky-plugin", "main.py"), encoding="utf-8") as f:
            main = f.read()
        self.assertRegex(main, r'GPU_RIGHT = os\.path\.join\(decky\.DECKY_PLUGIN_DIR, "kyty-gpu-right\.sh"\)')
        self.assertEqual(len(re.findall(r"kyty-gpu-right\.sh", main)), 1)
        places = re.search(r"GPU_RIGHT_AT = \(([^)]*)\)", main).group(1).replace('"', "").replace(",", "")
        with open(os.path.join(REPO, "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            self.assertIn(f"for a in {places}; do", f.read())
        for script in ("tools/bc250-lodhw/install-helper.sh", "packaging/appimage/install-helper.sh"):
            with open(os.path.join(REPO, script), encoding="utf-8") as f:
                text = f.read()
                self.assertNotIn("KYTY_HELPER_FILES/kyty-gpu-right", text)
                self.assertEqual(len(re.findall(r"--gpu-priority\b(?=\)| \])", text)), 1)  # (what that does: tools/bc250-gpu-right/test/run.sh)


class RunScript(unittest.TestCase):
    """The part of kytyps5-run.sh that chooses the starter, with folders of this test's."""

    def start(self, starter, **env):
        with open(os.path.join(REPO, "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            text = f.read()
        begin = text.index("\tRIGHT=()\n")
        text = text[begin:text.index("\n", text.index("export KYTY_GPU_RIGHT=", begin))]
        places = re.search(r"for a in ([^;]*); do", text).group(1)
        with tempfile.TemporaryDirectory() as d:
            emu, there, asked = (os.path.join(d, n) for n in ("emu", "kyty-gpu-right", "asked"))
            with open(emu, "w") as f:
                f.write("KYTY_GPU_RIGHT")
            if starter is not None:
                with open(there, "w") as f:
                    f.write("#!/bin/sh\necho >> '%s'\n%s\n" % (asked, starter))
                os.chmod(there, 0o755)
            r = subprocess.run(["bash", "-uc", text.replace(places, "/nowhere '%s'" % d) + '\necho "${#RIGHT[@]} ${KYTY_GPU_RIGHT:-none}"'],
                               env=dict({"PATH": os.environ["PATH"], "EMU": emu, "KYTY_GPU_RIGHT": "/left/over"}, **env), capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stderr), (0, ""))
            return r.stdout.strip().replace(d, "D"), os.path.exists(asked)

    def test_off(self):
        for env in ({}, {"KYTY_PRESENT_QUEUE_HIGH": ""}, {"KYTY_PRESENT_QUEUE_HIGH": "0"}, {"KYTY_PRESENT_QUEUE_HIGH": "1", "KYTY_PRESENT_QUEUE": "0"}):
            with self.subTest(env=env):
                self.assertEqual(self.start("exit 0", **env), ("0 none", False))  # (the starter is not even tried)

    def test_on(self):
        self.assertEqual(self.start("exit 0", KYTY_PRESENT_QUEUE_HIGH="1"), ("1 D/kyty-gpu-right", True))

    def test_on_without_a_starter_that_works(self):
        self.assertEqual(self.start(None, KYTY_PRESENT_QUEUE_HIGH="1"), ("0 none", False))
        self.assertEqual(self.start("exit 126", KYTY_PRESENT_QUEUE_HIGH="1"), ("0 none", True))


if __name__ == "__main__":
    unittest.main()
