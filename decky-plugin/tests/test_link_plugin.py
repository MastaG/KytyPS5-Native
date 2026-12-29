"""What the Decky plugin's backend (main.py) makes of KytyLink's service, with a made-up systemctl, a made-up Kyty and a made-up socket "control".

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import json
import os
import pwd
import shutil
import socket
import threading
import time
import unittest

from test_link_service import Case
from test_trophies import TMP, main


class Control:
    """The service's end of the socket: it answers "list" and others, and keeps those who say "watch"."""

    def __init__(self, folder):
        os.makedirs(folder, mode=0o700, exist_ok=True)
        self.path = os.path.join(folder, "control")
        self.asked, self.watchers, self.rest, self.lost = [], [], "new allowed\n", threading.Event()
        self.answers = {}
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.socket.bind(self.path)
        self.socket.listen(8)
        threading.Thread(target=self.serve, daemon=True).start()

    def text(self, rest=None):
        return ("KytyLink 1\n%send\n" % (self.rest if rest is None else rest)).encode()

    def serve(self):
        while True:
            try:
                s, _ = self.socket.accept()
            except OSError:
                return
            question = s.recv(1000).decode()
            if not question:
                s.close()
                continue
            self.asked.append(question)
            s.send(self.text(self.answers.get(question)))
            if question != "watch" or question in self.answers:
                s.close()
                continue
            self.watchers.append(s)
            threading.Thread(target=self.wait, args=(s,), daemon=True).start()

    def wait(self, s):
        try:
            s.recv(10)
        except OSError:
            pass
        if s in self.watchers:
            self.watchers.remove(s)
        s.close()
        self.lost.set()

    def say(self, rest):
        self.rest = rest
        for s in list(self.watchers):
            s.send(self.text())

    def end(self):
        self.socket.close()
        os.remove(self.path)
        for s in list(self.watchers):
            s.shutdown(socket.SHUT_RDWR)


class Plugin(Case):
    def setUp(self):
        super().setUp()
        saved = {n: getattr(main, n) for n in ("_ids", "_kyty", "_user_env", "HOME", "CONFIG_DIR", "KYTYLINK", "LINK_DIR", "LINK_UNIT", "LINK_TITLES",
                                               "LINK_ANSWERS_S", "LINK_LOOKS_S", "PROC", "SETTINGS", "_load")}
        self.addCleanup(lambda: [setattr(main, n, v) for n, v in saved.items()])
        main._ids = lambda: (os.getuid(), os.getgid())
        main._kyty = lambda: {"source": "plugin", "dir": self.kyty, "emulator": os.path.join(self.kyty, "kyty_emulator")}
        main._user_env = lambda: self.env
        main.HOME, main.CONFIG_DIR, main.KYTYLINK = self.home, self.config, os.path.join(self.config, "kytylink")
        main.LINK_DIR, main.LINK_UNIT, main.LINK_TITLES = self.folder, self.unit, self.titles_file
        main.LINK_ANSWERS_S, main.LINK_LOOKS_S = 0.5, 0.1
        main.SETTINGS = os.path.join(self.dir, "settings.json")
        main.PROC = os.path.join(self.dir, "proc")
        os.makedirs(main.PROC)
        self.settings(games_dir=self.games)
        self.plugin = main.Plugin()

    def settings(self, **s):
        with open(main.SETTINGS, "w") as f:
            json.dump(s, f)

    def control(self):
        c = Control(self.folder)
        self.addCleanup(lambda: os.path.exists(c.path) and c.end())
        return c

    def process(self, pid, *words):
        self.put(os.path.join(main.PROC, str(pid), "comm"), "kyty_emulator\n")
        self.put(os.path.join(main.PROC, str(pid), "cmdline"), "".join(w + "\0" for w in ("/k/kyty_emulator", *words)))

    def test_the_switch_brings_the_service(self):
        self.game("MADE00001")
        self.settings(games_dir=self.games, games={"MADE00001": {"appid": 5, "keep_steam": True}})
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": False, "log": "Service not running"})  # nobody answers
        self.assertTrue(main._kytylink_on())
        self.control()
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": True})
        self.assertEqual(self.titles()[0]["options"], ["--keep-steam"])
        self.assertEqual(set(self.ON) - set(self.files()), set())
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(False)), {"ok": True})
        self.assertEqual(self.files(), [".config/KytyPS5-Native/kytylink.d/control"])
        self.put(os.path.join(self.bin, "broken"), "")
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": False, "log": "Service: Failed to connect to bus: No medium found"})

    def test_a_kyty_without_the_service(self):
        """The switch alone, as before; and one that is put back removes the unit of the newer one."""
        self.control()
        asyncio.run(self.plugin.set_kytylink(True))
        os.remove(self.script)
        self.assertIsNone(main._link_script())
        self.asked()
        main._link_renew()
        self.assertEqual(self.asked(), ["--user disable --now kytylink.service", "--user daemon-reload"])
        self.assertEqual(self.files(), [self.ON[0], ".config/KytyPS5-Native/kytylink.d/control"])
        asyncio.run(self.plugin.set_kytylink(False))
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": True})
        self.assertEqual(self.asked(), [])

    def test_the_list_follows(self):
        """Looked at when Decky starts, and written again when there is something to write; not beside a game."""
        self.control()
        runs, real = [], main._link_run
        main._link_run = lambda script, word, *more: runs.append(word) or real(script, word, *more)
        self.addCleanup(setattr, main, "_link_run", real)

        async def until(what):
            for _ in range(200):
                if what():
                    return
                await asyncio.sleep(0.05)
            self.fail("not within ten seconds")

        async def go():
            keep = asyncio.create_task(self.plugin._link_keep())
            await asyncio.sleep(0.5)
            self.assertEqual(runs, [])  # KytyLink is off: nothing runs
            self.put(os.path.join(self.bin, "broken"), "")  # Decky is there before the player's systemd
            self.put(main.KYTYLINK, "network\n")  # on since before there was a service
            await until(lambda: len(runs) > 2)
            await until(lambda: not os.path.exists(self.unit))
            os.remove(os.path.join(self.bin, "broken"))
            await until(lambda: os.path.exists(self.unit) and os.path.exists(self.titles_file))
            await asyncio.sleep(0.7)
            settled = len(runs)
            await asyncio.sleep(0.7)
            self.assertEqual(len(runs), settled)
            self.game("MADE00001")
            await until(lambda: len(self.titles()) == 1)
            self.settings(games_dir=self.games, games={"MADE00001": {"appid": 5, "keep_steam": False}})
            await until(lambda: self.titles()[0].get("steam"))
            self.process(7, "--game", "x")
            self.game("MADE00002")
            await asyncio.sleep(0.5)
            self.assertEqual(len(self.titles()), 1)
            shutil.rmtree(os.path.join(main.PROC, "7"))
            await until(lambda: len(self.titles()) == 2)
            await asyncio.sleep(1)
            os.remove(self.unit)  # by somebody else
            await until(lambda: os.path.exists(self.unit))
            os.remove(main.KYTYLINK)
            await until(lambda: self.files() == [".config/KytyPS5-Native/kytylink.d/control"])
            keep.cancel()
        asyncio.run(go())

    def test_the_service_is_no_game(self):
        self.assertFalse(main._game_running())
        self.process(5, "--link-service")
        self.process(6, "--supports-vr", "/x")
        self.assertFalse(main._game_running())
        self.process(30, "--game", "/x")
        self.process(9, "/x")
        self.assertEqual(main._game_pids(), [9, 30])
        self.put(os.path.join(main.PROC, "9", "comm"), "other\n")
        self.assertEqual(main._game_pids(), [30])

    @unittest.skipUnless(os.geteuid() == 0, "needs root, as Decky has it")
    def test_root_writes_nothing(self):
        """All of it is the player's, and nothing was root's for a moment: a folder that root alone could write in stays empty."""
        who = pwd.getpwnam("nobody")
        saved = main.USER
        self.addCleanup(setattr, main, "USER", saved)
        main.USER, main._ids = "nobody", lambda: (who.pw_uid, who.pw_gid)
        self.game("MADE00001")
        for d, folders, names in os.walk(self.dir):
            for path in (d, *(os.path.join(d, n) for n in names)):
                os.chown(path, who.pw_uid, who.pw_gid)
        os.chmod(TMP, 0o755)
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True))["log"], "Service not running")
        self.assertEqual(self.files(), self.ON)
        for d, folders, names in os.walk(self.home):
            for path in (d, *(os.path.join(d, n) for n in names)):
                self.assertEqual(os.lstat(path).st_uid, who.pw_uid, path)
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(False)), {"ok": True})
        self.assertEqual(self.files(), [])
        os.chown(self.config, 0, 0)
        os.chmod(self.config, 0o755)
        self.assertFalse(asyncio.run(self.plugin.set_kytylink(True))["ok"])
        self.assertEqual(self.files(), [])


if __name__ == "__main__":
    unittest.main()
