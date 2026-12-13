"""Per-game launch settings of the Decky plugin's backend (main.py): the files the launch wrapper reads.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import json
import os
import tempfile
import unittest

from test_trophies import TMP, main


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
        self.put("env/PPSA00001", "KYTY_FLIP_RATE=0 # mine\n")
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["upscaler"], s["flip_rate"], s["env_sets"]), ("game", "title", {"KYTY_FLIP_RATE": "0"}))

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
        self.assertEqual((s["postfx_supported"], s["postfx"], s["postfx_env"], s["postfx_lut"]),
                         (True, {"KYTY_POSTFX_SHARPEN": "40", "KYTY_POSTFX_VIBRANCE": "-30", "KYTY_POSTFX_LUT_MIX": "100"},
                          {"KYTY_POSTFX_GAMMA": "120"}, True))
        self.assertTrue(ok("KYTY_POSTFX_SHARPEN", 0))  # back to neutral: line removed
        self.assertNotIn("KYTY_POSTFX_SHARPEN", main._keys_read(menu))
        main._game_running = lambda: True
        self.assertFalse(ok("KYTY_POSTFX_SHARPEN", 50))
        main._game_running = lambda: False
        self.assertTrue(ok(None, None))  # reset
        with open(menu) as f:
            self.assertEqual(f.read(), "KYTY_UPSCALER=fsr4\n# kept\n")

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
                          k("PPSA00003", "01.000.000"), k("PPSA00004", "01.000.000"), k("PPSA26344", "x"),
                          k("PPSA09999", "01.000.000")), ("TAA", "", "FSR3", "", "", "FSR3", ""))
        self.assertEqual(main._launch_settings("PPSA00002", "01.000.000")["upscaler_game_kind"], "FSR3")
        # The env file's profile in the config wins; one outside it is not read.
        os.makedirs(os.path.join(self.root, "upscaler-profiles"))
        self.put("upscaler-profiles/mine.json", {"runtime": {"adapter": "taa_paths_v1"}})
        self.put("env/PPSA00002", "KYTY_UPSCALER_PROFILE=" + os.path.join(self.root, "upscaler-profiles/mine.json") + "\n")
        self.assertEqual(k("PPSA00002", "01.000.000"), "TAA")
        self.put("env/PPSA00002", "KYTY_UPSCALER_PROFILE=/etc/passwd\n")
        self.assertEqual(k("PPSA00002", "01.000.000"), "FSR3")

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
        # With the profile's final composite (GTA VI): HLX output sizes only with a wrapper that sizes them there.
        gp = {"schema": "kyty-upscaler-profile", "game": {"title_id": "PPSA00001", "version": "01.002.001"},
              "runtime": {"adapter": "taa_static_v1", "taa": {"startup_render_presets": {"patch": "P-render-<preset>.json"},
                                                              "upscale_composite": {"shader_hash": "ff9ad6962ce37a33"}}}}
        self.put("kyty/title-profiles/P-01.json", gp)
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["outputs_hlx"], [])
        self.put("kyty/kytyps5-run.sh", six + "export('KYTY_MENU_OUTPUT_HLX', '1800,1440')\nhlx_comp = bool(x)\n")
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["outputs_hlx"], ["1800", "1440"])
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
        # title-defaults' "resolution" wins; output_game keeps 1080 only.
        self.put("kyty/title-defaults/PPSA00001.json", {"resolution": {"presets": ["quality", "performance", "native"],
                                                                       "output_game": [2160, 1080]}})
        s = main._launch_settings("PPSA00001", "01.002.001")
        self.assertEqual((s["presets"], s["outputs_game"]), (["quality", "performance"], ["1080"]))
        # No profile, no title-defaults: no render row, the output row with nothing beyond 4K.
        s = main._launch_settings("PPSA00002", "01.000.000")
        self.assertEqual((s["preset_supported"], s["presets"], s["output_supported"], s["outputs_hlx"], s["outputs_game"]),
                         (False, [], True, [], []))
        # Ghost of Yotei: its own scaling and every preset, HLX outputs without a profile file.
        s = main._launch_settings("PPSA26344", "01.000.000")
        self.assertEqual((s["presets"][:2], len(s["presets"]), s["outputs_hlx"]), (["dynamic", "dlaa"], 7, ["1800", "1440"]))
        ids, main._ids = main._ids, lambda: (os.getuid(), os.getgid())
        self.addCleanup(setattr, main, "_ids", ids)
        p = main.Plugin()
        self.assertTrue(asyncio.run(p.set_upscale_output("PPSA00001", "1440"))["ok"])
        self.assertTrue(asyncio.run(p.set_upscale_preset("PPSA26344", "dynamic"))["ok"])
        self.assertFalse(asyncio.run(p.set_upscale_output("PPSA00001", "2160"))["ok"])
        self.assertFalse(asyncio.run(p.set_upscale_output("PPSA00001", "720"))["ok"])
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["output"], "1440")
        self.assertEqual(main._launch_settings("PPSA26344", "01.000.000")["preset"], "dynamic")
        self.assertTrue(asyncio.run(p.set_upscale_output("PPSA00001", "default"))["ok"])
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
        self.assertFalse(asyncio.run(p.set_upscaler("PPSA00001", "fsr3"))["ok"])  # older Kyty
        with open(emu, "ab") as f:
            f.write(b"fsr3_context\0")
        os.utime(emu, ns=(1, 2))
        self.put("kyty/kytyps5-run.sh", "if k in ('KYTY_UPSCALER', 'KYTY_FRAMEGEN', 'KYTY_FLIP_RATE', 'KYTY_UPSCALE_PRESET', 'KYTY_UPSCALER_SHARPNESS')")
        self.assertTrue(asyncio.run(p.set_upscaler("PPSA00001", "fsr3"))["ok"])
        self.assertTrue(asyncio.run(p.set_upscaler_sharpness("PPSA00001", "0.3"))["ok"])
        for bad in ("1.5", "0.35", "on"):
            self.assertFalse(asyncio.run(p.set_upscaler_sharpness("PPSA00001", bad))["ok"], bad)
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["fsr3_supported"], s["sharpness_supported"], s["upscaler"], s["sharpness"]), (True, True, "fsr3", "0.3"))
        self.put("menu/PPSA00001", "KYTY_UPSCALER_SHARPNESS=1.5\n")
        self.assertEqual(main._launch_settings("PPSA00001", "")["sharpness"], "default")
        self.assertEqual((main.SHARPNESS[0], main.SHARPNESS[1], main.SHARPNESS[-1]), ("off", "0.0", "1.0"))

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
        self.assertFalse(asyncio.run(p.set_upscaler("PPSA00001", "hlx_fsr4_full"))["ok"])  # older Kyty and wrapper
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
        self.assertTrue(asyncio.run(p.set_upscaler("PPSA00001", "hlx_fsr4_full"))["ok"])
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
        # GTA VI 01.002.001 with its live render scale on (title defaults): the "gta" backend; not with an older Kyty
        # or wrapper, nor with KYTY_LIVE_RENDER_SCALE=0 in the env file, nor for another version or title.
        self.put("kyty/title-defaults/PPSA38500.json", {"env": {"KYTY_LIVE_RENDER_SCALE": "menu"}})
        s = main._launch_settings("PPSA38500", "01.002.001")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr"]), ("gta", False, "default"))
        with open(emu, "wb") as f:
            f.write(b"\0" + main.RENDER_RES_MARK + b"%s: %s\0")
        self.assertFalse(main._launch_settings("PPSA38500", "01.002.001")["rr_supported"])  # older wrapper
        self.put("kyty/kytyps5-run.sh", "'KYTY_UPSCALER_SHARPNESS', 'KYTY_HLX_BACKEND', 'KYTY_RENDER_RESOLUTION')\n")
        s = main._launch_settings("PPSA38500", "01.002.001")
        self.assertEqual((s["rr_supported"], s["rr_scales"][0], s["rr_scales"][-1], s["rr_heights"], s["rr_ps5"], s["rr_drs"]),
                         (True, 100, 50, [1440, 1296, 1080, 720], 1440, False))
        self.assertEqual(main._launch_settings("PPSA38500", "01.003.000")["rr_backend"], "")
        self.put("env/PPSA38500", "KYTY_LIVE_RENDER_SCALE=0\n")
        self.assertEqual(main._launch_settings("PPSA38500", "01.002.001")["rr_backend"], "")
        os.remove(os.path.join(self.root, "env/PPSA38500"))
        self.assertEqual(main._launch_settings("PPSA00001", "01.002.001")["rr_backend"], "")
        # Ghost of Yotei 02.002.000: the "table" backend, every height, an upper limit, its title-default preset.
        self.put("kyty/title-defaults/PPSA26344.json", {"upscale_preset": "quality"})
        s = main._launch_settings("PPSA26344", "02.002.000")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr_heights"][0], s["rr_ps5"], s["rr_drs"], s["rr_default"]),
                         ("table", True, 2160, 0, True, "quality"))
        self.assertEqual(main._launch_settings("PPSA26344", "02.001.000")["rr_backend"], "")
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
        self.put("env/PPSA26344", "KYTY_RENDER_RESOLUTION=fixed:1080\n")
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
        self.assertEqual((s["rr_supported"], s["rr_scales"][0], s["rr_heights"], s["rr_ps5"], s["rr_drs"]),
                         (True, 150, [2160, 1800, 1656, 1440, 1296, 1080, 720], 1440, False))
        for v in ("fixed:1800", "scale:115", "game"):
            self.assertTrue(run(p.set_render_resolution("PPSA01341", v))["ok"], v)
            self.assertEqual(main._launch_settings("PPSA01341", "01.007.000")["rr"], v)
        self.assertEqual(main._launch_settings("PPSA01341", "01.006.000")["rr_backend"], "")
        self.put("env/PPSA01341", "KYTY_RENDER_MODE_TABLE=0\n")
        self.assertEqual(main._launch_settings("PPSA01341", "01.007.000")["rr_backend"], "")
        # GT7 01.710.000: the same backend; scale up to 100, its own 2160.
        s = main._launch_settings("PPSA01317", "01.710.000")
        self.assertEqual((s["rr_backend"], s["rr_supported"], s["rr_scales"][0], s["rr_ps5"], s["rr_drs"]), ("mode", True, 100, 2160, False))
        # Saros 01.005.002: "bounds", live, upper limits; only with a Kyty that has it.
        s = main._launch_settings("PPSA07631", "01.005.002")
        self.assertEqual((s["rr_backend"], s["rr_supported"]), ("bounds", False))
        # Astro Bot 01.019.000: "tier", Fixed only (no scales), its tiers; 1368 is a valid value.
        with open(emu, "wb") as f:
            f.write(b"\0" + main.RENDER_RES_MARK + b"%s\0" + main.RENDER_RES_BOUNDS_MARK + b", cvars\0" + main.RENDER_RES_TIER_MARK + b", x\0")
        s = main._launch_settings("PPSA07631", "01.005.002")
        self.assertEqual((s["rr_supported"], s["rr_scales"][0], s["rr_ps5"], s["rr_drs"]), (True, 150, 1296, True))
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

    def test_native_rt(self):
        self.assertFalse(main._launch_settings("PPSA00001", "")["rt_available"])
        self.put("kyty/title-defaults/PPSA00001.json", {"nativeRt": "1"})
        s = main._launch_settings("PPSA00001", "")
        self.assertEqual((s["rt_available"], s["rt"]), (True, True))
        self.put("env/PPSA00001", "KYTY_NATIVE_RT=0\n")
        self.assertFalse(main._launch_settings("PPSA00001", "")["rt"])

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

    def test_ghost_built_in(self):
        self.assertTrue(main._launch_settings("PPSA26344", "02.002.000")["upscaler_supported"])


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
            self.assertEqual(f["supports"], {"hlx_vulkan": False, "live_render_scale": False, "amm_winmap": False, "dmem_winmap": False, "status_shm": False, "upscaler_fit": False, "hlx_skip_guard": False, "hlx_skip_retry": False, "oom_adj": False})  # no helper or Kyty in the test's folder
            helper = os.path.join(self.root, "hlx-helper.so")
            with open(helper, "wb") as fh:
                fh.write(b"\0" * 100 + main.HLX_VULKAN_MARK + b" (HelixSR)\0")
            saved_helper, main.HLX_HELPER = main.HLX_HELPER, helper
            try:
                self.assertEqual(main._flags("")["supports"], {"hlx_vulkan": True, "live_render_scale": False, "amm_winmap": False, "dmem_winmap": False, "status_shm": False, "upscaler_fit": False, "hlx_skip_guard": False, "hlx_skip_retry": False, "oom_adj": False})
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
            emu_fit = os.path.join(self.root, "kyty_emulator_upscaler_fit")
            with open(emu_fit, "wb") as fh:
                fh.write(b"\0" * 100 + main.UPSCALER_FIT_MARK + b"\0")
            main._emulator = lambda: emu_fit
            try:
                self.assertTrue(main._flags("")["supports"]["upscaler_fit"])
                self.assertFalse(main._flags("")["supports"]["status_shm"])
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
            for args in (("", "KYTYPS5_SWAP", "1"), ("PPSA00001", "KYTYPS5_LOG", "0"), ("", "KYTYPS5_OOM_ADJX", "1")):
                self.assertFalse(run(p.set_flag(*args))["ok"], args)
            os.makedirs(os.path.join(self.root, "kyty"), exist_ok=True)
            self.put("kyty/kytyps5-run.sh", "open(os.path.join(config, 'env-default'))\n")
            self.assertTrue(main._flags("")["global_supported"])
            self.assertFalse(main._flags("")["supports"]["oom_adj"])
            self.put("kyty/kytyps5-run.sh", "oom_adj() {\n\tlocal want=${KYTYPS5_OOM_ADJ:-}\n}\n")
            self.assertTrue(main._flags("")["supports"]["oom_adj"])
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
        saved = main._load, main._save
        settings = {"games_dir": os.path.join(root, "Games"), "games": {}}
        main._load, main._save = (lambda: settings), (lambda s: None)
        try:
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
        finally:
            main._load, main._save = saved

    def test_set_shortcut_games(self):
        import asyncio
        saved = main._load, main._save
        settings = {}
        main._load, main._save = (lambda: settings), (lambda s: settings.update(s))
        try:
            r = asyncio.run(main.Plugin().set_shortcut_games(
                [{"path": "/a/b/", "appid": 1}, {"path": "/a//b", "appid": 2}, {"path": "rel", "appid": 3},
                 {"path": "/x\0y", "appid": 4}, {"path": "/c", "appid": "5"}, "junk"]))
            self.assertTrue(r["ok"])
            self.assertEqual(settings["shortcut_games"], [{"path": "/a/b", "appid": 1}])
            many = [{"path": "/g%d" % i, "appid": i} for i in range(300)]
            asyncio.run(main.Plugin().set_shortcut_games(many))
            self.assertEqual(len(settings["shortcut_games"]), main.SHORTCUT_GAMES_MAX)
        finally:
            main._load, main._save = saved


class Addons(unittest.TestCase):
    """A first look at a game's add-ons keeps an add-on file the plugin did not write."""
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = main.ADDCONT_DIR, main._load, main._save, main._find_addons, main._addon_key, main._ids
        self.settings = {}
        main.ADDCONT_DIR = self.dir
        main._load, main._save = (lambda: self.settings), (lambda s: None)
        main._find_addons = lambda path: ["GHOST2APP0000000", "GHOST2BASE000000", "GHOST2DLC0000001"]
        main._addon_key = lambda path: "k1"
        main._ids = lambda: (os.getuid(), os.getgid())

    def tearDown(self):
        main.ADDCONT_DIR, main._load, main._save, main._find_addons, main._addon_key, main._ids = self.saved

    def test_hand_file_kept(self):
        path = os.path.join(self.dir, "PPSA26344")
        text = "# Base game only\nGHOST2APP0000000\nGHOST2BASE000000\nMYLABEL000000001=/x\n"
        with open(path, "w") as f:
            f.write(text)
        self.assertEqual(main._addons_scan([{"title_id": "PPSA26344", "path": "/g"}]), 1)
        with open(path) as f:
            self.assertEqual(f.read(), text)
        e = self.settings["addcont"]["PPSA26344"]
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
            "contentId": "EP1004-PPSA38500_00-GRANDTHEFTAUTO00",
            "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": "X"}, "fr-FR": {"titleName": "X"}},
            "ageLevel": {"default": 21, "US": 17},
            "pubtools": {"creationDate": "2026-11-14 03:57:48"},
            "requiredSystemSoftwareVersion": "0x0950000000000000",
        }
        self.assertEqual(
            main._param_facts(param),
            {"content_id": "EP1004-PPSA38500_00-GRANDTHEFTAUTO00", "languages": 2, "age": "21", "created": "2026-11-14", "system": "9.50"},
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
            "_load", "_save", "_pc_helper", "_game_running", "_read")}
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
        self.settings = {}
        main._load = lambda: dict(self.settings)
        main._save = lambda s: self.settings.update(s) or [self.settings.pop(k) for k in set(self.settings) - set(s)]
        main._game_running = lambda: False
        read = self.saved["_read"]
        main._read = lambda p: "boot-1" if p == "/proc/sys/kernel/random/boot_id" else read(p)

    def tearDown(self):
        for k, v in self.saved.items():
            setattr(main, k, v)

    def states(self):
        return {c["key"]: (c["state"], c["fix"]) for c in main._pc_checks()}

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
        self.assertEqual(self.settings["pc_changes"], ["max_map_count", "render", "zswap"])
        self.assertEqual(self.settings["pc_group_boot"], "boot-1")
        self.assertTrue(os.path.exists(main.SYSCTL_CONF) and os.path.exists(main.ZSWAP_CONF))
        self.assertIn(("usermod", "-aG", "render", main.USER), self.calls)
        self.assertTrue(asyncio.run(p.get_pc())["reboot"])  # the group applies to new logins
        r = asyncio.run(p.pc_undo())
        self.assertTrue(r["ok"], r["log"])
        self.assertFalse(os.path.exists(main.SYSCTL_CONF) or os.path.exists(main.ZSWAP_CONF))
        self.assertIn(("gpasswd", "-d", main.USER, "render"), self.calls)
        self.assertEqual(self.settings["pc_changes"], [])

    def test_zswap_file_of_the_appimage_is_kept(self):
        self.put(main.ZSWAP_CONF, "w x - - - - N\n")
        self.member = True
        asyncio.run(main.Plugin().pc_setup())
        self.assertNotIn("zswap", self.settings["pc_changes"])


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
