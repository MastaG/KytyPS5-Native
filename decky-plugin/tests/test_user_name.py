"""The PS5 user name row of the Decky plugin's backend (main.py): the files the launch wrapper reads.

    python3 -m unittest discover -s decky-plugin/tests"""
import os
import tempfile
import unittest

from test_trophies import TMP, main

VDF = '''"users"
{
	"1"
	{
		"AccountName"		"a"
		"PersonaName"		"Older One"
		"MostRecent"		"0"
	}
	"2"
	{
		"AccountName"		"b"
		"PersonaName"		"Vad \\"the\\" Player 123456"
		"MostRecent"		"1"
	}
}
'''


class UserName(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = (main._ids, main.HOME, main.CONFIG_DIR, main.USER_NAME_FILE, main.USER_NAME_STEAM, main.USER_NAME_OFF)
        main._ids = lambda: (os.getuid(), os.getgid())
        main.HOME = os.path.join(self.dir, "home")
        main.CONFIG_DIR = os.path.join(self.dir, "config")
        main.USER_NAME_FILE = os.path.join(main.CONFIG_DIR, "user-name")
        main.USER_NAME_STEAM = os.path.join(main.CONFIG_DIR, "user-name-steam")
        main.USER_NAME_OFF = os.path.join(main.CONFIG_DIR, "user-name.off")
        os.makedirs(main.CONFIG_DIR)

    def tearDown(self):
        (main._ids, main.HOME, main.CONFIG_DIR, main.USER_NAME_FILE, main.USER_NAME_STEAM, main.USER_NAME_OFF) = self.saved

    def steam(self, base=".local/share/Steam"):
        os.makedirs(os.path.join(main.HOME, base, "config"))
        with open(os.path.join(main.HOME, base, "config/loginusers.vdf"), "w") as f:
            f.write(VDF)

    def test_clean(self):
        self.assertEqual(main._user_name_clean("  Na\tme\x01 \r\n"), "Name")
        self.assertEqual(main._user_name_clean("abcdefghijklmnopqrstuvwxyz"), "abcdefghijklmnop")
        self.assertEqual(main._user_name_clean("abcdefghijklmno\u0457\u0457"), "abcdefghijklmno")
        self.assertEqual(main._user_name_clean("   "), "")

    def test_steam_persona(self):
        self.assertIsNone(main._steam_persona())
        self.steam(".steam/steam")
        self.assertEqual(main._steam_persona(), 'Vad "the" Player 123456')

    def test_state_and_choices(self):
        self.assertEqual(main._user_name_state(), {"mode": "kyty", "custom": "", "steam": ""})
        self.steam()
        self.assertEqual(main._user_name_state(), {"mode": "kyty", "custom": "", "steam": 'Vad "the" Player'})
        main._user_name_set("steam")
        self.assertTrue(os.path.exists(main.USER_NAME_STEAM))
        self.assertEqual(main._user_name_state()["mode"], "steam")
        main._user_name_set("kyty")
        self.assertFalse(os.path.exists(main.USER_NAME_STEAM))
        self.assertEqual(main._user_name_state()["mode"], "kyty")

    def test_typed_name_is_set_aside_not_deleted(self):
        with open(main.USER_NAME_FILE, "w") as f:
            f.write("Typed\n")
        self.assertEqual(main._user_name_state(), {"mode": "custom", "custom": "Typed", "steam": ""})
        main._user_name_set("steam")
        self.assertFalse(os.path.exists(main.USER_NAME_FILE))
        self.assertEqual(main._user_name_state(), {"mode": "steam", "custom": "Typed", "steam": ""})
        main._user_name_set("kyty")
        self.assertEqual(main._user_name_state(), {"mode": "kyty", "custom": "Typed", "steam": ""})
        main._user_name_set("custom")
        with open(main.USER_NAME_FILE) as f:
            self.assertEqual(f.read(), "Typed\n")
        self.assertEqual(main._user_name_state()["mode"], "custom")
        main._user_name_set("custom")  # already in force: nothing changes
        self.assertEqual(main._user_name_state()["mode"], "custom")

    def test_entered_name_is_written_and_cut(self):
        self.assertEqual(main._user_name_set("custom", "  Player One\n"), "Player One")
        with open(main.USER_NAME_FILE) as f:
            self.assertEqual(f.read(), "Player One\n")
        self.assertEqual(main._user_name_state(), {"mode": "custom", "custom": "Player One", "steam": ""})
        self.assertEqual(main._user_name_set("custom", "A" * 20), "A" * 16)
        self.assertEqual(main._user_name_set("custom", "\u0411" * 9), "\u0411" * 8)  # 2 bytes each: cut on a whole character
        main._user_name_set("steam")
        self.assertEqual(main._user_name_state()["custom"], "\u0411" * 8)  # set aside, as before
        self.assertEqual(main._user_name_set("custom", "New"), "New")  # replaces the one set aside
        self.assertFalse(os.path.lexists(main.USER_NAME_OFF))
        self.assertEqual(main._user_name_state()["mode"], "custom")

    def test_entered_name_without_content_is_refused(self):
        with open(main.USER_NAME_FILE, "w") as f:
            f.write("Typed\n")
        for bad in ("", "   ", "\x07\n"):
            with self.assertRaises(OSError):
                main._user_name_set("custom", bad)
        self.assertEqual(main._user_name_state()["custom"], "Typed")

    def test_entered_name_is_not_written_through_a_link(self):
        target = os.path.join(self.dir, "elsewhere-name")
        with open(target, "w") as f:
            f.write("untouched\n")
        os.symlink(target, main.USER_NAME_FILE)
        self.assertEqual(main._user_name_set("custom", "Mine"), "Mine")
        self.assertFalse(os.path.islink(main.USER_NAME_FILE))
        with open(target) as f:
            self.assertEqual(f.read(), "untouched\n")

    def test_custom_without_a_typed_name_is_refused(self):
        with self.assertRaises(OSError):
            main._user_name_set("custom")
        self.assertEqual(main._user_name_state()["mode"], "kyty")

    def test_steam_flag_is_not_written_through_a_link(self):
        target = os.path.join(self.dir, "elsewhere")
        os.symlink(target, main.USER_NAME_STEAM)
        with self.assertRaises(OSError):
            main._user_name_set("steam")
        self.assertFalse(os.path.exists(target))


if __name__ == "__main__":
    unittest.main()
