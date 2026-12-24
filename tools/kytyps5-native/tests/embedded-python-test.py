#!/usr/bin/env python3
"""The shell scripts parse, and so does the Python inside them (python3 -c '...').

An apostrophe inside such a block, in a comment too, ends the shell's string: python3 then gets half the program and
stops with a syntax error, only when that line runs. bash -n does not see it. Each block is read here up to the quote
that ends it for the shell, compiled, and must be followed by the end of the word.
Usage: python3 tools/kytyps5-native/tests/embedded-python-test.py [file...]   (default: every bash/sh script in git)
Exit status 0 when every check passed.
"""
import re
import subprocess
import sys
from pathlib import Path

START = re.compile(r"\bpython3?(?: +-[A-Za-z]+)* +-[A-Za-z]*c +'")
QUOTE = "'\\''"  # how a shell string holds an apostrophe


def scripts():
    top = subprocess.run(["git", "rev-parse", "--show-toplevel"], cwd=Path(__file__).parent, check=True,
                         capture_output=True, text=True).stdout.strip()
    names = subprocess.run(["git", "ls-files", "-z", "tools", "packaging", "decky-plugin"], cwd=top, check=True,
                           capture_output=True, text=True).stdout.split("\0")
    for name in filter(None, names):
        path = Path(top, name)
        if path.is_file() and not path.is_symlink():
            with path.open("rb") as f:
                if re.match(rb"#! ?/(usr/)?bin/(env )?(ba)?sh\b", f.readline()):
                    yield path


def blocks(text):
    for m in START.finditer(text):
        end = m.end()
        while True:
            end = text.find("'", end)
            if end < 0 or not text.startswith(QUOTE, end):
                break
            end += len(QUOTE)
        line = text.count("\n", 0, m.start()) + 1
        if end < 0:
            yield line, text[m.end():], ""
        else:
            yield line, text[m.end():end].replace(QUOTE, "'"), text[end + 1:end + 2]


def main():
    paths = [Path(a) for a in sys.argv[1:]] or list(scripts())
    fails = count = 0
    for path in paths:
        shell = subprocess.run(["bash", "-n", str(path)], capture_output=True, text=True)
        if shell.returncode:
            fails += 1
            print("FAIL %s: bash -n: %s" % (path, shell.stderr.strip()))
        for line, code, after in blocks(path.read_text(errors="replace")):
            count += 1
            problem = ""
            try:
                compile(code, "%s:%d" % (path, line), "exec")
            except SyntaxError as e:
                problem = "line %s of the block: %s" % (e.lineno, e.msg)
            if after and after not in " \t\n;|&)\"`":
                problem += "%sthe string goes on after its end (an apostrophe inside?)" % (problem and "; ")
            if problem:
                fails += 1
                print("FAIL %s:%d: %s" % (path, line, problem))
    print("%d scripts, %d Python blocks, %d failed" % (len(paths), count, fails))
    if not paths or (len(sys.argv) == 1 and not count):
        print("FAIL nothing was checked")
        return 1
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
