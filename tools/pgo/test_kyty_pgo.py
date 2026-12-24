#!/usr/bin/env python3
"""What tools/pgo/kyty-pgo answers about a profile: python3 -B tools/pgo/test_kyty_pgo.py. LLVM's two tools are scripts of this test's, so none is needed."""
import os, stat, subprocess, sys, tempfile, time, unittest

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "kyty-pgo")
# Two functions with 90 and 10 % of the counted work, each in a file of its own.
PROFILE = "".join(f"  {name}:\n    Hash: 0x{code:x}\n    Counters: 1\n    Block counts: [{n}]\n" for name, code, n in (("_Zbig", 1, 90), ("_Zsmall", 2, 10)))
BIG, SMALL = "src/graphics/big.cpp", "src/graphics/deep/small.cpp"


class Pgo(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        for name, text in (("llvm-profdata", "#!/bin/sh\ncat \"$(dirname \"$0\")/../profile.txt\"\n"), ("llvm-dis", "#!/bin/sh\ncat \"$1\"\n")):
            self.write("bin/" + name, text)
            os.chmod(self.at("bin/" + name), stat.S_IRWXU)
        self.write("profile.txt", PROFILE)
        self.write(BIG, "big")
        self.write(SMALL, "small")
        self.write("p.profdata", "")
        self.note({BIG: "0" * 16, SMALL: "0" * 16})

    def at(self, path):
        return os.path.join(self.dir.name, path)

    def write(self, path, text):
        os.makedirs(os.path.dirname(self.at(path)), exist_ok=True)
        with open(self.at(path), "w") as f:
            f.write(text)

    def note(self, hashes):
        self.write("p.profdata.txt", "# 2026-12-24: 1 titles. Percent\n" + "".join(f"{p:.4f} {hashes[s]} {s}\n" for p, s in ((90, BIG), (10, SMALL))))

    def noted(self):
        with open(self.at("p.profdata.txt")) as f:
            return f.read()

    def tool(self, *args):
        done = subprocess.run([sys.executable, "-B", TOOL, *args], cwd=self.dir.name, env=dict(os.environ, LLVM_BIN=self.at("bin")), capture_output=True, text=True)
        return done.returncode, done.stdout + done.stderr

    def objects(self, big=1, small=2):
        """A counting build: what the compiler counts, as llvm-dis shows it."""
        for source, name, code in ((BIG, "_Zbig", big), (SMALL, "_Zsmall", small)):
            if code is not None:
                self.write(f"build/CMakeFiles/kyty_emulator.dir/{source}.o", f"@__profd_{name} = private global {{ i64 }} {{ i64 7, i64 {code}, ptr null }}\ndefine void @f()\n")

    def log(self, compiled, lost=()):
        self.write("ninja.log", "".join(f"[1/9] Building CXX object CMakeFiles/kyty_emulator.dir/{s}.o\n" for s in compiled) +
                   "[2/9] Building CXX object CMakeFiles/other_tests.dir/" + BIG + ".o\n" +
                   "".join(f"warning: x.cpp: function control flow change detected (hash mismatch) {n} Hash = 5 up to 9 count discarded [-Wbackend-plugin]\n" for n in lost))

    def test_note_of_a_whole_counting_build(self):
        self.objects()
        self.assertNotEqual(self.tool("age", "p.profdata")[0], 0)
        code, says = self.tool("fits", "--note", "p.profdata", "build")
        self.assertEqual(code, 0, says)
        self.assertIn("100.0 % of the counted work still fits; 0 of 2 functions do not", says)
        code, says = self.tool("age", "p.profdata")
        self.assertEqual(code, 0, says)
        self.assertIn("100 % of the counted work", says)

    def test_note_is_refused(self):
        was = self.noted()
        self.write("empty.log", "")
        self.log([BIG, SMALL])
        for built in ("empty.log", "ninja.log"):  # a log, of whatever build
            code, says = self.tool("fits", "--note", "p.profdata", built)
            self.assertNotEqual(code, 0)
            self.assertIn("needs the folder of a whole counting build", says)
        self.objects(small=None)  # a build that stopped
        code, says = self.tool("fits", "--note", "p.profdata", "build")
        self.assertNotEqual(code, 0)
        self.assertIn(SMALL + " is not in it", says)
        self.objects(big=5)  # the work no longer fits
        code, says = self.tool("fits", "--note", "p.profdata", "build")
        self.assertNotEqual(code, 0)
        self.assertIn("more than 5 %", says)
        self.objects()
        later = time.time() + 100
        os.utime(self.at(BIG), (later, later))  # changed since it was built
        code, says = self.tool("fits", "--note", "p.profdata", "build")
        self.assertNotEqual(code, 0)
        self.assertIn(BIG + " is newer", says)
        self.assertEqual(self.noted(), was)

    def test_a_log(self):
        self.log([BIG, SMALL], ["_Zsmall"])
        self.assertIn("90.0 % of the counted work still fits; 1 of 2 functions do not", self.tool("fits", "p.profdata", "ninja.log")[1])
        self.log([SMALL])  # an incremental build
        code, says = self.tool("fits", "p.profdata", "ninja.log")
        self.assertEqual(code, 0, says)
        self.assertNotIn("still fits", says)
        self.assertIn("0 functions with 0.00 % of the counted work do not fit any more in the 1 of 2 files that were compiled in this log (10 % of the work; of the rest nothing is known)", says)
        self.log([])  # the tests' objects are not the emulator's
        code, says = self.tool("fits", "p.profdata", "ninja.log")
        self.assertNotEqual(code, 0)
        self.assertIn("it says nothing of the profile", says)

    def test_a_missing_file_has_changed(self):
        self.objects()
        self.assertEqual(self.tool("fits", "--note", "p.profdata", "build")[0], 0)
        os.remove(self.at(BIG))
        self.assertIn("10 % of the counted work", self.tool("age", "p.profdata")[1])
        self.note({BIG: "-", SMALL: "-"})  # noted when neither was there
        code, says = self.tool("age", "p.profdata")
        self.assertNotEqual(code, 0)
        self.assertIn(" 0 % of the counted work", says)


if __name__ == "__main__":
    unittest.main()
