"""The VR headset row of the Decky plugin's backend (main.py): the file the launch wrapper reads, and which games have it.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import json
import os
import re
import tempfile
import unittest

from test_trophies import TMP, main

HERE = os.path.dirname(os.path.abspath(__file__))
TID = "PPSA00001"


class Vr(unittest.TestCase):
    NAMES = ("_ids", "CONFIG_DIR", "VR_DIR", "KYTYLINK", "LINK_FIREWALL", "PAD_DIR", "ENV_DIR", "ENV_DEFAULT", "SETTINGS", "_emulator", "_games", "_kyty")

    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = {n: getattr(main, n) for n in self.NAMES}
        main._ids = lambda: (os.getuid(), os.getgid())
        main.CONFIG_DIR = os.path.join(self.dir, "config")
        main.VR_DIR = os.path.join(main.CONFIG_DIR, "vr")
        main.KYTYLINK = os.path.join(main.CONFIG_DIR, "kytylink")
        main.LINK_FIREWALL = os.devnull  # (sh does nothing with it)
        main.PAD_DIR = os.path.join(main.CONFIG_DIR, "controllers")
        main.ENV_DIR = os.path.join(main.CONFIG_DIR, "env")
        main.ENV_DEFAULT = os.path.join(main.CONFIG_DIR, "env-default")
        main.SETTINGS = os.path.join(self.dir, "settings.json")
        main.Plugin._addons_lock = None  # (a lock belongs to the event loop of one call here)
        self.game = os.path.join(self.dir, "game")
        os.makedirs(os.path.join(self.game, "sce_sys"))
        main._games = lambda s=None: [{"title_id": TID, "name": "G", "path": self.game, "size": 1}]
        self.emulator = os.path.join(self.dir, "kyty_emulator")
        main._emulator = lambda: self.emulator
        main._kyty = lambda: {"emulator": self.emulator, "dir": self.dir}
        self.wrapper("--vr-auto")
        # Its answer is "yes" when the executable has the word headset in it (the overlay's first, as Kyty does).
        self.kyty("""[ $# = 2 ] && [ "$1" = --supports-vr ] || exit 1
f="$2/../%s.overlay/eboot.bin"; [ -f "$f" ] || f="$2/eboot.bin"; [ -f "$f" ] || exit 1
echo "$2" >> "$2/../asked"
echo 'SELF: a line of its log'
grep -q headset "$f" && echo yes || echo no
""" % TID)
        self.plugin = main.Plugin()

    def tearDown(self):
        for n, v in self.saved.items():
            setattr(main, n, v)
        main.Plugin._addons_lock = None

    def call(self, coro):
        main.Plugin._addons_lock = None
        return asyncio.run(coro)

    def kyty(self, text):
        with open(self.emulator, "w") as f:
            f.write("#!/bin/sh\n" + text)
        os.chmod(self.emulator, 0o755)

    def wrapper(self, text):
        with open(os.path.join(self.dir, "kytyps5-run.sh"), "w") as f:
            f.write(text)

    def asked(self):
        try:
            with open(os.path.join(self.dir, "asked")) as f:
                return len(f.readlines())
        except OSError:
            return 0

    def eboot(self, data):
        with open(os.path.join(self.game, "eboot.bin"), "wb") as f:
            f.write(data)

    def test_set(self):
        path = os.path.join(main.VR_DIR, TID)
        self.assertEqual(self.call(self.plugin.set_vr(TID, "automatic")), {"ok": True})
        with open(path) as f:
            self.assertEqual(f.read(), "automatic\n")
        self.assertEqual(self.call(self.plugin.set_vr(TID, "off")), {"ok": True})
        with open(path) as f:
            self.assertEqual(f.read(), "off\n")

    def test_refused(self):
        for title, mode in ((TID, "yes"), (TID, "on"), (TID, ""), (TID, None), ("", "off"), ("../x", "off"), ("..", "off"), ("a/b", "off")):
            self.assertFalse(self.call(self.plugin.set_vr(title, mode))["ok"], (title, mode))
        self.assertFalse(os.path.exists(main.VR_DIR))

    def test_kyty_says_which_game_supports_vr(self):
        self.eboot(b"headset")
        self.assertIs(main._supports_vr(self.game), True)
        self.eboot(b"")
        self.assertIs(main._supports_vr(self.game), False)
        os.remove(os.path.join(self.game, "eboot.bin"))
        self.assertIsNone(main._supports_vr(self.game))
        for text in ("echo yes; exit 1\n", "", "echo maybe\n", "echo yes; echo 'unknown option'\n"):  # (an older Kyty)
            self.kyty(text)
            self.assertIsNone(main._supports_vr(self.game), text)
        os.remove(self.emulator)
        self.assertIsNone(main._supports_vr(self.game))

    def test_kyty_knows_the_question(self):
        with open(os.path.join(HERE, "..", "..", "src", "main.cpp"), encoding="utf-8") as f:
            self.assertIn('argc == 3 && std::string_view(argv[1]) == "--supports-vr"', f.read())

    def test_an_archive_that_ends_early_has_no_labels(self):
        zar = os.path.join(self.dir, "g.zar")
        open(zar, "w").close()
        self.kyty("[ \"$1 $3\" = '--zar-cat eboot.bin' ] && printf 'nothing'\n")
        self.assertEqual(main._executable_labels(zar), set())
        self.kyty("printf 'half'; exit 1\n")
        self.assertIsNone(main._executable_labels(zar))

    def test_looked_at_once_per_executable(self):
        self.eboot(b"headset")
        self.assertIsNone(main._vr_title(main._load(), TID, self.game))
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": True})
        self.assertIs(main._vr_title(main._load(), TID, self.game), True)
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": True})
        self.assertEqual(self.asked(), 1)
        self.eboot(b"an update without it")
        self.assertIsNone(main._vr_title(main._load(), TID, self.game))
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": False})
        self.assertEqual(self.asked(), 2)
        self.assertIs(main._vr_title(main._load(), TID, self.game), False)
        self.assertFalse(self.call(self.plugin.find_headset("PPSA00002"))["ok"])

    def test_an_executable_laid_over_the_game_is_looked_at(self):
        """<title id>.overlay/eboot.bin is what the game gets; the game's own file stays as it was."""
        with open(os.path.join(self.game, "sce_sys", "param.json"), "w") as f:
            json.dump({"titleId": TID}, f)
        self.eboot(b"the game's own")
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": False})
        over = os.path.join(self.dir, TID + ".overlay")
        os.makedirs(over)
        with open(os.path.join(over, "eboot.bin"), "wb") as f:
            f.write(b"headset")
        self.assertIsNone(main._vr_title(main._load(), TID, self.game))
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": True})
        os.remove(os.path.join(over, "eboot.bin"))
        self.assertIsNone(main._vr_title(main._load(), TID, self.game))

    def test_the_key_of_an_executable(self):
        """The add-on search keeps its results by it as well: without an overlay it stays what it was."""
        with open(os.path.join(self.game, "sce_sys", "param.json"), "w") as f:
            json.dump({"titleId": TID}, f)
        self.eboot(b"1234")
        os.utime(os.path.join(self.game, "eboot.bin"), (5, 5))
        self.assertEqual(main._addon_key(self.game, TID), self.game + "|4|5")
        zar = os.path.join(self.dir, "g.zar")
        with open(zar, "wb") as f:
            f.write(b"123")
        os.utime(zar, (7, 7))
        self.assertEqual(main._addon_key(zar, TID), zar + "|3|7")
        over = os.path.join(self.dir, TID + ".overlay", "eboot.bin")
        os.makedirs(os.path.dirname(over))
        with open(over, "wb") as f:
            f.write(b"1234")
        os.utime(over, (5, 5))
        for path in (self.game, zar):  # (Kyty's --zar-cat takes it for an archive too)
            self.assertEqual(main._addon_key(path, TID), over + "|4|5")
        self.assertEqual(main._addon_key(os.path.join(self.dir, "none"), "PPSA00002"), "")

    def test_a_damaged_entry_counts_as_none(self):
        self.eboot(b"headset")
        for headset in (None, "x", [], 1, {TID: None}, {TID: "x"}, {TID: [1]}, {TID: {"key": None}}, {TID: {}}):
            with open(main.SETTINGS, "w") as f:
                json.dump({"headset": headset, "games_dir": "/kept"}, f)
            self.assertIsNone(self.call(self.plugin.get_game(TID))["vr_title"], headset)
            self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": True}, headset)
            self.assertIs(self.call(self.plugin.get_game(TID))["vr_title"], True, headset)
            self.assertEqual(main._load()["games_dir"], "/kept")

    def test_an_unreadable_executable_is_looked_at_again(self):
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": False, "uses": False})
        self.assertNotIn("headset", main._load())

    def test_what_is_remembered_is_bounded(self):
        with open(main.SETTINGS, "w") as f:
            json.dump({"headset": {"T%d" % i: {"key": "k", "uses": True} for i in range(main.SHORTCUT_GAMES_MAX)}}, f)
        self.eboot(b"")
        self.call(self.plugin.find_headset(TID))
        seen = main._load()["headset"]
        self.assertEqual(len(seen), main.SHORTCUT_GAMES_MAX)
        self.assertNotIn("T0", seen)
        self.assertIn(TID, seen)

    def test_a_game_with_the_setting_keeps_its_row(self):
        """Set in the Home menu, which also knows what the game's other modules need."""
        self.eboot(b"")
        for word, row in (("automatic", True), ("on", True), ("off", True), ("maybe", None)):
            os.makedirs(main.VR_DIR, exist_ok=True)
            with open(os.path.join(main.VR_DIR, TID), "w") as f:
                f.write(word + "\n")
            self.assertIs(main._vr_title({}, TID, self.game), row, word)

    def test_get_game(self):
        self.eboot(b"headset")
        g = self.call(self.plugin.get_game(TID))
        self.assertEqual((g["vr"], g["vr_title"]), ("automatic", None))
        self.call(self.plugin.find_headset(TID))
        g = self.call(self.plugin.get_game(TID))
        self.assertEqual((g["vr"], g["vr_title"]), ("automatic", True))  # nothing is set
        self.call(self.plugin.set_vr(TID, "off"))
        self.assertEqual(self.call(self.plugin.get_game(TID))["vr"], "off")
        self.call(self.plugin.set_vr(TID, "automatic"))
        g = self.call(self.plugin.get_game(TID))
        self.assertEqual((g["vr"], g["vr_title"]), ("automatic", True))
        with open(os.path.join(main.VR_DIR, TID), "w") as f:
            f.write("on\n")  # what it was called before
        for on in (True, False):  # it is not KytyLink's
            self.call(self.plugin.set_kytylink(on))
            g = self.call(self.plugin.get_game(TID))
            self.assertEqual((g["vr"], g["vr_title"]), ("automatic", True))

    def test_an_older_kyty_is_said_and_not_asked(self):
        """It cannot say which game supports VR: every game has the row then, greyed, but for those known to have none."""
        self.eboot(b"headset")
        self.wrapper("a run script of before")
        g = self.call(self.plugin.get_game(TID))
        self.assertEqual((g["vr_supported"], g["vr_title"]), (False, True))  # (a page asks for null only)
        self.assertEqual(self.call(self.plugin.find_headset(TID)), {"ok": True, "uses": True})
        self.assertEqual(self.asked(), 0)
        self.assertNotIn("headset", main._load())
        self.wrapper("--vr-auto")  # the update
        g = self.call(self.plugin.get_game(TID))
        self.assertEqual((g["vr_supported"], g["vr_title"]), (True, None))
        self.eboot(b"")
        self.call(self.plugin.find_headset(TID))
        self.wrapper("a run script of before")
        self.assertIs(self.call(self.plugin.get_game(TID))["vr_title"], False)

    def test_the_codec_is_looked_for_where_kyty_looks(self):
        program, copy, system = (os.path.join(self.dir, d) for d in ("program", "copy", "system"))
        for d in (program, copy, system):
            os.makedirs(d)
        main._kyty = lambda: {"emulator": os.path.join(program, "kyty_emulator"), "dir": copy}
        saved = main.shutil.which
        ldconfig = os.path.join(system, "ldconfig")
        try:
            main.shutil.which = lambda *a, **k: None
            self.assertIs(main._kytylink_library(), False)
            for d in (program, copy):
                path = os.path.join(d, main.KYTYLINK_LIBRARY)
                with open(path, "w"):
                    self.assertIs(main._kytylink_library(), True, d)
                os.remove(path)
            os.symlink("nowhere", os.path.join(program, main.KYTYLINK_LIBRARY))
            self.assertIs(main._kytylink_library(), False)
            main.shutil.which = lambda *a, **k: ldconfig
            for name, there in ((main.KYTYLINK_LIBRARY, True), (main.KYTYLINK_LIBRARY + "0", False), ("libpyrowave-shared.so", False)):
                with open(ldconfig, "w") as f:
                    f.write("#!/bin/sh\necho '1 libs found in cache'\necho '\t%s (libc6,x86-64) => /usr/lib/%s'\n" % (name, name))
                os.chmod(ldconfig, 0o755)
                self.assertIs(main._kytylink_library(), there, name)
        finally:
            main.shutil.which = saved

    def test_the_codec_has_the_emulators_name(self):
        for name in (("headsetLinkHost.cpp",), ("link", "coder.cpp")):
            with open(os.path.join(HERE, "..", "..", "src", "graphics", "presentation", *name), encoding="utf-8") as f:
                self.assertIn('LIBRARY = "%s"' % main.KYTYLINK_LIBRARY, f.read())

    def test_whether_this_kyty_has_kytylink(self):
        """By a line of its log, which only a build with the library has; never by the codec, which may lie there without it."""
        link = os.path.join(HERE, "..", "..", "src", "graphics", "presentation", "link")
        with open(os.path.join(link, "host.cpp"), "rb") as f:
            self.assertIn(b'"' + main.KYTYLINK_MARK, f.read())
        with open(os.path.join(link, "linkOff.cpp"), "rb") as f:
            self.assertNotIn(main.KYTYLINK_MARK, f.read())
        for text, there in ((b"\0KytyLink: not running: it was asked for\0", False), (b"\0" + main.KYTYLINK_MARK + b"{}\n\0", True)):
            path = os.path.join(self.dir, "kyty-%s" % there)
            with open(path, "wb") as f:
                f.write(text)
            self.assertIs(main._binary_has(path, main.KYTYLINK_MARK), there)
        with open(os.path.join(HERE, "..", "src", "index.tsx"), encoding="utf-8") as f:
            row = f.read().split('label="KytyLink"')[1].split("onChange=")[0]
        self.assertIn("state.kytylink_built && state.kytylink_library", row[row.index("disabled="):])

    def test_the_version_of_kytylink(self):
        """Out of the program's file, so that no title has to run; nothing is said where it has none."""
        with open(os.path.join(HERE, "..", "..", "src", "graphics", "presentation", "link", "link.cpp"), "rb") as f:
            self.assertIn(b'"' + main.KYTYLINK_VERSION_MARK + b'" KYTYLINK_VERSION', f.read())
        path = os.path.join(self.dir, "kyty")
        mark = main.KYTYLINK_VERSION_MARK
        self.assertEqual(main._kytylink_version(path), "")  # no Kyty
        at = 4 << 20  # so much is read at once
        for text, version in ((b"\0" + mark + b"0.1.1\0", "0.1.1"), (b"\0" + main.KYTYLINK_MARK + b"{}\n\0", ""),
                              (mark + b"\0" + mark + b"12.0.34\0", "12.0.34"), (mark + b"soon\0", ""), (mark + b"1.2", ""),
                              *((b"x" * (at - cut) + mark + b"0.10.2\0", "0.10.2") for cut in (1, len(mark), len(mark) + 3, len(mark) + 6)),
                              (b"x" * (2 * at - 5) + mark + b"3.2.1\0", "3.2.1")):
            with open(path, "wb") as f:
                f.write(text)
            main._has_cache.clear()  # (they may come within one tick of the file's time)
            self.assertEqual(main._kytylink_version(path), version)
            self.assertEqual(main._kytylink_version(path), version)  # (kept)
            self.assertIs(main._binary_has(path, main.KYTYLINK_MARK), main.KYTYLINK_MARK in text)
        with open(os.path.join(HERE, "..", "src", "index.tsx"), encoding="utf-8") as f:
            row = f.read().split('label="KytyLink"')[1].split("checked=")[0]
        self.assertIn("{state.kytylink_version && <div>", row)

    def test_the_row_says_nothing_of_kytylink(self):
        with open(os.path.join(HERE, "..", "src", "game.tsx"), encoding="utf-8") as f:
            text = f.read()
        row = text[text.index('label="VR headset"'):]
        self.assertNotIn("KytyLink", row[:row.index("/>")])

    def test_kytylink(self):
        self.assertFalse(main._kytylink_on())
        self.assertEqual(self.call(self.plugin.set_kytylink(True)), {"ok": True})
        with open(main.KYTYLINK) as f:
            self.assertEqual(f.read(), "network\n")
        self.assertTrue(main._kytylink_on())
        self.assertEqual(self.call(self.plugin.set_kytylink(False)), {"ok": True})
        self.assertFalse(os.path.exists(main.KYTYLINK))
        self.assertEqual(self.call(self.plugin.set_kytylink(False)), {"ok": True})
        for word in ("on", "off", "Network", "", "yes"):  # ("on": from before it was open to the home network)
            with open(main.KYTYLINK, "w") as f:
                f.write(word + "\n")
            self.assertFalse(main._kytylink_on(), word)

    def test_the_headsets_controllers_are_listed_with_kytylink(self):
        kinds = main._pad_kinds
        self.assertNotIn("headset", kinds())
        self.call(self.plugin.set_kytylink(True))
        self.assertEqual(kinds(), [*main.PAD_KINDS, "headset"])
        os.makedirs(main.PAD_DIR)
        for name in ("headset", "usb-054c-09cc"):
            with open(os.path.join(main.PAD_DIR, name), "w") as f:
                f.write("stick_dead_zone=10\n")
        self.assertEqual(kinds(), [*main.PAD_KINDS, "headset", "usb-054c-09cc"])
        self.call(self.plugin.set_kytylink(False))
        self.assertIn("headset", kinds())  # what was set stays in sight

    def test_the_wrapper_reads_the_file(self):
        """vr_supported and kytylink_supported look for the wrapper's own words."""
        with open(os.path.join(HERE, "..", "main.py"), encoding="utf-8") as f:
            text = f.read()
        with open(os.path.join(HERE, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            wrapper = f.read()
        for name in ("vr_supported", "kytylink_supported"):
            marker = re.search('"' + name + r'": _wrapper_has\(\'([^\']+)\'\)', text).group(1)
            self.assertIn(marker, wrapper, name)


if __name__ == "__main__":
    unittest.main()
