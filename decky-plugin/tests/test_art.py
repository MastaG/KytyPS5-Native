"""The artwork of the Steam shortcuts: which of the game's pictures the backend reads and has made (main.py), what of pic2 is a
logo (logo.ts), and that nothing in Steam is replaced (shortcuts.ts).

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import base64
import json
import os
import shutil
import subprocess
import tempfile
import unittest

from test_trophies import TMP, main

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src")
TYPESCRIPT = os.path.abspath(os.path.join(SRC, "..", "node_modules", "typescript", "lib", "typescript.js"))

# In place of kyty_emulator: writes down what it is asked, and has files of an archive in a folder beside it.
KYTY = """#!/bin/sh
%s
echo "$*" >> "${0%%/*}/asked"
[ "$1" = --zar-cat ] || exit 9
case $#$2 in
3*.zar) exec cat "$2.d/$3" ;;
4*) d=$2; case $2 in *.zar) d=$2.d ;; esac; [ -s "$d/$3" ] || { echo half; exit 1; }; echo "made of $(cat "$d/$3") $4" ;;
*) exit 1 ;;
esac
"""


class Backend(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = (main._emulator, main.ART_CACHE, main.HOME, main._ids)
        self.emulator = os.path.join(self.dir, "bin", "kyty_emulator")
        main._emulator = lambda: self.emulator
        main.ART_CACHE = os.path.join(self.dir, "art")
        main.HOME = os.path.join(self.dir, "home")
        main._ids = lambda: (os.getuid(), os.getgid())
        self.game = os.path.join(self.dir, "games", "one")
        self.kyty("# " + main.PICTURE_MARK.decode())
        self.put(self.game, "param.json", '{"titleId": "MADE00001"}')
        self.put(self.game, "icon0.png", "an icon")

    def tearDown(self):
        (main._emulator, main.ART_CACHE, main.HOME, main._ids) = self.saved

    def put(self, root, name, text):
        path = os.path.join(root, "sce_sys", name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def kyty(self, mark):
        os.makedirs(os.path.dirname(self.emulator), exist_ok=True)
        with open(self.emulator, "w") as f:
            f.write(KYTY % mark)
        os.chmod(self.emulator, 0o755)

    def asked(self):
        try:
            with open(os.path.join(self.dir, "bin", "asked")) as f:
                said = f.read().splitlines()
            os.remove(os.path.join(self.dir, "bin", "asked"))
            return said
        except FileNotFoundError:
            return []

    def art(self, path=None):
        return {k: base64.b64decode(v).decode() for k, v in asyncio.run(main.Plugin().get_art(path or self.game)).items()}

    def test_the_png_first_then_the_dds(self):
        for name in ("pic0.png", "pic0.dds", "pic2.dds"):
            self.put(self.game, name, name)
        self.assertEqual(self.art(), {"icon": "an icon", "pic": "pic0.png", "over": "made of pic2.dds 2560x1440\n"})
        self.assertEqual(self.asked(), ["--zar-cat %s sce_sys/pic2.dds 2560x1440" % self.game])
        self.put(self.game, "pic2.png", "pic2.png")
        self.assertEqual(self.art()["over"], "pic2.png")
        self.assertEqual(self.asked(), [])

    def test_all_three_kinds(self):
        os.remove(os.path.join(self.game, "sce_sys", "icon0.png"))
        for name in ("icon0.dds", "pic0.dds", "pic2.dds"):
            self.put(self.game, name, name)
        self.assertEqual(self.art(), {"icon": "made of icon0.dds 512x512\n", "pic": "made of pic0.dds 1920x1080\n", "over": "made of pic2.dds 2560x1440\n"})

    def test_a_game_with_neither_is_not_asked_for(self):
        self.assertEqual(self.art(), {"icon": "an icon", "pic": "", "over": ""})
        self.assertEqual(self.asked(), [])

    def test_out_of_an_archive(self):
        zar = os.path.join(self.dir, "games", "two.zar")
        with open(zar, "w"):
            pass
        self.put(zar + ".d", "icon0.png", "packed icon")
        self.put(zar + ".d", "pic2.dds", "packed layer")
        self.assertEqual(self.art(zar), {"icon": "packed icon", "pic": "", "over": "made of packed layer 2560x1440\n"})

    def test_what_lies_over_the_game(self):
        self.put(os.path.join(self.dir, "games", "MADE00001.overlay"), "pic2.dds", "another layer")
        self.art()  # (which file it is Kyty looks up itself: gamePicture.cpp)
        self.assertEqual(self.asked(), ["--zar-cat %s sce_sys/pic2.dds 2560x1440" % self.game])

    def test_a_kyty_from_before_is_as_it_was(self):
        self.kyty("# --zar-cat <zar> <file>")
        for name in ("pic0.png", "pic2.dds"):
            self.put(self.game, name, name)
        self.assertEqual(self.art(), {"icon": "an icon", "pic": "pic0.png", "over": ""})
        self.assertEqual(self.asked(), [])
        self.assertFalse(main._makes_pictures())

    def test_one_that_cannot_be_made(self):
        self.put(self.game, "pic2.dds", "")
        self.assertEqual(self.art()["over"], "")
        os.remove(self.emulator)
        self.assertEqual(self.art()["over"], "")

    def test_an_icon_that_cannot_be_made_is_asked_for_once(self):
        os.remove(os.path.join(self.game, "sce_sys", "icon0.png"))
        self.put(self.game, "icon0.dds", "")
        for _ in range(3):
            self.assertFalse(os.path.exists(main._icon(self.game, "MADE00009")))
        self.assertEqual(len(self.asked()), 1)
        self.put(self.game, "icon0.dds", "whole now")  # (another file: again)
        os.utime(os.path.join(self.game, "sce_sys", "icon0.dds"), (1, 1))
        with open(main._icon(self.game, "MADE00009")) as f:
            self.assertEqual(f.read(), "made of whole now 512x512\n")

    def test_kyty_reads_a_game_as_the_player(self):
        self.put(self.game, "pic2.dds", "pic2.dds")
        saved, seen = main._player, []
        main._player = lambda: seen.append(1) or saved()
        try:
            self.art()
        finally:
            main._player = saved
        self.assertEqual(len(seen), 1)

    def test_the_mark_is_in_kytys_help(self):
        with open(os.path.join(SRC, "..", "..", "src", "main.cpp"), encoding="utf-8") as f:
            self.assertIn(main.PICTURE_MARK.decode(), f.read())

    def test_the_icon(self):
        png, dds = (os.path.join(self.game, "sce_sys", "icon0" + e) for e in (".png", ".dds"))
        self.assertEqual(main._icon(self.game, "MADE00001"), png)
        os.remove(png)
        self.assertEqual(main._icon(self.game, "MADE00001"), png)  # (as before: Steam shows none)
        self.put(self.game, "icon0.dds", "icon")
        made = main._icon(self.game, "MADE00001")
        with open(made) as f:
            self.assertEqual((os.path.dirname(made), f.read()), (main.ART_CACHE, "made of icon 512x512\n"))
        self.asked()
        self.assertEqual((main._icon(self.game, "MADE00001"), self.asked()), (made, []))  # kept

    def test_what_steam_has(self):
        def has(appid):
            return asyncio.run(main.Plugin().art_in_steam(appid))
        self.assertEqual(has(3000000001), [])
        for user, names in (("11", ["3000000001p.png", "3000000001_hero.jpg", "3000000001.json", "3000000002_logo.png"]), ("22", ["3000000003.png", "30000000031_logo.png"])):
            grid = os.path.join(main.HOME, ".local/share/Steam/userdata", user, "config/grid")
            os.makedirs(grid)
            for name in names:
                with open(os.path.join(grid, name), "w"):
                    pass
        self.assertEqual(has(3000000001), ["capsule", "hero"])
        self.assertEqual(has(3000000001 - (1 << 32)), ["capsule", "hero"])  # (Steam's files have it without a sign)
        self.assertEqual((has(3000000002), has(3000000003), has(3000000004)), (["logo"], ["wide"], []))


LOAD = """
import { readFileSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
const [typescript, source, made] = process.argv.slice(2);
const ts = createRequire(import.meta.url)(typescript);
const load = (name) => {
  const text = ts.transpileModule(readFileSync(`${source}/${name}.ts`, "utf8"), { compilerOptions: { module: "ESNext", target: "ES2020" } }).outputText;
  writeFileSync(`${made}/${name}.mjs`, text.replace('"@decky/api"', '"./decky.mjs"').replace('"./logo"', '"./logo.mjs"').replace('"./steamapps"', '"./steam.mjs"'));
  return import(`${made}/${name}.mjs`);
};
"""

# Made-up layers of 960x540: `paint(x, y)` gives a pixel.
RULE = LOAD + """
const { cutLogo } = await load("logo");
const W = 960, H = 540;
const layer = (paint, width = W, height = H) => {
  const data = new Uint8ClampedArray(width * height * 4);
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) data.set(paint(x, y), (y * width + x) * 4);
  return cutLogo({ width, height, data });
};
const none = [0, 0, 0, 0], white = [255, 255, 255, 255];
const box = (x0, y0, x1, y1, colour, other = none) => layer((x, y) => (x >= x0 && x < x1 && y >= y0 && y < y1 ? colour : other));
const size = (p) => p && [p.width, p.height];
const at = (p, x, y) => [...p.data.slice((y * p.width + x) * 4, (y * p.width + x) * 4 + 4)];
const said = {};
const logo = box(100, 300, 340, 380, white);
said.logo = [size(logo), at(logo, 10, 10), at(logo, 9, 10), at(logo, 249, 89), at(logo, 250, 89)];
said.wide = size(box(50, 400, 910, 480, white)); // over nearly all of the width, but low
said.edge = size(box(0, 0, 240, 80, white));
said.empty = size(box(0, 0, 0, 0, white));
said.whole = size(box(0, 0, W, H, white));
said.figure = size(box(200, 0, 900, H, white));
said.haze_alone = size(box(0, 0, W, H, [255, 255, 255, 90]));
const haze = box(100, 300, 340, 380, white, [40, 0, 0, 90]);
said.haze = [size(haze), at(haze, 125, 50), at(haze, 5, 50)[3] < 90, at(haze, 0, 50)[3], at(haze, 259, 50)[3], at(haze, 125, 0)[3], at(haze, 125, 99)[3]];
said.dark = size(box(100, 300, 340, 380, [30, 30, 30, 255]));
said.little_light = size(layer((x, y) => (x >= 100 && x < 340 && y >= 300 && y < 380 ? (x < 130 ? white : [30, 30, 30, 255]) : none)));
said.part_light = size(layer((x, y) => (x >= 100 && x < 340 && y >= 300 && y < 380 ? (x < 170 ? white : [30, 30, 30, 255]) : none)));
said.flat = size(box(100, 300, 200, 307, white));
said.speck = [47, 48].map((w) => size(box(100, 300, 100 + w, 320, white)));
said.lying = [321, 320].map((w) => size(box(100, 300, 100 + w, 320, white)));
said.standing = [321, 320].map((h) => size(layer((x, y) => (x >= 40 && x < 60 && y >= 100 && y < 100 + h ? white : none), 200, 700)));
console.log(JSON.stringify(said));
"""

# Steam and the backend are made up: what is set in Steam, and what is asked of the backend.
SYNC = LOAD + """
writeFileSync(`${made}/steam.mjs`, "export const kytyShortcuts = async () => new Map();");
writeFileSync(`${made}/decky.mjs`, "export const callable = (name) => (...words) => globalThis.backend(name, ...words);");
let there, set, asked, kept;
globalThis.backend = async (name, ...words) => {
  asked.push(`${name} ${words[0]}`);
  if (name === "art_in_steam") return there;
  if (name === "get_cached_art") return kept;
};
const apps = { SetCustomArtworkForApp: async (appid, data, kind, number) => set.push([appid, data, number]), AddShortcut: async () => 77 };
globalThis.window = {
  SteamClient: { Apps: new Proxy(apps, { get: (t, n) => t[n] ?? (() => {}) }), Settings: { GetCurrentLanguage: async () => "english" } },
  appStore: { allApps: [], GetAppOverviewByAppID: (id) => (id === 5 ? {} : undefined) },
};
await load("logo");
const { syncGame, artVersion } = await load("shortcuts");
const run = async (appid, has, art, makes, redo) => {
  there = has; kept = art; set = []; asked = [];
  await syncGame({ title_id: "MADE00001", name: "One", path: "/one", appid }, "r", "d", artVersion(makes), redo);
  return [set, asked.filter((a) => !a.startsWith("set_game"))];
};
const all = { capsule: "c", hero: "h", wide: "w", logo: "l" }, said = {};
said.fresh = await run(0, [], all, true, false);
said.known = await run(5, [], all, true, false);
said.logo_missing = await run(5, ["capsule", "hero", "wide"], all, true, true);
said.logo_there = await run(5, ["logo", "hero"], all, true, true);
said.all_there = await run(5, ["capsule", "hero", "logo", "wide"], all, true, true);
said.no_logo = await run(5, ["capsule", "hero", "wide"], { ...all, logo: "" }, true, true);
said.before = await run(0, [], all, false, false);
console.log(JSON.stringify(said));
"""


@unittest.skipUnless(shutil.which("node") and os.path.isfile(TYPESCRIPT), "needs node and the plugin's node_modules")
class FrontEnd(unittest.TestCase):
    def node(self, script):
        folder = tempfile.mkdtemp(dir=TMP)
        path = os.path.join(folder, "run.mjs")
        with open(path, "w", encoding="utf-8") as f:
            f.write(script)
        run = subprocess.run(["node", path, TYPESCRIPT, os.path.abspath(SRC), folder], capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        return json.loads(run.stdout)

    def test_what_is_a_logo(self):
        said = self.node(RULE)
        self.assertEqual(said["logo"], [[260, 100], [255] * 4, [0] * 4, [255] * 4, [0] * 4])
        self.assertEqual((said["wide"], said["edge"], said["part_light"]), ([930, 150], [250, 90], [260, 100]))
        for none in ("empty", "whole", "figure", "haze_alone", "dark", "little_light", "flat"):
            self.assertIsNone(said[none], none)
        # At both borders: a twentieth of the layer's width, and 16 times as long as thick.
        self.assertEqual((said["speck"], said["lying"], said["standing"]), ([None, [56, 28]], [None, [346, 46]], [None, [100, 400]]))
        # A logo in haze: the haze ends softly where it is cut.
        self.assertEqual(said["haze"], [[260, 100], [255] * 4, True, 0, 0, 0, 0])

    def test_what_is_in_steam_stays(self):
        said = self.node(SYNC)
        key = ["art_in_steam 77", "get_cached_art MADE00001-v4"]
        everything = [["c", 0], ["h", 1], ["w", 3], ["l", 2]]
        self.assertEqual(said["fresh"], [[[77, *a] for a in everything], key])
        self.assertEqual(said["known"], [[], []])
        self.assertEqual(said["logo_missing"][0], [[5, "l", 2]])
        self.assertEqual(said["logo_there"][0], [[5, "c", 0], [5, "w", 3]])
        self.assertEqual(said["all_there"], [[], ["art_in_steam 5"]])
        self.assertEqual(said["no_logo"][0], [])
        self.assertEqual(said["before"], [[[77, *a] for a in everything], ["art_in_steam 77", "get_cached_art MADE00001-v3"]])  # a Kyty from before

    def test_it_waits_for_a_newer_kyty_and_for_the_game_to_end(self):
        with open(os.path.join(SRC, "api.ts"), encoding="utf-8") as f:
            text = f.read()
        self.assertIn("const wantsArt = (s: State) => s.art_version < artVersion(s.makes_pictures) && !s.game_running;", text)
        self.assertEqual(text.count("wantsArt(s)"), 2)


if __name__ == "__main__":
    unittest.main()
