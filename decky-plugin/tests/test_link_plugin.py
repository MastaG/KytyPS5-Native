"""What the Decky plugin's backend (main.py) makes of KytyLink's service, with a made-up systemctl, a made-up Kyty and a made-up socket "control".

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import fcntl
import json
import os
import pwd
import shutil
import socket
import subprocess
import tempfile
import threading
import time
import unittest
from unittest import mock

from test_link_service import Case, REPO
from test_trophies import TMP, main

A, B = "0a" * 32, "0b" * 32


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
        saved = {n: getattr(main, n) for n in ("_ids", "_kyty", "_user_env", "HOME", "CONFIG_DIR", "KYTYLINK", "LINK_DIR", "LINK_UNIT", "LINK_TITLES", "_link_watch",
                                               "LINK_WAITS_S", "LINK_LEAVES_S", "LINK_ANSWERS_S", "LINK_LOOKS_S", "PROC", "SETTINGS", "_load", "LINK_FIREWALL", "LINK_SEEN")}
        self.addCleanup(lambda: [setattr(main, n, v) for n, v in saved.items()])
        main._ids = lambda: (os.getuid(), os.getgid())
        main._kyty = lambda: {"source": "plugin", "dir": self.kyty, "emulator": os.path.join(self.kyty, "kyty_emulator")}
        main._user_env = lambda: self.env
        main.HOME, main.CONFIG_DIR, main.KYTYLINK = self.home, self.config, os.path.join(self.config, "kytylink")
        main.LINK_STEAM = os.path.join(self.config, "kytylink-steam")
        main.LINK_DIR, main.LINK_UNIT, main.LINK_TITLES = self.folder, self.unit, self.titles_file
        main.LINK_WAITS_S, main.LINK_LEAVES_S, main.LINK_ANSWERS_S, main.LINK_LOOKS_S = 1, 0.3, 0.5, 0.1
        main.SETTINGS = os.path.join(self.dir, "settings.json")
        main.PROC = self.proc
        main.LINK_FIREWALL = os.path.join(self.dir, "firewall.sh")
        self.program(main.LINK_FIREWALL, 'echo "$@" >> "%s/firewall"; [ ! -e "%s/firewall-broken" ]\n' % (self.dir, self.dir))
        self.settings(games_dir=self.games)
        main._link_watch = main._LinkWatch()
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

    def firewall(self):
        try:
            with open(os.path.join(self.dir, "firewall")) as f:
                return f.read().split()
        except FileNotFoundError:
            return []

    def test_the_firewall_follows_the_switch(self):
        self.control()
        for on in (True, False):
            self.assertEqual(asyncio.run(self.plugin.set_kytylink(on)), {"ok": True})
        self.assertEqual(self.firewall(), ["open", "close"])
        self.put(os.path.join(self.dir, "firewall-broken"), "")
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": False, "log": "Firewall: port not opened"})
        self.assertTrue(main._kytylink_on())  # the rest is done
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(False)), {"ok": False, "log": "Firewall: port not closed"})
        self.assertFalse(main._kytylink_on())
        os.remove(os.path.join(self.dir, "firewall-broken"))
        self.program(self.script, "raise SystemExit('no')\n")  # KytyLink stays off: nothing is opened
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": False, "log": "no"})
        self.assertEqual(self.firewall(), ["open", "close"] * 2)
        os.remove(self.script)  # a Kyty without the service: its games listen themselves
        self.assertEqual(asyncio.run(self.plugin.set_kytylink(True)), {"ok": True})
        self.assertEqual(self.firewall(), ["open", "close"] * 2 + ["open"])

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

    def test_the_code_wherever_steam_is(self):
        self.put(main.KYTYLINK, "network\n")
        kyty = self.control()

        async def go():
            ask = self.plugin.link_watch
            first = await ask(0)
            self.assertEqual((first["asks"], first["code"], first["blocked"]), (None, None, False))
            waiting = asyncio.create_task(ask(first["number"]))
            while not kyty.watchers:
                await asyncio.sleep(0.02)
            kyty.say("new allowed\nasks Tablet 9\ncode 012345\n")
            since = time.monotonic()
            now = await waiting
            self.assertLess(time.monotonic() - since, 0.5)
            self.assertEqual((now["asks"], now["code"]), ("Tablet 9", "012345"))
            kyty.answers["list"] = "new allowed\nasks Tablet 9\n"
            self.assertEqual((await self.plugin.get_link())["code"], "012345")
            same = await ask(now["number"])  # nothing new: the same, after a while
            self.assertEqual(same, now)
            kyty.say("new allowed\n")
            gone = await ask(now["number"])
            self.assertEqual((gone["asks"], gone["code"]), (None, None))
            kyty.say("new allowed\nasks Tablet\ncode 12345x\n")  # no code
            self.assertIsNone((await ask(gone["number"]))["code"])
            kyty.say("new allowed\nasks Tablet\ncode 111111\n")
            now = await ask(0)
            while now["code"] != "111111":
                now = await ask(now["number"])
            # The service dies: its code counts no more. It is back: watched again.
            kyty.end()
            self.assertIsNone((await ask(now["number"]))["code"])
            again = self.control()
            while not again.watchers:
                now = await ask(now["number"])
            # Steam is gone: nobody would show a code, so nobody watches.
            again.lost.clear()
            await asyncio.sleep(1.5)
            self.assertEqual(again.watchers, [])
            now = await ask(0)
            now = await ask(now["number"])
            self.assertEqual(len(again.watchers), 1)
            os.remove(main.KYTYLINK)  # switched off
            while again.watchers:
                await ask(0)
                await asyncio.sleep(0.05)
        asyncio.run(asyncio.wait_for(go(), 60))
        self.assertEqual(set(kyty.asked), {"watch", "list"})

    def test_new_devices_are_blocked_by_kyty(self):
        """The player is told once for each time that it comes, by whoever Kyty lets; that he blocks them himself is no news."""
        self.put(main.KYTYLINK, "network\n")
        kyty = self.control()
        guessed = "new blocked\nguessed\n"
        kyty.answers["told"] = guessed

        async def go():
            now = await self.plugin.link_watch(0)
            while not kyty.watchers:
                now = await self.plugin.link_watch(now["number"])
            await asyncio.sleep(0.2)
            kyty.say(guessed)
            now = await self.plugin.link_watch(now["number"])
            self.assertTrue(now["blocked"])
            kyty.say(guessed + "device %s 0 1 One\n" % A)
            self.assertFalse((await self.plugin.link_watch(now["number"]))["blocked"])  # once
            kyty.say("new allowed\n")
            kyty.say("new blocked\n")  # by the player
            now = await self.plugin.link_watch(now["number"])
            self.assertFalse(now["blocked"])
            self.assertEqual(kyty.asked.count("told"), 1)
            # Steam starts anew, and with it the plugin: he was told, by this plugin or by a game.
            kyty.answers["told"] = "error told already\n"
            kyty.rest = guessed
            main._link_watch = main._LinkWatch()
            now = await self.plugin.link_watch(0)
            for _ in range(2):
                now = await self.plugin.link_watch(now["number"])
                self.assertFalse(now["blocked"])
            self.assertEqual(kyty.asked.count("told"), 2)
            self.assertTrue((await self.plugin.get_link())["guessed"])
        asyncio.run(asyncio.wait_for(go(), 60))

    def test_a_game_that_does_not_know_watch(self):
        self.put(main.KYTYLINK, "network\n")
        kyty = self.control()
        kyty.answers["watch"] = "error not a question\n"

        async def go():
            for _ in range(3):
                self.assertIsNone((await self.plugin.link_watch(1))["code"])
        asyncio.run(go())
        self.assertEqual(kyty.asked, ["watch"])  # not again and again

    def test_the_entry_steam(self):
        emulator = os.path.join(self.home, "kyty_for_steam")
        with mock.patch.object(main, "_emulator", lambda: emulator):
            self.put(emulator, "a Kyty without it")
            self.assertIsNone(asyncio.run(self.plugin.get_link())["steam"])
            self.assertEqual(asyncio.run(self.plugin.link_steam(True)), {"ok": False, "log": "Not in this Kyty"})
            self.assertFalse(os.path.lexists(main.LINK_STEAM))
            self.put(emulator, "one with KytyLinkSteam in it")
            os.utime(emulator, (1, 1))
            self.assertIs(asyncio.run(self.plugin.get_link())["steam"], False)  # off by default
            self.assertIs(asyncio.run(self.plugin.link_steam(True))["steam"], True)
            with open(main.LINK_STEAM) as f:
                self.assertEqual(f.read(), "on\n")
            self.assertIs(asyncio.run(self.plugin.get_link())["steam"], True)
            told = []
            with mock.patch.object(main, "_as_user", lambda *cmd, **more: told.append((cmd, os.path.lexists(main.LINK_STEAM))) or (0, "")):
                self.assertIs(asyncio.run(self.plugin.link_steam(True))["steam"], True)
                self.assertEqual(told, [])
                self.assertIs(asyncio.run(self.plugin.link_steam("yes"))["steam"], False)  # nothing but True switches it on
                self.assertFalse(os.path.lexists(main.LINK_STEAM))
                # Whoever is in there goes: the program finds the file gone, and after that is told to end.
                self.assertEqual(told, [(("systemctl", "--user", "kill", "--kill-whom=main", "--signal=TERM", "kytylink-steam.service"), False)])  # and is never killed

    def test_who_sees_steam(self):
        """By the entry's file, as long as somebody holds its lock; said to Steam's side at once, and gone with the holder."""
        self.put(main.KYTYLINK, "network\n")
        main.LINK_SEEN = os.path.join(self.dir, "%d.seen")
        path = main.LINK_SEEN % main._ids()[0]
        kyty = self.control()
        kyty.rest = "new allowed\ndevice %s 1 0 One\ndevice - 1 0 Two\n" % A
        seen = lambda: asyncio.run(self.plugin.get_link())["seen_by"]
        self.assertIsNone(seen())
        self.put(path, A + "\n")
        self.assertIsNone(seen())  # nobody holds it: what a crash has left
        with open(path) as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            self.assertEqual(seen(), "One")
            self.put(path, "-\n")
            self.assertEqual(seen(), "Two")
            self.put(path, B + "\n")
            self.assertEqual(seen(), "")  # one that the list does not have
            self.put(path, "x" * 64)
            self.assertIsNone(seen())
        self.put(path, A + "\n")

        async def go():
            now = await self.plugin.link_watch(0)
            while not kyty.watchers:
                now = await self.plugin.link_watch(now["number"])
            kyty.say("new allowed\ndevice %s 1 0 One\n" % A)
            await asyncio.sleep(0.3)
            now = await self.plugin.link_watch(0)
            self.assertIsNone(now["seen_by"])
            with open(path) as f:
                fcntl.flock(f, fcntl.LOCK_EX)
                since = time.monotonic()
                now = await self.plugin.link_watch(now["number"])
                self.assertEqual(now["seen_by"], "One")
                self.assertLess(time.monotonic() - since, 0.9)
            self.assertIsNone((await self.plugin.link_watch(now["number"]))["seen_by"])
        asyncio.run(asyncio.wait_for(go(), 30))

    def test_who_may_start_games(self):
        kyty = self.control()
        kyty.rest = "new allowed\ndevice %s 1 0 One\ndevice %s 0 3 Two\nwatch-only %s\n" % (A, B, B)
        s = asyncio.run(self.plugin.get_link())
        self.assertEqual(([d["starts"] for d in s["devices"]], s["service"]), ([True, False], True))
        for on, word in ((True, "allowed"), (False, "blocked")):
            self.assertTrue(asyncio.run(self.plugin.link_starts(B, on))["ok"])
            self.assertEqual(kyty.asked[-1], "starts %s %s" % (B, word))
        self.assertEqual(asyncio.run(self.plugin.link_starts("x\nnew allowed", True)), {"ok": False, "log": "not a device"})
        kyty.end()
        self.assertEqual(asyncio.run(self.plugin.link_starts(B, True)), {"ok": False, "log": "KytyLink not running"})
        self.put(os.path.join(self.folder, "devices"), "KytyLink devices 1\n%s 1 2 One\nend\n" % A)
        self.assertIsNone(asyncio.run(self.plugin.get_link())["devices"][0]["starts"])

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


# watcher.ts imports nothing: node runs what the plugin's own TypeScript makes of it (as test_frame_limit.py does).
TYPESCRIPT = os.path.join(REPO, "decky-plugin", "node_modules", "typescript", "lib", "typescript.js")
WATCHER = """
import { readFileSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
const [typescript, source, made] = process.argv.slice(2);
const ts = createRequire(import.meta.url)(typescript);
writeFileSync(made, ts.transpileModule(readFileSync(source, "utf8"), { compilerOptions: { module: "ESNext", target: "ES2020" } }).outputText);
const { Watcher } = await import(made);
const wait = (ms) => new Promise((r) => setTimeout(r, ms));
let said = [], marks = [];
const w = new Watcher((name, what) => said.push(name + " " + what), 300);
const stop = w.watch((name) => marks.push(name));
const all = {};
const take = (name) => { all[name] = [said, marks]; said = []; marks = []; };
w.seen(null); w.seen("One"); w.seen("One");
take("comes");
for (let i = 0; i < 5; i++) { w.seen(null); await wait(20); w.seen("One"); await wait(20); } // its network comes and goes
take("flutters");
w.seen(null); await wait(600);
take("goes");
w.seen("One"); w.seen("Two");
take("another");
w.seen(null); w.end(); await wait(600);
take("ends");
stop(); w.seen("One");
all.after = marks;
w.end();
console.log(JSON.stringify(all));
"""


class FrontEnd(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node") and os.path.isfile(TYPESCRIPT), "needs node and the plugin's node_modules")
    def test_who_sees_steam_is_said_once_and_shown_all_the_time(self):
        folder = tempfile.mkdtemp(dir=TMP)
        path = os.path.join(folder, "run.mjs")
        with open(path, "w", encoding="utf-8") as f:
            f.write(WATCHER)
        run = subprocess.run(["node", path, TYPESCRIPT, os.path.join(REPO, "decky-plugin", "src", "watcher.ts"), os.path.join(folder, "watcher.mjs")],
                             capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(json.loads(run.stdout), {
            "comes": [["One Connected"], [None, "One"]],
            "flutters": [[], [None, "One"] * 5],
            "goes": [["One Disconnected"], [None]],
            "another": [["One Connected", "One Disconnected", "Two Connected"], ["One", "Two"]],
            "ends": [[], [None]],
            "after": [],
        })

    def read(self, name):
        with open(os.path.join(REPO, "decky-plugin", "src", name), encoding="utf-8") as f:
            return f.read()

    def test_the_front_end(self):
        index, link = self.read("index.tsx"), self.read("link.tsx")
        self.assertIn("const stopLink = watchLink();", index)
        self.assertIn("stopLink();", index[index.index("onDismount"):])
        self.assertIn('label="Can start games"', link)
        self.assertIn('"New devices: Blocked"', link)
        # Who sees Steam: a mark in the side panel and on the plugin's icon, beside the messages.
        self.assertIn("<WatcherRow />", index)
        self.assertIn("icon: <LinkIcon />,", index)
        self.assertIn("watcher.seen(now.seen_by);", link)


if __name__ == "__main__":
    unittest.main()
