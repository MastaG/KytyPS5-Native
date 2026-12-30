"""HLX DLSS's set-up from the Decky plugin's backend (main.py, gaps.md G65): the shared progress file, which run counts
as running (its pid file), what starts it (as the user, nice 19, its own session; never during a game) and what Cancel
stops. No set-up is
run: stand-ins for Popen, the script and kill.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

from test_trophies import main


class HlxDlss(unittest.TestCase):
    def setUp(self):
        self.ids, self.script, self.game = main._ids, main._hlx_dlss_script, main._game_running
        main._ids = lambda: (os.getuid(), os.getgid())
        main._game_running = lambda: False
        self.tmp = tempfile.mkdtemp()
        self.fake = os.path.join(self.tmp, "kytyps5-setup-helix-dlss.sh")
        with open(self.fake, "w") as f:
            f.write("#!/bin/sh\nexit 0\n")
        os.chmod(self.fake, 0o755)
        main._hlx_dlss_script = lambda: self.fake
        for p in (main.HLX_DLSS_STATUS, main.HLX_DLSS_STATUS + ".pid", main.HLX_DLSS_DLL, main.HLX_DLSS_HELPER):
            if os.path.exists(p):
                os.remove(p)
        os.makedirs(os.path.dirname(main.HLX_DLSS_HELPER), exist_ok=True)
        open(main.HLX_DLSS_HELPER, "w").close()

    def tearDown(self):
        main._ids, main._hlx_dlss_script, main._game_running = self.ids, self.script, self.game
        shutil.rmtree(self.tmp, ignore_errors=True)
        shutil.rmtree(os.path.join(main.SHARE, "hlx"), ignore_errors=True)
        for p in (main.HLX_DLSS_STATUS, main.HLX_DLSS_STATUS + ".pid", main.HLX_DLSS_START_STATUS, main.HLX_DLSS_START_STATUS + ".pid"):
            if os.path.exists(p):
                os.remove(p)

    def write(self, text):
        os.makedirs(os.path.dirname(main.HLX_DLSS_STATUS), exist_ok=True)
        with open(main.HLX_DLSS_STATUS, "w") as f:
            f.write(text)

    def test_parse(self):
        p = main._hlx_dlss_parse("title=x\nstate=running\npercent=28\ntext=shaders 6/389\nnote=y\n")
        self.assertEqual(p, {"job": "running", "percent": 28, "text": "shaders 6/389", "left": ""})
        self.assertEqual(main._hlx_dlss_parse("state=running\nleft=about 4 minutes left\n")["left"], "about 4 minutes left")
        self.assertEqual(main._hlx_dlss_parse("state=running\r\npercent=-1\r\n")["percent"], -1)
        self.assertEqual(main._hlx_dlss_parse("state=running\npercent=250\n")["percent"], -1)
        self.assertEqual(main._hlx_dlss_parse("state=what\n")["job"], "")
        self.assertEqual(main._hlx_dlss_parse("")["job"], "")
        self.assertEqual(main._hlx_dlss_parse("text=a=b\nstate=failed\n"), {"job": "failed", "percent": -1, "text": "a=b", "left": ""})

    def test_running_without_a_live_set_up_is_stopped(self):
        self.write("state=running\npercent=40\ntext=shaders 9/389\n")
        s = main._hlx_dlss_status()
        self.assertEqual((s["job"], s["running"]), ("stopped", False))
        with open(main.HLX_DLSS_STATUS + ".pid", "w") as f:
            f.write("%d\n" % os.getpid())  # (a live pid, but not the set-up's)
        self.assertEqual(main._hlx_dlss_status()["job"], "stopped")

    def test_a_live_set_up_counts_from_its_pid_file(self):
        p = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)", "kytyps5-setup-helix-dlss"])
        try:
            with open(main.HLX_DLSS_STATUS + ".pid", "w") as f:
                f.write("%d\n" % p.pid)
            self.write("state=running\npercent=40\ntext=shaders 9/389\n")
            s = main._hlx_dlss_status()
            self.assertEqual((s["job"], s["running"], s["percent"]), ("running", True, 40))
            self.assertFalse(main._hlx_dlss_start(popen=lambda *a, **k: self.fail("started twice"))["ok"])
        finally:
            p.kill()
            p.wait()

    def test_old_results_are_not_shown(self):
        self.write("state=failed\ntext=Could not set up HLX DLSS: no internet connection?\n")
        self.assertEqual(main._hlx_dlss_status()["job"], "failed")
        old = time.time() - 25 * 3600
        os.utime(main.HLX_DLSS_STATUS, (old, old))
        self.assertEqual(main._hlx_dlss_status()["job"], "")

    def test_not_available_before_hlx_is_set_up(self):
        os.remove(main.HLX_DLSS_HELPER)
        s = main._hlx_dlss_status()
        self.assertFalse(s["available"])
        r = main._hlx_dlss_start(popen=lambda *a, **k: self.fail("started"))
        self.assertFalse(r["ok"])
        self.assertIn("first game start", r["log"])

    def test_not_while_a_game_runs(self):
        main._game_running = lambda: True
        s = main._hlx_dlss_status()
        self.assertTrue(s["available"] and s["game_running"])
        r = main._hlx_dlss_start(popen=lambda *a, **k: self.fail("started during a game"))
        self.assertFalse(r["ok"])
        self.assertIn("close it first", r["log"])

    def test_how_long_it_takes_comes_from_the_set_ups_clock(self):
        clock = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools/kytyps5-native/kytyps5-setup-progress.py")
        self.assertEqual(main._hlx_dlss_status()["takes"], "")  # (none beside this script)
        shutil.copy(clock, os.path.join(self.tmp, "kytyps5-setup-progress.py"))
        self.assertEqual(main._hlx_dlss_status()["takes"], "about 5 minutes")
        with open(os.path.join(main.SHARE, "hlx/dlss-setup-times"), "w") as f:
            f.write("shaders 1100\n")
        self.assertEqual(main._hlx_dlss_status()["takes"], "about 20 minutes")

    def test_start_runs_the_script_as_the_user(self):
        calls = []
        r = main._hlx_dlss_start(popen=lambda argv, **kw: calls.append((argv, kw)))
        self.assertTrue(r["ok"])
        argv, kw = calls[0]
        self.assertEqual(argv, ["nice", "-n", "19", self.fake, "--auto", "--status", main.HLX_DLSS_STATUS])
        self.assertEqual((kw["user"], kw["group"], kw["extra_groups"], kw["start_new_session"]), (os.getuid(), os.getgid(), [], True))
        self.assertEqual(kw["env"]["HOME"], main.HOME)
        self.assertNotIn("LD_PRELOAD", kw["env"])
        self.assertEqual(main._hlx_dlss_parse(main._read(main.HLX_DLSS_STATUS))["job"], "running")

    def cancel(self, code, patience):
        """Cancel against a stand-in for the script that runs `code`; the job's words, and whether its helper is left."""
        self.assertFalse(main._hlx_dlss_cancel()["ok"])
        code = "import os, signal, subprocess, sys, time\nh = subprocess.Popen(['sleep', '30'])\nprint(h.pid, flush=True)\n" + code
        p = subprocess.Popen([sys.executable, "-c", code, "kytyps5-setup-helix-dlss", main.HLX_DLSS_STATUS], start_new_session=True,
                             stdout=subprocess.PIPE, text=True)
        try:
            helper = int(p.stdout.readline())
            self.write("state=running\npercent=40\ntext=shaders 9/389\n")
            with open(main.HLX_DLSS_STATUS + ".pid", "w") as f:
                f.write("%d\n" % p.pid)
            time.sleep(0.3)
            self.assertTrue(main._hlx_dlss_cancel(patience=patience)["ok"])
            p.wait(10)
        finally:
            p.kill()
            p.wait()
            p.stdout.close()
        for _ in range(50):
            if main._hlx_dlss_parse(main._read(main.HLX_DLSS_STATUS))["job"] == "cancelled":
                break
            time.sleep(0.1)
        time.sleep(0.1)
        try:
            with open("/proc/%d/stat" % helper) as f:
                left = f.read().rpartition(")")[2].split()[0] != "Z"
        except OSError:
            left = False
        return main._hlx_dlss_parse(main._read(main.HLX_DLSS_STATUS)), left

    def test_the_set_up_before_a_games_start_is_shown_and_stopped_here_too(self):
        p = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)", "kytyps5-setup-helix-dlss"], start_new_session=True)
        try:
            with open(main.HLX_DLSS_START_STATUS, "w") as f:
                f.write("state=running\npercent=12\ntext=shaders 40/389\nleft=about 4 minutes left\n")
            with open(main.HLX_DLSS_START_STATUS + ".pid", "w") as f:
                f.write("%d\n" % p.pid)
            time.sleep(0.3)
            s = main._hlx_dlss_status()
            self.assertEqual((s["running"], s["percent"], s["left"]), (True, 12, "about 4 minutes left"))
            self.assertFalse(main._hlx_dlss_start()["ok"])
            sent, own = [], main._read(main.HLX_DLSS_STATUS)
            self.assertTrue(main._hlx_dlss_cancel(kill=lambda pid, sig: sent.append((pid, sig)), patience=0)["ok"])
            time.sleep(0.3)
            self.assertEqual(sent, [(p.pid, signal.SIGTERM)])  # (its own words are the run script's matter)
            self.assertEqual(main._read(main.HLX_DLSS_STATUS), own)
        finally:
            p.kill()
            p.wait()
        self.assertFalse(main._hlx_dlss_status()["running"])

    def test_choosing_it_keeps_what_ran_before(self):
        menus, main.MENU_DIR = main.MENU_DIR, os.path.join(self.tmp, "menu")
        self.addCleanup(setattr, main, "MENU_DIR", menus)
        os.makedirs(main.MENU_DIR)
        p, menu = main.Plugin(), os.path.join(main.MENU_DIR, "PPSA00001")
        choose = lambda v: self.assertTrue(asyncio.run(p.set_image_option("PPSA00001", "KYTY_UPSCALER", v))["ok"])
        choose("hlx_fsr4")
        choose("hlx_dlss_e")
        self.assertEqual(main._keys_read(menu), {"KYTY_UPSCALER": "hlx_dlss_e", "KYTY_UPSCALER_BEFORE": "hlx_fsr4"})
        choose("hlx_dlss_e")
        self.assertEqual(main._keys_read(menu)["KYTY_UPSCALER_BEFORE"], "hlx_fsr4")
        choose("game")
        self.assertEqual(main._keys_read(menu), {"KYTY_UPSCALER": "game"})

    def test_cancel_leaves_the_words_to_the_script(self):
        said, left = self.cancel("def stop(*a):\n    h.kill(); h.wait()\n    open(sys.argv[2], 'w').write('state=cancelled\\ntext=its own\\n')\n"
                                 "    sys.exit(3)\nsignal.signal(signal.SIGTERM, stop)\ntime.sleep(30)\n", 15)
        self.assertEqual((said["job"], said["text"], left), ("cancelled", "its own", False))

    def test_cancel_ends_a_script_that_dies_alone_or_does_not_answer(self):
        for code in ("time.sleep(30)", "signal.signal(signal.SIGTERM, signal.SIG_IGN)\ntime.sleep(30)"):
            said, left = self.cancel(code, 1)
            self.assertEqual((said["job"], said["text"], left), ("cancelled", "Stopped. It is tried again at the next game start.", False))


if __name__ == "__main__":
    unittest.main()
