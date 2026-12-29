"""The frame limit that is set in Steam: the front end reads it (src/framelimit.ts), the backend keeps it in a file for the launch wrapper.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import json
import os
import shutil
import subprocess
import tempfile
import unittest

from test_trophies import TMP, main

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src")


class Backend(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = (main._ids, main.CONFIG_DIR, main.STEAM_FRAME_LIMIT)
        main._ids = lambda: (os.getuid(), os.getgid())
        main.CONFIG_DIR = os.path.join(self.dir, "config")
        main.STEAM_FRAME_LIMIT = os.path.join(main.CONFIG_DIR, "steam-frame-limit")

    def tearDown(self):
        (main._ids, main.CONFIG_DIR, main.STEAM_FRAME_LIMIT) = self.saved

    def set(self, limit):
        return asyncio.run(main.Plugin().set_steam_frame_limit(limit))

    def file(self):
        try:
            with open(main.STEAM_FRAME_LIMIT) as f:
                return f.read()
        except FileNotFoundError:
            return None

    def test_written_changed_and_none(self):
        self.assertEqual(self.set(120), {"ok": True})
        self.assertEqual(self.file(), "120\n")
        self.set(0)  # the limit is disabled
        self.assertEqual(self.file(), "0\n")
        self.assertEqual(self.set(None), {"ok": True})  # not known, or not switched on
        self.assertIsNone(self.file())
        self.assertEqual(self.set(None), {"ok": True})

    def test_the_same_is_not_written_again(self):
        self.set(90)
        before = os.stat(main.STEAM_FRAME_LIMIT).st_ino
        self.set(90)
        self.assertEqual(os.stat(main.STEAM_FRAME_LIMIT).st_ino, before)

    def test_refused(self):
        self.set(120)
        for bad in (-1, 10000, True, False, 59.94, "60", "", [60]):
            self.assertFalse(self.set(bad)["ok"], bad)
        self.assertEqual(self.file(), "120\n")

    def test_gone_with_the_plugin(self):
        self.set(120)
        asyncio.run(main.Plugin()._uninstall())
        self.assertIsNone(self.file())

    def test_the_wrapper_reads_this_file(self):
        with open(os.path.join(SRC, "..", "..", "tools", "kytyps5-native", "kytyps5-run.sh"), encoding="utf-8") as f:
            self.assertIn('"$CONFIG/%s"' % os.path.basename(main.STEAM_FRAME_LIMIT), f.read())


# framelimit.ts imports nothing: node runs what the plugin's own TypeScript makes of it, with a made-up Steam.
TYPESCRIPT = os.path.abspath(os.path.join(SRC, "..", "node_modules", "typescript", "lib", "typescript.js"))
SCRIPT = """
import { readFileSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
const [typescript, source, made] = process.argv.slice(2);
const ts = createRequire(import.meta.url)(typescript);
writeFileSync(made, ts.transpileModule(readFileSync(source, "utf8"), { compilerOptions: { module: "ESNext", target: "ES2020" } }).outputText);
const { steamFrameLimit, watchFrameLimit } = await import(made);
const wait = () => new Promise((r) => setTimeout(r, 60));
const set = (enabled, disabled, target) => {
  globalThis.settingsStore = { m_ClientSettings: { gamescope_enable_app_target_framerate: enabled, gamescope_disable_framelimit: disabled, gamescope_app_target_framerate: target } };
};
const said = {};
console.error = () => {};
said.read = [[true, false, 120], [true, true, 120], [false, false, 120], [undefined, false, 120], [true, undefined, 120], [true, false, "120"], [true, false, 0], [true, false, 59.9]]
  .map((s) => (set(...s), steamFrameLimit() === undefined ? "unknown" : steamFrameLimit()));
globalThis.settingsStore = { get m_ClientSettings() { throw new Error("gone"); } };
said.throws = steamFrameLimit() === undefined;

let changed, launched, unregistered = 0, told = [], fail = false;
const tell = async (l) => { told.push(l); await wait(); return fail ? { ok: false } : { ok: true }; };
const launch = (hook) => { launched = hook; return () => unregistered++; };
globalThis.SteamClient = { Settings: { RegisterForSettingsArrayChanges: (f) => { changed = f; return { unregister: () => unregistered++ }; }, RegisterForSettingsChanges: () => { throw new Error("gone"); } } };
delete globalThis.settingsStore;
let end = watchFrameLimit(tell, launch, 5);
launched();
said.early = [...told];
set(true, false, 120);
await wait(); await wait();
said.start = [...told];
changed(); await wait();
said.same = [...told];
set(true, false, 90); changed(); await new Promise((r) => setTimeout(r, 10));
set(true, false, 40); changed(); set(true, false, 60); changed();
await wait(); await wait(); await wait();
said.last = told.at(-1); said.between = told.includes(40);
fail = true; set(true, true, 60); launched(); await wait(); await wait();
fail = false; launched(); await wait(); await wait();
said.again = told.slice(-2);
end();
set(true, false, 30); changed(); launched(); await wait();
said.ended = told.at(-1); said.unregistered = unregistered;

// Without any of it: once "not known", after the first looks.
delete globalThis.SteamClient; delete globalThis.settingsStore; told = [];
end = watchFrameLimit(tell, launch, 1);
said.none_early = [...told];
await wait(); await wait(); await wait();
said.none = told; end();
console.log(JSON.stringify(said));
"""


class FrontEnd(unittest.TestCase):
    def read(self, name):
        with open(os.path.join(SRC, name), encoding="utf-8") as f:
            return f.read()

    def test_it_is_watched(self):
        index = self.read("index.tsx")
        self.assertIn("const stopFrameLimit = watchFrameLimit(setSteamFrameLimit, onLaunch);", index)
        self.assertIn("stopFrameLimit();", index[index.index("onDismount"):])
        self.assertIn('("set_steam_frame_limit")', self.read("api.ts"))

    @unittest.skipUnless(shutil.which("node") and os.path.isfile(TYPESCRIPT), "needs node and the plugin's node_modules")
    def test_what_it_reads_and_tells(self):
        folder = tempfile.mkdtemp(dir=TMP)
        path = os.path.join(folder, "run.mjs")
        with open(path, "w", encoding="utf-8") as f:
            f.write(SCRIPT)
        run = subprocess.run(["node", path, TYPESCRIPT, os.path.join(SRC, "framelimit.ts"), os.path.join(folder, "framelimit.mjs")],
                             capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        said = json.loads(run.stdout)
        self.assertEqual(said["read"], [120, 0, None, "unknown", "unknown", "unknown", "unknown", "unknown"])
        self.assertTrue(said["throws"])
        self.assertEqual(said["early"], [])  # Steam has not read its settings yet: the file stays
        self.assertEqual(said["start"], [120])
        self.assertEqual(said["same"], [120])
        self.assertEqual((said["last"], said["between"]), (60, False))
        self.assertEqual(said["again"], [0, 0])  # it failed: the next look tells it again
        self.assertEqual((said["ended"], said["unregistered"]), (0, 2))
        self.assertEqual((said["none_early"], said["none"]), ([], [None]))


if __name__ == "__main__":
    unittest.main()
