"""Trophy reading of the Decky plugin's backend (main.py), without Decky: a stand-in `decky` module.

    python3 -m unittest discover -s decky-plugin/tests

KYTY_TROPHY_SAMPLES=<folder> also reads real packages there (<title id>-trophy00.ucp, with
<title id>-trophies_<user>_0.json next to it); they are not part of the repository."""
import importlib.util
import json
import os
import struct
import sys
import tempfile
import types
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp(prefix="kyty-trophies-test-")
decky = types.ModuleType("decky")
decky.DECKY_USER = "user"
decky.DECKY_USER_HOME = os.path.join(TMP, "home")
decky.DECKY_PLUGIN_SETTINGS_DIR = os.path.join(TMP, "settings")
decky.DECKY_PLUGIN_RUNTIME_DIR = os.path.join(TMP, "data")
decky.DECKY_PLUGIN_DIR = os.path.join(TMP, "plugin")
decky.DECKY_PLUGIN_LOG_DIR = os.path.join(TMP, "logs")
decky.DECKY_PLUGIN_VERSION = "test"
decky.logger = types.SimpleNamespace(info=print, error=print, warning=print, exception=print)
sys.modules["decky"] = decky
spec = importlib.util.spec_from_file_location("plugin_main", os.path.join(HERE, "..", "main.py"))
main = importlib.util.module_from_spec(spec)
spec.loader.exec_module(main)

PNG = b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR" + struct.pack(">II", 4, 3) + b"\x08\x06\x00\x00\x00rest"


def ucp(files):
    """A trophy package holding `files` ({name: bytes}), laid out as Kyty reads one."""
    toc = 0x40
    table_end = toc + 0x20 + len(files) * 0x40
    body, entries, offset = b"", b"", table_end
    for name, data in files.items():
        entries += name.encode().ljust(0x20, b"\0") + struct.pack(">QQ", offset, len(data)) + b"\0" * 0x10
        body += data
        offset += len(data)
    head = struct.pack(">IIQII", 0xb228c60a, 1, offset, len(files), toc).ljust(toc, b"\0")
    return head + b"\0" * 0x20 + entries + body


def conf(trophies, default="en-US"):
    return json.dumps({"defaultLanguage": default, "trophies": trophies}).encode()


def meta(title, trophies, groups=()):
    return json.dumps({"metadata": {"titleMetadata": {"name": title}, "trophyMetadata": trophies,
                                    "groupMetadata": list(groups)}}).encode()


def parse(data, locale="en-US"):
    read = lambda o, n: data[o:o + n]
    files = main._ucp_files(read, len(data))
    return files and main._ucp_parse(read, files, locale)


class Package(unittest.TestCase):
    def sample(self):
        return ucp({
            "tropconf.json": conf([
                {"id": 0, "grade": "P", "hidden": False},
                {"id": "1", "grade": "G", "platinumTrophyId": 0, "hidden": True},
                {"id": 2, "grade": "B", "groupId": "1",
                 "unlockCondition": {"progressive": True, "targetValue": "25"}},
            ]),
            "tropmeta_en-US.json": meta("Game", [{"id": 0, "name": "All", "detail": "Every one"},
                                                 {"id": 1, "name": "Secret", "detail": "Hush"},
                                                 {"id": "2", "name": "Twenty-five", "detail": "Do it 25 times"}],
                                        [{"id": 1, "name": "DLC"}]),
            "tropmeta_de-DE.json": meta("Spiel", [{"id": 0, "name": "Alle"}]),
            "trop0000.png": PNG,
            "trop0002.png": PNG,
        })

    def test_reads_what_kyty_reads(self):
        p = parse(self.sample())
        self.assertEqual(p["title"], "Game")
        self.assertEqual([g["id"] for g in p["groups"]], [-1, 1])
        self.assertEqual(p["groups"][1]["name"], "DLC")
        t = {x["id"]: x for x in p["trophies"]}
        self.assertEqual((t[0]["grade"], t[1]["grade"], t[2]["grade"]), ("platinum", "gold", "bronze"))
        self.assertTrue(t[1]["hidden"])
        self.assertEqual(t[1]["platinum"], 0)
        self.assertEqual((t[2]["group"], t[2]["target"]), (1, 25))
        self.assertEqual((t[0]["icon"], t[1]["icon"]), (True, False))
        self.assertEqual(t[2]["detail"], "Do it 25 times")

    def test_language_and_fallback(self):
        self.assertEqual(parse(self.sample(), "de-DE")["title"], "Spiel")
        self.assertEqual(parse(self.sample(), "fr-FR")["title"], "Game")

    def test_rejects_what_kyty_rejects(self):
        good = self.sample()
        self.assertIsNone(main._ucp_files(lambda o, n: b"\0" * n, len(good)))  # no magic
        self.assertFalse(parse(ucp({"tropconf.json": conf([{"id": 0, "grade": "X"}]),
                                    "tropmeta_en-US.json": meta("G", [])})))
        self.assertFalse(parse(ucp({"tropconf.json": conf([{"id": 0, "grade": "B"}, {"id": 0, "grade": "B"}]),
                                    "tropmeta_en-US.json": meta("G", [])})))
        self.assertFalse(parse(ucp({"tropconf.json": conf([{"id": -1, "grade": "B"}]),
                                    "tropmeta_en-US.json": meta("G", [])})))
        # An entry reaching past the package's end.
        bad = bytearray(good)
        struct.pack_into(">Q", bad, 0x40 + 0x20 + 0x28, len(good))
        self.assertIsNone(main._ucp_files(lambda o, n: bytes(bad[o:o + n]), len(bad)))


class Game(unittest.TestCase):
    def setUp(self):
        self.game = tempfile.mkdtemp(dir=TMP)
        os.makedirs(os.path.join(self.game, "sce_sys", "trophy2"))
        with open(os.path.join(self.game, "sce_sys", "param.json"), "w") as f:
            json.dump({"titleId": "PPSA00001"}, f)
        with open(os.path.join(self.game, "sce_sys", "trophy2", "trophy00.ucp"), "wb") as f:
            f.write(Package().sample())
        unlocks = os.path.join(main.TROPHY_UNLOCKS_DIR, "PPSA00001")
        os.makedirs(unlocks, exist_ok=True)
        with open(os.path.join(unlocks, "trophies_1000_0.json"), "w") as f:
            json.dump({"unlockedTrophies": [1, 2], "unlockedAt": {"1": main.TROPHY_EPOCH_TICK + 5_000_000,
                                                                  "7": main.TROPHY_EPOCH_TICK},
                       "progressValues": {"2": 25}, "maxStats": {}}, f)

    def test_trophies_with_unlocks_and_icons(self):
        r = main._trophies(self.game, 1)
        self.assertEqual(r["title_id"], "PPSA00001")
        self.assertEqual(r["unlocked"], {"1": 5, "2": 0})
        self.assertEqual(r["progress"], {"2": 25})
        icons = os.path.join(main.TROPHY_DIR, "PPSA00001")
        self.assertTrue(os.path.exists(os.path.join(icons, "trop0000.png")))
        with open(os.path.join(icons, "trop0000_locked.svg")) as f:
            svg = f.read()
        self.assertIn('width="4" height="3"', svg)
        self.assertFalse(os.path.exists(os.path.join(icons, "trop0001.png")))

    def test_icon_sets_are_bounded(self):
        for i in range(main.TROPHY_ICON_GAMES + 3):
            d = os.path.join(main.TROPHY_DIR, f"OLD{i:05}")
            os.makedirs(d, exist_ok=True)
            with open(os.path.join(d, "stamp"), "w") as f:
                f.write("x")
            os.utime(os.path.join(d, "stamp"), (1000 + i, 1000 + i))
        main._trophies(self.game, 1)
        kept = os.listdir(main.TROPHY_DIR)
        self.assertEqual(len(kept), main.TROPHY_ICON_GAMES)
        self.assertIn("PPSA00001", kept)

    def test_lists_are_bounded(self):
        for language in range(main.TROPHY_LISTS + 3):
            main._trophies(self.game, language)
        self.assertLessEqual(len(main._trophy_lists), main.TROPHY_LISTS)

    def test_no_package(self):
        os.remove(os.path.join(self.game, "sce_sys", "trophy2", "trophy00.ucp"))
        self.assertIsNone(main._trophies(self.game, 1))


class Cache(unittest.TestCase):
    def test_zar_cache_is_bounded(self):
        main._zar_files.clear()
        main._zar_cache_put("big", b"x" * (main.ZAR_CACHE_FILE + 1))
        self.assertNotIn("big", main._zar_files)
        for i in range(10):
            main._zar_cache_put(i, b"x" * (main.ZAR_CACHE_FILE // 2))
        self.assertLessEqual(sum(map(len, main._zar_files.values())), main.ZAR_CACHE_TOTAL)
        self.assertIn(9, main._zar_files)
        self.assertNotIn(0, main._zar_files)


class Source(unittest.TestCase):
    """Which Kyty the plugin uses: its own, then the kytyps5-native-git package, then the AppImage's copy."""
    def make(self, folder, *names):
        os.makedirs(folder, exist_ok=True)
        for n in names:
            with open(os.path.join(folder, n), "w") as f:
                f.write("x")
            os.chmod(os.path.join(folder, n), 0o755)

    def test_order(self):
        root = tempfile.mkdtemp(dir=TMP)
        saved = (main.KYTY_DIR, main.PACKAGE_DIR, main.PACKAGE_RUNNER, main.APPIMAGE_DIR)
        main.KYTY_DIR, main.PACKAGE_DIR = os.path.join(root, "kyty"), os.path.join(root, "usr-lib")
        main.PACKAGE_RUNNER, main.APPIMAGE_DIR = os.path.join(root, "bin", "kytyps5-run"), os.path.join(root, "appimage")
        try:
            self.assertEqual(main._kyty()["source"], "")
            self.make(main.APPIMAGE_DIR, "kyty_emulator", "kytyps5-run.sh")
            self.assertEqual(main._kyty()["source"], "appimage")
            self.make(main.PACKAGE_DIR, "kyty_emulator")
            self.assertEqual(main._kyty()["source"], "appimage")  # no runner yet
            self.make(os.path.dirname(main.PACKAGE_RUNNER), "kytyps5-run")
            k = main._kyty()
            self.assertEqual((k["source"], k["runner"]), ("package", main.PACKAGE_RUNNER))
            self.assertEqual(k["emulator"], os.path.join(main.PACKAGE_DIR, "kyty_emulator"))
            self.make(main.KYTY_DIR, "kyty_emulator")
            self.assertEqual(main._kyty()["source"], "plugin")
        finally:
            main.KYTY_DIR, main.PACKAGE_DIR, main.PACKAGE_RUNNER, main.APPIMAGE_DIR = saved


@unittest.skipUnless(os.environ.get("KYTY_TROPHY_SAMPLES"), "KYTY_TROPHY_SAMPLES not set")
class Samples(unittest.TestCase):
    def test_real_packages(self):
        folder = os.environ["KYTY_TROPHY_SAMPLES"]
        for name in sorted(os.listdir(folder)):
            if not name.endswith("-trophy00.ucp"):
                continue
            with open(os.path.join(folder, name), "rb") as f:
                data = f.read()
            p = parse(data)
            self.assertTrue(p, name)
            grades = {}
            for t in p["trophies"]:
                grades[t["grade"]] = grades.get(t["grade"], 0) + 1
            print(f"\n{name}: {p['title']!r}, {len(p['trophies'])} trophies {grades}, "
                  f"{len(p['groups'])} groups, {sum(t['icon'] for t in p['trophies'])} icons, "
                  f"{sum(t['target'] > 0 for t in p['trophies'])} progressive; first: {p['trophies'][1]['name']!r}")


if __name__ == "__main__":
    unittest.main()
