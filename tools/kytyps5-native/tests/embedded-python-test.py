#!/usr/bin/env python3
"""The shell scripts parse, and so does the Python inside them (python3 -c '...').

An apostrophe inside such a block, in a comment too, ends the shell's string: python3 then gets half the program and
stops with a syntax error, only when that line runs. bash -n does not see it. Each block is read here up to the quote
that ends it for the shell, compiled, and must be followed by the end of the word. A block of several lines must also end
with a quote at the start of a line: what an apostrophe cuts off may compile (`x = 0  # the readers' bars`).
Not seen: Python in double quotes, in a heredoc, or run through another path than python/python3.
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
    top = Path(__file__).resolve().parents[3]
    dirs = ["tools", "packaging", "decky-plugin"]
    try:
        names = subprocess.run(["git", "ls-files", "-z", *dirs], cwd=top, check=True, capture_output=True,
                               text=True).stdout.split("\0")
    except (OSError, subprocess.CalledProcessError):
        print("no git here: every script in the folders %s" % ", ".join(dirs))
        names = [str(p.relative_to(top)) for d in dirs for p in Path(top, d).rglob("*")
                 if not {"node_modules", "dist"} & set(p.relative_to(top).parts)]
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
            if "\n" in code and not code.endswith("\n"):
                problem += "%sa block of several lines ends in the middle of a line (an apostrophe inside?)" % (problem and "; ")
            if after and after not in " \t\n;|&)<>\"`":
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
