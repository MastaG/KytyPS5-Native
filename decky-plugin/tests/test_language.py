"""The console language rows of the Decky plugin's backend (main.py): the files the launch wrapper reads.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import os
import re
import tempfile
import unittest

from test_trophies import TMP, main

HERE = os.path.dirname(os.path.abspath(__file__))


class Language(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = (main._ids, main.CONFIG_DIR, main.LANGUAGE_DIR, main.LANGUAGE_DEFAULT)
        main._ids = lambda: (os.getuid(), os.getgid())
        main.CONFIG_DIR = os.path.join(self.dir, "config")
        main.LANGUAGE_DIR = os.path.join(main.CONFIG_DIR, "language")
        main.LANGUAGE_DEFAULT = os.path.join(main.CONFIG_DIR, "language-default")
        self.plugin = main.Plugin()

    def tearDown(self):
        (main._ids, main.CONFIG_DIR, main.LANGUAGE_DIR, main.LANGUAGE_DEFAULT) = self.saved

    def call(self, coro):
        return asyncio.run(coro)

    def read(self, path):
        with open(path) as f:
            return f.read()

    def test_game_language(self):
        path = os.path.join(main.LANGUAGE_DIR, "PPSA00001")
        self.assertEqual(self.call(self.plugin.set_language("PPSA00001", "uk-UA")), {"ok": True})
        self.assertEqual(self.read(path), "uk-UA\n")
        self.assertEqual(main._word_read(path, main.TROPHY_LOCALES), "uk-UA")
        self.assertEqual(self.call(self.plugin.set_language("PPSA00001", "zh-Hant")), {"ok": True})
        self.assertEqual(self.read(path), "zh-Hant\n")
        self.assertEqual(self.call(self.plugin.set_language("PPSA00001", "global")), {"ok": True})
        self.assertFalse(os.path.exists(path))

    def test_game_language_refused(self):
        for title, code in (("PPSA00001", "klingon"), ("PPSA00001", "steam"), ("PPSA00001", ""), ("", "uk-UA"),
                            ("../x", "uk-UA"), ("..", "uk-UA"), ("a/b", "uk-UA")):
            self.assertFalse(self.call(self.plugin.set_language(title, code))["ok"], (title, code))
        self.assertFalse(os.path.exists(main.LANGUAGE_DIR))

    def test_default_language(self):
        self.assertEqual(self.call(self.plugin.set_language_default("de-DE")), {"ok": True})
        self.assertEqual(self.read(main.LANGUAGE_DEFAULT), "de-DE\n")
        self.assertEqual(self.call(self.plugin.set_language_default("steam")), {"ok": True})
        self.assertFalse(os.path.exists(main.LANGUAGE_DEFAULT))
        self.assertFalse(self.call(self.plugin.set_language_default("global"))["ok"])
        self.assertFalse(self.call(self.plugin.set_language_default("xx-XX"))["ok"])

    def test_a_hand_written_word_that_is_no_language_reads_as_unset(self):
        os.makedirs(main.LANGUAGE_DIR)
        path = os.path.join(main.LANGUAGE_DIR, "PPSA00001")
        with open(path, "w") as f:
            f.write("english\n")
        self.assertIsNone(main._word_read(path, main.TROPHY_LOCALES))

    def test_the_three_lists_agree(self):
        """The backend's codes, the front end's names and the launch wrapper's list: same codes, same order."""
        root = os.path.dirname(os.path.dirname(HERE))
        with open(os.path.join(root, "decky-plugin", "src", "languages.ts"), encoding="utf-8") as f:
            front = re.findall(r'^\s*\["([^"]+)", "[^"]+"\],$', f.read(), re.M)
        with open(os.path.join(root, "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            wrapper = re.search(r"^CONSOLE_LOCALES=\(([^)]*)\)", f.read(), re.M | re.S).group(1).split()
        with open(os.path.join(root, "src", "common", "localization.cpp"), encoding="utf-8") as f:
            kyty = re.findall(r'"([a-z]{2}-[A-Za-z0-9]{2,4})"', re.search(r"\{([^{}]*\"ja-JP\"[^{}]*)\}", f.read(), re.S).group(1))
        self.assertEqual(front, list(main.TROPHY_LOCALES))
        self.assertEqual(wrapper, list(main.TROPHY_LOCALES))
        self.assertEqual(kyty, list(main.TROPHY_LOCALES))
        self.assertEqual(len(front), 31)


if __name__ == "__main__":
    unittest.main()
