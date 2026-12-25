"""The shell scripts' embedded Python (tools/kytyps5-native/tests/embedded-python-test.py), run with the plugin's tests, and
the faults that check has to see."""
import os
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
CHECK = os.path.join(REPO, "tools", "kytyps5-native", "tests", "embedded-python-test.py")


class EmbeddedPythonTest(unittest.TestCase):
    def check(self, *args):
        return subprocess.run([sys.executable, CHECK, *args], capture_output=True, text=True)

    def script(self, body):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "s.sh")
            with open(path, "w") as f:
                f.write("#!/bin/bash\n" + body)
            return self.check(path)

    def test_the_scripts_in_the_tree(self):
        r = self.check()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_a_good_block(self):
        for body in ("python3 -c 'print(1)' > /dev/null\n", "python3 -c 'print(1)'>/dev/null\n",
                     "x | python3 -u -c '\nimport sys\nprint(1)\n' || true\n"):
            r = self.script(body)
            self.assertEqual(r.returncode, 0, r.stdout)

    def test_an_apostrophe_in_a_comment(self):
        for body in ("python3 -c '\nif 1:\n    # the download's own bar, it's cut\n    print(1)\n'\n",
                     # what is left before the apostrophe compiles, and a blank follows it
                     "python3 -c '\nx = 0  # both readers' bars, not the downloads' own\nprint(x)\n'\n"):
            r = self.script(body)
            self.assertEqual(r.returncode, 1, r.stdout)


if __name__ == "__main__":
    unittest.main()
