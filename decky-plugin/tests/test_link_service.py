"""KytyLink's service: tools/kytyps5-native/kytyps5-link.py (switch, unit, list of titles), with a made-up systemctl and a made-up Kyty. All titles are made up.
What main.py makes of it: test_link_plugin.py.

    python3 -m unittest discover -s decky-plugin/tests"""
import importlib.util
import json
import os
import re
import shutil
import stat
import struct
import subprocess
import tempfile
import time
import unittest

from test_trophies import TMP

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..", "..")
SCRIPT = os.path.join(REPO, "tools", "kytyps5-native", "kytyps5-link.py")

SYSTEMCTL = """#!/usr/bin/env python3
import os, sys
units = os.path.join(os.environ["HOME"], ".config/systemd/user")
unit, wanted = os.path.join(units, "kytylink.service"), os.path.join(units, "default.target.wants/kytylink.service")
here, words = os.path.dirname(os.path.abspath(__file__)), sys.argv[1:]
with open(os.path.join(here, "asked"), "a") as f:
    f.write(" ".join(words) + (" (switched off)" if not os.path.exists(os.path.join(os.environ["HOME"], ".config/KytyPS5-Native/kytylink")) else "") + "\\n")
assert words.pop(0) == "--user" and os.environ["XDG_RUNTIME_DIR"]
if os.path.exists(os.path.join(here, "broken")):
    print("Failed to connect to bus: No medium found")
    sys.exit(1)
if words[0] == "enable":
    os.makedirs(os.path.dirname(wanted), exist_ok=True)
    os.symlink(unit, wanted)
elif words[0] == "disable":
    assert os.path.exists(unit)
    os.remove(wanted)
    os.rmdir(os.path.dirname(wanted))
elif words[0] in ("start", "restart"):
    assert os.path.exists(unit)
"""

KYTY = """#!/bin/sh
# KytyLink: ready at   --link-service
echo "$@" >> "${0%/*}/asked"
case $1 in
--zar-cat) [ ! -e "${0%/*}/broken" ] && exec cat "$2.param" ;;
--supports-vr) grep -q headset "$2/eboot.bin" && echo yes || echo no ;;
esac
"""


def shortcuts(*entries):
    """Steam's shortcuts.vdf with (number, exe, options)."""
    out = b"\0shortcuts\0"
    for i, (number, exe, options) in enumerate(entries):
        out += b"\0%d\0" % i + b"\x02appid\0" + struct.pack("<I", number) + b"\x01AppName\0Made-up\0"
        out += b"\x01Exe\0" + exe.encode() + b"\0" + b"\x01LaunchOptions\0" + options.encode() + b"\0" + b"\0tags\0\x010\0one\0\x08" + b"\x08"
    return out + b"\x08\x08"


class Case(unittest.TestCase):
    def setUp(self):
        if os.geteuid() == 0 and self._testMethodName != "test_root_writes_nothing":
            self.skipTest("the player is not root")
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.home = os.path.join(self.dir, "home")
        self.bin, self.kyty, self.games = (os.path.join(self.dir, d) for d in ("bin", "kyty 100% $x", "games"))
        for d in (self.home, self.bin, self.kyty, self.games):
            os.makedirs(d)
        self.config = os.path.join(self.home, ".config/KytyPS5-Native")
        self.folder = os.path.join(self.config, "kytylink.d")
        self.titles_file = os.path.join(self.folder, "titles.json")
        self.unit = os.path.join(self.home, ".config/systemd/user/kytylink.service")
        self.program(os.path.join(self.bin, "systemctl"), SYSTEMCTL)
        self.program(os.path.join(self.kyty, "kyty_emulator"), KYTY)
        self.script, self.proc = os.path.join(self.kyty, "kytyps5-link.py"), os.path.join(self.dir, "proc")
        os.mkdir(self.proc)
        with open(SCRIPT, encoding="utf-8") as f:
            text = f.read()
        self.assertEqual(text.count('\nPROC = "/proc"\n'), 1)  # it sees this test's processes alone, no emulator that runs on this machine
        self.put(self.script, text.replace('\nPROC = "/proc"\n', "\nPROC = %r\n" % self.proc))
        self.env = {"HOME": self.home, "PATH": self.bin + ":" + os.environ["PATH"], "XDG_RUNTIME_DIR": self.dir}
        self.addCleanup(shutil.rmtree, self.dir, True)

    def program(self, path, text):
        with open(path, "w") as f:
            f.write(text)
        os.chmod(path, 0o755)

    def put(self, path, text, mode="w"):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, mode) as f:
            f.write(text)

    def game(self, tid, name="", folder=None, eboot="none"):
        path = os.path.join(folder or self.games, tid + "-app")
        self.put(os.path.join(path, "sce_sys/param.json"), json.dumps(
            {"titleId": tid, "localizedParameters": {"defaultLanguage": "de-DE", "de-DE": {"titleName": name or "Made-up " + tid}}}))
        self.put(os.path.join(path, "eboot.bin"), eboot)
        return path

    def asked(self, folder=None):
        path = os.path.join(folder or self.bin, "asked")
        try:
            with open(path) as f:
                out = f.read().splitlines()
        except FileNotFoundError:
            return []
        os.remove(path)
        return out

    def run_it(self, *words, **known):
        """(exit status, what it said)"""
        known.setdefault("folder", self.games)
        p = subprocess.run(["python3", self.script, *words, "--decky"], input=json.dumps(known), env=self.env, capture_output=True, text=True, timeout=120)
        return p.returncode, (p.stdout + p.stderr).strip()

    def titles(self):
        with open(self.titles_file, encoding="utf-8") as f:
            doc = json.load(f)
        self.assertEqual(doc["version"], 1)
        return doc["titles"]

    def files(self):
        return sorted(os.path.relpath(os.path.join(d, name), self.home) for d, _, names in os.walk(self.home) for name in names)

    ON = [".config/KytyPS5-Native/kytylink", ".config/KytyPS5-Native/kytylink.d/titles.json", ".config/systemd/user/default.target.wants/kytylink.service",
          ".config/systemd/user/kytylink.service"]


class Service(Case):
    def test_by_the_run_script(self):
        """--kytylink on and off, without the plugin; which games support VR is looked for in a unit of its own."""
        run = shutil.copy(os.path.join(REPO, "tools/kytyps5-native/kytyps5-run.sh"), self.kyty)
        self.program(os.path.join(self.bin, "systemd-run"), "#!/bin/sh\necho \"$*\" > \"${0%/*}/unit\"\nshift 3\nexec \"$@\"\n")
        self.game("MADE00001", folder=os.path.join(self.home, "Games"), eboot="headset")

        def by_script(*words):
            p = subprocess.run(["bash", run, *words], env=self.env, capture_output=True, text=True, timeout=120)
            return p.returncode, (p.stdout + p.stderr).strip()
        self.assertEqual(by_script("--kytylink", "on")[0], 0)
        self.assertEqual([(t["id"], t["vr"]) for t in self.titles()], [("MADE00001", True)])
        with open(os.path.join(self.bin, "unit")) as f:
            self.assertEqual(f.read(), "--user --collect --quiet python3 %s list\n" % self.script)
        self.assertEqual(set(self.ON) - set(self.files()), set())
        self.assertEqual(by_script("--kytylink", "off"), (0, "KytyLink: off"))
        self.assertFalse(set(self.ON) & set(self.files()))
        for wrong in ((), ("maybe",)):
            self.assertEqual(by_script("--kytylink", *wrong)[0], 2)
        self.program(os.path.join(self.kyty, "kyty_emulator"), "#!/bin/sh\n")
        self.assertEqual(by_script("--kytylink", "on"), (1, "Not in this Kyty"))

    def test_on_off_and_on_again(self):
        self.game("MADE00001")
        for _ in range(2):
            self.assertEqual(self.run_it("on"), (0, "KytyLink: on"))
            self.assertEqual(self.files(), self.ON)
            self.assertEqual(self.asked(), ["--user daemon-reload", "--user enable kytylink.service", "--user restart kytylink.service"])
            self.assertEqual([stat.S_IMODE(os.stat(p).st_mode) for p in (self.folder, self.titles_file, self.unit)], [0o700, 0o600, 0o644])
            before = os.stat(self.titles_file).st_mtime_ns
            self.assertEqual(self.run_it("on")[0], 0)  # again: nothing is another, but it has to run
            self.assertEqual(self.asked(), ["--user start kytylink.service"])
            self.assertEqual(os.stat(self.titles_file).st_mtime_ns, before)
            self.put(os.path.join(self.folder, "service.lock"), "")
            self.put(os.path.join(self.folder, "devices"), "KytyLink devices 1\nend\n")
            self.put(os.path.join(self.home, ".cache/KytyPS5-Native/link-art/MADE00001.jpg"), "")  # the service's copies of the pictures
            self.assertEqual(self.run_it("off"), (0, "KytyLink: off"))
            # The switch goes first: by that the service knows.
            self.assertEqual(self.asked(), ["--user disable --now kytylink.service (switched off)", "--user daemon-reload (switched off)"])
            self.assertEqual(self.files(), [".config/KytyPS5-Native/kytylink.d/devices", ".config/KytyPS5-Native/kytylink.d/service.lock"])
            self.assertEqual(self.run_it("off"), (0, "KytyLink: off"))
            self.assertEqual(self.asked(), [])
            os.remove(os.path.join(self.folder, "service.lock"))
            os.remove(os.path.join(self.folder, "devices"))

    def test_the_unit(self):
        self.run_it("on")
        with open(self.unit) as f:
            lines = f.read().splitlines()
        for line in ("Type=simple", "Restart=always", "RestartSec=1", "StartLimitIntervalSec=0", "NoNewPrivileges=yes", "MemoryMax=192M", "TasksMax=32",
                     "WantedBy=default.target"):
            self.assertIn(line, lines)
        self.assertLess(lines.index("[Unit]"), lines.index("StartLimitIntervalSec=0"))
        self.assertLess(lines.index("StartLimitIntervalSec=0"), lines.index("[Service]"))
        self.assertIn('ExecStart="%s/kyty 100%%%% $x/kyty_emulator" --link-service' % self.dir, lines)
        for wrong in ("a \"b", "it's", "back\\slash"):
            kyty = os.path.join(self.dir, wrong)
            shutil.copytree(self.kyty, kyty)
            p = subprocess.run(["python3", os.path.join(kyty, "kytyps5-link.py"), "on"], env=self.env, capture_output=True, text=True)
            self.assertEqual((p.returncode, p.stderr[:20]), (1, "Service: no unit for"), wrong)
        analyze = shutil.which("systemd-analyze")
        if analyze:  # as systemd itself reads it
            p = subprocess.run([analyze, "verify", "--user", self.unit], capture_output=True, text=True, env={**os.environ, "HOME": self.home})
            self.assertNotIn("kytylink.service", p.stdout + p.stderr)

    def test_an_update(self):
        """Kyty is another program at another place, or its unit was one of before: list alone brings that about."""
        self.run_it("on")
        self.asked()
        with open(self.unit, "a") as f:
            f.write("# before\n")
        self.assertEqual(self.run_it("list")[0], 0)
        self.assertEqual(self.asked(), ["--user daemon-reload", "--user restart kytylink.service"])
        self.assertEqual(self.files(), self.ON)
        self.program(os.path.join(self.kyty, "kyty_emulator"), KYTY.replace("ready at", ""))  # one without KytyLink: the switch stays
        self.assertEqual(self.run_it("list")[0], 0)
        self.assertEqual(self.files(), self.ON[:1])
        self.assertEqual(self.run_it("on"), (1, "Not in this Kyty"))
        self.program(os.path.join(self.kyty, "kyty_emulator"), KYTY)
        self.run_it("list")
        self.assertEqual(self.files(), self.ON)

    def test_what_an_off_that_was_cut_short_has_left(self):
        self.run_it("on")
        os.remove(os.path.join(self.config, "kytylink"))
        self.assertEqual(self.run_it("list"), (0, "KytyLink: off"))
        self.assertEqual(self.files(), [])
        self.put(os.path.join(self.config, "kytylink"), "on\n")  # the word of before
        self.run_it("list")
        self.assertEqual(self.files(), [".config/KytyPS5-Native/kytylink"])

    def test_without_the_users_systemd(self):
        self.put(os.path.join(self.bin, "broken"), "")
        self.assertEqual(self.run_it("on"), (1, "Service: Failed to connect to bus: No medium found"))
        self.assertEqual(self.files(), self.ON[:2])  # each title has its own door then
        os.remove(os.path.join(self.bin, "broken"))
        self.assertEqual(self.run_it("on")[0], 0)
        self.assertEqual(self.files(), self.ON)
        self.put(os.path.join(self.bin, "broken"), "")
        self.assertEqual(self.run_it("off")[0], 1)
        self.assertEqual(self.files(), [])

    def test_off_while_the_list_is_made(self):
        """A list that took long does not come back."""
        os.mkfifo(os.path.join(self.dir, "slow"))
        self.program(os.path.join(self.kyty, "kyty_emulator"), KYTY.replace("exec cat", "read x < '%s/slow'; exec cat" % self.dir))
        self.put(os.path.join(self.games, "a.zar"), "")
        self.put(os.path.join(self.games, "a.zar.param"), '{"titleId": "MADE00001"}')
        p = subprocess.Popen(["python3", self.script, "on"], env={**self.env, "HOME": self.home}, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        os.symlink(self.games, os.path.join(self.home, "Games"))
        with open(os.path.join(self.dir, "slow"), "w") as f:  # it is in the middle of it
            self.assertEqual(self.run_it("off")[0], 0)
            f.write("\n")
        self.assertEqual(p.communicate(timeout=30)[1].strip(), "Switched off meanwhile")
        os.remove(os.path.join(self.home, "Games"))
        self.assertEqual(self.files(), [])

    def test_the_list(self):
        one = self.game("MADE00001", "One®  two")
        self.game("MADE00002")
        far = self.game("MADE00003", folder=os.path.join(self.dir, "far away"))
        own = self.game("MADE00004")
        self.put(os.path.join(self.games, "MADE00002.zar"), "packed as well")
        self.put(os.path.join(self.games, "MADE00002.zar.param"), '{"titleId": "MADE00002"}')
        self.put(os.path.join(self.games, "five.zar"), "packed")
        self.put(os.path.join(self.games, "five.zar.param"), '{"titleId": "MADE00005", "localizedParameters": {"en-US": {"titleName": "Five"}}}')
        self.put(os.path.join(self.games, "no-game/readme"), "")
        for wrong in ("../../etc", "-x", "a b", "A" * 33):
            self.put(os.path.join(self.games, "wrong%d" % len(wrong), "sce_sys/param.json"), json.dumps({"titleId": wrong}))
        self.put(os.path.join(self.games, "MADE00001.overlay/sce_sys/param.json"),
                 '{"titleId": "MADE00001", "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": "Over it"}}}')
        self.put(os.path.join(self.home, ".local/share/KytyPS5-Native/logs/MADE00005.log"), "")
        os.utime(os.path.join(self.home, ".local/share/KytyPS5-Native/logs/MADE00005.log"), (1790000000, 1790000000))
        run = '"%s/kytyps5-run.sh"' % self.kyty
        steam = os.path.join(self.home, ".local/share/Steam")
        for user, entries in (("11", [(5, run, '"%s"' % one)]), ("22", [
                (4000000001, run, '"%s" --keep-steam --console-language=4 --other $(rm)' % one), (7, '"/usr/bin/other"', '"%s"' % one),
                (8, '"/x/KytyPS5-Native-1.AppImage"', '"%s" "--addcont-dir=/a b"' % far), (9, run, '"broken'), (10, run, ""),
                (11, run, '"%s" --keep-steam --console-language=4' % own)])):
            self.put(os.path.join(steam, "userdata", user, "config/shortcuts.vdf"), shortcuts(*entries), "wb")
        self.put(os.path.join(steam, "config/loginusers.vdf"), '"users"\n{\n"%d"\n{\n"MostRecent" "0"\n}\n"%d"\n{\n"mostrecent"\t\t"1"\n}\n}\n' % (
            0x0110000100000000 + 11, 0x0110000100000000 + 22))
        self.assertEqual(self.run_it("on", "--no-look", games={"MADE00004": {"appid": 11, "keep_steam": False}, "MADE00002": {"appid": 0}},
                                     shortcuts=[{"path": os.path.join(self.games, "five.zar"), "appid": 12}, {"path": one, "appid": 13}])[0], 0)
        got = self.titles()
        self.assertEqual([t["id"] for t in got], ["MADE00005", "MADE00002", "MADE00003", "MADE00004", "MADE00001"])  # played last, then by name
        t = {x["id"]: x for x in got}
        self.assertEqual(t["MADE00001"], {"id": "MADE00001", "name": "Over it", "path": one, "steam": str(4000000001 << 32 | 0x02000000),
                                          "options": ["--keep-steam", "--console-language=4"], "vr": False, "last_played": 0})
        self.assertEqual((t["MADE00002"]["path"], t["MADE00002"].get("steam")), (os.path.join(self.games, "MADE00002-app"), None))
        self.assertEqual((t["MADE00003"]["steam"], t["MADE00003"]["options"]), (str(8 << 32 | 0x02000000), ["--addcont-dir=/a b"]))
        self.assertEqual((t["MADE00004"]["steam"], t["MADE00004"]["options"]), (str(11 << 32 | 0x02000000), ["--console-language=4"]))  # the plugin's word
        self.assertEqual((t["MADE00005"]["name"], t["MADE00005"]["steam"], t["MADE00005"]["last_played"]), ("Five", str(12 << 32 | 0x02000000), 1790000000))
        # Archives are not read again, and one that cannot be read for a moment stays. A drive that is away keeps its titles.
        self.asked(self.kyty)
        self.put(os.path.join(self.kyty, "broken"), "")
        with open(os.path.join(self.games, "five.zar"), "a") as f:
            f.write("+")
        shutil.rmtree(os.path.dirname(far))
        shutil.rmtree(own)
        self.run_it("list", "--no-look")
        self.assertEqual({x["id"]: x["name"] for x in self.titles()},
                         {"MADE00005": "Five", "MADE00002": "Made-up MADE00002", "MADE00003": "Made-up MADE00003", "MADE00004": "Made-up MADE00004", "MADE00001": "Over it"})
        self.assertEqual(sorted(self.asked(self.kyty)), ["--zar-cat %s sce_sys/param.json" % os.path.join(self.games, n)
                                                         for n in ("MADE00002.zar", "five.zar")])  # (the first is not on the list: the folder is)
        for user in ("11", "22"):
            self.put(os.path.join(steam, "userdata", user, "config/shortcuts.vdf"), "rubbish")
        self.run_it("list", "--no-look")
        self.assertEqual([x["id"] for x in self.titles()], ["MADE00005", "MADE00002", "MADE00003", "MADE00001"])  # deleted: the folder is there and it is not

    def test_which_titles_support_vr(self):
        self.game("MADE00001", eboot="headset")
        self.game("MADE00002")
        self.game("MADE00003")
        self.put(os.path.join(self.config, "vr/MADE00003"), "off\n")
        vr = lambda: {t["id"]: t["vr"] for t in self.titles()}
        self.run_it("on", "--no-look")
        self.assertEqual(vr(), {"MADE00001": False, "MADE00002": False, "MADE00003": True})
        self.assertEqual(self.asked(self.kyty), [])
        self.put(os.path.join(self.proc, "7/comm"), "kyty_emulator\n")
        self.put(os.path.join(self.proc, "7/cmdline"), "kyty_emulator\0/games/one\0")
        self.run_it("list")
        self.assertEqual((vr()["MADE00001"], self.asked(self.kyty)), (False, []))  # a game runs
        shutil.rmtree(os.path.join(self.proc, "7"))
        self.run_it("list")
        self.assertEqual(vr(), {"MADE00001": True, "MADE00002": False, "MADE00003": True})
        self.assertEqual(len(self.asked(self.kyty)), 3)
        self.run_it("list")
        self.assertEqual(self.asked(self.kyty), [])  # once for each program
        self.game("MADE00002", eboot="a headset")
        self.run_it("list", "--no-look")
        self.assertFalse(vr()["MADE00002"])
        self.run_it("list")
        self.assertTrue(vr()["MADE00002"])
        self.assertEqual(len(self.asked(self.kyty)), 1)

    def test_no_title_is_asked_beside_a_game(self):
        self.game("MADE00001", eboot="headset")
        self.put(os.path.join(self.proc, "7/comm"), "kyty_emulator\n")
        for words, asks in ((("--game", "x"), 0), (("--link-service",), 1)):  # the service is the same program and there all the time
            self.put(os.path.join(self.proc, "7/cmdline"), "".join(w + "\0" for w in ("/k/kyty_emulator", *words)))
            self.run_it("on")
            self.assertEqual(len(self.asked(self.kyty)), asks, words)
            self.assertEqual([t["vr"] for t in self.titles()], [bool(asks)])

    def test_a_thousand_titles(self):
        for i in range(1005):
            self.game("MADE%05d" % i, "Made-up title with a name that is not short at all %d" % i)
        since = time.monotonic()
        self.assertEqual(self.run_it("on", "--no-look")[0], 0)
        self.assertLess(time.monotonic() - since, 20)
        self.assertEqual(len(self.titles()), 1000)
        self.assertLess(os.path.getsize(self.titles_file), 1 << 20)

    def test_a_megabyte_at_most(self):
        spec = importlib.util.spec_from_file_location("kytyps5_link", SCRIPT)
        link = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(link)
        link.FOLDER, link.TITLES = self.dir, os.path.join(self.dir, "titles.json")
        link.write_titles([{"id": "MADE%05d" % i, "name": "é" * 100, "path": "/" + "x" * 4000} for i in range(1000)])
        with open(link.TITLES, encoding="utf-8") as f:
            titles = json.load(f)["titles"]
        self.assertGreater(len(titles), 200)
        self.assertLessEqual(os.path.getsize(link.TITLES), 1 << 20)
        self.assertEqual(titles[0]["id"], "MADE00000")
        with self.assertRaises(ValueError):
            link.vdf(b"\0shortcuts\0\x09x\0")

    def test_wrong_words(self):
        for words in ((), ("what",), ("on", "--what")):
            p = subprocess.run(["python3", self.script, *words], env=self.env, capture_output=True, text=True, stdin=subprocess.DEVNULL)
            self.assertEqual((p.returncode, p.stdout), (2, ""), words)
        self.assertEqual(self.files(), [])


class Words(unittest.TestCase):
    def read(self, *path):
        with open(os.path.join(REPO, *path), encoding="utf-8") as f:
            return f.read()

    def test_the_words_are_kytys(self):
        script = self.read("tools", "kytyps5-native", "kytyps5-link.py")
        self.assertIn(re.search(r'MARK = b"([^"]+)"', script).group(1), self.read("src", "graphics", "presentation", "link", "host.cpp"))
        kyty = self.read("src", "main.cpp")
        if "link-service" in kyty:  # (the service's own part)
            self.assertIn(re.search(r'OPTION = "([^"]+)"', script).group(1), kyty)
        self.assertIn("SHARE/logs/$TITLE.log", self.read("tools", "kytyps5-native", "kytyps5-run.sh"))


if __name__ == "__main__":
    unittest.main()
