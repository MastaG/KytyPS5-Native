"""Per-game launch settings of the Decky plugin's backend (main.py): the files the launch wrapper reads.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import contextlib
import importlib.util
import io
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
import unittest.mock

from test_trophies import TMP, main

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def settings_file(test, content=None):
    """The plugin's settings in a file of the test's own; the function it returns reads them."""
    saved, main.SETTINGS = main.SETTINGS, os.path.join(tempfile.mkdtemp(dir=TMP), "settings.json")
    test.addCleanup(setattr, main, "SETTINGS", saved)
    if content is not None:
        with open(main.SETTINGS, "w") as f:
            f.write(content if isinstance(content, str) else json.dumps(content))
    return main._load


class Files(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.ids = main._ids
        main._ids = lambda: (os.getuid(), os.getgid())

    def tearDown(self):
        main._ids = self.ids

    def test_keys_write_keeps_other_lines(self):
        path = os.path.join(self.dir, "env", "PPSA00001")
        os.makedirs(os.path.dirname(path))
        with open(path, "w") as f:
            f.write("# mine\nKYTY_A=1\n  KYTY_NATIVE_RT=1  # by hand\n# KYTY_NATIVE_RT=5\nKYTY_B=x=y\n")
        main._keys_write(path, "KYTY_NATIVE_RT", "0")
        with open(path) as f:
            self.assertEqual(f.read(), "# mine\nKYTY_A=1\n# KYTY_NATIVE_RT=5\nKYTY_B=x=y\nKYTY_NATIVE_RT=0\n")
        self.assertEqual(main._keys_read(path), {"KYTY_A": "1", "KYTY_B": "x=y", "KYTY_NATIVE_RT": "0"})
        main._keys_write(path, "KYTY_NATIVE_RT", None)
        self.assertNotIn("KYTY_NATIVE_RT", main._keys_read(path))
        self.assertTrue(os.path.exists(path))

    def test_keys_write_removes_empty_file(self):
        path = os.path.join(self.dir, "menu", "PPSA00001")
        main._keys_write(path, "KYTY_UPSCALER", "hlx_fsr4")
        main._keys_write(path, "KYTY_FLIP_RATE", "0")
        self.assertEqual(main._keys_read(path), {"KYTY_UPSCALER": "hlx_fsr4", "KYTY_FLIP_RATE": "0"})
        main._keys_write(path, "KYTY_UPSCALER", None)
        main._keys_write(path, "KYTY_FLIP_RATE", None)
        self.assertFalse(os.path.exists(path))

    def test_keys_write_not_through_link(self):
        path = os.path.join(self.dir, "PPSA00001")
        target = os.path.join(self.dir, "elsewhere")
        os.symlink(target, path + ".tmp")
        main._keys_write(path, "K", "1")  # the stale .tmp link is removed, not followed
        self.assertFalse(os.path.exists(target))
        self.assertEqual(main._keys_read(path), {"K": "1"})


class Launch(unittest.TestCase):
    def setUp(self):
        root = tempfile.mkdtemp(dir=TMP)
        self.saved = (main.MENU_DIR, main.ENV_DIR, main.VBLANK_DIR, main.VBLANK_DEFAULT, main.PACKAGE_SHARE, main._kyty,
                      main.HDR_DIR, main.SDR_FLAG)
        main.HDR_DIR, main.SDR_FLAG = os.path.join(root, "hdr"), os.path.join(root, "sdr")
        main.MENU_DIR, main.ENV_DIR = os.path.join(root, "menu"), os.path.join(root, "env")
        main.VBLANK_DIR, main.VBLANK_DEFAULT = os.path.join(root, "vblank"), os.path.join(root, "vblank-default")
        main.PACKAGE_SHARE = os.path.join(root, "share")
        here = os.path.join(root, "kyty")
        main._kyty = lambda: {"dir": here, "emulator": os.path.join(here, "kyty_emulator")}
        for d in ("kyty/title-profiles", "kyty/title-defaults", "share/title-defaults", "menu", "env", "vblank", "hdr"):
            os.makedirs(os.path.join(root, d))
        self.root = root

    def tearDown(self):
        (main.MENU_DIR, main.ENV_DIR, main.VBLANK_DIR, main.VBLANK_DEFAULT, main.PACKAGE_SHARE, main._kyty,
         main.HDR_DIR, main.SDR_FLAG) = self.saved

    def put(self, rel, data):
        with open(os.path.join(self.root, rel), "w") as f:
            f.write(data if isinstance(data, str) else json.dumps(data))

    def test_nothing_set(self):
        s = main._launch_settings("PPSA00001", "01.000.000")
        self.assertEqual((s["upscaler"], s["upscaler_default"], s["upscaler_supported"]), ("default", "game", False))
        self.assertEqual((s["flip_rate"], s["flip_rate_default"], s["refresh_hz"], s["env_sets"]),
                         ("default", "title", 0, {}))  # 0: the screen's rate

    def test_profile_defaults_menu_env(self):
        self.put("kyty/title-profiles/A.json", {"schema": "kyty-upscaler-profile",
                                                "game": {"title_id": "PPSA00002", "title_ids": ["PPSA00001"],
                                                         "version": "01.002.001"}})
        self.put("kyty/title-profiles/A.calibration.json", {"schema": "kyty-upscaler-profile",
                                                            "game": {"title_id": "PPSA00001", "version": "9"}})
        self.put("share/title-defaults/PPSA00001.json", {"upscaler": "hlx_fsr4", "env": {"KYTY_FLIP_RATE": "1"}})
        self.put("vblank-default", "120\n")
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["upscaler_supported"], s["upscaler_versions"], s["upscaler_default"]),
                         (True, ["01.002.001"], "hlx_fsr4"))
        self.assertEqual((s["flip_rate_default"], s["refresh_hz"]), ("1", 120))
        self.assertFalse(main._launch_settings("PPSA00001", "01.000.000")["upscaler_supported"])
        self.put("menu/PPSA00001", "KYTY_UPSCALER=game\nKYTY_FRAMEGEN=off\nKYTY_FLIP_RATE=title\n")
        # An env file line of a name the menu file holds: the menu file wins, nothing to say.
        self.put("env/PPSA00001", "KYTY_FLIP_RATE=0 # mine\n")
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["upscaler"], s["flip_rate"], s["env_sets"], s["env_starts"]), ("game", "title", {}, {}))
        # Pinned (KYTYPS5_PIN): the env file's value wins and the row says so.
        self.put("env/PPSA00001", "KYTY_FLIP_RATE=0 # mine\nKYTYPS5_PIN=KYTY_FLIP_RATE\n")
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["flip_rate"], s["env_sets"], s["env_starts"]), ("title", {"KYTY_FLIP_RATE": "0"}, {}))
        # Not pinned and no menu line: what the game starts with.
        self.put("menu/PPSA00001", "KYTY_UPSCALER=game\n")
        self.put("env/PPSA00001", "KYTY_FLIP_RATE=0\n")
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["env_sets"], s["env_starts"]), ({}, {"KYTY_FLIP_RATE": "0"}))

    def test_postfx(self):
        lut = os.path.join(self.root, "lut")
        saved, main.LUT_DIR = main.LUT_DIR, lut
        self.addCleanup(setattr, main, "LUT_DIR", saved)
        running, main._game_running = main._game_running, lambda: False
        self.addCleanup(setattr, main, "_game_running", running)
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        self.assertFalse(main._launch_settings("PPSA00001", "01.002.001")["postfx_supported"])  # older wrapper
        self.put("kyty/kytyps5-run.sh", "or k.startswith('KYTY_POSTFX_')) and v and not E.get(k):")
        menu = os.path.join(main.MENU_DIR, "PPSA00001")
        with open(menu, "w") as f:
            f.write("KYTY_UPSCALER=fsr4\n# kept\n")
        self.put("env/PPSA00001", "KYTY_POSTFX_GAMMA=120\n")
        p = main.Plugin()
        ok = lambda *a: asyncio.run(p.set_postfx("PPSA00001", *a))["ok"]
        self.assertTrue(ok("KYTY_POSTFX_SHARPEN", 40))
        self.assertTrue(ok("KYTY_POSTFX_VIBRANCE", -30))
        self.assertTrue(ok("KYTY_POSTFX_SATURATION", 100))  # neutral: no line
        for bad in (("KYTY_POSTFX_SHARPEN", 110), ("KYTY_POSTFX_CONTRAST", 40), ("KYTY_POSTFX_DEBAND", "2"),
                    ("KYTY_POSTFX_DEBAND", True), ("KYTY_POSTFX_LUT", 1), ("KYTY_POSTFX_LUT_MIX", 50)):  # no LUT file
            self.assertFalse(ok(*bad), bad)
        os.makedirs(lut)
        open(os.path.join(lut, "PPSA00001.cube"), "w").close()
        self.assertTrue(ok("KYTY_POSTFX_LUT_MIX", 100))  # written whenever there is a LUT file
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["postfx_supported"], s["postfx"], s["postfx_env"], s["postfx_starts"], s["postfx_lut"]),
                         (True, {"KYTY_POSTFX_SHARPEN": "40", "KYTY_POSTFX_VIBRANCE": "-30", "KYTY_POSTFX_LUT_MIX": "100"},
                          {}, {"KYTY_POSTFX_GAMMA": "120"}, True))
        self.assertTrue(ok("KYTY_POSTFX_SHARPEN", 0))  # back to neutral: line removed
        self.assertNotIn("KYTY_POSTFX_SHARPEN", main._keys_read(menu))
        # Neutral over the env file's unpinned value: a line, else that value would apply at the next start.
        self.assertTrue(ok("KYTY_POSTFX_GAMMA", 100))
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["postfx"]["KYTY_POSTFX_GAMMA"], s["postfx_env"], s["postfx_starts"]), ("100", {}, {}))
        self.assertTrue(ok("KYTY_POSTFX_GAMMA", None))
        self.assertNotIn("KYTY_POSTFX_GAMMA", main._keys_read(menu))
        # Pinned (KYTYPS5_PIN): the env file's value wins, a neutral one leaves no line.
        self.put("env/PPSA00001", "KYTY_POSTFX_GAMMA=120\nKYTYPS5_PIN=KYTY_POSTFX_GAMMA\n")
        self.assertTrue(ok("KYTY_POSTFX_GAMMA", 100))
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertNotIn("KYTY_POSTFX_GAMMA", s["postfx"])
        self.assertEqual((s["postfx_env"], s["postfx_starts"]), ({"KYTY_POSTFX_GAMMA": "120"}, {}))
        main._game_running = lambda: True
        self.assertFalse(ok("KYTY_POSTFX_SHARPEN", 50))
        main._game_running = lambda: False
        self.assertTrue(ok(None, None))  # reset
        with open(menu) as f:
            self.assertEqual(f.read(), "KYTY_UPSCALER=fsr4\n# kept\n")

    def test_image_defaults(self):
        """What a start without a line in the menu file uses (the image rows' "Default: ..."), in the launch wrapper's order."""
        saved = main.ENV_DEFAULT, main.PLAN_DIR
        self.addCleanup(lambda: setattr(main, "ENV_DEFAULT", saved[0]) or setattr(main, "PLAN_DIR", saved[1]))
        main.ENV_DEFAULT, main.PLAN_DIR = os.path.join(self.root, "env-default"), os.path.join(self.root, "plan")
        tid = "PPSA00001"
        d = lambda: main._image_plan(tid)["defaults"]
        # Nothing set: Kyty's own, for every row that writes the menu file here, each one of the row's values.
        self.assertEqual(d(), main.IMAGE_KYTY_DEFAULTS)
        self.assertEqual(set(d()), {k for k, v in main.IMAGE_KEYS.items() if v is not None})
        for k, v in d().items():
            self.assertIn(v, main.IMAGE_KEYS[k], k)
        self.assertNotIn("KYTY_SHARPEN", main._image_plan(tid)["values"])  # (no line: the default entry)
        # The title defaults; its output sizes only with one of Kyty's upscalers.
        self.put("kyty/title-defaults/PPSA00001.json", {"framegen": "fsr3", "upscale_output": "3200x1800", "upscale_output_pssr": "2560x1440",
                                                        "env": {"KYTY_FLIP_RATE": "1", "KYTY_MAKO_FG_HUD_MASK": "0"}})
        s = d()
        self.assertEqual((s["KYTY_FLIP_RATE"], s["KYTY_MAKO_FG_HUD_MASK"], s["KYTY_FRAMEGEN"], s["KYTY_UPSCALER"], s["KYTY_UPSCALE_OUTPUT"]),
                         ("1", "0", "fsr3", "game", ""))
        self.put("menu/PPSA00001", "KYTY_UPSCALER=fsr3\n")
        self.assertEqual(d()["KYTY_UPSCALE_OUTPUT"], "1800")
        self.put("menu/PPSA00001", "KYTY_UPSCALER=fsr3\nKYTY_IMAGE_SOURCE=pssr\n")
        self.assertEqual(d()["KYTY_UPSCALE_OUTPUT"], "1440")
        self.put("menu/PPSA00001", "KYTY_IMAGE_SOURCE=pssr\n")
        self.assertEqual(d()["KYTY_UPSCALE_OUTPUT"], "")
        # The title's own upscaler counts like the menu file's; 2160 is the 4K option's value.
        self.put("kyty/title-defaults/PPSA00001.json", {"upscaler": "fsr3", "upscale_output": "3840x2160"})
        self.assertEqual((d()["KYTY_UPSCALER"], d()["KYTY_UPSCALE_OUTPUT"]), ("fsr3", ""))
        # env-default is below the title defaults, and the names the wrapper decides itself are not taken from it.
        self.put("env-default", "KYTY_MAKO_FG_HUD_MASK=0\nKYTY_FRAMEGEN=mako\n")
        self.assertEqual((d()["KYTY_MAKO_FG_HUD_MASK"], d()["KYTY_FRAMEGEN"]), ("0", "off"))
        self.put("kyty/title-defaults/PPSA00001.json", {"env": {"KYTY_MAKO_FG_HUD_MASK": "1"}})
        self.assertEqual(d()["KYTY_MAKO_FG_HUD_MASK"], "1")
        # The env file's unpinned line is above both; a pinned one is said by env_sets.
        self.put("env/PPSA00001", "KYTY_FRAMEGEN=fsr3\nKYTY_SHARPEN=3\nKYTY_FLIP_RATE=2\nKYTYPS5_PIN=KYTY_FLIP_RATE\n")
        info = main._image_plan(tid)
        self.assertEqual((info["defaults"]["KYTY_FRAMEGEN"], info["defaults"]["KYTY_SHARPEN"], info["defaults"]["KYTY_FLIP_RATE"]), ("fsr3", "3", "title"))
        self.assertEqual((info["env_sets"], info["env_starts"]), ({"KYTY_FLIP_RATE": "2"}, {"KYTY_FRAMEGEN": "fsr3", "KYTY_SHARPEN": "3"}))

    def test_qssr(self):
        """The Upscaler row's QSSR: whether it is there, when Kyty picks the upscaler itself, and that a pick is never written as the player's choice."""
        saved = main.ENV_DEFAULT, main.PLAN_DIR, main.QSSR_STATE, main._ids, main._game_pids
        self.addCleanup(lambda: [setattr(main, k, v) for k, v in zip(("ENV_DEFAULT", "PLAN_DIR", "QSSR_STATE", "_ids", "_game_pids"), saved)])
        main.ENV_DEFAULT, main.PLAN_DIR, main.QSSR_STATE = (os.path.join(self.root, x) for x in ("env-default", "plan", "state.json"))
        main._ids, main._game_pids = (lambda: (os.getuid(), os.getgid())), (lambda: [])
        tid, p = "PPSA00001", main.Plugin()
        info = lambda: main._image_plan(tid)
        choose = lambda key, value: self.assertTrue(asyncio.run(p.set_image_option(tid, key, value))["ok"])
        menu = lambda: main._keys_read(os.path.join(main.MENU_DIR, tid))
        self.put("kyty/title-defaults/PPSA00001.json", {"upscale_output_pssr": "2560x1440"})
        self.put("menu/PPSA00001", "KYTY_IMAGE_SOURCE=pssr\n")
        usual = main.SWITCHES["KYTY_QSSR"]
        self.assertEqual(info()["qssr"], {"on": usual, "may_pick": False, "picks": False, "bad_end": "", "again": False})  # (no PSSR path here)
        self.put("kyty/title-profiles/PPSA00001-01.000.000.pssr.json", {"schema": "kyty-pssr-route"})
        self.put("env/PPSA00001", "KYTY_QSSR=0\n")
        self.put("env-default", "KYTY_QSSR=1\n")
        self.assertFalse(info()["qssr"]["on"] or info()["qssr"]["picks"])  # (the game's own file first)
        for value, on in (("1x", True), ("10", True), ("true", usual), ("0x", False), ("00", False)):  # (as Kyty reads it: the first character)
            self.put("env/PPSA00001", "KYTY_QSSR=%s\n" % value)
            self.assertEqual((info()["qssr"]["on"], info()["qssr"]["picks"]), (on, on), value)
        self.put("env/PPSA00001", "KYTY_QSSR_PICK=00\n")
        self.assertEqual((info()["qssr"]["on"], info()["qssr"]["picks"]), (True, False))
        os.remove(os.path.join(main.ENV_DIR, tid))
        # None chosen: Kyty picks, and the title's output for that path counts.
        self.assertEqual((info()["qssr"]["picks"], info()["defaults"]["KYTY_UPSCALE_OUTPUT"]), (True, "1440"))
        self.assertNotIn("KYTY_UPSCALER", info()["values"])
        # A choice, and back to none. "Game" beside PS5 Pro in a file is a choice; PS5 Pro chosen after it is one against it.
        choose("KYTY_UPSCALER", "qssr")
        self.assertFalse(info()["qssr"]["picks"])
        choose("KYTY_UPSCALER", "default")
        self.assertTrue(info()["qssr"]["picks"] and menu() == {"KYTY_IMAGE_SOURCE": "pssr"})
        choose("KYTY_UPSCALER", "game")
        self.assertFalse(info()["qssr"]["picks"])
        self.assertEqual(menu()["KYTY_UPSCALER"], "game")
        choose("KYTY_IMAGE_SOURCE", "standard")
        self.assertEqual(menu()["KYTY_UPSCALER"], "game")
        choose("KYTY_IMAGE_SOURCE", "pssr")
        self.assertTrue(info()["qssr"]["picks"] and "KYTY_UPSCALER" not in menu())
        for upscaler, line in (("hlx_fsr4", ""), ("game", "KYTY_QSSR_PICK=0\n")):  # (his own stays; and without the pick both do)
            choose("KYTY_UPSCALER", upscaler)
            self.put("env/PPSA00001", line)
            choose("KYTY_IMAGE_SOURCE", "pssr")
            self.assertEqual((menu()["KYTY_UPSCALER"], info()["qssr"]["picks"]), (upscaler, False))
        self.put("env/PPSA00001", "")
        # The last run with it did not end in order: it is asked for that run alone, and not while a game runs.
        self.put("menu/PPSA00001", "KYTY_IMAGE_SOURCE=pssr\n")
        for since in ("2026-12-30T10:00:00Z", "2026-12-31T10:00:00Z"):
            self.put("state.json", {"in_use": {"title": tid, "since": since}})
            self.assertEqual((info()["qssr"]["bad_end"], info()["qssr"]["again"]), (since, False))
            self.assertTrue(asyncio.run(p.set_qssr_again(tid))["ok"])
            self.assertEqual((menu()["KYTY_QSSR_AGAIN"], info()["qssr"]["again"]), (since, True))
        main._game_pids = lambda: [1]
        self.assertEqual(info()["qssr"]["bad_end"], "")
        self.assertFalse(asyncio.run(p.set_qssr_again(tid))["ok"])
        main._game_pids = lambda: []
        choose("KYTY_UPSCALER", "hlx_fsr4")  # (nobody is waiting for it)
        self.assertEqual(info()["qssr"]["bad_end"], "")
        choose("KYTY_UPSCALER", "default")
        for text in ('{"in_use": {"since": "x\\nKYTY_UPSCALER=game"}}', '{"in_use": 1}', "[]", "{", '{"copies": []}'):
            self.put("state.json", text)
            self.assertEqual(info()["qssr"]["bad_end"], "", text)

    def test_title_rates(self):
        """The rates the Frame rate cap row counts in, by the rate set by hand and who gets 120 Hz (Kyty's vrr.h)."""
        saved = (main.ENV_DEFAULT, main.PLAN_DIR)
        self.addCleanup(lambda: (setattr(main, "ENV_DEFAULT", saved[0]), setattr(main, "PLAN_DIR", saved[1])))
        main.ENV_DEFAULT, main.PLAN_DIR = os.path.join(self.root, "env-default"), os.path.join(self.root, "plan")
        rates = lambda: main._image_plan("PPSA00001")["title_rates"]
        self.assertEqual(rates(), [60, 120])  # the screen's: not known here
        for default, own, expected in (("60", None, [60]), ("90", None, [90]), ("120", None, [60, 120]), ("60", "120", [60, 120]), ("120", "60", [60])):
            self.put("vblank-default", default + "\n")
            if own:
                self.put("vblank/PPSA00001", own + "\n")
            self.assertEqual(rates(), expected, (default, own))
        # Every game gets 120 Hz only where that is set by hand; the env file comes before env-default.
        self.put("env-default", "KYTY_VBLANK_HIGH_RATE=always\n")
        self.assertEqual(rates(), [60])
        self.put("vblank/PPSA00001", "120\n")
        self.assertEqual(rates(), [120])
        self.put("env/PPSA00001", "KYTY_VBLANK_HIGH_RATE=asked\n")
        self.assertEqual(rates(), [60, 120])
        os.remove(os.path.join(self.root, "env/PPSA00001"))
        os.remove(os.path.join(self.root, "vblank/PPSA00001"))
        os.remove(os.path.join(self.root, "vblank-default"))
        self.assertEqual(rates(), [60, 120])

    def test_graphics(self):
        cfg = os.path.join(self.root, "cfg")
        os.makedirs(cfg)
        saved = (main.CONFIG_DIR, main.GFX_DIR, main._emulator, main._game_running, main._ids)
        self.addCleanup(lambda: setattr(main, "CONFIG_DIR", saved[0]) or setattr(main, "GFX_DIR", saved[1]) or
                        setattr(main, "_emulator", saved[2]) or setattr(main, "_game_running", saved[3]) or
                        setattr(main, "_ids", saved[4]))
        main.CONFIG_DIR, main.GFX_DIR = self.root, os.path.join(self.root, "graphics")
        emu = os.path.join(cfg, "kyty_emulator")
        with open(emu, "wb") as f:
            f.write(b"old\0")
        main._emulator, main._game_running, main._ids = (lambda: emu), (lambda: False), (lambda: (os.getuid(), os.getgid()))
        p = main.Plugin()
        T = "PPSA38500"
        self.assertFalse(main._launch_settings(T, "01.002.001")["graphics_supported"])
        with open(emu, "ab") as f:
            f.write(b"kyty-graphics-settings-v1\0")
        os.utime(emu, ns=(1, 2))
        self.assertTrue(main._launch_settings(T, "01.002.001")["graphics_supported"])
        self.assertFalse(main._launch_settings("PPSA00001", "01.002.001")["graphics_supported"])
        self.put("env/" + T, "KYTY_GRAPHICS_SETTINGS=0\n")  # turned off in the env file, as Kyty reads it
        self.assertFalse(asyncio.run(p.get_graphics(T))["on"])
        self.assertFalse(asyncio.run(p.set_graphics_value(T, "motion_blur", False))["ok"])
        self.put("env/" + T, "KYTY_OTHER=1\n")  # no line: on, with Kyty's default file
        path = os.path.join(main.GFX_DIR, T + ".graphics.json")
        self.assertEqual(asyncio.run(p.get_graphics(T))["path"], path)
        ok = lambda k, v: asyncio.run(p.set_graphics_value(T, k, v))["ok"]
        self.assertTrue(ok("motion_blur", False))
        self.assertTrue(ok("directional_shadow_map", 3))
        self.assertTrue(ok("lod_scale", 1.25))
        for bad in (("motion_blur", 0), ("directional_shadow_map", 4), ("lod_scale", 1.27), ("lod_scale", True),
                    ("tex_lod_scale", "1.0"), ("unknown", 1)):
            self.assertFalse(ok(*bad), bad)
        with open(path) as f:
            doc = json.load(f)
        doc["values"]["someone_elses"] = 7
        with open(path, "w") as f:
            json.dump(doc, f)
        with open(path + ".status.json", "w") as f:
            json.dump({"settings": {"motion_blur": {"mode": "live", "original": "On", "effective": "Off"}}}, f)
        g = asyncio.run(p.get_graphics(T))
        self.assertEqual((g["on"], g["outside"], g["values"], g["status"]["motion_blur"]["original"], len(g["catalog"])),
                         (True, False, {"motion_blur": False, "directional_shadow_map": 3, "lod_scale": 1.25}, "On", 31))
        self.assertTrue(ok("lod_scale", None))
        self.assertTrue(asyncio.run(p.set_graphics_value(T, None, None))["ok"])  # reset keeps unknown ids
        with open(path) as f:
            self.assertEqual(json.load(f)["values"], {"someone_elses": 7})
        main._game_running = lambda: True
        self.assertFalse(ok("motion_blur", True))
        main._game_running = lambda: False
        # A file named outside the config: not read, not written.
        self.put("env/" + T, "KYTY_GRAPHICS_SETTINGS=/etc/passwd\n")
        self.assertTrue(asyncio.run(p.get_graphics(T))["outside"])
        self.assertFalse(ok("motion_blur", True))
        self.put("env/" + T, "KYTY_GRAPHICS_SETTINGS=Off\n")
        self.assertFalse(asyncio.run(p.get_graphics(T))["on"])

    def test_upscaler_kind(self):
        saved = main.CONFIG_DIR
        main.CONFIG_DIR = self.root
        self.addCleanup(setattr, main, "CONFIG_DIR", saved)
        def prof(name, tid, version, adapter):
            self.put("kyty/title-profiles/" + name, {"schema": "kyty-upscaler-profile",
                                                     "game": {"title_id": tid, "version": version},
                                                     "runtime": {"adapter": adapter} if adapter else None})
        prof("A-01.json", "PPSA00001", "01.000.000", "taa_static_v1")
        prof("B-01.json", "PPSA00002", "01.000.000", "ffx_agc_fsr3upscaler_v1")
        prof("C-01.json", "PPSA00003", "01.000.000", None)
        prof("D-01.json", "PPSA00004", "01.000.000", "taa_paths_v1")
        prof("D-02.json", "PPSA00004", "01.000.000", "ffx_agc_fsr3upscaler_v1")  # two that disagree
        self.put("kyty/title-profiles/A-01.calibration.json", {"schema": "kyty-upscaler-profile",
                                                               "game": {"title_id": "PPSA00001", "version": "01.000.000"},
                                                               "runtime": {"adapter": "ffx_agc_fsr3upscaler_v1"}})
        k = main._upscaler_kind
        self.assertEqual((k("PPSA00001", "01.000.000"), k("PPSA00001", "01.001.000"), k("PPSA00002", "01.000.000"),
                          k("PPSA00003", "01.000.000"), k("PPSA00004", "01.000.000"),
                          k("PPSA09999", "01.000.000")), ("TAA", "", "FSR 3", "", "", ""))
        self.assertEqual(main._launch_settings("PPSA00002", "01.000.000")["upscaler_game_kind"], "FSR 3")
        # The env file's profile in the config wins; one outside it is not read.
        os.makedirs(os.path.join(self.root, "upscaler-profiles"))
        self.put("upscaler-profiles/mine.json", {"runtime": {"adapter": "taa_paths_v1"}})
        self.put("env/PPSA00002", "KYTY_UPSCALER_PROFILE=" + os.path.join(self.root, "upscaler-profiles/mine.json") + "\n")
        self.assertEqual(k("PPSA00002", "01.000.000"), "TAA")
        self.put("env/PPSA00002", "KYTY_UPSCALER_PROFILE=/etc/passwd\n")
        self.assertEqual(k("PPSA00002", "01.000.000"), "FSR 3")
        # The title-defaults file's word wins, in every version; one that is no name is not used.
        self.put("kyty/title-defaults/PPSA00002.json", {"own_upscaler": "TSR"})
        self.assertEqual((k("PPSA00002", "01.000.000"), k("PPSA00002", "09.000.000")), ("TSR", "TSR"))
        for bad in (3, "", "much too long a name", "a\nb"):
            self.put("kyty/title-defaults/PPSA00002.json", {"own_upscaler": bad})
            self.assertEqual(k("PPSA00002", "01.000.000"), "FSR 3")

    def test_resolution_pair(self):
        six = "fixed = ('dlaa', 'ultra_quality', 'quality', 'balanced', 'performance', 'ultra_performance')\n"
        self.put("kyty/kytyps5-run.sh", "if k in ('KYTY_UPSCALER', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE', 'KYTY_UPSCALE_PRESET')\n" + six)
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["output_supported"], s["outputs_hlx"], s["output"]), (False, [], "default"))  # older wrapper
        self.put("kyty/kytyps5-run.sh", six + "export('KYTY_MENU_OUTPUT_HLX', '1800,1440')\n")
        # A profile with render patches for two presets next to it.
        self.put("kyty/title-profiles/P-01.json", {"schema": "kyty-upscaler-profile",
                                                   "game": {"title_id": "PPSA00001", "version": "01.002.001"},
                                                   "runtime": {"adapter": "taa_static_v1", "taa": {"startup_render_presets": {
                                                       "patch": "P-render-<preset>.json"}}}})
        for p in ("dlaa", "balanced"):
            self.put("kyty/title-profiles/P-render-%s.json" % p, {})
        s = main._launch_settings("PPSA00001", "01.002.001")
        # (no HLX output sizes with startup render patches and no final composite in the profile)
        self.assertEqual((s["preset_supported"], s["presets"], s["outputs_hlx"], s["outputs_game"]),
                         (True, ["dlaa", "balanced"], [], []))
        self.assertEqual((s["preset_own"], s["size_table"]), (0, False))
        self.put("kyty/title-profiles/P-01.json", {"schema": "kyty-upscaler-profile", "game": {"title_id": "PPSA00001", "version": "01.002.001"},
                                                   "runtime": {"taa": {"startup_render_presets": {"patch": "P-render-<preset>.json", "game_lines": 1296}}}})
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["preset_own"], 1296)
        # With the profile's final composite (PPSA38500): HLX output sizes only with a wrapper that sizes them there.
        gp = {"schema": "kyty-upscaler-profile", "game": {"title_id": "PPSA00001", "version": "01.002.001"},
              "runtime": {"adapter": "taa_static_v1", "taa": {"startup_render_presets": {"patch": "P-render-<preset>.json"},
                                                              "upscale_composite": {"shader_hash": "ff9ad6962ce37a33"}}}}
        self.put("kyty/title-profiles/P-01.json", gp)
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["outputs_hlx"], [])
        self.put("kyty/kytyps5-run.sh", six + "export('KYTY_MENU_OUTPUT_HLX', '1800,1440')\nhlx_comp = bool(x)\n")
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["outputs_hlx"], ["1800", "1440"])
        with open(os.path.join(REPO, "tools/kytyps5-native/kytyps5-run.sh")) as f:  # and all of them with one that has the list: this Kyty's
            self.put("kyty/kytyps5-run.sh", f.read())
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["outputs_hlx"], ["1800", "1440", "1080"])
        self.put("kyty/kytyps5-run.sh", six + "export('KYTY_MENU_OUTPUT_HLX', '1800,1440')\n")
        # The size written into the game's mode table in place of a patch, where the title's defaults or the env file ask for that way.
        with open(os.path.join(REPO, "tools/kytyps5-native/kytyps5-run.sh")) as f:
            self.put("kyty/kytyps5-run.sh", f.read())
        taa = {"taa": {"upscale_composite": {"shader_hash": "2d23dad5f93f9b1c"}}}
        facts, on = ("folder", taa["taa"], {}, False), {"env": {"KYTY_UPSCALER_RR_COMPOSITE": "1"}}
        offer = lambda defaults, env: main._resolution_offer(facts, defaults, main.RENDER_PRESETS, env)[1]
        self.assertEqual((offer({}, {}), offer(on, {}), offer(on, {"KYTY_UPSCALER_RR_COMPOSITE": "0"}), offer({}, on["env"])),
                         ([], ["1800", "1440", "1080"], [], ["1800", "1440", "1080"]))
        self.put("kyty/kytyps5-run.sh", six + "export('KYTY_MENU_OUTPUT_HLX', '1800,1440')\n")
        # A profile with neither render patches nor a mapped table (Wolverine): no HLX output sizes.
        q = {"schema": "kyty-upscaler-profile", "game": {"title_id": "PPSA00003", "version": "01.000.000"},
             "runtime": {"adapter": "taa_paths_v1", "taa": {}}}
        self.put("kyty/title-profiles/Q-01.json", q)
        s = main._launch_settings("PPSA00003", "01.000.000")
        self.assertEqual((s["preset_supported"], s["outputs_hlx"]), (False, []))
        # A profile that maps a dynamic-resolution table: HLX's output sizes.
        q["runtime"]["resolution_controller"] = {"kind": "level_table_override"}
        self.put("kyty/title-profiles/Q-01.json", q)
        self.assertEqual(main._launch_settings("PPSA00003", "01.000.000")["outputs_hlx"], ["1800", "1440"])
        # The same profile named by the env file, and none shipped: the wrapper reads its table there, too. Of a named one
        # with a last pass and render patches it takes neither.
        os.remove(os.path.join(self.root, "kyty/title-profiles/Q-01.json"))
        saved = main.CONFIG_DIR
        main.CONFIG_DIR = self.root
        self.addCleanup(setattr, main, "CONFIG_DIR", saved)
        self.put("env/Q-own.json", q)
        self.put("env/PPSA00003", "KYTY_UPSCALER_PROFILE=%s\n" % os.path.join(main.ENV_DIR, "Q-own.json"))
        self.assertEqual(main._launch_settings("PPSA00003", "01.000.000")["outputs_hlx"], ["1800", "1440"])
        self.put("env/Q-own.json", dict(gp, game=q["game"]))
        self.assertEqual(main._launch_settings("PPSA00003", "01.000.000")["outputs_hlx"], [])
        os.remove(os.path.join(main.ENV_DIR, "PPSA00003"))
        # A profile that names the engine's upsampling shaders: with a Kyty that sets the engine's upscale target, and only
        # while that backend's switches are on.
        del q["runtime"]["resolution_controller"]
        q["runtime"]["taa"] = {"upsampling_shader_hashes": ["0123456789abcdef"]}
        self.put("kyty/title-profiles/Q-01.json", q)
        self.assertEqual(main._launch_settings("PPSA00003", "01.000.000")["outputs_hlx"], [])
        has, main._binary_has = main._binary_has, lambda path, mark: mark == main.RR_UPSCALE_TARGET_MARK
        self.addCleanup(setattr, main, "_binary_has", has)
        self.assertEqual(main._launch_settings("PPSA00003", "01.000.000")["outputs_hlx"], ["1800", "1440"])
        for switch in ("KYTY_RENDER_DRS_UPSAMPLING", "KYTY_RENDER_DRS_BOUNDS"):
            self.put("env/PPSA00003", switch + "=0\n")
            self.assertEqual(main._launch_settings("PPSA00003", "01.000.000")["outputs_hlx"], [], switch)
        os.remove(os.path.join(main.ENV_DIR, "PPSA00003"))
        main._binary_has = has
        # title-defaults' "resolution" wins; output_game keeps 1080 only.
        self.put("kyty/title-defaults/PPSA00001.json", {"resolution": {"presets": ["quality", "performance", "native"],
                                                                       "output_game": [2160, 1080]}})
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["presets"], s["outputs_game"]), (["quality", "performance"], ["1080"]))
        # No profile, no title-defaults: no render row, the output row with nothing beyond 4K.
        s = main._launch_settings("PPSA00002", "01.000.000")
        self.assertEqual((s["preset_supported"], s["presets"], s["output_supported"], s["outputs_hlx"], s["outputs_game"]),
                         (False, [], True, [], []))
        # A profile that maps the game's table of render sizes: its own scaling, every preset and the HLX outputs. The
        # shipped PPSA26344 file is one; without it, or for another version, the title is as any other without a profile.
        here = os.path.dirname(os.path.abspath(__file__))
        table = "PPSA26344-02.002.000-0c5377bb5fa7.json"
        with open(os.path.join(here, "..", "..", "beta", "title-profiles", table), encoding="utf-8") as f:
            self.put("kyty/title-profiles/" + table, f.read())
        self.assertFalse(main._launch_settings("PPSA00001", "01.002.001")["size_table"])
        s = main._launch_settings("PPSA26344", "02.002.000")
        self.assertTrue(s["size_table"])
        self.assertEqual((s["presets"][:2], len(s["presets"]), s["outputs_hlx"]), (["dynamic", "dlaa"], 7, ["1800", "1440"]))
        self.assertEqual((s["upscaler_supported"], s["upscaler_game_kind"]), (True, "FSR 3"))
        s = main._launch_settings("PPSA26344", "02.003.000")
        self.assertEqual((s["upscaler_supported"], s["upscaler_game_kind"], s["presets"], s["outputs_hlx"]), (False, "", [], []))
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        p = main.Plugin()
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALE_OUTPUT", "1440"))["ok"])
        self.assertTrue(asyncio.run(p.set_upscale_preset("PPSA26344", "dynamic"))["ok"])
        self.assertFalse(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALE_OUTPUT", "2160"))["ok"])
        self.assertFalse(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALE_OUTPUT", "720"))["ok"])
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["output"], "1440")
        self.assertEqual(main._launch_settings("PPSA26344", "02.002.000")["preset"], "dynamic")
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALE_OUTPUT", "default"))["ok"])
        self.assertFalse(os.path.exists(os.path.join(main.MENU_DIR, "PPSA00001")))

    def test_fsr3(self):
        cfg = os.path.join(self.root, "bin")
        os.makedirs(cfg)
        emu = os.path.join(cfg, "kyty_emulator")
        with open(emu, "wb") as f:
            f.write(b"old\0")
        saved, main._emulator = main._emulator, (lambda: emu)
        self.addCleanup(setattr, main, "_emulator", saved)
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["fsr3_supported"], s["sharpness_supported"], s["sharpness"]), (False, False, "default"))
        p = main.Plugin()
        self.assertFalse(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALER", "fsr3"))["ok"])  # older Kyty
        with open(emu, "ab") as f:
            f.write(b"fsr3_context\0")
        os.utime(emu, ns=(1, 2))
        self.put("kyty/kytyps5-run.sh", "if k in ('KYTY_UPSCALER', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE', 'KYTY_UPSCALE_PRESET', 'KYTY_UPSCALER_SHARPNESS')")
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALER", "fsr3"))["ok"])
        main._keys_write(os.path.join(main.MENU_DIR, "PPSA00001"), "KYTY_UPSCALER_SHARPNESS", "0.3")  # (a former line)
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["fsr3_supported"], s["sharpness_supported"], s["upscaler"], s["sharpness"]), (True, True, "fsr3", "0.3"))
        self.put("menu/PPSA00001", "KYTY_UPSCALER_SHARPNESS=1.5\n")
        self.assertEqual(main._launch_settings("PPSA00001", "")["sharpness"], "default")
        self.assertEqual((main.SHARPNESS[0], main.SHARPNESS[1], main.SHARPNESS[-1]), ("off", "0.0", "1.0"))

    def test_despeckle(self):
        # Offered for a title whose profile names its final composite, with a wrapper that passes the menu line.
        gp = {"schema": "kyty-upscaler-profile", "game": {"title_id": "PPSA00001", "version": "01.002.001"},
              "runtime": {"adapter": "taa_static_v1", "taa": {"upscale_composite": {"shader_hash": "ff9ad6962ce37a33"}}}}
        self.put("kyty/title-profiles/P-01.json", gp)
        self.put("kyty/kytyps5-run.sh", "'KYTY_UPSCALER_SHARPNESS', 'KYTY_HLX_BACKEND', 'KYTY_RENDER_RESOLUTION')\n")
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["despeckle_supported"], s["despeckle"]), (False, "default"))  # older wrapper
        self.put("kyty/kytyps5-run.sh", "'KYTY_RENDER_RESOLUTION', 'KYTY_HLX_DESPECKLE') or k.startswith('KYTY_POSTFX_')\n")
        self.assertTrue(main._launch_settings("PPSA00001", "01.002.001")["despeckle_supported"])
        self.assertFalse(main._launch_settings("PPSA00001", "01.003.000")["despeckle_supported"])  # no profile
        gp["runtime"]["taa"] = {}
        self.put("kyty/title-profiles/P-01.json", gp)
        self.assertFalse(main._launch_settings("PPSA00001", "01.002.001")["despeckle_supported"])  # no composite
        # Written in the Home menu's key; 1 and "default" remove the line (Kyty's default).
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        p = main.Plugin()
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_HLX_DESPECKLE", "0"))["ok"])
        self.assertEqual(main._keys_read(os.path.join(self.root, "menu/PPSA00001")).get("KYTY_HLX_DESPECKLE"), "0")
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["despeckle"], "0")
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_HLX_DESPECKLE", "2"))["ok"])
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["despeckle"], "2")
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_HLX_DESPECKLE", "default"))["ok"])
        self.assertNotIn("KYTY_HLX_DESPECKLE", main._keys_read(os.path.join(self.root, "menu/PPSA00001")))
        for bad in ("3", "on", ""):
            self.assertFalse(asyncio.run(p.set_image_option("PPSA00001", "KYTY_HLX_DESPECKLE", bad))["ok"], bad)
        self.put("menu/PPSA00001", "KYTY_HLX_DESPECKLE=7\n")
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["despeckle"], "default")
        self.put("env/PPSA00001", "KYTY_HLX_DESPECKLE=0\nKYTYPS5_PIN=all\n")
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["env_sets"], {"KYTY_HLX_DESPECKLE": "0"})

    def test_hlx_fsr4_full(self):
        import zipfile
        emu = os.path.join(self.root, "kyty", "kyty_emulator")
        with open(emu, "wb") as f:
            f.write(b"old\0")
        saved, main._emulator = main._emulator, (lambda: emu)
        self.addCleanup(setattr, main, "_emulator", saved)
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        dll, main.HLX_FULL_DLL = main.HLX_FULL_DLL, os.path.join(self.root, "share", "hlx-full", "amd_fidelityfx_upscaler_dx12.dll")
        self.addCleanup(setattr, main, "HLX_FULL_DLL", dll)
        p = main.Plugin()
        self.assertFalse(main._launch_settings("PPSA00001", "")["hlx_full_supported"])
        self.assertFalse(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALER", "hlx_fsr4_full"))["ok"])  # older Kyty and wrapper
        with open(emu, "ab") as f:
            f.write(b"hlx_fsr4_full\0")
        os.utime(emu, ns=(1, 2))
        self.put("kyty/kytyps5-run.sh", "HLX_FULL = 'helixsr-scaler/OptiScaler/custom/HLX FSR 4 Full/ffx/'\n")
        self.assertFalse(main._hlx_full_supported())  # no HelixSR release here, nothing unpacked
        os.makedirs(os.path.join(self.root, "kyty", "helixsr"))
        with zipfile.ZipFile(os.path.join(self.root, "kyty", "helixsr", "HelixSR-3.1.0.zip"), "w") as z:
            z.writestr("HelixSR-3.1.0/HLX-FSR4/amd_fidelityfx_upscaler_dx12.dll", b"x")
        self.assertFalse(main._hlx_full_supported())  # a release without it
        with zipfile.ZipFile(os.path.join(self.root, "kyty", "helixsr", "HelixSR-3.4.1.zip"), "w") as z:
            z.writestr("HelixSR-3.4.1/" + main.HLX_FULL_MEMBER, b"x")
        self.assertTrue(main._hlx_full_supported())  # the newest release has it
        self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALER", "hlx_fsr4_full"))["ok"])
        self.assertEqual(main._keys_read(os.path.join(main.MENU_DIR, "PPSA00001")), {"KYTY_UPSCALER": "hlx_fsr4_full"})
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["hlx_full_supported"], s["upscaler"]), (True, "hlx_fsr4_full"))
        os.remove(os.path.join(self.root, "kyty", "helixsr", "HelixSR-3.4.1.zip"))
        self.assertFalse(main._hlx_full_supported())
        os.makedirs(os.path.dirname(main.HLX_FULL_DLL))
        with open(main.HLX_FULL_DLL, "wb") as f:
            f.write(b"x")
        self.assertTrue(main._hlx_full_supported())  # unpacked by an earlier start

    def test_hlx_skip(self):
        hlx = os.path.join(self.root, "share", "hlx")
        saved = main.HLX_SKIP_FILE, main.HLX_D3D12CORE, main.ENV_DEFAULT, main._game_running
        self.addCleanup(lambda: setattr(main, "HLX_SKIP_FILE", saved[0]) or setattr(main, "HLX_D3D12CORE", saved[1]) or
                        setattr(main, "ENV_DEFAULT", saved[2]) or setattr(main, "_game_running", saved[3]))
        main.HLX_SKIP_FILE = os.path.join(hlx, "dlls", "hlx", "HLX_FSR_skip.txt")
        main.HLX_D3D12CORE = os.path.join(hlx, "wine-prefix", "drive_c", "windows", "system32", "d3d12core.dll")
        main.ENV_DEFAULT = os.path.join(self.root, "env-default")
        main._game_running = lambda: False
        os.makedirs(os.path.dirname(main.HLX_SKIP_FILE))
        os.makedirs(os.path.dirname(main.HLX_D3D12CORE))
        p = main.Plugin()
        run = asyncio.run
        # An older wrapper: no row, no switch, clearing refused even with a list there.
        with open(main.HLX_SKIP_FILE, "w") as f:
            f.write("tier 0 d3d12core 6533134\n")
        s = main._hlx_skip()
        self.assertEqual((s["supported"], s["exists"], s["tiers"]), (False, True, [0]))
        self.assertFalse(main._flags("")["supports"]["hlx_skip_guard"])
        self.assertFalse(run(p.hlx_skip_clear())["ok"])
        self.assertTrue(os.path.exists(main.HLX_SKIP_FILE))
        # A wrapper with the guard.
        self.put("kyty/kytyps5-run.sh", "def hlx_skip_guard(home):\n    if E.get('KYTY_HLX_SKIP_GUARD') == '1': pass\n")
        self.assertTrue(main._flags("")["supports"]["hlx_skip_guard"])
        self.assertFalse(main._flags("")["supports"]["hlx_skip_retry"])
        self.put("kyty/kytyps5-run.sh", "def hlx_skip_retry(home, skip, note, current, read, entry):\n    pass\n"
                 "def hlx_skip_guard(home):\n    if E.get('KYTY_HLX_SKIP_GUARD') == '1': pass\n")
        self.assertTrue(main._flags("")["supports"]["hlx_skip_retry"])
        with open(main.HLX_D3D12CORE, "wb") as f:
            f.write(b"\0" * 4321)
        with open(main.HLX_SKIP_FILE, "w") as f:
            f.write("tier 0 d3d12core 6533134\ntier 8 d3d12core 6533134\ntier 2 d3d12core 4321\nsomething else\n")
        with open(main.HLX_SKIP_FILE) as f:
            original = f.read()
        self.assertEqual(main._flags("PPSA00001")["hlx_skip"],
                         {"supported": True, "exists": True, "tiers": [0, 2, 8], "stale": [0, 8], "d3d12core": 4321})
        # Refused while a game runs: the file stays.
        main._game_running = lambda: True
        r = run(p.hlx_skip_clear())
        self.assertFalse(r["ok"])
        self.assertIn("a game is running", r["log"])
        self.assertEqual(os.listdir(os.path.dirname(main.HLX_SKIP_FILE)), ["HLX_FSR_skip.txt"])
        # Cleared: moved to a dated backup, unchanged.
        main._game_running = lambda: False
        r = run(p.hlx_skip_clear())
        self.assertTrue(r["ok"], r)
        self.assertFalse(os.path.exists(main.HLX_SKIP_FILE))
        baks = [n for n in os.listdir(os.path.dirname(main.HLX_SKIP_FILE)) if main.HLX_SKIP_BACKUP.fullmatch(n)]
        self.assertEqual(len(baks), 1)
        self.assertIn(baks[0], r["log"])
        with open(os.path.join(os.path.dirname(main.HLX_SKIP_FILE), baks[0])) as f:
            self.assertEqual(f.read(), original)
        s = main._hlx_skip()
        self.assertEqual((s["exists"], s["tiers"], s["stale"]), (False, [], []))
        # Nothing to clear.
        r = run(p.hlx_skip_clear())
        self.assertEqual((r["ok"], r["log"]), (True, "no skip list"))
        # Backups bounded: the newest 3 of the dated ones; one named by hand stays.
        folder = os.path.dirname(main.HLX_SKIP_FILE)
        for n in os.listdir(folder):
            os.remove(os.path.join(folder, n))
        for d in ("20261201-000000", "20261202-000000", "20261203-000000"):
            with open(os.path.join(folder, "HLX_FSR_skip.txt.bak-" + d), "w") as f:
                f.write("old\n")
        with open(os.path.join(folder, "HLX_FSR_skip.txt.bak-removed-1212"), "w") as f:
            f.write("mine\n")
        with open(main.HLX_SKIP_FILE, "w") as f:
            f.write("tier 0 d3d12core 4321\n")
        self.assertTrue(run(p.hlx_skip_clear())["ok"])
        left = sorted(os.listdir(folder))
        self.assertEqual(len([n for n in left if main.HLX_SKIP_BACKUP.fullmatch(n)]), 3)
        self.assertNotIn("HLX_FSR_skip.txt.bak-20261201-000000", left)
        self.assertIn("HLX_FSR_skip.txt.bak-removed-1212", left)
        # No d3d12core.dll in the prefix: nothing is called stale.
        os.remove(main.HLX_D3D12CORE)
        with open(main.HLX_SKIP_FILE, "w") as f:
            f.write("tier 0 d3d12core 6533134\n")
        s = main._hlx_skip()
        self.assertEqual((s["tiers"], s["stale"], s["d3d12core"]), ([0], [], 0))
        # The switch is a flag like the others: for every game or per game.
        self.put("kyty/kytyps5-run.sh", "def hlx_skip_guard(home):\nopen(os.path.join(config, 'env-default'))\n")
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        self.assertTrue(run(p.set_flag("", "KYTY_HLX_SKIP_GUARD", "1"))["ok"])
        self.assertEqual(main._flags("")["global"], {"KYTY_HLX_SKIP_GUARD": "1"})
        self.assertTrue(run(p.set_flag("PPSA00001", "KYTY_HLX_SKIP_GUARD", "0"))["ok"])
        self.assertEqual(main._flags("PPSA00001")["game"], {"KYTY_HLX_SKIP_GUARD": "0"})

    def test_vblank_default_screen(self):
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        p = main.Plugin()
        path = main.VBLANK_DEFAULT
        self.assertTrue(asyncio.run(p.set_vblank_default("60"))["ok"])  # 60 is a choice now, written
        self.assertEqual(main._vblank_read(path), "60")
        self.assertEqual(main._launch_settings("PPSA00001", "")["refresh_hz"], 60)
        self.assertTrue(asyncio.run(p.set_vblank_default("screen"))["ok"])
        self.assertFalse(os.path.exists(path))
        self.assertEqual(main._launch_settings("PPSA00001", "")["refresh_hz"], 0)
        self.assertFalse(asyncio.run(p.set_vblank_default("75"))["ok"])

    def test_render_preset(self):
        taa = {"startup_render_presets": {"patch": "X-render-<preset>.json"}}
        self.put("kyty/title-profiles/A.json", {"schema": "kyty-upscaler-profile", "runtime": {"taa": taa},
                                                "game": {"title_id": "PPSA00001", "version": "01.002.001"}})
        self.put("kyty/title-profiles/B.json", {"schema": "kyty-upscaler-profile",
                                                "game": {"title_id": "PPSA00001", "version": "01.003.000"}})
        self.put("kyty/title-defaults/PPSA00001.json", {"upscaler": "game", "upscale_preset": "performance"})
        s = main._launch_settings("PPSA00001", "01.002.001")
        # An older wrapper does not read the preset from the menu file: not offered.
        self.assertEqual((s["preset"], s["preset_default"], s["preset_versions"], s["preset_supported"]),
                         ("default", "performance", ["01.002.001"], False))
        self.put("kyty/kytyps5-run.sh", "if k in ('KYTY_UPSCALER', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE', 'KYTY_UPSCALE_PRESET')")
        self.assertTrue(main._launch_settings("PPSA00001", "01.002.001")["preset_supported"])
        self.assertFalse(main._launch_settings("PPSA00001", "01.003.000")["preset_supported"])  # no presets there
        # That wrapper applies the base three only; one with all six offers them all.
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["presets"], ["quality", "balanced", "performance"])
        self.put("kyty/kytyps5-run.sh", "if k in ('KYTY_UPSCALER', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE', 'KYTY_UPSCALE_PRESET')\n"
                 "fixed = ('dlaa', 'ultra_quality', 'quality', 'balanced', 'performance', 'ultra_performance')")
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["presets"],
                         ["dlaa", "ultra_quality", "quality", "balanced", "performance", "ultra_performance"])
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        p = main.Plugin()
        self.assertTrue(asyncio.run(p.set_upscale_preset("PPSA00001", "balanced"))["ok"])
        self.assertEqual(main._keys_read(os.path.join(main.MENU_DIR, "PPSA00001")), {"KYTY_UPSCALE_PRESET": "balanced"})
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["preset"], "balanced")
        self.assertTrue(asyncio.run(p.set_upscale_preset("PPSA00001", "ultra_performance"))["ok"])
        self.assertFalse(asyncio.run(p.set_upscale_preset("PPSA00001", "native"))["ok"])
        self.assertTrue(asyncio.run(p.set_upscale_preset("PPSA00001", "default"))["ok"])
        self.assertFalse(os.path.exists(os.path.join(main.MENU_DIR, "PPSA00001")))

    def test_render_resolution(self):
        emu = os.path.join(self.root, "kyty", "kyty_emulator")
        running, main._game_running = main._game_running, lambda: False
        self.addCleanup(setattr, main, "_game_running", running)
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        # PPSA38500 01.002.001 with its live render scale on (title defaults): the "live" backend; not with an older Kyty
        # or wrapper, nor with KYTY_LIVE_RENDER_SCALE=0 in the env file, nor for another version or title.
        self.put("kyty/title-defaults/PPSA38500.json", {"env": {"KYTY_LIVE_RENDER_SCALE": "menu"}})
        s = main._launch_settings("PPSA38500", "01.002.001")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr"]), ("live", False, "default"))
        with open(emu, "wb") as f:
            f.write(b"\0" + main.RENDER_RES_MARK + b"%s: %s\0")
        self.assertFalse(main._launch_settings("PPSA38500", "01.002.001")["rr_supported"])  # older wrapper
        self.put("kyty/kytyps5-run.sh", "'KYTY_UPSCALER_SHARPNESS', 'KYTY_HLX_BACKEND', 'KYTY_RENDER_RESOLUTION')\n")
        s = main._launch_settings("PPSA38500", "01.002.001")
        self.assertEqual((s["rr_supported"], s["rr_scales"], s["rr_heights"], s["rr_ps5"], s["rr_drs"]),
                         (True, [], [1440, 1296, 1152, 1080, 1008, 936, 864, 720], 1440, False))
        # A percentage of its size from before the table of heights: the nearest height, of two as near the larger one.
        for line, rr in (("scale:100", "fixed:1440"), ("scale:85", "fixed:1296"), ("scale:75", "fixed:1080"), ("scale:67", "fixed:936"), ("scale:50", "fixed:720")):
            self.put("menu/PPSA38500", "KYTY_RENDER_RESOLUTION=%s\n" % line)
            self.assertEqual(main._launch_settings("PPSA38500", "01.002.001")["rr"], rr, line)
        os.remove(os.path.join(self.root, "menu/PPSA38500"))
        self.assertEqual(main._launch_settings("PPSA38500", "01.003.000")["rr_backend"], "")
        self.put("env/PPSA38500", "KYTY_LIVE_RENDER_SCALE=0\n")
        self.assertEqual(main._launch_settings("PPSA38500", "01.002.001")["rr_backend"], "")
        os.remove(os.path.join(self.root, "env/PPSA38500"))
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["rr_backend"], "")
        # A profile that maps the game's table of sizes (PPSA26344 02.002.000's): the "table" backend, every height, an upper limit;
        # with the game's own upscaler its title-default preset does not run, so none is shown (gaps.md G14; YoteiDefaultTest).
        self.put("kyty/title-defaults/PPSA26344.json", {"upscale_preset": "quality"})
        self.assertEqual(main._launch_settings("PPSA26344", "02.002.000")["rr_backend"], "")  # (without the file)
        table = "PPSA26344-02.002.000-0c5377bb5fa7.json"
        with open(os.path.join(REPO, "beta", "title-profiles", table), encoding="utf-8") as f:
            self.put("kyty/title-profiles/" + table, f.read())
        s = main._launch_settings("PPSA26344", "02.002.000")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr_heights"][0], s["rr_ps5"], s["rr_drs"], s["rr_default"]),
                         ("table", True, 2160, 0, True, ""))
        self.assertEqual(main._launch_settings("PPSA26344", "02.001.000")["rr_backend"], "")
        # On its PSSR route nothing holds that table: the page says so instead of a size that the start does not take.
        route = "PPSA26344-02.002.000.pssr.json"
        self.put("menu/PPSA26344", "KYTY_IMAGE_SOURCE=pssr\nKYTY_UPSCALER=hlx_fsr4\nKYTY_RENDER_RESOLUTION=fixed:1080\n")
        by_game = lambda: (lambda s: (s["rr_backend"], s["rr"], s["rr_by_game"]))(main._launch_settings("PPSA26344", "02.002.000"))
        self.assertEqual(by_game(), ("table", "fixed:1080", False))  # (a Kyty without the route)
        shutil.copy(os.path.join(REPO, "beta", "title-profiles", route), os.path.join(self.root, "kyty/title-profiles"))
        self.assertEqual(by_game(), ("table", "fixed:1080", True))
        self.put("menu/PPSA26344", "KYTY_IMAGE_SOURCE=pssr\nKYTY_UPSCALER=game\nKYTY_RENDER_RESOLUTION=fixed:1080\n")
        self.assertEqual(by_game(), ("table", "fixed:1080", False))  # (nothing takes the packets: the route stays closed)
        os.remove(os.path.join(self.root, "kyty/title-profiles", route))
        # Written to the menu file in the Home menu's key, other lines kept; refused while a game runs.
        self.put("menu/PPSA26344", "KYTY_UPSCALER=hlx_fsr4\n")
        p = main.Plugin()
        run = asyncio.run
        for v in ("scale:75", "fixed:1440", "game"):
            self.assertTrue(run(p.set_render_resolution("PPSA26344", v))["ok"], v)
            self.assertEqual(main._launch_settings("PPSA26344", "02.002.000")["rr"], v)
        self.assertEqual(main._keys_read(os.path.join(main.MENU_DIR, "PPSA26344")),
                         {"KYTY_UPSCALER": "hlx_fsr4", "KYTY_RENDER_RESOLUTION": "game"})
        for bad in ("scale:74", "fixed:1441", "fixed:01440", "scale:", "Game", "fixed:1440\nKYTY_X=1", "1440"):
            self.assertFalse(run(p.set_render_resolution("PPSA26344", bad))["ok"], bad)
        self.assertFalse(run(p.set_render_resolution("../x", "game"))["ok"])
        main._game_running = lambda: True
        self.assertFalse(run(p.set_render_resolution("PPSA26344", "fixed:1080"))["ok"])
        main._game_running = lambda: False
        self.assertEqual(main._launch_settings("PPSA26344", "02.002.000")["rr"], "game")
        self.assertTrue(run(p.set_render_resolution("PPSA26344", "default"))["ok"])
        self.assertEqual(main._keys_read(os.path.join(main.MENU_DIR, "PPSA26344")), {"KYTY_UPSCALER": "hlx_fsr4"})
        # A line Kyty would not take reads as the default.
        self.put("menu/PPSA26344", "KYTY_RENDER_RESOLUTION=fixed:999\n")
        self.assertEqual(main._launch_settings("PPSA26344", "02.002.000")["rr"], "default")
        # The env file's line wins: shown as such.
        self.put("env/PPSA26344", "KYTY_RENDER_RESOLUTION=fixed:1080\nKYTYPS5_PIN=KYTY_RENDER_RESOLUTION\n")
        self.assertEqual(main._launch_settings("PPSA26344", "02.002.000")["env_sets"], {"KYTY_RENDER_RESOLUTION": "fixed:1080"})
        # Wolverine 01.001.005: the "step" backend, only with a Kyty that has it; its table's heights, upper limits;
        # its heights are valid values; KYTY_RENDER_STEP_TABLE=0 in the env file turns it off; another version: none.
        s = main._launch_settings("PPSA03671", "01.001.005")
        self.assertEqual((s["rr_backend"], s["rr_supported"]), ("step", False))
        with open(emu, "wb") as f:
            f.write(b"\0" + main.RENDER_RES_MARK + b"%s\0" + main.RENDER_RES_STEP_MARK + b" at 0x%llx\0")
        s = main._launch_settings("PPSA03671", "01.001.005")
        self.assertEqual((s["rr_supported"], s["rr_heights"][0], s["rr_heights"][-1], s["rr_ps5"], s["rr_drs"], s["rr_default"]),
                         (True, 1872, 936, 0, True, ""))
        for v in ("fixed:1008", "fixed:1872", "scale:75", "game"):
            self.assertTrue(run(p.set_render_resolution("PPSA03671", v))["ok"], v)
            self.assertEqual(main._launch_settings("PPSA03671", "01.001.005")["rr"], v)
        self.assertFalse(run(p.set_render_resolution("PPSA03671", "fixed:1000"))["ok"])
        self.assertEqual(main._launch_settings("PPSA03671", "01.001.004")["rr_backend"], "")
        self.put("env/PPSA03671", "KYTY_RENDER_STEP_TABLE=0\n")
        self.assertEqual(main._launch_settings("PPSA03671", "01.001.005")["rr_backend"], "")
        # Demon's Souls 01.007.000: the "mode" backend (at start), only with a Kyty that has it; every scale step and
        # the fixed heights, not upper limits; KYTY_RENDER_MODE_TABLE=0 turns it off; another version: none.
        s = main._launch_settings("PPSA01341", "01.007.000")
        self.assertEqual((s["rr_backend"], s["rr_supported"]), ("mode", False))
        with open(emu, "wb") as f:
            f.write(b"\0" + main.RENDER_RES_MARK + b"%s\0" + main.RENDER_RES_MODE_MARK + b"%s\n\0")
        s = main._launch_settings("PPSA01341", "01.007.000")
        self.assertEqual((s["rr_supported"], s["rr_scales"], s["rr_heights"], s["rr_ps5"], s["rr_drs"]),
                         (True, [], [2160, 1800, 1656, 1440, 1296, 1152, 1080, 1008, 936, 864, 720], 1440, False))
        for v, rr in (("scale:100", "game"), ("scale:150", "fixed:2160"), ("scale:67", "fixed:936"), ("scale:50", "fixed:720")):  # (100 %: each mode as it is)
            self.assertTrue(run(p.set_render_resolution("PPSA01341", v))["ok"], v)
            self.assertEqual(main._launch_settings("PPSA01341", "01.007.000")["rr"], rr, v)
        for v in ("fixed:1800", "fixed:1152", "game"):
            self.assertTrue(run(p.set_render_resolution("PPSA01341", v))["ok"], v)
            self.assertEqual(main._launch_settings("PPSA01341", "01.007.000")["rr"], v)
        self.assertEqual(main._launch_settings("PPSA01341", "01.006.000")["rr_backend"], "")
        self.put("env/PPSA01341", "KYTY_RENDER_MODE_TABLE=0\n")
        self.assertEqual(main._launch_settings("PPSA01341", "01.007.000")["rr_backend"], "")
        # GT7 01.710.000: the same backend, its own 2160.
        s = main._launch_settings("PPSA01317", "01.710.000")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr_scales"], s["rr_ps5"], s["rr_drs"]), ("mode", True, [], 2160, False))
        # Its PSSR route renders at another size without a choice, whatever the table has.
        sizes = lambda: (lambda s: (s["rr_ps5"], s["rr_game"], s["rr_by_game"]))(main._launch_settings("PPSA01317", "01.710.000"))
        shutil.copy(os.path.join(REPO, "beta", "title-profiles", "PPSA01317-01.710.000.pssr.json"), os.path.join(self.root, "kyty/title-profiles"))
        self.assertEqual(sizes(), (2160, 2160, False))
        self.put("menu/PPSA01317", "KYTY_IMAGE_SOURCE=pssr\nKYTY_UPSCALER=fsr3\n")
        self.assertEqual(sizes(), (2160, 1440, False))
        self.put("menu/PPSA01317", "KYTY_IMAGE_SOURCE=pssr\n")  # (no upscaler: Kyty picks one where it may)
        self.assertEqual(sizes(), (2160, 1440, False) if main.SWITCHES["KYTY_QSSR"] else (2160, 2160, False))
        # Saros 01.005.002: "bounds", live, upper limits; only with a Kyty that has it.
        s = main._launch_settings("PPSA07631", "01.005.002")
        self.assertEqual((s["rr_backend"], s["rr_supported"]), ("bounds", False))
        # Astro Bot 01.019.000: "tier", Fixed only (no scales), its tiers; 1368 is a valid value.
        with open(emu, "wb") as f:
            f.write(b"\0" + main.RENDER_RES_MARK + b"%s\0" + main.RENDER_RES_BOUNDS_MARK + b", cvars\0" + main.RENDER_RES_TIER_MARK + b", x\0")
        s = main._launch_settings("PPSA07631", "01.005.002")
        self.assertEqual((s["rr_supported"], s["rr_scales"][0], s["rr_ps5"], s["rr_drs"]), (True, 150, 1296, True))
        # PPSA10112 01.000.001: the same backend with its own bounds (1296p..2160p); only with a Kyty that names it.
        t = main._launch_settings("PPSA10112", "01.000.001")
        self.assertEqual((t["rr_backend"], t["rr_supported"], t["rr_ps5"], t["rr_game_floor"], t["rr_scales"][0], t["rr_drs"]),
                         ("bounds", False, 2160, 1296, 100, True))
        with open(emu, "ab") as f:
            f.write(b"\0PPSA10112 01.000.001\0")
        self.assertTrue(main._launch_settings("PPSA10112", "01.000.001")["rr_supported"])
        self.assertEqual(main._launch_settings("PPSA10112", "01.000.002")["rr_backend"], "")  # another version: no rows
        self.assertTrue(main._flags("PPSA10112")["supports"]["rr_bounds"])
        # The marks of this backend are strings Kyty really has (a log line reworded there takes the rows away here).
        src = os.path.join(os.path.dirname(os.path.abspath(main.__file__)), "..", "src", "loader", "renderDrsBounds.cpp")
        if os.path.isfile(src):
            with open(src, "rb") as f:
                text = re.sub(rb"//[^\n]*", b"", f.read())  # (the code only: a comment names them too)
            for mark in [main.RENDER_RES_FLOOR_MARK, main.RR_UPSCALE_TARGET_MARK] + [m for m, _, _ in main.RENDER_RES_BOUNDS_ALL.values()]:
                self.assertIn(mark, text)
        # Saros's Lowest row: only with a Kyty that takes ",min:" (RENDER_RES_FLOOR_MARK); the value without it in "rr".
        self.assertEqual((s["rr_floor_supported"], s["rr_floor"], s["rr_game_floor"]), (False, 0, 900))
        self.assertEqual(s["rr_floors"], [1296, 1152, 1080, 936, 900, 864, 720, 648, 576, 504, 432])
        with open(emu, "ab") as f:
            f.write(b"\0render drs bounds: %s: %s, min %.3f " + main.RENDER_RES_FLOOR_MARK + b"%.0fx%.0f)\0")
        for v, rr, fl in (("scale:50,min:450", "scale:50", 432), ("scale:50,min:576", "scale:50", 576), ("game,min:720", "game", 720), ("fixed:1440,min:1080", "fixed:1440", 1080),
                          ("scale:75", "scale:75", 0)):
            self.assertTrue(run(p.set_render_resolution("PPSA07631", v))["ok"], v)
            s = main._launch_settings("PPSA07631", "01.005.002")
            self.assertEqual((s["rr_floor_supported"], s["rr"], s["rr_floor"]), (True, rr, fl), v)
        for bad in ("scale:50,min:451", "scale:50,min:", "scale:74,min:450", ",min:450", "game,min:450,min:450"):
            self.assertFalse(run(p.set_render_resolution("PPSA07631", bad))["ok"], bad)
        self.assertFalse(main._launch_settings("PPSA26344", "02.002.000")["rr_floor_supported"])
        s = main._launch_settings("PPSA21564", "01.019.000")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr_scales"], s["rr_heights"], s["rr_ps5"], s["rr_drs"]),
                         ("tier", True, [], [2160, 1872, 1368], 1368, False))
        self.assertTrue(run(p.set_render_resolution("PPSA21564", "fixed:1368"))["ok"])
        self.assertEqual(main._launch_settings("PPSA21564", "01.019.000")["rr"], "fixed:1368")
        # A Kyty that resizes tier 3 at start: the heights between the tiers too; 1440 is a valid value.
        with open(emu, "ab") as f:
            f.write(b"\0" + main.RENDER_RES_TIER_RESIZE_MARK + b" %dx%d\0")
        s = main._launch_settings("PPSA21564", "01.019.000")
        self.assertEqual(s["rr_heights"], [2160, 1872, 1800, 1656, 1440, 1368, 1296, 1080, 720])
        self.assertTrue(run(p.set_render_resolution("PPSA21564", "fixed:1440"))["ok"])
        self.assertEqual(main._launch_settings("PPSA21564", "01.019.000")["rr"], "fixed:1440")
        self.put("env/PPSA21564", "KYTY_RENDER_FIXED_TIER=0\n")
        self.assertEqual(main._launch_settings("PPSA21564", "01.019.000")["rr_backend"], "")

    def test_wrapper_dir_first(self):
        self.put("kyty/title-defaults/PPSA00001.json", {"upscaler": "game"})
        self.put("share/title-defaults/PPSA00001.json", {"upscaler": "hlx_fsr4"})
        self.assertEqual(main._launch_settings("PPSA00001", "")["upscaler_default"], "game")

    def test_hdr(self):
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["hdr"], s["hdr_all"], s["hdr_per_game"]), ("global", True, False))
        self.put("kyty/kytyps5-run.sh", 'case $(head -1 "$CONFIG/hdr/$TITLE" 2>/dev/null) in\n')
        self.put("sdr", "")
        self.put("hdr/PPSA00001", "on\n")
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["hdr"], s["hdr_all"], s["hdr_per_game"]), ("on", False, True))
        self.put("hdr/PPSA00001", "maybe\n")
        self.assertEqual(main._launch_settings("PPSA00001", "")["hdr"], "global")

    def test_pad_glyphs_row_only_with_a_recipe(self):
        emu = os.path.join(self.root, "kyty", "kyty_emulator")
        os.makedirs(os.path.dirname(emu), exist_ok=True)
        saved, main._emulator = main._emulator, (lambda: emu)
        self.addCleanup(setattr, main, "_emulator", saved)
        with open(emu, "wb") as f:
            f.write(b"\0older kyty\0")
        self.assertFalse(main._flags("PPSA38500")["supports"]["pad_glyphs"])  # a Kyty without the switch
        with open(emu, "wb") as f:
            f.write(b"\0pad glyphs: KYTY_PAD_GLYPHS=\0 not understood\0")
        self.assertTrue(main._flags("PPSA38500")["supports"]["pad_glyphs"])  # PPSA38500: the recipe's title
        self.assertFalse(main._flags("PPSA00001")["supports"]["pad_glyphs"])  # another game
        self.assertFalse(main._flags("")["supports"]["pad_glyphs"])  # the page for every game

    def test_screen_vrr(self):
        """The screen's range as amdgpu's debug files give it; a connector without a screen fails to be read; no file: not known."""
        root = tempfile.mkdtemp(dir=TMP)
        saved, main.VRR_RANGE_FILES = main.VRR_RANGE_FILES, os.path.join(root, "*", "*", "vrr_range")
        self.addCleanup(setattr, main, "VRR_RANGE_FILES", saved)

        def connector(name, text):
            path = os.path.join(root, "0", name, "vrr_range")
            os.makedirs(os.path.dirname(path), exist_ok=True)
            if text is None:
                os.makedirs(path, exist_ok=True)  # (a read of it fails, as of a connector without a screen)
            else:
                with open(path, "w") as f:
                    f.write(text)

        self.assertIsNone(main._screen_vrr())
        connector("HDMI-A-1", None)
        self.assertIsNone(main._screen_vrr())
        connector("DP-1", "Min: 0\nMax: 0\n")
        self.assertIs(main._screen_vrr(), False)
        connector("DP-1", "Min: 60\nMax: 60\n")
        self.assertIs(main._screen_vrr(), False)
        connector("DP-1", "nonsense")
        self.assertIsNone(main._screen_vrr())
        connector("DP-1", "Min: 48\nMax: 120\n")
        self.assertIs(main._screen_vrr(), True)
        self.assertEqual(main._flags("")["screen"], {"vrr": True})

    def test_title_gates(self):
        """A title-gated row or value (FLAG_TITLES) is offered on its titles' pages, their other regions' IDs included,
        on no other game's page, and on the page for every game with its titles named (gaps.md G43)."""
        emu = os.path.join(self.root, "kyty", "kyty_emulator")
        saved, main._emulator = main._emulator, (lambda: emu)
        self.addCleanup(setattr, main, "_emulator", saved)
        pssr = [n for n in os.listdir(os.path.join(REPO, "beta", "title-profiles")) if n.endswith(".pssr.json")]
        self.assertEqual(main._flags("")["flag_titles"]["pssr_base"], [])  # (a Kyty without the files)
        for name in pssr:
            shutil.copy(os.path.join(REPO, "beta", "title-profiles", name), os.path.join(self.root, "kyty/title-profiles"))
        with open(emu, "wb") as f:  # a Kyty with every switch the page asks about
            f.write(b"\0".join(v for k, v in vars(main).items() if k.endswith("_MARK") and isinstance(v, bytes)))
        regions = lambda t: [t] + [r for r, c in main.TITLE_REGION_OF.items() if c == t]
        everyone = main._flags("")
        gates = main._flag_titles()
        self.assertEqual(set(gates["pssr_base"]), {n.split("-")[0] for n in pssr})
        self.assertEqual((gates["pssr_live"], gates["pssr_base_free"]),
                         (("PPSA38500",), ("PPSA01317", "PPSA01341", "PPSA03671", "PPSA07631", "PPSA21564", "PPSA26344", "PPSA38500")))
        for key, titles in gates.items():
            for t in titles:
                for tid in regions(t):
                    self.assertTrue(main._flags(tid)["supports"][key], (key, tid))
            for tid in FlagTextTest.TITLES:
                if main._canon(tid) not in titles:
                    self.assertFalse(main._flags(tid)["supports"][key], (key, tid))
            self.assertFalse(main._flags("PPSA00001")["supports"][key], key)
            game_only = key in main.FLAG_TITLES_GAME_ONLY
            self.assertEqual(everyone["supports"][key], not game_only, key)
            self.assertEqual(everyone["flag_titles"].get(key), None if game_only else list(titles), key)
        self.assertNotIn("flag_titles", main._flags("PPSA38500"))
        # Without the switch in the Kyty in use the row stays hidden on its own title too.
        with open(emu, "wb") as f:
            f.write(b"\0older kyty\0")
        self.assertFalse(main._flags("PPSA38500")["supports"]["exact_inputs"])
        self.assertTrue(main._flags("PPSA07631")["supports"]["rr_bounds"])  # (a pure title gate)

    def test_flag_with_a_former_name(self):
        saved = main.ENV_DEFAULT, main.ENV_DIR, main._ids
        main.ENV_DEFAULT, main.ENV_DIR = os.path.join(self.root, "env-default-f"), os.path.join(self.root, "env-f")
        main._ids = lambda: (os.getuid(), os.getgid())
        self.addCleanup(lambda: [setattr(main, k, v) for k, v in zip(("ENV_DEFAULT", "ENV_DIR", "_ids"), saved)])
        new, former = "KYTY_UPSCALER_EXACT_INPUTS", main.FLAG_FORMER["KYTY_UPSCALER_EXACT_INPUTS"]
        os.makedirs(main.ENV_DIR)
        path = os.path.join(main.ENV_DIR, "PPSA38500")
        with open(path, "w") as f:
            f.write("# mine\n%s=0\nKYTY_HLX_RT=1\n" % former)
        self.assertEqual(main._flags("PPSA38500")["game"], {new: "0", "KYTY_HLX_RT": "1"})
        with open(path, "a") as f:  # (both: the new name counts, as in Kyty)
            f.write("%s=1\n" % new)
        self.assertEqual(main._flags("PPSA38500")["game"][new], "1")
        self.assertTrue(asyncio.run(main.Plugin().set_flag("PPSA38500", new, None))["ok"])
        with open(path) as f:  # "Default" leaves neither name behind
            self.assertEqual(f.read(), "# mine\nKYTY_HLX_RT=1\n")
        with open(main.ENV_DEFAULT, "w") as f:
            f.write("%s=0\n" % former)
        self.assertEqual(main._flags("")["global"], {new: "0"})

    def test_former_standard_is_dropped_once(self):
        """The PS5 register row's old "Standard" was a list without align: it must not turn off what the default has on."""
        settings = settings_file(self)
        saved = main.ENV_DEFAULT, main.ENV_DIR, main._ids
        main.ENV_DEFAULT, main.ENV_DIR = os.path.join(self.root, "env-default-s"), os.path.join(self.root, "env-s")
        main._ids = lambda: (os.getuid(), os.getgid())
        self.addCleanup(lambda: [setattr(main, k, v) for k, v in zip(("ENV_DEFAULT", "ENV_DIR", "_ids"), saved)])
        os.makedirs(main.ENV_DIR)
        key, old = "KYTY_NATIVE_GPU_PS5_REGS", main.FLAG_FORMER_STANDARD["KYTY_NATIVE_GPU_PS5_REGS"]
        files = {main.ENV_DEFAULT: "%s=%s\n" % (key, old),
                 os.path.join(main.ENV_DIR, "PPSA00001"): "# mine\n%s=%s  # Standard\nKYTY_A=1\n" % (key, old),
                 os.path.join(main.ENV_DIR, "PPSA00002"): "%s=hqd\n" % key,
                 os.path.join(main.ENV_DIR, "PPSA00003"): "KYTYPS5_PIN=%s\n%s=%s\n" % (key, key, old),
                 os.path.join(main.ENV_DIR, "PPSA00001.bak-mine"): "%s=%s\n" % (key, old)}
        for path, text in files.items():
            with open(path, "w") as f:
                f.write(text)
        main._drop_former_standards()
        self.assertFalse(os.path.exists(main.ENV_DEFAULT))
        self.assertEqual(main._keys_read(os.path.join(main.ENV_DIR, "PPSA00001")), {"KYTY_A": "1"})
        self.assertEqual(main._keys_read(os.path.join(main.ENV_DIR, "PPSA00002")), {key: "hqd"})  # a list of one's own stays
        self.assertEqual(main._keys_read(os.path.join(main.ENV_DIR, "PPSA00003"))[key], old)  # and a pinned line
        self.assertEqual(main._keys_read(os.path.join(main.ENV_DIR, "PPSA00001.bak-mine")), {key: old})  # and a copy
        kept = [main.ENV_DEFAULT, os.path.join(main.ENV_DIR, "PPSA00001")]
        for path in kept:  # what was changed is kept as it was, nothing else is
            with open(path + ".bak-align-default") as f:
                self.assertEqual(f.read(), files[path])
        self.assertEqual(sorted(n for n in os.listdir(main.ENV_DIR) if n.endswith(".bak-align-default")), ["PPSA00001.bak-align-default"])
        self.assertTrue(settings()["former_standards_dropped"])
        # "Without align" is the same list: chosen from now on, it stays.
        self.assertTrue(asyncio.run(main.Plugin().set_flag("PPSA00001", key, old))["ok"])
        main._drop_former_standards()
        self.assertEqual(main._keys_read(os.path.join(main.ENV_DIR, "PPSA00001"))[key], old)

    def test_image_row_with_a_former_name(self):
        """A menu or env file from before 2026-12-23 has the pacing rows under MAKO FG's names (a pin too)."""
        saved = main.MENU_DIR, main.ENV_DIR, main.ENV_DEFAULT, main._ids
        main.MENU_DIR, main.ENV_DIR, main.ENV_DEFAULT = (os.path.join(self.root, d) for d in ("menu-n", "env-n", "env-default-n"))
        main._ids = lambda: (os.getuid(), os.getgid())
        self.addCleanup(lambda: [setattr(main, k, v) for k, v in zip(("MENU_DIR", "ENV_DIR", "ENV_DEFAULT", "_ids"), saved)])
        os.makedirs(main.MENU_DIR)
        os.makedirs(main.ENV_DIR)
        menu, env = os.path.join(main.MENU_DIR, "PPSA38500"), os.path.join(main.ENV_DIR, "PPSA38500")
        with open(menu, "w") as f:
            f.write("KYTY_MAKO_FG_PACE_LEAD=0\nKYTY_FRAMEGEN=mako\n")
        with open(env, "w") as f:
            f.write("KYTY_MAKO_FG_DRAW_AHEAD=0\n")
        plan = main._image_plan("PPSA38500")
        self.assertEqual(plan["values"], {"KYTY_FRAMEGEN": "mako", "KYTY_FRAMEGEN_PACE_LEAD": "0"})
        self.assertEqual((plan["env_starts"], plan["env_sets"]), ({"KYTY_FRAMEGEN_DRAW_AHEAD": "0"}, {}))
        with open(env, "a") as f:
            f.write("KYTYPS5_PIN=KYTY_MAKO_FG_DRAW_AHEAD\n")
        self.assertEqual(main._image_plan("PPSA38500")["env_sets"], {"KYTY_FRAMEGEN_DRAW_AHEAD": "0"})
        with open(main.ENV_DEFAULT, "w") as f:
            f.write("KYTY_MAKO_FG_PACE_LEAD=0\n")
        self.assertEqual(main._image_plan("PPSA38500")["defaults"]["KYTY_FRAMEGEN_PACE_LEAD"], "0")
        self.assertTrue(asyncio.run(main.Plugin().set_image_option("PPSA38500", "KYTY_FRAMEGEN_PACE_LEAD", "1"))["ok"])
        with open(menu) as f:
            self.assertEqual(sorted(f.read().splitlines()), ["KYTY_FRAMEGEN=mako", "KYTY_FRAMEGEN_PACE_LEAD=1", "KYTY_MAKO_FG_PACE_LEAD=1"])
        self.assertEqual(main._image_plan("PPSA38500")["values"], {"KYTY_FRAMEGEN": "mako", "KYTY_FRAMEGEN_PACE_LEAD": "1"})
        self.assertTrue(asyncio.run(main.Plugin().set_image_option("PPSA38500", "KYTY_FRAMEGEN_PACE_LEAD", "default"))["ok"])
        with open(menu) as f:
            self.assertEqual(f.read(), "KYTY_FRAMEGEN=mako\n")

    def test_flags(self):
        saved = main.ENV_DEFAULT, main._ids
        main.ENV_DEFAULT = os.path.join(self.root, "env-default")
        main._ids = lambda: (os.getuid(), os.getgid())
        try:
            self.put("kyty/title-defaults/PPSA00001.json", {"env": {"KYTY_AMM_APR_ORDER": "0", "OTHER": "1"}})
            self.put("env/PPSA00001", "KYTY_SYNC_FASTPATH=1\nDXVK_HUD=1\n")
            f = main._flags("PPSA00001")
            self.assertEqual(f["global"], {})
            self.assertFalse(f["global_supported"])  # no wrapper script in the test's Kyty folder
            self.assertEqual(f["game"], {"KYTY_SYNC_FASTPATH": "1"})
            self.assertEqual(f["title_defaults"], {"KYTY_AMM_APR_ORDER": "0"})
            self.assertEqual(f["supports"], {"hlx_vulkan": False, "live_render_scale": False, "live_render_scale_sync": False, "stream_guards": False, "zar_dontneed": False, "exact_inputs": False, "fg_flow_direct": False, "amm_winmap": False, "dmem_winmap": False, "status_shm": False, "rr_composite": False, "vrr_anchor": False, "vrr_tell": False, "vblank_follow": False, "display_pace": False, "present_tiled_import": False, "present_dcc_import": False, "present_import_gtt": False, "stop_skip_kfd": False, "fallback_tick": False, "overlay_new": False, "hlx_skip_guard": False, "hlx_skip_retry": False, "oom_adj": False, "native_pssr": False, "pssr_base": False, "trinity": False, "mako_fg": False, "fg_pace": False, "fg_hold": False, "fg_dynamic_real": False, "present_queue_high": False, "pad_glyphs": False, "pssr_live": False, "pssr_base_free": False, "pssr_live_fov": False, "pssr_cb_sil": False, "pssr_tonemap_bridge": False, "pssr_hlx": False, "rr_mode": False, "rr_step": False, "rr_bounds": False, "rr_upsampling": False, "rr_tier": False, "dmem_range_1000000000": False, "dmem_range_8000000000": False, "dmem_range_2000000000": False})  # no helper or Kyty in the test's folder
            helper = os.path.join(self.root, "hlx-helper.so")
            with open(helper, "wb") as fh:
                fh.write(b"\0" * 100 + main.HLX_VULKAN_MARK + b" (HelixSR)\0")
            saved_helper, main.HLX_HELPER = main.HLX_HELPER, helper
            try:
                self.assertEqual(main._flags("")["supports"], {"hlx_vulkan": True, "live_render_scale": False, "live_render_scale_sync": False, "stream_guards": False, "zar_dontneed": False, "exact_inputs": False, "fg_flow_direct": False, "amm_winmap": False, "dmem_winmap": False, "status_shm": False, "rr_composite": False, "vrr_anchor": False, "vrr_tell": False, "vblank_follow": False, "display_pace": False, "present_tiled_import": False, "present_dcc_import": False, "present_import_gtt": False, "stop_skip_kfd": False, "fallback_tick": False, "overlay_new": False, "hlx_skip_guard": False, "hlx_skip_retry": False, "oom_adj": False, "native_pssr": False, "pssr_base": False, "trinity": False, "mako_fg": False, "fg_pace": False, "fg_hold": False, "fg_dynamic_real": False, "present_queue_high": False, "pad_glyphs": False, "pssr_live": False, "pssr_base_free": False, "pssr_live_fov": False, "pssr_cb_sil": False, "pssr_tonemap_bridge": False, "pssr_hlx": True, "rr_mode": True, "rr_step": True, "rr_bounds": True, "rr_upsampling": True, "rr_tier": True, "dmem_range_1000000000": True, "dmem_range_8000000000": True, "dmem_range_2000000000": True})
            finally:
                main.HLX_HELPER = saved_helper
            emu = os.path.join(self.root, "kyty_emulator")
            with open(emu, "wb") as fh:
                fh.write(b"\0" * 100 + b" (the game's; " + main.LIVE_SCALE_MARK + b" on)\0")
            saved_emu, main._emulator = main._emulator, lambda: emu
            try:
                self.assertTrue(main._flags("")["supports"]["live_render_scale"])
                self.assertFalse(main._flags("")["supports"]["amm_winmap"])
            finally:
                main._emulator = saved_emu
            emu_wm = os.path.join(self.root, "kyty_emulator_winmap")
            with open(emu_wm, "wb") as fh:
                fh.write(b"\0" * 100 + main.AMM_WINMAP_MARK + b"%u window(s) of up to\0")
            main._emulator = lambda: emu_wm
            try:
                self.assertTrue(main._flags("")["supports"]["amm_winmap"])
            finally:
                main._emulator = saved_emu
            emu_dw = os.path.join(self.root, "kyty_emulator_dmem_winmap")
            with open(emu_dw, "wb") as fh:
                fh.write(b"\0" * 100 + main.DMEM_WINMAP_MARK + b"%d): %d explicit range(s)\0")
            main._emulator = lambda: emu_dw
            try:
                self.assertTrue(main._flags("")["supports"]["dmem_winmap"])
                self.assertFalse(main._flags("")["supports"]["amm_winmap"])
            finally:
                main._emulator = saved_emu
            self.assertFalse(main._flags("")["supports"]["dmem_winmap"])  # no Kyty with the mark in the test's folder
            emu_ss = os.path.join(self.root, "kyty_emulator_status_shm")
            with open(emu_ss, "wb") as fh:
                fh.write(b"\0" * 100 + main.STATUS_SHM_MARK + b"%s\n\0")
            main._emulator = lambda: emu_ss
            try:
                self.assertTrue(main._flags("")["supports"]["status_shm"])
                self.assertFalse(main._flags("")["supports"]["amm_winmap"])
            finally:
                main._emulator = saved_emu
            emu_new = os.path.join(self.root, "kyty_emulator_detile_vrr")
            with open(emu_new, "wb") as fh:
                fh.write(b"\0" * 100 + main.VRR_ANCHOR_MARK + b"\0" + main.VBLANK_FOLLOW_MARK + b"\0")
            main._emulator = lambda: emu_new
            try:
                s = main._flags("")["supports"]
                self.assertTrue(s["vrr_anchor"])
                self.assertTrue(s["vblank_follow"])
                self.assertFalse(s["stop_skip_kfd"])
            finally:
                main._emulator = saved_emu
            # The PSSR route's colour copy switches: each row only with a Kyty that names its switch.
            emu_pssr = os.path.join(self.root, "kyty_emulator_pssr_pack")
            with open(emu_pssr, "wb") as fh:
                fh.write(b"\0" * 100 + main.NATIVE_PSSR_MARK + b"\0" + main.PSSR_CB_SIL_MARK + b"\0")
            main._emulator = lambda: emu_pssr
            try:
                s = main._flags("")["supports"]
                self.assertTrue(s["native_pssr"])
                self.assertTrue(s["pssr_cb_sil"])
                self.assertFalse(s["pssr_tonemap_bridge"])
                self.assertFalse(s["pssr_base"])
            finally:
                main._emulator = saved_emu
            emu_bridge = os.path.join(self.root, "kyty_emulator_pssr_bridge")
            with open(emu_bridge, "wb") as fh:
                fh.write(b"\0" * 100 + main.PSSR_TONEMAP_BRIDGE_MARK + b"\0")
            main._emulator = lambda: emu_bridge
            try:
                s = main._flags("")["supports"]
                self.assertTrue(s["pssr_tonemap_bridge"])
                self.assertFalse(s["pssr_cb_sil"])
            finally:
                main._emulator = saved_emu
            self.assertNotIn("game", main._flags(""))
            p = main.Plugin()
            run = asyncio.run
            self.assertTrue(run(p.set_flag("", "KYTY_AVPLAYER_THREADS", "2"))["ok"])
            self.assertEqual(main._flags("")["global"], {"KYTY_AVPLAYER_THREADS": "2"})
            self.assertTrue(run(p.set_flag("PPSA00001", "KYTY_SYNC_FASTPATH", None))["ok"])
            with open(os.path.join(self.root, "env/PPSA00001")) as fh:
                self.assertEqual(fh.read(), "DXVK_HUD=1\n")
            for args in (("", "KYTY_UPSCALER", "game"), ("", "LD_PRELOAD", "x"), ("", "KYTY_A", "1\nKYTY_B=2"),
                         ("", "KYTY_A", "$(x)"), ("../x", "KYTY_A", "1"), ("", "KYTY_A", "")):
                self.assertFalse(run(p.set_flag(*args))["ok"], args)
            # KYTYPS5_OOM_ADJ: the one wrapper switch offered, per game and for every game; other KYTYPS5_ names are not.
            self.assertTrue(run(p.set_flag("PPSA00001", "KYTYPS5_OOM_ADJ", "-500"))["ok"])
            self.assertEqual(main._flags("PPSA00001")["game"], {"KYTYPS5_OOM_ADJ": "-500"})
            self.assertTrue(run(p.set_flag("", "KYTYPS5_OOM_ADJ", "-250"))["ok"])
            self.assertEqual(main._flags("")["global"]["KYTYPS5_OOM_ADJ"], "-250")
            self.assertTrue(run(p.set_flag("PPSA00001", "KYTYPS5_OOM_ADJ", None))["ok"])
            with open(os.path.join(self.root, "env/PPSA00001")) as fh:
                self.assertEqual(fh.read(), "DXVK_HUD=1\n")
            # KYTYPS5_TRINITY (PS5 Pro mode): per game only, never for every game.
            self.assertTrue(run(p.set_flag("PPSA00001", "KYTYPS5_TRINITY", "1"))["ok"])
            self.assertEqual(main._flags("PPSA00001")["game"], {"KYTYPS5_TRINITY": "1"})
            self.assertFalse(run(p.set_flag("", "KYTYPS5_TRINITY", "1"))["ok"])
            self.assertNotIn("KYTYPS5_TRINITY", main._flags("")["global"])
            self.assertTrue(run(p.set_flag("PPSA00001", "KYTYPS5_TRINITY", None))["ok"])
            for args in (("", "KYTYPS5_SWAP", "1"), ("PPSA00001", "KYTYPS5_LOG", "0"), ("", "KYTYPS5_OOM_ADJX", "1")):
                self.assertFalse(run(p.set_flag(*args))["ok"], args)
            os.makedirs(os.path.join(self.root, "kyty"), exist_ok=True)
            self.put("kyty/kytyps5-run.sh", "open(os.path.join(config, 'env-default'))\n")
            self.assertTrue(main._flags("")["global_supported"])
            self.assertFalse(main._flags("")["supports"]["oom_adj"])
            self.put("kyty/kytyps5-run.sh", "oom_adj() {\n\tlocal want=${KYTYPS5_OOM_ADJ:-}\n}\n")
            self.assertTrue(main._flags("")["supports"]["oom_adj"])
            self.assertFalse(main._flags("")["supports"]["trinity"])
            self.put("kyty/kytyps5-run.sh", "if [ \"${KYTYPS5_TRINITY:-0}\" = 1 ]; then EXTRA_ARGS+=(--trinity); fi\n")
            self.assertTrue(main._flags("")["supports"]["trinity"])
        finally:
            main.ENV_DEFAULT, main._ids = saved


class ShortcutGames(unittest.TestCase):
    """Games of Kyty shortcuts outside the games folder are listed with the folder's."""
    def game(self, folder, tid):
        os.makedirs(os.path.join(folder, "sce_sys"))
        with open(os.path.join(folder, "sce_sys", "param.json"), "w") as f:
            json.dump({"titleId": tid, "localizedParameters": {"defaultLanguage": "en-US",
                                                               "en-US": {"titleName": "Game " + tid}}}, f)
        return folder

    def test_games(self):
        root = tempfile.mkdtemp(dir=TMP)
        settings = {"games_dir": os.path.join(root, "Games"), "games": {}}
        with unittest.mock.patch.object(main, "_load", lambda: settings):
            self.game(os.path.join(root, "Games", "A"), "PPSA00001")
            other = self.game(os.path.join(root, "drive", "B"), "PPSA00002")
            dup = self.game(os.path.join(root, "drive", "A2"), "PPSA00001")
            mine = self.game(os.path.join(root, "old", "C"), "PPSA00003")
            settings["shortcut_games"] = [{"path": other, "appid": 11}, {"path": dup, "appid": 12},
                                          {"path": mine, "appid": 13},
                                          {"path": os.path.join(root, "Games", "A"), "appid": 14},
                                          {"path": os.path.join(root, "gone"), "appid": 15}]
            settings["games"] = {"PPSA00003": {"appid": 13}, "PPSA00002": {"appid": 11, "own": False}}
            games = main._games()
            self.assertEqual([(g["title_id"], g["path"], g["outside"]) for g in games],
                             [("PPSA00001", os.path.join(root, "Games", "A"), False), ("PPSA00002", other, True)])
            settings["games_dir"] = os.path.join(root, "missing")
            self.assertEqual([g["title_id"] for g in main._games()], ["PPSA00002", "PPSA00001"])

    def test_set_shortcut_games(self):
        settings = settings_file(self)
        r = asyncio.run(main.Plugin().set_shortcut_games(
            [{"path": "/a/b/", "appid": 1}, {"path": "/a//b", "appid": 2}, {"path": "rel", "appid": 3},
             {"path": "/x\0y", "appid": 4}, {"path": "/c", "appid": "5"}, "junk"]))
        self.assertTrue(r["ok"])
        self.assertEqual(settings()["shortcut_games"], [{"path": "/a/b", "appid": 1}])
        many = [{"path": "/g%d" % i, "appid": i} for i in range(300)]
        asyncio.run(main.Plugin().set_shortcut_games(many))
        self.assertEqual(len(settings()["shortcut_games"]), main.SHORTCUT_GAMES_MAX)


class SettingsAtOnce(unittest.TestCase):
    """The settings and the small files, written by many calls at a time (Decky's loop and its worker threads)."""
    def setUp(self):
        self.root = tempfile.mkdtemp(dir=TMP)
        self.settings = settings_file(self, {"games_dir": "/games"})
        for name, value in (("_sce_sys", lambda path, name: json.dumps({"titleId": os.path.basename(path)[:9]}).encode()),
                            ("_size", lambda path: 1), ("_icon", lambda path, tid: ""),
                            ("_ids", lambda: (os.getuid(), os.getgid()))):
            p = unittest.mock.patch.object(main, name, value)
            p.start()
            self.addCleanup(p.stop)

    def at_once(self, work, threads=8):
        """work(n) on this many threads, all let go together; what they raised."""
        failed, gate = [], threading.Barrier(threads)

        def run(n):
            gate.wait()
            try:
                work(n)
            except Exception as e:
                failed.append(repr(e))
        ts = [threading.Thread(target=run, args=(n,)) for n in range(threads)]
        [t.start() for t in ts]
        [t.join() for t in ts]
        return failed

    def test_scans_and_changes(self):
        folders = []
        for n in range(8):
            folders.append(os.path.join(self.root, str(n)))
            os.makedirs(folders[n])
            with open(os.path.join(folders[n], "PPSA0000%d.zar" % n), "w"):
                pass
        empty = []

        def work(n):
            for i in range(40):
                if n % 2:
                    main._scan(folders[(n + i) % 8])  # (another list of archives than the last scan's: it is saved)
                else:
                    asyncio.run(main.Plugin().set_game("PPSA%05d" % (n * 100 + i), 1 + i, False))
                if main._load().get("games_dir") != "/games":
                    empty.append((n, i))
        self.assertEqual(self.at_once(work), [])
        self.assertEqual(empty, [])  # never read half written
        s = self.settings()
        self.assertEqual(s["games_dir"], "/games")
        self.assertEqual(len(s["games"]), 4 * 40)  # and no change is lost
        self.assertEqual(len(s["zar_meta"]), 8)
        self.assertEqual(sorted(os.listdir(os.path.dirname(main.SETTINGS))), ["settings.json"])

    def test_lines_of_one_file(self):
        path = os.path.join(self.root, "menu", "PPSA00001")
        self.assertEqual(self.at_once(lambda n: [main._keys_write(path, "K%d_%d" % (n, i), "1") for i in range(20)]), [])
        self.assertEqual(len(main._keys_read(path)), 160)

    def test_unreadable_is_kept(self):
        for bad in (b'{"games_dir": ', b"[1]", b"", b'{"games_dir": "/g\xe4mes"}', '{"games_dir": "/games"}'.encode("utf-16"), b"\x00\xff" * 64):
            with open(main.SETTINGS, "wb") as f:
                f.write(bad)
            self.assertEqual(main._load(), {})
            asyncio.run(main.Plugin().set_games_dir("/new"))
            self.assertEqual(self.settings(), {"games_dir": "/new"})
            with open(main.SETTINGS + ".unreadable", "rb") as f:
                self.assertEqual(f.read(), bad)

    def test_a_failed_save_of_the_archive_list(self):
        with open(os.path.join(self.root, "PPSA00001.zar"), "w"):
            pass

        def full(*a, **k):
            raise OSError(28, "No space left on device")
        with unittest.mock.patch.object(main, "_write_file", full):
            self.assertEqual([g["title_id"] for g in main._scan(self.root)], ["PPSA00001"])
            with self.assertRaises(OSError):  # a change of the player's is not lost in silence
                asyncio.run(main.Plugin().set_games_dir("/new"))
        self.assertEqual(self.settings()["games_dir"], "/games")

    def test_a_block_that_raises_saves_nothing(self):
        with self.assertRaises(KeyError):
            with main._settings() as s:
                s["games_dir"] = "/new"
                s["none"]
        self.assertEqual(self.settings(), {"games_dir": "/games"})


class Addons(unittest.TestCase):
    """A first look at a game's add-ons keeps an add-on file the plugin did not write."""
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = main.ADDCONT_DIR, main._find_addons, main._addon_key, main._ids
        self.settings = settings_file(self)
        main.ADDCONT_DIR = self.dir
        main._find_addons = lambda path: ["GHOST2APP0000000", "GHOST2BASE000000", "GHOST2DLC0000001"]
        main._addon_key = lambda path, tid: "k1"
        main._ids = lambda: (os.getuid(), os.getgid())

    def tearDown(self):
        main.ADDCONT_DIR, main._find_addons, main._addon_key, main._ids = self.saved

    def test_hand_file_kept(self):
        path = os.path.join(self.dir, "PPSA26344")
        text = "# Base game only\nGHOST2APP0000000\nGHOST2BASE000000\nMYLABEL000000001=/x\n"
        with open(path, "w") as f:
            f.write(text)
        self.assertEqual(main._addons_scan([{"title_id": "PPSA26344", "path": "/g"}]), 1)
        with open(path) as f:
            self.assertEqual(f.read(), text)
        e = self.settings()["addcont"]["PPSA26344"]
        self.assertEqual((e["off"], e["extra"]), (["GHOST2DLC0000001"], ["MYLABEL000000001=/x"]))
        self.assertEqual(main._addons_scan([{"title_id": "PPSA26344", "path": "/g"}]), 0)  # same key: not again

    def test_no_file_all_on(self):
        main._addons_scan([{"title_id": "PPSA26344", "path": "/g"}])
        self.assertEqual(main._addcont_lines("PPSA26344"),
                         ["GHOST2APP0000000", "GHOST2BASE000000", "GHOST2DLC0000001"])
        self.assertFalse(main._addcont_foreign("PPSA26344"))


class TrophiesSwitch(unittest.TestCase):
    def test_on_by_default(self):
        self.assertTrue(main._trophies_on({}))
        self.assertTrue(main._trophies_on({"trophies_in_steam": True}))
        self.assertFalse(main._trophies_on({"trophies_in_steam": False}))


class WrapperOwnTest(unittest.TestCase):
    def test_matches_run_script(self):
        """The flag manager refuses for env-default exactly the names the run script does not take from it."""
        import ast
        import re
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            m = re.search(r"^OWN = (\{[^}]*\})", f.read(), re.M)
        self.assertIsNotNone(m)
        self.assertEqual(main.FLAG_WRAPPER_OWN, ast.literal_eval(m.group(1)))


class RunScriptPresetTest(unittest.TestCase):
    """kytyps5-run.sh takes the title's own render height and the generator of its plans from the profile: the part of it that sets a start up,
    run in an empty home for a game that nobody knows."""

    def setUp(self):
        self.root = tempfile.mkdtemp(dir=TMP)
        os.makedirs(os.path.join(self.root, "game"))
        profiles = os.path.join(self.root, "here", "title-profiles")
        os.makedirs(profiles)
        for name, content in {
                "PPSA00009-01.000.000-x.json": {"schema": "kyty-upscaler-profile", "game": {"title_id": "PPSA00009", "version": "01.000.000"},
                                                "runtime": {"taa": {"startup_render_presets": {
                                                    "patch": "PPSA00009-render-<preset>.json", "game_lines": 1080, "generator": "plans.py"}}}},
                "PPSA00009-render-performance.json": {"mods": []}, "PPSA00009-render-ultra_performance.json": {"mods": []},
                "PPSA00009-render-quality.json": {"mods": []}}.items():
            with open(os.path.join(profiles, name), "w") as f:
                json.dump(content, f)
        with open(os.path.join(profiles, "plans.py"), "w") as f:  # (writes a plan, prints its sizes: ultra_performance fits, the rest not)
            f.write("import sys\nopen(sys.argv[3], 'w').write('{\"mods\": []}')\n"
                    "print('960x540 0x0' if sys.argv[1] == 'ultra_performance' else '2560x1440 0x0', sys.argv[4])\n")
        with open(os.path.join(self.root, "game", "eboot.bin"), "wb") as f:
            f.write(b"game")

    def start(self, **env):
        with open(os.path.join(REPO, "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            text = f.read()
        begin = text.index("<<'PY'\n", text.index("\nSETUP=$(")) + 7
        at = lambda name: os.path.join(self.root, name)
        r = subprocess.run([sys.executable, "-I", "-", '{"contentVersion": "01.000.000"}'], input=text[begin:text.index("\nPY\n", begin) + 1],
                           env=dict({"PATH": os.environ["PATH"], "HOME": self.root, "HERE": at("here"), "CONFIG": at("config"), "SHARE": at("share"),
                                     "TITLE": "PPSA00009", "GAME": at("game"), "EMU": "/bin/false", "PRESENT_SET": "0", "KYTY_UPSCALER": "fsr3"}, **env),
                           capture_output=True, text=True, check=True)
        out = {}
        for line in r.stdout.splitlines():
            if line.startswith("export "):
                k, _, v = line[7:].partition("=")
                out[k] = "".join(shlex.split(v))
        return out

    def test_a_former_name_counts_as_the_new_one(self):
        new, former = "KYTY_UPSCALER_EXACT_INPUTS", main.FLAG_FORMER["KYTY_UPSCALER_EXACT_INPUTS"]
        os.makedirs(os.path.join(self.root, "config"))
        path = os.path.join(self.root, "config", "env-default")
        with open(path, "w") as f:
            f.write(new + "=1\n")
        self.assertEqual(self.start(**{former: "0"})[new], "0")  # the game's own file goes before the one for every game
        with open(path, "w") as f:
            f.write(former + "=0\n")
        self.assertEqual(self.start()[new], "0")
        self.assertNotIn(new, self.start(**{new: "1"}))  # (stays as it is)

    def test_a_former_name_in_the_menu_file(self):
        os.makedirs(os.path.join(self.root, "config", "menu"))
        new, former = "KYTY_FRAMEGEN_PACE_LEAD", main.FLAG_FORMER["KYTY_FRAMEGEN_PACE_LEAD"]
        for text, want in ((former + "=0\n", "0"), ("%s=1\n%s=0\n" % (new, former), "1"), ("%s=0\n%s=1\n" % (former, new), "1")):
            with open(os.path.join(self.root, "config", "menu", "PPSA00009"), "w") as f:
                f.write(text)
            self.assertEqual(self.start()[new], want, text)
        self.assertEqual(self.start(**{former: "0", "KYTYPS5_PIN": former})[new], "0")  # pinned under its former name

    def test_a_share_of_the_games_own_height(self):
        s = self.start(KYTY_RENDER_RESOLUTION="scale:100")
        self.assertEqual((s["KYTY_UPSCALE_PRESET"], os.path.basename(s["KYTY_RENDER_PRESET_PATCH"])), ("performance", "PPSA00009-render-performance.json"))
        self.assertEqual(self.start(KYTY_RENDER_RESOLUTION="scale:67")["KYTY_UPSCALE_PRESET"], "ultra_performance")

    def test_a_size_that_is_not_fixed_is_told(self):
        told = lambda **env: self.start(**env)["KYTY_FALLBACKS"].split("|")[:3]
        path = os.path.join(self.root, "here", "title-profiles", "PPSA00009-01.000.000-x.json")
        with open(path) as f:
            prof = json.load(f)
        for own in ({"KYTY_RENDER_RESOLUTION": "game"}, {"KYTY_UPSCALE_PRESET": "dynamic"}):  # (its own height is known: that preset)
            self.assertEqual((told(**own), self.start(**own)["KYTY_UPSCALE_PRESET"]), ([""], "performance"))
        presets = prof["runtime"]["taa"]["startup_render_presets"]
        del presets["game_lines"]
        with open(path, "w") as f:
            json.dump(prof, f)
        self.assertEqual(told(KYTY_RENDER_RESOLUTION="game"), ["render", "the game's size", "1440p"])
        self.assertEqual(told(KYTY_RENDER_RESOLUTION="scale:75"), ["render", "Scale 75 %", "1440p"])
        self.assertEqual(told(KYTY_UPSCALE_PRESET="dynamic"), ["render", "the game's size", "1440p"])
        self.assertEqual(told(KYTY_RENDER_RESOLUTION="fixed:1080"), [""])
        self.assertEqual(told(KYTY_RENDER_RESOLUTION="game", KYTY_UPSCALER="game"), [""])  # its own upscaler takes any size
        # Without presets the game keeps its own size, which is what was asked for.
        del prof["runtime"]["taa"]["startup_render_presets"]
        with open(path, "w") as f:
            json.dump(prof, f)
        self.assertEqual(told(KYTY_UPSCALE_PRESET="dynamic"), [""])

    def test_a_plan_for_another_executable(self):
        here = os.path.join(self.root, "here", "title-profiles")
        for name in ("performance", "quality"):
            with open(os.path.join(here, "PPSA00009-render-%s.json" % name), "w") as f:
                json.dump({"mods": [{"memory": [{"off": "00ff00ff"}]}]}, f)
        path = os.path.join(here, "PPSA00009-01.000.000-x.json")
        with open(path) as f:
            prof = json.load(f)
        own, why = "the game's size", "This version of the game renders at its own size only"
        for lines in (1080, None):  # with its own height known, and not
            if lines is None:
                del prof["runtime"]["taa"]["startup_render_presets"]["game_lines"]
                with open(path, "w") as f:
                    json.dump(prof, f)
            for line, told in (({"KYTY_RENDER_RESOLUTION": "game"}, ""), ({"KYTY_UPSCALE_PRESET": "dynamic"}, ""),  # it runs as asked
                               ({"KYTY_RENDER_RESOLUTION": "scale:100"}, "render|%s|" % ("1080p" if lines else "Scale 100 %") + own + "|" + why + "|off|game|own_size_only"),
                               ({"KYTY_RENDER_RESOLUTION": "fixed:1440"}, "render|1440p|" + own + "|" + why + "|off|game|own_size_only")):
                with self.subTest(line=line, lines=lines):
                    s = self.start(**line)
                    self.assertEqual((s["KYTY_FALLBACKS"], "KYTY_RENDER_PRESET_PATCH" in s), (told, False))

    def test_a_plan_for_another_output(self):
        s = self.start(KYTY_UPSCALE_PRESET="ultra_performance", KYTY_RENDER_PRESET_SCALED="1", KYTY_UPSCALE_OUTPUT="1440")
        self.assertEqual(s["KYTY_RENDER_PRESET_PATCH"], os.path.join(self.root, "config", "render-presets", "PPSA00009-render-ultra_performance-1440p.json"))
        s = self.start(KYTY_UPSCALE_PRESET="performance", KYTY_RENDER_PRESET_SCALED="1", KYTY_UPSCALE_OUTPUT="1800")  # larger than the game's own
        self.assertEqual(os.path.dirname(s["KYTY_RENDER_PRESET_PATCH"]), os.path.join(self.root, "here", "title-profiles"))


class YoteiDefaultTest(unittest.TestCase):
    """Ghost of Yotei's Render resolution default is the preset the start runs with (gaps.md G14)."""

    def setUp(self):  # (its shipped profile, whatever Kyty is installed)
        self.addCleanup(setattr, main, "_wrapper_dirs", main._wrapper_dirs)
        main._wrapper_dirs = lambda name: [os.path.join(REPO, "beta", name)]

    def rr(self, menu, env=None):
        return main._render_resolution("PPSA26344", "02.002.000", {"upscale_preset": "quality"}, menu, env or {})["rr_default"]

    def test_game_upscaler_no_line(self):
        self.assertEqual(self.rr({}), "")

    def test_kyty_upscaler(self):
        self.assertEqual(self.rr({"KYTY_UPSCALER": "fsr3"}), "quality")
        self.assertEqual(self.rr({"KYTY_UPSCALER": "hlx_fsr4"}), "quality")

    def test_players_line(self):
        self.assertEqual(self.rr({"KYTY_UPSCALE_PRESET": "balanced"}), "balanced")
        self.assertEqual(self.rr({"KYTY_UPSCALER": "fsr3"}, {"KYTY_UPSCALE_PRESET": "performance"}), "performance")


def _ts_flags(path):
    """The flags of src/flagcatalog.ts as the page gets them: (name, label, def, desc, opts [(value, label, needs)],
    needs). A reader for the catalog's own few forms: f(...) calls, {...f(...), needs: "x"}, value lists, nums(...),
    ONOFF."""
    import re
    with open(path, encoding="utf-8") as fh:
        src = fh.read()
    toks = [t for t in re.findall(r'"(?:[^"\\]|\\.)*"|//[^\n]*|/\*.*?\*/|\.\.\.|[A-Za-z_]\w*|\S', src, re.S)
            if not t.startswith(("//", "/*"))]
    pos = 0

    def value():
        nonlocal pos
        t = toks[pos]
        pos += 1
        if t.startswith('"'):
            return json.loads(t)
        if t == "[":
            out = []
            while toks[pos] != "]":
                out.append(value())
                if toks[pos] == ",":
                    pos += 1
            pos += 1
            return out
        if t == "nums" and toks[pos] == "(":
            pos += 1
            out = []
            while toks[pos] != ")":
                v = value()
                out.append([v, v])
                if toks[pos] == ",":
                    pos += 1
            pos += 1
            return out
        if t == "ONOFF":
            return [["1", "On"], ["0", "Off"]]
        raise ValueError("flagcatalog.ts: cannot read %r near token %d" % (t, pos))

    flags = []
    i = 0
    while i < len(toks) - 1:
        if toks[i] == "f" and toks[i + 1] == "(" and toks[i - 1] != "=":
            pos = i + 2
            args = []
            while toks[pos] != ")":
                args.append(value())
                if toks[pos] == ",":
                    pos += 1
            needs = None
            if toks[i - 1] == "...":  # {...f(...), needs: "key"}
                j = pos
                while toks[j] != "}":
                    if toks[j] == "needs" and toks[j + 1] == ":":
                        needs = json.loads(toks[j + 2])
                    j += 1
            opts = args[4] if len(args) > 4 else [["1", "On"], ["0", "Off"]]
            flags.append((args[0], args[1], args[2], args[3], [tuple(o) + (None,) * (3 - len(o)) for o in opts], needs))
            i = pos
        i += 1
    return flags


class FlagTextTest(unittest.TestCase):
    """A game's flag page names no other game (gaps.md G43): rows and values that act on some titles only are offered
    on those titles' pages (FLAG_TITLES), and no label, value or description shown on a page names another title."""

    # Every title the plugin knows (title defaults, the image catalog, the profiles) with the names its texts could use.
    # IDs with the same names are one game (regions).
    TITLES = {
        "PPSA38500": ("PPSA38500",), "PPSA01547": ("PPSA38500",), "PPSA29660": ("PPSA38500",),
        "PPSA01341": ("Demon",), "PPSA01342": ("Demon",),
        "PPSA26344": ("Yotei", "Yōtei", "Ghost of"),
        "PPSA03671": ("Wolverine",),
        "PPSA21564": ("Astro", "ASTRO"), "PPSA21567": ("Astro", "ASTRO"),
        "PPSA07631": ("Saros", "SAROS"),
        "PPSA01317": ("GT7", "Gran Turismo"),
        "PPSA02712": ("Destruction AllStars",),
        "PPSA04264": (), "PPSA05684": (),
        "PPSA12544": ("Silksong",),
        "PPSA10112": ("Silent Hill", "Short Message"),
        "PPSA34056": ("Rayman",),
    }

    def setUp(self):
        here = os.path.dirname(os.path.abspath(__file__))
        self.src = os.path.join(here, "..", "src")
        with unittest.mock.patch.object(main, "_wrapper_dirs", lambda name: [os.path.join(REPO, "beta", name)]):
            self.gates = main._flag_titles()
        self.flags = _ts_flags(os.path.join(self.src, "flagcatalog.ts"))

    def others(self, tid):
        """What may not show on `tid`'s page: other titles' names and IDs."""
        import re
        own = [tid] + [t for t, n in self.TITLES.items() if t != tid and n and n == self.TITLES.get(tid)]
        names = {n for t, ns in self.TITLES.items() if t not in own for n in ns}
        return re.compile("|".join([re.escape(n) for n in sorted(names)] + [r"PPSA(?!%s)\d{5}" % "|".join(x[4:] for x in own)]))

    def page(self, tid):
        """The texts of the rows and values `tid`'s page offers (every switch Kyty has, as on an up-to-date Kyty)."""
        on = lambda needs: needs not in self.gates or main._canon(tid) in self.gates[needs]
        out = []
        for name, label, default, desc, opts, needs in self.flags:
            offered = [o for o in opts if on(o[2])]
            if on(needs) and (offered or not opts):
                out.append((name, " | ".join([name, label, default, desc] + [o[1] for o in offered])))
        return out

    def test_catalog_read(self):
        names = [x[0] for x in self.flags]
        self.assertGreater(len(names), 150)
        self.assertEqual(len(names), len(set(names)))
        used = {x[5] for x in self.flags} | {o[2] for x in self.flags for o in x[4]}
        for key in self.gates:  # every gate is used by a row or a value (no typo)
            self.assertIn(key, used, key)

    def test_no_other_title_on_a_game_page(self):
        for tid in list(self.TITLES) + ["PPSA00001"]:
            bad = self.others(tid)
            for name, text in self.page(tid):
                self.assertIsNone(bad.search(text), "%s's page, %s: %s" % (tid, name, text))

    def test_title_rows_on_their_titles(self):
        rows = lambda tid: {n for n, _ in self.page(tid)}
        for name in ("KYTY_UPSCALER_EXACT_INPUTS", "KYTY_LIVE_RENDER_SCALE", "KYTY_PSSR_BASE", "KYTY_PAD_GLYPHS"):
            for tid in ("PPSA38500", "PPSA01547", "PPSA29660"):
                self.assertIn(name, rows(tid))
            if name != "KYTY_PSSR_BASE":
                self.assertNotIn(name, rows("PPSA07631"))
        # (the base-console PSSR path has a PPSA07631 01.005.002 entry since 2026-12-20; its live render size does not)
        self.assertIn("KYTY_PSSR_BASE", rows("PPSA07631"))
        self.assertIn("KYTY_PSSR_BASE_FREE", rows("PPSA07631"))
        self.assertNotIn("KYTY_PSSR_LIVE", rows("PPSA07631"))
        for tid in ("PPSA01341", "PPSA01342", "PPSA21564"):
            self.assertIn("KYTY_PSSR_BASE", rows(tid))
        for tid in ("PPSA21567", "PPSA34056"):  # (no file; the first has another executable than PPSA21564)
            self.assertNotIn("KYTY_PSSR_BASE", rows(tid))
        self.assertIn("KYTY_RENDER_DRS_BOUNDS", rows("PPSA07631"))
        self.assertNotIn("KYTY_RENDER_DRS_BOUNDS", rows("PPSA38500"))
        self.assertIn("KYTY_RENDER_MODE_TABLE", rows("PPSA01342"))
        self.assertIn("KYTY_RENDER_MODE_TABLE", rows("PPSA01317"))
        self.assertIn("KYTY_RENDER_STEP_TABLE", rows("PPSA03671"))
        self.assertIn("KYTY_RENDER_FIXED_TIER", rows("PPSA21564"))
        self.assertNotIn("KYTY_RENDER_FIXED_TIER", rows("PPSA21567"))  # (01.018: no backend)
        # Window ranges: each title its own; a game with none has no row.
        ranges = lambda tid: [t for n, t in self.page(tid) if n == "KYTY_DMEM_WINMAP_RANGES"]
        self.assertIn("0x1000000000 +192 GiB", ranges("PPSA07631")[0])
        self.assertNotIn("0x8000000000", ranges("PPSA07631")[0])
        self.assertIn("0x8000000000 +256 GiB", ranges("PPSA26344")[0])
        self.assertEqual(ranges("PPSA38500"), [])
        self.assertIn("0x2000000000", ranges("PPSA34056")[0])
        for tid in ("PPSA07631", "PPSA26344"):
            self.assertNotIn("0x2000000000", ranges(tid)[0])
        # Generic rows stay on every page.
        for tid in self.TITLES:
            self.assertIn("KYTY_DIRECT_MEMORY_SHRINK_MB", rows(tid))

    def test_title_ranges_are_offered(self):
        """A title default for the window ranges is one of the row's values, letter for letter: the page marks it by that."""
        offered = {v for name, _, _, _, opts, _ in self.flags if name == "KYTY_DMEM_WINMAP_RANGES" for v, _, _ in opts}
        folder = os.path.join(REPO, "beta", "title-defaults")
        for name in sorted(n for n in os.listdir(folder) if n.endswith(".json")):
            with open(os.path.join(folder, name), encoding="utf-8") as f:
                value = json.load(f).get("env", {}).get("KYTY_DMEM_WINMAP_RANGES")
            if value is not None:
                self.assertIn(value, offered, name)

    def test_values_plain(self):
        """Value labels are values, not a game's default: the page marks the title default itself."""
        for name, label, default, desc, opts, needs in self.flags:
            for value, text, _ in opts:
                self.assertNotIn("default)", text, name)

    def test_image_catalog_texts(self):
        """The image pipeline's rows (bundled imageOptions.json; the Home menu's Graphics tab and the game page show them
        on every game) name no title in their labels, descriptions and reasons."""
        with open(os.path.join(self.src, "imageOptions.json"), encoding="utf-8") as fh:
            cat = json.load(fh)
        bad = self.others("PPSA00001")
        texts = [r.get(k) or "" for r in cat["rows"] for k in ("label", "description")]
        texts += [o.get(k) or "" for r in cat["rows"] for o in r["options"] for k in ("label", "description")]
        texts += [r.get("text") or "" for r in cat["reasons"]] + [w.get("text") or "" for w in cat["when"]]
        for text in texts:
            self.assertIsNone(bad.search(text), text)

    def test_no_vblank_or_flip_outside_the_flags_page(self):
        """The plugin's pages say frames a second; the words of the video output are for the flags' page."""
        import re
        for name in sorted(os.listdir(self.src)):
            if not name.endswith(".tsx") or name == "flags.tsx":
                continue
            with open(os.path.join(self.src, name), encoding="utf-8") as fh:
                code = re.sub(r"//[^\n]*", "", fh.read())
            for text in re.findall(r'"(?:[^"\\\n]|\\.)*"', code):
                self.assertIsNone(re.search(r"\b(v-?blanks?|flips?|every (\w+ )?refresh)\b", text, re.I), "%s: %s" % (name, text))

    def test_flags_page_texts(self):
        """The flag page's own texts (flags.tsx, comments left out) name no title."""
        import re
        with open(os.path.join(self.src, "flags.tsx"), encoding="utf-8") as fh:
            code = re.sub(r"//[^\n]*", "", fh.read())
        self.assertIsNone(self.others("PPSA00001").search(code))


class RegionTest(unittest.TestCase):
    """Another region's ID gets the title's rows (gaps.md G17); the catalog, the run script and the plugin agree."""

    def test_tables_agree(self):
        import ast
        import re
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "beta", "image-options.json"), encoding="utf-8") as f:
            cat = {t["title"]: t["region_of"] for t in json.load(f)["titles"] if t.get("region_of")}
        with open(os.path.join(here, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            m = re.search(r"^REGION_OF = (\{[^}]*\})", f.read(), re.M)
        self.assertIsNotNone(m)
        self.assertEqual(main.TITLE_REGION_OF, cat)
        self.assertEqual(ast.literal_eval(m.group(1)), cat)

    # What another region's title defaults leave out of the title's, and why.
    REGION_LACKS = {
        "PPSA01342": {"KYTY_DEMONS_SCREAM_ASSERT_RECOVERY"},  # arms for PPSA01341's ID only
    }

    def test_defaults_agree(self):
        """A default given to a title is given to its other regions too: each has a file of its own, which is easily forgotten."""
        def load(tid):
            with open(os.path.join(REPO, "beta", "title-defaults", tid + ".json"), encoding="utf-8") as f:
                return json.load(f)
        for tid, of in main.TITLE_REGION_OF.items():
            want, lacks = load(of), self.REGION_LACKS.get(tid, set())
            self.assertLessEqual(lacks, set(want["env"]), tid)
            want["env"] = {k: v for k, v in want["env"].items() if k not in lacks}
            self.assertEqual(load(tid), want, "%s against %s" % (tid, of))

    def test_plan_steps(self):
        """The render rows' steps come from Kyty's plan file when it lists them for this backend (G27)."""
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        d = tmp.name
        saved, main.PLAN_DIR = main.PLAN_DIR, d
        self.addCleanup(setattr, main, "PLAN_DIR", saved)
        self.assertIsNone(main._plan_steps("PPSA07631", "bounds"))  # no plan file
        rows = [{"key": "render_value", "values": [{"value": "scale:100", "label": "x"}, {"value": "scale:75", "label": "x"},
                                                   {"value": "fixed:1440", "label": "x"}, {"value": "fixed:oops", "label": "x"}]},
                {"key": "lowest", "values": [{"value": "1080", "label": "1080p"}, {"value": "720", "label": "720p"}]}]
        with open(os.path.join(d, "PPSA07631.json"), "w", encoding="utf-8") as f:
            json.dump({"schema": "kyty-image-plan", "title": "PPSA07631", "backend": "bounds", "rows": rows}, f)
        self.assertEqual(main._plan_steps("PPSA07631", "bounds"), {"scales": [100, 75], "heights": [1440], "floors": [1080, 720]})
        self.assertIsNone(main._plan_steps("PPSA07631", "table"))  # another backend: Decky's own lists
        self.assertIsNone(main._plan_steps("PPSA00001", "bounds"))  # another title

    def test_plan_stale_and_fallbacks(self):
        """The game page marks a plan older than the menu file as stale and shows its fallbacks (G47)."""
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        for name in ("PLAN_DIR", "MENU_DIR", "ENV_DIR"):
            d = os.path.join(tmp.name, name)
            os.makedirs(d)
            saved = getattr(main, name)
            setattr(main, name, d)
            self.addCleanup(setattr, main, name, saved)
        tid = "PPSA38500"
        plan = os.path.join(main.PLAN_DIR, tid + ".json")
        with open(plan, "w", encoding="utf-8") as f:
            json.dump({"schema": "kyty-image-plan", "title": tid, "rows": [], "fallbacks": [{"row": "upscaler", "text": "asked a, running b: c"}]}, f)
        self.assertFalse(main._image_plan(tid)["stale"])
        menu = os.path.join(main.MENU_DIR, tid)
        with open(menu, "w", encoding="utf-8") as f:
            f.write("KYTY_UPSCALER=fsr3\n")
        os.utime(plan, (1000, 1000))
        info = main._image_plan(tid)
        self.assertTrue(info["stale"])
        self.assertEqual(info["plan"]["fallbacks"][0]["text"], "asked a, running b: c")
        here = os.path.dirname(os.path.abspath(__file__))
        page = open(os.path.join(here, "..", "src", "imagepipeline.tsx"), encoding="utf-8").read()
        self.assertIn("plan?.fallbacks", page)
        self.assertIn("!f.waits", page)  # (what only waited is over when the game is)
        self.assertIn("info.stale", page)
        # A pause is said while the game of the plan runs: a plan written since that Kyty began.
        pids = []
        for name in ("_run", "_game_pids"):
            self.addCleanup(setattr, main, name, getattr(main, name))
        main._run = lambda *a, **k: (0, "   60\n") if a == ("ps", "-o", "etimes=", "-p", "4242") else (1, "")
        main._game_pids = lambda: pids
        self.assertFalse(main._image_plan(tid)["running"])
        pids += [4242, 5000]
        self.assertFalse(main._image_plan(tid)["running"])  # (the plan is from 1970: another game runs)
        os.utime(plan)
        self.assertTrue(main._image_plan(tid)["running"])
        self.assertIn("info.running", page)

    def test_upscaler_default_without_helper(self):
        """An HLX title default that Kyty's last start could not set up starts with the game's own (G47 G7)."""
        plan = lambda reason: {"rows": [{"key": "upscaler", "options": [{"value": "hlx_fsr4", "ok": not reason, "reason": reason}]}]}
        self.assertEqual(main._upscaler_default({"upscaler": "hlx_fsr4"}, plan("missing:proton")), "game")
        self.assertEqual(main._upscaler_default({"upscaler": "hlx_fsr4"}, plan("")), "hlx_fsr4")
        self.assertEqual(main._upscaler_default({"upscaler": "hlx_fsr4"}, plan("sdr_only")), "hlx_fsr4")
        self.assertEqual(main._upscaler_default({"upscaler": "hlx_fsr4"}), "hlx_fsr4")  # (no plan yet)
        self.assertEqual(main._upscaler_default({"upscaler": "fsr3"}, plan("missing:proton")), "fsr3")
        self.assertEqual(main._upscaler_default({}), "game")

    def test_old_setters_gone(self):
        """The image rows' former setters are gone (G26): set_image_option writes every row."""
        for n in ("set_upscaler", "set_upscale_output", "set_upscaler_sharpness", "set_despeckle", "set_flip_rate"):
            self.assertFalse(hasattr(main.Plugin, n), n)
        here = os.path.dirname(os.path.abspath(__file__))
        api = open(os.path.join(here, "..", "src", "api.ts"), encoding="utf-8").read()
        for n in ("set_upscaler", "set_upscale_output", "set_upscaler_sharpness", "set_despeckle", "set_flip_rate"):
            self.assertNotIn('("%s")' % n, api, n)

    def test_mako_licence_link(self):
        """The MAKO FG licence opens from a button (G25): api.ts's URL is main.py's, both pages use it."""
        here = os.path.dirname(os.path.abspath(__file__))
        src = lambda n: open(os.path.join(here, "..", "src", n), encoding="utf-8").read()
        self.assertIn('export const MAKO_LICENSE_URL = "%s";' % main.MAKO_LICENSE_URL, src("api.ts"))
        for page in ("imagepipeline.tsx", "setup.tsx"):
            self.assertIn("Navigation.NavigateToExternalWeb(", src(page), page)
            self.assertIn("MAKO_LICENSE_URL", src(page), page)

    def test_fallback_labels(self):
        """The run script's UPSCALER_LABEL (KYTY_FALLBACKS, G47) is the catalog's upscaler labels."""
        import ast
        import re
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "beta", "image-options.json"), encoding="utf-8") as f:
            row = [r for r in json.load(f)["rows"] if r["key"] == "upscaler"][0]
        with open(os.path.join(here, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            m = re.search(r"^UPSCALER_LABEL = (\{[^}]*\})", f.read(), re.M)
        self.assertIsNotNone(m)
        self.assertEqual(ast.literal_eval(m.group(1)), {o["value"]: o["label"] for o in row["options"]})

    def test_fallback_reasons(self):
        """Every reason the run script gives has its text there: a code without one would reach the player as it is."""
        import ast
        import re
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            script = f.read()
        texts = ast.literal_eval(re.search(r"^FALLBACK_REASONS = (\{.*?^\})", script, re.M | re.S).group(1))
        calls = [n for n in ast.walk(ast.parse(re.search(r"^import filecmp.*?^PY$", script, re.M | re.S).group(0).removesuffix("PY")))
                 if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id == "fallback"]
        self.assertGreater(len(calls), 8)
        given = {c.value for n in calls for a in n.args[3:4] for c in ast.walk(a) if isinstance(c, ast.Constant) and isinstance(c.value, str) and re.fullmatch("[a-z]+(_[a-z]+)+", c.value)}
        given |= set(re.findall(r"\bHDR_FB=([a-z_]+)", script)) | set(re.findall(r"DLSS_WHY=[\"']?([a-z_]+)", script))
        self.assertGreater(len(given), 12)
        self.assertEqual(given - set(texts), set())

    def test_env_file_row_keys(self):
        """The run script's IMAGE_ROW_KEYS (KYTY_ENV_FILE_KEYS, G21) are the catalog's menu keys."""
        import ast
        import re
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "beta", "image-options.json"), encoding="utf-8") as f:
            cat = {r["menu_key"] for r in json.load(f)["rows"] if r.get("menu_key")}
        with open(os.path.join(here, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            m = re.search(r"^IMAGE_ROW_KEYS = (\([^)]*\))", f.read(), re.M)
        self.assertIsNotNone(m)
        self.assertEqual(set(ast.literal_eval(m.group(1))), cat)

    def test_preset_heights(self):
        """The run script's render preset heights (G39) are the catalog's."""
        import ast
        import re
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "beta", "image-options.json"), encoding="utf-8") as f:
            cat = {p["preset"]: p["height"] for p in json.load(f)["preset_heights"]}
        with open(os.path.join(here, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            m = re.search(r"^PRESET_HEIGHTS = (\{[^}]*\})", f.read(), re.M)
        self.assertIsNotNone(m)
        self.assertEqual(ast.literal_eval(m.group(1)), cat)

    def test_render_heights(self):
        """One table of heights: Kyty's (loader/renderResolution.h), the run script's and this plugin's."""
        import ast
        import re
        repo = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
        with open(os.path.join(repo, "src", "loader", "renderResolution.h"), encoding="utf-8") as f:
            header = f.read()
        kyty = lambda name: tuple(int(n) for n in re.search(r"constexpr int %s\[\] *= \{([^}]*)\}" % name, header).group(1).split(","))
        with open(os.path.join(repo, "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            script = ast.literal_eval(re.search(r"^RENDER_HEIGHTS = (\([^)]*\))", f.read(), re.M).group(1))
        self.assertEqual((script, main.RENDER_RES_HEIGHTS), (kyty("kFixedHeights"),) * 2)
        self.assertEqual(main.RENDER_RES_FLOOR_HEIGHTS, kyty("kFloorHeights"))
        self.assertEqual(tuple(main.RENDER_RES_FORMER_FLOORS), kyty("kFormerFloors"))
        self.assertEqual(main.RENDER_RES_SCALES, kyty("kScaleSteps"))
        for h in main.RENDER_RES_HEIGHTS + main.RENDER_RES_FLOOR_HEIGHTS:
            self.assertEqual((h % 72, h * 16 % 9), (0, 0), h)

    def test_profiles_list_the_regions(self):
        """A profile shipped for a title lists its regions' IDs (PPSA38500): those are in the table."""
        here = os.path.dirname(os.path.abspath(__file__))
        d = os.path.join(here, "..", "..", "beta", "title-profiles")
        for name in os.listdir(d):
            if not name.endswith(".json"):
                continue
            with open(os.path.join(d, name), encoding="utf-8") as f:
                prof = json.load(f)
            g = prof.get("game") if isinstance(prof, dict) and prof.get("schema") == "kyty-upscaler-profile" else None
            for rid in (g or {}).get("title_ids") or []:
                if rid != g["title_id"]:
                    self.assertEqual(main.TITLE_REGION_OF.get(rid), g["title_id"], name)
            # The IDs it was not checked on (gaps.md G18, G29) are its own: the run script marks those starts untested.
            for rid in (g or {}).get("untested_title_ids") or []:
                self.assertIn(rid, [g["title_id"]] + list(g.get("title_ids") or []), name)

    def test_rows_of_a_regional_copy(self):
        self.assertEqual(main._render_resolution("PPSA01342", "01.007.000", {}, {}, {})["rr_backend"], "mode")
        self.assertTrue(main._render_resolution("PPSA01342", "01.007.000", {}, {}, {})["rr_second_mode"])
        self.assertFalse(main._render_resolution("PPSA01317", "01.710.000", {}, {}, {})["rr_second_mode"])
        self.assertEqual(main._render_resolution("PPSA01547", "01.002.001", {"env": {"KYTY_LIVE_RENDER_SCALE": "menu"}}, {}, {})["rr_backend"], "live")
        self.assertEqual(main._render_resolution("PPSA01342", "01.004.000", {}, {}, {})["rr_backend"], "")
        self.assertTrue(main._gfx_path("PPSA01547")[0].endswith("PPSA38500.graphics.json"))


class ImagePipelineTest(unittest.TestCase):
    def catalog(self):
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "beta", "image-options.json"), encoding="utf-8") as f:
            return json.load(f)

    def generator(self):
        here = os.path.dirname(os.path.abspath(__file__))
        spec = importlib.util.spec_from_file_location("gen_image_options", os.path.join(here, "..", "..", "tools", "image-options", "gen_image_options.py"))
        gen = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gen)
        return gen

    def test_written_from_the_catalog(self):
        """What the run script and the plugin know of the options is what gen_image_options.py writes from the catalog."""
        gen, said = self.generator(), io.StringIO()
        repository = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
        files = (gen.SOURCE, gen.HEADER, gen.DECKY, gen.RUN_SCRIPT, gen.PLUGIN, gen.FLAGS)
        with contextlib.redirect_stdout(said):
            self.assertEqual(gen.main(["--check", repository]), 0, said.getvalue())
            root = tempfile.mkdtemp(dir=TMP)
            for name in files:
                os.makedirs(os.path.dirname(os.path.join(root, name)), exist_ok=True)
                shutil.copy(os.path.join(repository, name), os.path.join(root, name))

            def change(name, old, new):
                with open(os.path.join(root, name), encoding="utf-8") as f:
                    text = f.read()
                self.assertIn(old, text)
                with open(os.path.join(root, name), "w", encoding="utf-8") as f:
                    f.write(text.replace(old, new, 1))
            # One written by hand is found, and written anew.
            for name, old, new in ((gen.RUN_SCRIPT, "'FSR 3.1.6 (Kyty)'", "'FSR 3'"), (gen.PLUGIN, '"mako_dynamic"', '"mako_60"'), (gen.HEADER, "FSR 3.1.6 FG (2x)", "FSR"),
                                   (gen.FLAGS, 'f("KYTY_QSSR", "QSSR"', 'f("KYTY_QSSR", "Q"')):
                change(name, old, new)
                self.assertEqual(gen.main(["--check", root]), 1, name)
                self.assertEqual((gen.main([root]), gen.main(["--check", root])), (0, 0), name)
            # A new upscaler is one entry in the catalog.
            cat = self.catalog()
            next(r for r in cat["rows"] if r["key"] == "upscaler")["options"].append({"key": "new", "value": "new", "label": "It's new", "description": "A new one."})
            cat["memory"]["upscaler_as"].append({"option": "new", "as": "fsr3"})
            with open(os.path.join(root, gen.SOURCE), "w", encoding="utf-8") as f:
                json.dump(cat, f)
            self.assertEqual((gen.main(["--check", root]), gen.main([root]), gen.main(["--check", root])), (1, 0, 0))
            known = {}
            for name in (gen.RUN_SCRIPT, gen.PLUGIN):
                with open(os.path.join(root, name), encoding="utf-8") as f:
                    text = f.read()
                exec(text[text.index(gen.BEGIN):text.index(gen.END)], known)
            self.assertEqual(known["UPSCALER_LABEL"]["new"], "It's new")
            self.assertEqual(known["IMAGE_ROWS"]["KYTY_UPSCALER"], (*main.UPSCALERS, "new"))
            # Without its marks a file is not touched.
            change(gen.PLUGIN, gen.END, "")
            self.assertEqual((gen.main([root]), gen.main(["--check", root])), (1, 1))

    def test_nothing_left_out(self):
        """The generator refuses a catalog whose new option lacks a text, a reason or a figure."""
        gen = self.generator()
        self.assertEqual(gen.faults(self.catalog()), [])

        def after(change):
            cat = self.catalog()
            change(cat, {r["key"]: r["options"] for r in cat["rows"]})
            return gen.faults(cat)

        new = {"key": "new", "value": "new", "label": "New", "description": "A new one.", "missing": "missing:new"}
        self.assertEqual(after(lambda cat, rows: rows["upscaler"].append(dict(new))),
                         ["upscaler=new: missing:new is no reason", "memory of new: not one figure for each of %s" % sorted(gen.SIZES)])
        self.assertEqual(after(lambda cat, rows: (rows["upscaler"].append({**new, "missing": ""}), cat["memory"]["upscaler_as"].append({"option": "new", "as": "fsr3"}))), [])
        self.assertEqual(after(lambda cat, rows: rows["framegen"].append({**new, "missing": "", "description": ""})), ["framegen=new: no description"])
        self.assertEqual(after(lambda cat, rows: rows["framegen"][1].update(label="")), ["framegen=fsr3: no label"])
        self.assertEqual(after(lambda cat, rows: rows["framegen"][1].update(value="off")), ["framegen: value 'off' twice"])
        self.assertEqual(len(after(lambda cat, rows: cat["memory"]["upscaler"].pop(0))), 1)
        self.assertEqual(after(lambda cat, rows: cat["memory"]["upscaler_as"].append({"option": "fsr3", "as": "hlx_fsr4"})), ["memory of fsr3: measured, and counted as hlx_fsr4"])
        self.assertEqual(after(lambda cat, rows: cat["memory"]["upscaler_as"].append({"option": "gone", "as": "fsr3"})), ["memory of gone: no such upscaler"])
        self.assertEqual(after(lambda cat, rows: cat["costs"][0].update(option="gone")), ["costs: no option upscaler=gone"])

    def test_bundled_copy(self):
        """The plugin bundles src/imageOptions.json: the catalog's copy (gen_image_options.py writes it)."""
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "src", "imageOptions.json"), encoding="utf-8") as f:
            self.assertEqual(json.load(f), self.catalog())

    def test_keys_match_catalog(self):
        """Every catalog row with options writes a key the backend takes, with exactly the catalog's values."""
        for row in self.catalog()["rows"]:
            self.assertIn(row["menu_key"], main.IMAGE_KEYS, row["key"])
            if row["options"] and main.IMAGE_KEYS[row["menu_key"]] is not None:  # (None: its own setter)
                self.assertEqual(tuple(o["value"] for o in row["options"]), main.IMAGE_KEYS[row["menu_key"]], row["key"])

    def test_sharpen_start(self):
        """As Picture::Control::StartSharpen (tests/ImagePipelineTests.cpp), with the PPSA38500 menu file of 2026-12-18."""
        menu = {"KYTY_UPSCALER": "game", "KYTY_FRAMEGEN": "off", "KYTY_FLIP_RATE": "0", "KYTY_UPSCALE_PRESET": "quality",
               "KYTY_HLX_BACKEND": "d3d12", "KYTY_RENDER_RESOLUTION": "scale:50", "KYTY_POSTFX_SHARPEN": "50"}
        self.assertEqual(main._sharpen_start(menu), "5")
        self.assertEqual(main._sharpen_start({"KYTY_UPSCALER": "fsr3", "KYTY_UPSCALER_SHARPNESS": "0.3", "KYTY_POSTFX_SHARPEN": "80"}), "3")
        self.assertEqual(main._sharpen_start({"KYTY_UPSCALER": "game", "KYTY_UPSCALER_SHARPNESS": "0.3", "KYTY_POSTFX_SHARPEN": "80"}), "8")
        self.assertEqual(main._sharpen_start({"KYTY_UPSCALER_SHARPNESS": "off"}), "off")
        self.assertEqual(main._sharpen_start({"KYTY_SHARPEN": "2", "KYTY_POSTFX_SHARPEN": "90"}), "2")
        self.assertEqual(main._sharpen_start({}), "game")

    def test_plan_file(self):
        tid = "PPSA38500"
        os.makedirs(main.PLAN_DIR, exist_ok=True)
        path = os.path.join(main.PLAN_DIR, tid + ".json")
        try:
            self.assertIsNone(main._image_plan(tid)["plan"])
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"schema": "kyty-image-plan", "version": 1, "title": tid, "rows": []}, f)
            self.assertEqual(main._image_plan(tid)["plan"]["title"], tid)
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"schema": "kyty-image-plan", "title": "PPSA00000"}, f)
            self.assertIsNone(main._image_plan(tid)["plan"])  # another game's
        finally:
            if os.path.exists(path):
                os.remove(path)

    def test_set_image_option(self):
        tid = "PPSA38500"
        main._title_ok, ok = (lambda t: True), main._title_ok
        main._ids, ids = (lambda: (os.getuid(), os.getgid())), main._ids
        try:
            run = asyncio.run
            p = main.Plugin()
            self.assertTrue(run(p.set_image_option(tid, "KYTY_SHARPEN", "7"))["ok"])
            self.assertEqual(main._keys_read(os.path.join(main.MENU_DIR, tid)).get("KYTY_SHARPEN"), "7")
            self.assertFalse(run(p.set_image_option(tid, "KYTY_SHARPEN", "11"))["ok"])
            self.assertFalse(run(p.set_image_option(tid, "KYTY_RENDER_RESOLUTION", "game"))["ok"])
            self.assertFalse(run(p.set_image_option(tid, "KYTY_NATIVE_RT", "0"))["ok"])
            self.assertTrue(run(p.set_image_option(tid, "KYTY_SHARPEN", "default"))["ok"])
            self.assertIsNone(main._keys_read(os.path.join(main.MENU_DIR, tid)).get("KYTY_SHARPEN"))
            # Output 4K is a 2160 line (over a title default's output, G41); "default" removes the line
            self.assertTrue(run(p.set_image_option(tid, "KYTY_UPSCALE_OUTPUT", ""))["ok"])
            self.assertEqual(main._keys_read(os.path.join(main.MENU_DIR, tid)).get("KYTY_UPSCALE_OUTPUT"), "2160")
            # Another upscaler and back leaves the size as it was chosen, and the page has it all the while (I109)
            self.assertTrue(run(p.set_image_option(tid, "KYTY_UPSCALE_OUTPUT", "1440"))["ok"])
            for up in ("game", "hlx_dlss_e"):
                self.assertTrue(run(p.set_image_option(tid, "KYTY_UPSCALER", up))["ok"])
                values = run(p.get_image_plan(tid))["values"]
                self.assertEqual((values["KYTY_UPSCALER"], values["KYTY_UPSCALE_OUTPUT"]), (up, "1440"))
            self.assertTrue(run(p.set_image_option(tid, "KYTY_UPSCALER", "default"))["ok"])
            self.assertTrue(run(p.set_image_option(tid, "KYTY_UPSCALE_OUTPUT", "default"))["ok"])
            self.assertIsNone(main._keys_read(os.path.join(main.MENU_DIR, tid)).get("KYTY_UPSCALE_OUTPUT"))
        finally:
            main._title_ok = ok
            main._ids = ids


if __name__ == "__main__":
    unittest.main()


class ReleaseTag(unittest.TestCase):
    def test_release_tags(self):
        for tag in ("KytyPS5-Native-2026-12-06-3c09c3f", "nightly-2026-12-09-abc1234"):
            self.assertTrue(main._release_tag(tag), tag)
        for tag in ("trophies-526b73d98", "trophies-flags-wip", "KytyPS5-Native-", "", "local"):
            self.assertFalse(main._release_tag(tag), tag)


class KytyBuild(unittest.TestCase):
    def test_label(self):
        d = tempfile.mkdtemp(dir=TMP)
        p = os.path.join(d, "kyty_emulator")
        for data, want in ((b"\x00" * (5 << 20) + b"Source build fee2c8b-dirty\x00rest", ("fee2c8b", True, "")),
                           (b"xx\x00Official build KytyPS5-Native-2026-12-06-3c09c3f\x00", ("", False, "KytyPS5-Native-2026-12-06-3c09c3f")),
                           (b"Fork build someone/repo abc1234\x00", ("abc1234", False, "")),
                           (b"no label here", None)):
            with open(p, "wb") as f:
                f.write(data)
            os.utime(p, ns=(len(data) * 1000, len(data) * 1000))  # a new key for the cache
            b = main._kyty_build(p)
            self.assertEqual(b and (b["hash"], b["dirty"], b["tag"]), want, data[-60:])
        self.assertIsNone(main._kyty_build(os.path.join(d, "missing")))


class DumpFormat(unittest.TestCase):
    def test_formats(self):
        d = tempfile.mkdtemp(dir=TMP)
        self.assertEqual(main._dump_format(d), "folder")
        for tail, want in ((b"\x61\xbf\x3a\x01\x16\x9f\x52\xd6", "zar"), (b"KYL4\x16\x9f\x52\xd6", "kyl4"),
                           (b"ABCD\x16\x9f\x52\xd6", "zar?"), (b"\x61\xbf\x3a\x01xxxx", "zar?"), (b"\x16", "zar?")):
            p = os.path.join(d, "G.zar")
            with open(p, "wb") as f:
                f.write(b"data" * 10 + tail if len(tail) == 8 else tail)
            self.assertEqual(main._dump_format(p), want, tail)
        self.assertEqual(main._dump_format(os.path.join(d, "missing.zar")), "zar?")


class ParamFacts(unittest.TestCase):
    def test_facts(self):
        param = {
            "contentId": "EP1004-PPSA38500_00-TITLEID000000000",
            "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": "X"}, "fr-FR": {"titleName": "X"}},
            "ageLevel": {"default": 21, "US": 17},
            "pubtools": {"creationDate": "2026-11-14 03:57:48"},
            "requiredSystemSoftwareVersion": "0x0950000000000000",
        }
        self.assertEqual(
            main._param_facts(param),
            {"content_id": "EP1004-PPSA38500_00-TITLEID000000000", "languages": 2, "age": "21", "created": "2026-11-14", "system": "9.50"},
        )

    def test_missing_or_odd(self):
        self.assertEqual(main._param_facts({}), {"content_id": "", "languages": 0, "age": "", "created": "", "system": ""})
        odd = {"localizedParameters": "x", "ageLevel": [], "pubtools": None, "requiredSystemSoftwareVersion": "12"}
        self.assertEqual(main._param_facts(odd)["system"], "")
        self.assertEqual(main._param_facts({"requiredSystemSoftwareVersion": "0x1200000000000000"})["system"], "12.00")


class ThisPc(unittest.TestCase):
    """The checklist read from a fake /sys and /proc; set-up and undo with the system calls stubbed."""

    def setUp(self):
        self.root = tempfile.mkdtemp(dir=TMP)
        self.saved = {k: getattr(main, k) for k in (
            "SYSFS", "PROC", "SYSCTL_CONF", "ZSWAP_CONF", "_run", "_kernel_status", "_in_group", "_helper_files",
            "_pc_helper", "_game_running", "_read", "HELPER_SOCKET", "GPU_RIGHT_AT")}
        sysfs, proc = os.path.join(self.root, "sys"), os.path.join(self.root, "proc")
        def put(p, v):
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w") as f:
                f.write(v)
        self.put = put
        dev = os.path.join(sysfs, "class/drm/card0/device")
        put(os.path.join(dev, "vendor"), "0x1002\n")
        put(os.path.join(dev, "device"), "0x13fe\n")
        put(os.path.join(dev, "mem_info_vram_total"), str(512 << 20))
        put(os.path.join(sysfs, "class/kfd/kfd/topology/nodes/1/properties"), "simd_count 80\nsimd_per_cu 2\n")
        put(os.path.join(sysfs, "module/zswap/parameters/enabled"), "Y\n")
        put(os.path.join(sysfs, "module/zswap/parameters/shrinker_enabled"), "Y\n")
        put(os.path.join(sysfs, "module/amdgpu/parameters/bc250_prt_remainder"), "Y\n")
        put(os.path.join(proc, "sys/vm/max_map_count"), "65530\n")
        put(os.path.join(proc, "sys/kernel/osrelease"), "7.4.0-1-cachyos-bc250\n")
        main.SYSFS, main.PROC = sysfs, proc
        main.SYSCTL_CONF = os.path.join(self.root, "sysctl.conf")
        main.ZSWAP_CONF = os.path.join(self.root, "zswap.conf")
        self.calls = []
        main._run = lambda *cmd: (self.calls.append(cmd), (0 if cmd[0] in ("usermod", "gpasswd", "sysctl") else 1, ""))[1]
        self.kernel = {"all_ok": True, "reboot": False, "method": "grub", "ours": False}
        main._kernel_status = lambda: self.kernel
        self.member = False
        main._in_group = lambda user, group: self.member
        main._helper_files = lambda: ""
        self.settings = settings_file(self)
        main._game_running = lambda: False
        read = self.saved["_read"]
        main._read = lambda p: "boot-1" if p == "/proc/sys/kernel/random/boot_id" else read(p)

    def tearDown(self):
        for k, v in self.saved.items():
            setattr(main, k, v)

    def states(self):
        return {c["key"]: (c["state"], c["fix"]) for c in main._pc_checks()}

    def test_helper_and_the_starter_that_is_installed(self):
        said = lambda: next(c["detail"] for c in main._pc_checks() if c["key"] == "helper")
        main.HELPER_SOCKET = os.path.join(self.root, "socket")
        main.GPU_RIGHT_AT = (os.path.join(self.root, "a"), os.path.join(self.root, "b"))
        self.put(os.path.join(self.root, "b", "kyty-gpu-right"), "")
        self.assertTrue(said().startswith("Not running"))
        self.assertNotIn("kyty-gpu-right", said())
        self.put(main.HELPER_SOCKET, "")
        self.assertEqual(said(), "Running. Your programs may ask for a GPU queue of high priority (kyty-gpu-right). Kyty does with KYTY_PRESENT_QUEUE_HIGH=1 only: it helps beside work that fills the whole GPU and can cost pictures otherwise")
        os.remove(os.path.join(self.root, "b", "kyty-gpu-right"))
        self.assertEqual(said(), "Running")

    def test_vram_share(self):
        share = lambda mib: self.put(os.path.join(main.SYSFS, "class/drm/card0/device/mem_info_vram_total"), str(mib << 20))
        dynamic = lambda v: self.put(os.path.join(main.SYSFS, "module/amdgpu/parameters/bc250_dynamic_uma"), v + "\n")
        text = lambda: next(c["detail"] for c in main._pc_checks() if c["key"] == "vram")
        share(256)  # no such parameter: another kernel
        self.assertEqual(self.states()["vram"], ("warn", "hand"))
        dynamic("0")
        self.assertEqual(self.states()["vram"], ("warn", "hand"))
        self.assertIn("bc250_dynamic_uma=1", text())
        dynamic("1")
        self.assertEqual(self.states()["vram"], ("ok", ""))
        self.assertEqual(text(), "256 MiB")
        share(512)
        self.assertEqual(self.states()["vram"], ("warn", "bios"))
        self.assertIn("256 MiB is recommended", text())
        dynamic("0")
        self.assertEqual(self.states()["vram"], ("ok", ""))
        share(8192)
        self.assertEqual(self.states()["vram"], ("warn", "bios"))
        self.assertIn("512 MiB is recommended", text())

    def test_prepare_system_vram_share(self):
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../beta/packaging/prepare-system.py")
        if not os.path.exists(script):
            self.skipTest("the plugin's sources alone")
        def status(mib, dynamic, patched=True):
            self.put(os.path.join(self.root, "sys/class/drm/card0/device/mem_info_vram_total"), str(mib << 20))
            for name, v in (("bc250_dynamic_uma", dynamic), ("bc250_gfx_queues", "1" if patched else None)):
                p = os.path.join(self.root, "sys/module/amdgpu/parameters", name)
                if v is not None:
                    self.put(p, v + "\n")
                elif os.path.exists(p):
                    os.unlink(p)
            args = [sys.executable, script, "--status", "--root", self.root, "--os", "other"]
            keys = [i["key"] for i in json.loads(subprocess.run(args + ["--json"], capture_output=True, text=True, check=True).stdout)["items"]]
            line = next(l for l in subprocess.run(args, capture_output=True, text=True, check=True).stdout.splitlines() if "UMA/VRAM" in l)
            return "amdgpu.bc250_dynamic_uma" in keys, line.split()[0]
        self.assertEqual(status(256, "1"), (True, "OK"))
        self.assertEqual(status(256, "0"), (True, "CHECK"))
        self.assertEqual(status(256, None, patched=False), (False, "CHECK"))
        self.assertEqual(status(512, "0"), (True, "OK"))
        self.assertEqual(status(512, "1"), (True, "RECOMMENDED"))
        self.assertEqual(status(512, None, patched=False), (False, "OK"))
        self.assertEqual(status(8192, "0"), (False, "CHECK"))

    def test_checks(self):
        s = self.states()
        self.assertEqual(s["gpu"], ("ok", ""))
        self.assertEqual(s["vram"], ("ok", ""))
        self.assertEqual(s["cus"], ("ok", ""))
        self.assertEqual(s["governor"], ("warn", "hand"))
        self.assertEqual(s["kernel"], ("ok", ""))
        self.assertEqual(s["zswap"], ("warn", "auto"))
        self.assertEqual(s["max_map_count"], ("warn", "auto"))
        self.assertEqual(s["render"], ("fail", "auto"))
        self.assertEqual(s["helper"], ("warn", "hand"))  # no copy of the helper with this Kyty

    def test_setup_and_undo_only_own(self):
        p = main.Plugin()
        r = asyncio.run(p.pc_setup())
        self.assertTrue(r["ok"], r["log"])
        self.assertEqual(self.settings()["pc_changes"], ["max_map_count", "render", "zswap"])
        self.assertEqual(self.settings()["pc_group_boot"], "boot-1")
        self.assertTrue(os.path.exists(main.SYSCTL_CONF) and os.path.exists(main.ZSWAP_CONF))
        self.assertIn(("usermod", "-aG", "render", main.USER), self.calls)
        self.assertTrue(asyncio.run(p.get_pc())["reboot"])  # the group applies to new logins
        r = asyncio.run(p.pc_undo())
        self.assertTrue(r["ok"], r["log"])
        self.assertFalse(os.path.exists(main.SYSCTL_CONF) or os.path.exists(main.ZSWAP_CONF))
        self.assertIn(("gpasswd", "-d", main.USER, "render"), self.calls)
        self.assertEqual(self.settings()["pc_changes"], [])

    def test_zswap_file_of_the_appimage_is_kept(self):
        self.put(main.ZSWAP_CONF, "w x - - - - N\n")
        self.member = True
        asyncio.run(main.Plugin().pc_setup())
        self.assertNotIn("zswap", self.settings()["pc_changes"])


class GpuPriority(unittest.TestCase):
    """KYTY_PRESENT_QUEUE_HIGH: the starter is installed when the player turns the row on, and kept in order while it is on; never otherwise."""

    def setUp(self):
        self.root = tempfile.mkdtemp(dir=TMP)
        at = lambda *n: os.path.join(self.root, *n)
        self.there, self.runs, self.refuses, self.works = at("bin", "kyty-gpu-right"), [], None, True

        def run(*cmd):  # (the script, as tools/bc250-gpu-right/kyty-gpu-right.sh ends: tests/test_gpu_right.py)
            self.assertEqual(cmd[:2], ("sh", main.GPU_RIGHT))
            useless = 3, "kyty-gpu-right: installed as x, but a program started by it does not get the right here: Kyty runs at normal GPU priority"
            if cmd[2] == "check":
                return (0, "") if self.works else useless
            self.runs.append(cmd[2:])
            if cmd[2] == "remove":
                os.remove(cmd[3])
            elif self.refuses:
                if cmd[4:]:
                    os.remove(cmd[4])
                return self.refuses
            else:
                if not os.path.exists(self.there):
                    self.put(self.there, "")
                return (0, "") if self.works else useless
            return 0, ""
        for name, value in {"ENV_DEFAULT": at("env-default"), "ENV_DIR": at("env"), "GPU_RIGHT": at("plugin.sh"), "GPU_RIGHT_AT": (at("none"), at("bin")),
                            "_ids": lambda: (os.getuid(), os.getgid()), "_run": run, "_ps5_apu": lambda: True, "_helper_missing": lambda: False,
                            "_title_ok": lambda tid: tid == "PPSA00001", "_gpu_right_why": ""}.items():
            patch = unittest.mock.patch.object(main, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        settings_file(self)
        self.put(main.GPU_RIGHT, "")
        self.plugin = main.Plugin()

    def put(self, path, text):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def set(self, value, tid=""):
        return asyncio.run(self.plugin.set_flag(tid, main.GPU_PRIORITY, value))

    def starts(self):
        """The plugin's start, which knows nothing of what was said before; what it ran."""
        self.runs.clear()
        main._gpu_right_why = ""
        asyncio.run(self.plugin._repair_helper())
        return list(self.runs)

    note = lambda self, tid="": main._flags(tid)["not_working"][main.GPU_PRIORITY]
    INSTALL = ("install", str(os.getgid()))
    ours = property(lambda self: self.INSTALL + (self.there,))  # (the script is told which one is the plugin's)
    REMOVE = property(lambda self: ("remove", self.there))

    def test_off_nothing_is_installed(self):
        self.assertEqual(self.starts(), [])
        self.put(os.path.join(main.ENV_DIR, "PPSA00001.bak-x"), "KYTY_PRESENT_QUEUE_HIGH=1\n")
        for value in ("0", None):
            self.assertEqual(self.set(value), {"ok": True})
            self.assertEqual(self.starts(), [])
            self.assertEqual(self.note(), "")

    def test_with_the_helper_it_is_not_asked_for(self):
        with unittest.mock.patch.object(main.subprocess, "run", return_value=unittest.mock.Mock(returncode=0, stdout="", stderr="")) as run:
            main._install_helper()
            main._pc_helper()
        self.assertEqual([c.args[0][2:] for c in run.call_args_list], [[], []])

    def test_somebody_elses_is_left_alone(self):
        self.put(self.there, "by install-helper.sh --gpu-priority")
        self.assertEqual(self.starts(), [])
        self.set("1")
        self.set(None)
        self.assertEqual(self.starts(), [])
        asyncio.run(self.plugin._uninstall())
        self.assertTrue(os.path.exists(self.there))

    def test_somebody_elses_in_the_place_of_ours(self):
        self.set("1")
        os.remove(self.there)
        self.put(self.there + ".new", "by install-helper.sh --gpu-priority")
        os.utime(self.there + ".new", ns=(1, 1))
        os.rename(self.there + ".new", self.there)
        self.starts()  # (left alone: it is as it should be)
        self.set(None)
        self.assertEqual(self.starts(), [])
        self.assertTrue(os.path.exists(self.there))

    def test_somebody_elses_in_another_place(self):
        """One in /usr/local/bin beside the plugin's own in /var/lib/kyty-lodhw: each is known for what it is."""
        other = os.path.join(self.root, "none", "kyty-gpu-right")  # (looked at first)
        self.put(other, "by install-helper.sh --gpu-priority")
        self.set("1")
        self.assertEqual(self.runs, [self.INSTALL])
        self.assertEqual(self.starts(), [self.ours])
        self.runs.clear()
        self.set(None)
        self.assertEqual(self.runs, [self.REMOVE])
        self.assertEqual((os.path.exists(other), os.path.exists(self.there)), (True, False))

    def test_refused_later(self):
        """One that this plugin brought goes when there may be none, and one that somebody else set up stays."""
        self.set("1")
        self.refuses = 3, "kyty-gpu-right: others are in the group player too: Kyty runs at normal GPU priority"
        self.assertEqual(self.starts(), [self.ours])
        self.assertFalse(os.path.exists(self.there))
        self.assertIsNone(main._load().get("gpu_right"))
        self.put(self.there, "by install-helper.sh --gpu-priority")
        self.assertEqual(self.starts(), [self.INSTALL])
        self.assertTrue(os.path.exists(self.there))
        self.set(None)
        self.assertTrue(os.path.exists(self.there))

    def test_a_title_default(self):
        """It installs nothing unasked, and keeps what the player asked for when the row goes back to the default."""
        folder = os.path.join(self.root, "defaults")
        self.put(os.path.join(folder, "PPSA00001.json"), json.dumps({"env": {main.GPU_PRIORITY: "1"}}))
        with unittest.mock.patch.object(main, "_wrapper_dirs", lambda name: [folder]):
            self.assertEqual(self.starts(), [])
            self.assertIn("not installed", self.note("PPSA00001"))
            self.set("1", "PPSA00001")
            self.set(None, "PPSA00001")
            self.assertTrue(os.path.exists(self.there))
            self.assertEqual(self.note("PPSA00001"), "")
        self.assertEqual(self.starts(), [self.REMOVE])
        self.assertFalse(os.path.exists(self.there))  # (the default is gone)

    def test_on_and_off(self):
        for tid in ("", "PPSA00001"):
            with self.subTest(tid=tid):
                self.runs.clear()
                self.assertEqual(self.set("1", tid), {"ok": True})
                self.assertEqual(self.runs, [self.INSTALL])
                self.assertEqual(self.note(tid), "")
                self.assertEqual(self.starts(), [self.ours])  # (an update of the system or the plugin is put right)
                self.runs.clear()
                self.set(None, tid)
                self.assertEqual(self.runs, [self.REMOVE])
                self.assertEqual(self.starts(), [])
        self.set("1")
        self.set("1", "PPSA00001")
        self.set(None)
        self.assertTrue(os.path.exists(self.there))  # (one game still has it on)

    def test_refused(self):
        self.refuses = 3, "kyty-gpu-right: others are in the group player too: Kyty runs at normal GPU priority"
        r = self.set("1")
        self.assertEqual(r, {"ok": True, "log": "Games run at normal GPU priority: others are in the group player too"})
        self.assertEqual(self.note(), "others are in the group player too")
        self.assertEqual(main._keys_read(main.ENV_DEFAULT).get(main.GPU_PRIORITY), "1")
        self.starts()
        self.assertEqual(self.note(), "others are in the group player too")
        self.refuses = 1, ""
        self.assertIn("could not be installed", self.set("1")["log"])
        self.put(self.there, "")  # (put right by another: install-helper.sh --gpu-priority)
        self.assertEqual(self.note(), "")

    def test_installed_and_useless(self):
        self.works = False
        for _ in range(2):
            self.assertIn("does not get the right here", self.set("1")["log"])
            self.assertIn("does not get the right here", self.note())
            self.starts()
            self.assertIn("does not get the right here", self.note())
        self.works = True
        self.set("1")
        self.assertEqual(self.note(), "")
        self.works = False  # (an update of the system took the capability)
        self.assertIn("does not get the right here", self.note())

    def test_by_hand_and_with_the_helper(self):
        self.put(main.ENV_DEFAULT, "KYTY_PRESENT_QUEUE_HIGH=1\n")
        self.assertIn("not installed", self.note())
        self.assertEqual(self.starts(), [self.INSTALL])
        self.assertEqual(self.note(), "")
        # The player has the helper taken away, and the starter with it: it does not come back by itself.
        with main._settings() as s:
            s["pc_changes"] = ["helper"]
        gone = lambda remove=False: (os.remove(self.there), (0, ""))[1]
        with unittest.mock.patch.object(main, "_pc_helper", gone), unittest.mock.patch.object(main, "_game_running", lambda: False), \
                unittest.mock.patch.object(main, "_kernel_status", lambda: {"ours": False}):
            self.assertTrue(asyncio.run(self.plugin.pc_undo())["ok"])
        self.assertEqual(self.starts(), [])
        self.assertIn("not installed", self.note())
        # Asked for again without the helper: it stays, also over an update of the plugin, which Decky begins with _uninstall.
        self.assertEqual(self.set("1"), {"ok": True})
        asyncio.run(self.plugin._uninstall())
        self.assertFalse(os.path.exists(self.there))
        self.assertEqual(self.starts(), [self.INSTALL])
        self.assertEqual(self.note(), "")

    def test_without_the_own_queue(self):
        self.set("1")
        self.put(os.path.join(main.ENV_DIR, "PPSA00001"), "KYTY_PRESENT_QUEUE=0\n")
        self.assertIn("KYTY_PRESENT_QUEUE=0", self.note("PPSA00001"))
        self.assertEqual(self.note(), "")

    def test_a_plugin_without_it(self):
        os.remove(main.GPU_RIGHT)
        self.assertIn("came without", self.set("1")["log"])
        self.assertIn("came without", self.note())
        self.assertEqual(self.runs, [])

    def test_other_switches(self):
        self.assertEqual(asyncio.run(self.plugin.set_flag("", "KYTY_FLIP_AHEAD", "1")), {"ok": True})
        self.assertEqual(self.runs, [])

    def test_the_page_says_it(self):
        """The row's description begins with the reason, an answer of set_flag is shown, and the reason is read again after a change."""
        with open(os.path.join(REPO, "decky-plugin", "src", "flags.tsx"), encoding="utf-8") as f:
            page = f.read()
        self.assertIn("const why = flags.not_working?.[flag.name];", page)
        self.assertRegex(page, r"description=\{`[^\n]*\$\{why \? `Not working: \$\{why\}\. ` : \"\"\}")
        self.assertIn('if (!r.ok || r.log) toast(r.log || "failed");', page)
        self.assertIn("if (!r.ok || flags.not_working?.[key] !== undefined) load();", page)


class Controllers(unittest.TestCase):
    """Controller profiles: only the plugin's keys change, every other line stays, nothing while a game runs."""

    def setUp(self):
        self.saved = (main.PAD_DIR, main._ids, main._game_running)
        main.PAD_DIR = tempfile.mkdtemp(dir=TMP)
        main._ids = lambda: (os.getuid(), os.getgid())
        self.running = False
        main._game_running = lambda: self.running

    def tearDown(self):
        main.PAD_DIR, main._ids, main._game_running = self.saved

    def test_keeps_other_lines(self):
        path = os.path.join(main.PAD_DIR, "steam")
        with open(path, "w") as f:
            f.write("# KytyPS5-Native controller profile for Steam Controllers\nvibration=30\nmap.LeftPaddle1=L2\n"
                    "PPSA07631.map.LeftTrigger=L2@128\nsomething_new=5\n")
        p = main.Plugin()
        self.assertTrue(asyncio.run(p.set_controller("steam", "vibration", "50"))["ok"])
        self.assertTrue(asyncio.run(p.set_controller("steam", "grip_speaker", "1"))["ok"])
        with open(path) as f:
            lines = f.read().splitlines()
        self.assertEqual(lines, ["# KytyPS5-Native controller profile for Steam Controllers", "map.LeftPaddle1=L2",
                                 "PPSA07631.map.LeftTrigger=L2@128", "something_new=5", "vibration=50", "grip_speaker=1"])
        r = asyncio.run(p.get_controllers())
        steam = next(x for x in r["profiles"] if x["kind"] == "steam")
        self.assertEqual((steam["values"], steam["mappings"]), ({"vibration": "50", "grip_speaker": "1"}, 2))
        self.assertTrue(asyncio.run(p.set_controller("steam", "vibration", None))["ok"])
        with open(path) as f:
            self.assertNotIn("vibration=50", f.read())

    def test_refused(self):
        p = main.Plugin()
        for kind, key, value in (("steam", "vibration", "101"), ("dualsense", "speaker_volume", "201"),
                                 ("steam", "grip_speaker", "2"), ("../x", "vibration", "5"), ("steam", "map.A", "B"),
                                 ("usb-12-34", "vibration", "5")):
            self.assertFalse(asyncio.run(p.set_controller(kind, key, value))["ok"], (kind, key, value))
        self.assertTrue(asyncio.run(p.set_controller("usb-045e-028e", "vibration", "40"))["ok"])
        self.assertIn("usb-045e-028e", [x["kind"] for x in asyncio.run(p.get_controllers())["profiles"]])
        self.running = True
        self.assertFalse(asyncio.run(p.set_controller("dualsense", "speaker_volume", "150"))["ok"])
        self.assertFalse(os.path.exists(os.path.join(main.PAD_DIR, "dualsense")))

    def test_light_and_dead_zones(self):
        emu = os.path.join(main.PAD_DIR, "kyty_emulator")
        with open(emu, "wb") as f:
            f.write(b"old build\0" + main.PAD_GAME_STRENGTHS + b"\0")
        saved = main._emulator
        main._emulator = lambda: emu
        self.addCleanup(setattr, main, "_emulator", saved)
        p = main.Plugin()
        self.assertFalse(asyncio.run(p.get_controllers())["shaping"])
        self.assertFalse(asyncio.run(p.get_game_controllers("PPSA07631"))["shaping"])
        self.assertFalse(asyncio.run(p.set_controller("dualsense", "stick_dead_zone", "10"))["ok"])  # old Kyty
        self.assertTrue(asyncio.run(p.set_controller("dualsense", "vibration", "40"))["ok"])
        with open(emu, "ab") as f:
            f.write(b"stick_dead_zone\0")
        os.utime(emu, ns=(1, 2))  # another size and time: read again
        self.assertTrue(asyncio.run(p.get_controllers())["shaping"])
        self.assertTrue(asyncio.run(p.get_game_controllers("PPSA07631"))["shaping"])
        for key, least, most in (("light_brightness", 10, 100), ("stick_dead_zone", 0, 30), ("trigger_start", 0, 50),
                                 ("trigger_end", 50, 100)):
            for kind in ("steam", "dualsense", "xbox", "usb-054c-09cc"):
                for value in (least, most):
                    self.assertTrue(asyncio.run(p.set_controller(kind, key, str(value)))["ok"], (kind, key, value))
            for value in (str(least - 1), str(most + 1), "", "x"):
                self.assertFalse(asyncio.run(p.set_controller("xbox", key, value))["ok"], (key, value))
                self.assertFalse(asyncio.run(p.set_game_strength("PPSA07631", "xbox", key, value))["ok"], (key, value))
        self.assertTrue(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "stick_dead_zone", "0"))["ok"])
        ds = next(x for x in asyncio.run(p.get_game_controllers("PPSA07631"))["profiles"] if x["kind"] == "dualsense")
        self.assertEqual((ds["values"], ds["game_values"]),
                         ({"vibration": "40", "light_brightness": "100", "stick_dead_zone": "30", "trigger_start": "50",
                           "trigger_end": "100"}, {"stick_dead_zone": "0"}))
        for key in main.PAD_SHAPING_KEYS:
            self.assertTrue(asyncio.run(p.set_controller("dualsense", key, None))["ok"])
        with open(os.path.join(main.PAD_DIR, "dualsense")) as f:
            self.assertEqual(f.read(), "vibration=40\nPPSA07631.stick_dead_zone=0\n")

    def test_grip_of_a_headsets_controllers(self):
        emu = os.path.join(main.PAD_DIR, "kyty_emulator")
        with open(emu, "wb") as f:
            f.write(b"old build\0" + main.PAD_GAME_STRENGTHS + b"\0stick_dead_zone\0")
        saved = main._emulator
        main._emulator = lambda: emu
        self.addCleanup(setattr, main, "_emulator", saved)
        p = main.Plugin()
        kind = "headset-frame_controller_valve"
        self.assertFalse(asyncio.run(p.get_controllers())["hands"])
        self.assertFalse(asyncio.run(p.set_controller(kind, "grip", "1"))["ok"])  # old Kyty
        with open(emu, "ab") as f:
            f.write(b"hand_angle\0")
        os.utime(emu, ns=(1, 2))  # another size and time: read again
        self.assertTrue(asyncio.run(p.get_controllers())["hands"])
        self.assertTrue(asyncio.run(p.get_game_controllers("PPSA07631"))["hands"])
        for value in ("0", "1", "2"):
            self.assertTrue(asyncio.run(p.set_controller(kind, "grip", value))["ok"])
        for value in ("3", "-1", "", "firm"):
            self.assertFalse(asyncio.run(p.set_controller(kind, "grip", value))["ok"], value)
        for value in ("-30", "-5", "0", "7", "30"):
            self.assertTrue(asyncio.run(p.set_controller(kind, "hand_angle", value))["ok"], value)
        for value in ("-31", "31", "+5", "-0", "05", "", "5.5", "up"):
            self.assertFalse(asyncio.run(p.set_controller(kind, "hand_angle", value))["ok"], value)
        self.assertTrue(asyncio.run(p.set_controller(kind, "hand_angle", None))["ok"])
        # What the Home menu wrote stays, and the kind is listed because its file is there.
        with open(os.path.join(main.PAD_DIR, kind), "a") as f:
            f.write("hand_angle=-5\n")
        self.assertTrue(asyncio.run(p.set_controller(kind, "grip", "1"))["ok"])
        with open(os.path.join(main.PAD_DIR, kind)) as f:
            self.assertEqual(sorted(f.read().split()), ["grip=1", "hand_angle=-5"])
        self.assertIn(kind, main._pad_kinds())
        for name in ("headset-", "headset-../x", "headset-Frame"):
            self.assertFalse(asyncio.run(p.set_controller(name, "grip", "1"))["ok"], name)

    def test_the_headsets_controllers_have_kytys_names(self):
        """kindName and padProfiles.cpp KindLabel: the same kinds, by the same words."""
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "src", "libs", "padProfiles.cpp"), encoding="utf-8") as f:
            kyty = re.findall(r'\{"(headset[a-z0-9_-]*)", "([^"]+)"\}', f.read())
        with open(os.path.join(here, "..", "src", "controllers.tsx"), encoding="utf-8") as f:
            text = f.read()
        self.assertEqual(kyty, re.findall(r'^ +"?(headset[a-z0-9_-]*)"?: "([^"]+)",$', text, re.M))
        self.assertGreater(len(kyty), 1)
        self.assertIn("VR controllers (${kind.slice(8).replace(/_/g, \" \")})", text)  # the others

    def test_shaping_agrees_with_kyty(self):
        """The keys and bounds here are the ones of padProfiles.cpp."""
        here = os.path.dirname(os.path.abspath(__file__))
        with open(os.path.join(here, "..", "..", "src", "libs", "padProfiles.cpp"), encoding="utf-8") as f:
            text = f.read()

        def values(name):
            return re.search(name + r" = \{(.*?)\};", text, re.S).group(1).split(",")
        keys = [k.strip().strip('"') for k in values("kStrengthKeys")]
        bounds = zip(map(int, values("kStrengthMin")), map(int, values("kStrengthMax")))
        kyty = dict(zip(keys, bounds))
        self.assertEqual(kyty.pop(main.PAD_ANGLE), (0, 60))  # (-30 to 30 in the file)
        self.assertEqual(kyty, main.PAD_PERCENT)

    def test_game_mappings(self):
        path = os.path.join(main.PAD_DIR, "steam")
        with open(path, "w") as f:
            f.write("# header\nvibration=30\nmap.LeftPaddle1=Cross\nPPSA07631.map.LeftTrigger=L2@128\n"
                    "PPSA00002.map.South=Circle\n")
        td = main._title_defaults
        main._title_defaults = lambda tid: {"controllers": {"steam": {"LeftPaddle1": "L2", "Bogus": "X"}}}
        self.addCleanup(setattr, main, "_title_defaults", td)
        p = main.Plugin()
        steam = asyncio.run(p.get_game_controllers("PPSA07631"))["profiles"][0]
        self.assertEqual((steam["kind"], steam["game"], steam["every"], steam["shipped"], steam["values"]),
                         ("steam", {"LeftTrigger": "L2@128"}, {"LeftPaddle1": "Cross"}, {"LeftPaddle1": "L2"},
                          {"vibration": "30"}))
        self.assertTrue(asyncio.run(p.set_game_mapping("PPSA07631", "steam", "LeftPaddle1", "Disabled"))["ok"])
        self.assertTrue(asyncio.run(p.set_game_mapping("PPSA07631", "steam", "RightTrigger", "R2@64"))["ok"])
        self.assertTrue(asyncio.run(p.set_game_mapping("PPSA07631", "steam", "Misc1", "GyroToggle"))["ok"])
        self.assertTrue(asyncio.run(p.set_game_mapping("PPSA07631", "steam", "Misc1", None))["ok"])
        for bad in (("PPSA07631", "steam", "Bogus", "L2"), ("PPSA07631", "steam", "South", "L2@256"),
                    ("PPSA07631", "steam", "South", "rm -rf"), ("../x", "steam", "South", "L2"),
                    ("PPSA07631", "steam", None, "L2")):
            self.assertFalse(asyncio.run(p.set_game_mapping(*bad))["ok"], bad)
        with open(path) as f:
            text = f.read()
        self.assertIn("PPSA07631.map.LeftPaddle1=Disabled", text)
        self.assertIn("PPSA00002.map.South=Circle", text)  # another game's line stays
        self.assertTrue(asyncio.run(p.set_game_mapping("PPSA07631", "steam", None, None))["ok"])  # reset
        with open(path) as f:
            self.assertEqual(f.read(), "# header\nvibration=30\nmap.LeftPaddle1=Cross\nPPSA00002.map.South=Circle\n")
        # All games: "map.<source>=", its own reset leaves the game lines alone.
        self.assertTrue(asyncio.run(p.set_game_mapping("", "steam", "South", "Cross"))["ok"])
        self.assertTrue(asyncio.run(p.set_game_mapping("", "steam", None, None))["ok"])
        with open(path) as f:
            self.assertEqual(f.read(), "# header\nvibration=30\nPPSA00002.map.South=Circle\n")
        self.assertFalse(asyncio.run(p.get_game_controllers("PPSA07631"))["game_strengths"])
        self.running = True
        self.assertFalse(asyncio.run(p.set_game_mapping("PPSA07631", "steam", "South", "L2"))["ok"])

    def test_game_strengths(self):
        path = os.path.join(main.PAD_DIR, "dualsense")
        with open(path, "w") as f:
            f.write("vibration=50\nPPSA00002.vibration=10\nPPSA07631.map.South=Circle\n")
        emu = os.path.join(main.PAD_DIR, "kyty_emulator")
        with open(emu, "wb") as f:
            f.write(b"\0" * 100 + b"old build\0")
        saved = main._emulator
        main._emulator = lambda: emu
        self.addCleanup(setattr, main, "_emulator", saved)
        p = main.Plugin()
        r = asyncio.run(p.get_game_controllers("PPSA07631"))
        self.assertFalse(r["game_strengths"])
        self.assertFalse(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "vibration", "30"))["ok"])  # old Kyty
        with open(emu, "ab") as f:
            f.write(b"pad: %s: " + main.PAD_GAME_STRENGTHS + b" %s: %d line(s)\n\0")
        os.utime(emu, ns=(1, 2))  # another size and time: read again
        r = asyncio.run(p.get_game_controllers("PPSA07631"))
        self.assertTrue(r["game_strengths"])
        self.assertTrue(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "vibration", "30"))["ok"])
        self.assertTrue(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "trigger_effects", "0"))["ok"])
        self.assertFalse(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "speaker_volume", "201"))["ok"])
        self.assertFalse(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "map.South", "1"))["ok"])
        ds = next(x for x in asyncio.run(p.get_game_controllers("PPSA07631"))["profiles"] if x["kind"] == "dualsense")
        self.assertEqual((ds["values"], ds["game_values"], ds["game"]),
                         ({"vibration": "50"}, {"vibration": "30", "trigger_effects": "0"}, {"South": "Circle"}))
        self.assertTrue(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "vibration", None))["ok"])
        with open(path) as f:
            self.assertEqual(f.read(), "vibration=50\nPPSA00002.vibration=10\nPPSA07631.map.South=Circle\n"
                                       "PPSA07631.trigger_effects=0\n")
        self.running = True
        self.assertFalse(asyncio.run(p.set_game_strength("PPSA07631", "dualsense", "vibration", "5"))["ok"])
