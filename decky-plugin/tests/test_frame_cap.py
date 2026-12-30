"""The game page's Frame rate cap row: what it calls its values, and which it offers (src/framecap.ts, src/imagepipeline.tsx).

    python3 -m unittest discover -s decky-plugin/tests"""
import json
import os
import shutil
import subprocess
import tempfile
import unittest

from test_trophies import TMP, main

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src")
TYPESCRIPT = os.path.abspath(os.path.join(SRC, "..", "node_modules", "typescript", "lib", "typescript.js"))
# framecap.ts imports nothing: node runs what the plugin's own TypeScript makes of it, on the row of the catalog.
SCRIPT = """
import { readFileSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
const [typescript, source, made, catalog] = process.argv.slice(2);
const ts = createRequire(import.meta.url)(typescript);
writeFileSync(made, ts.transpileModule(readFileSync(source, "utf8"), { compilerOptions: { module: "ESNext", target: "ES2020" } }).outputText);
const { capLabel, capOffered, capText } = await import(made);
const { options } = JSON.parse(readFileSync(catalog, "utf8")).rows.find((r) => r.key === "fps_cap");
const offered = (chosen, can) => options.filter((o) => capOffered(o.value, chosen, can.includes(o.value))).map((o) => o.value);
console.log(JSON.stringify({
  labels: Object.fromEntries([60, 90, 120].map((hz) => [hz, options.map((o) => capLabel(o.value, o.label, hz))])),
  texts: Object.fromEntries(options.map((o) => [o.value, [[false, false], [true, false], [false, true], [true, true]].map((is) => capText(o, ...is))])),
  nothing: capText(undefined, true, true),
  none: offered("default", []), can: offered("default", ["title", "unlocked", "0", "40", "1", "2"]), kept: offered("unlocked", []), kept40: offered("40", ["unlocked"]),
}));
"""


class FrameCap(unittest.TestCase):
    def page(self):
        with open(os.path.join(SRC, "imagepipeline.tsx"), encoding="utf-8") as f:
            return f.read()

    def row(self):
        with open(os.path.join(SRC, "imageOptions.json"), encoding="utf-8") as f:
            return next(r for r in json.load(f)["rows"] if r["key"] == "fps_cap")

    @unittest.skipUnless(shutil.which("node") and os.path.isfile(TYPESCRIPT), "needs node and the plugin's node_modules")
    def test_labels_and_choices(self):
        folder = tempfile.mkdtemp(dir=TMP)
        path = os.path.join(folder, "run.mjs")
        with open(path, "w", encoding="utf-8") as f:
            f.write(SCRIPT)
        run = subprocess.run(["node", path, TYPESCRIPT, os.path.join(SRC, "framecap.ts"), os.path.join(folder, "framecap.mjs"), os.path.join(SRC, "imageOptions.json")],
                             capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        said = json.loads(run.stdout)
        self.assertEqual(said["labels"], {"60": ["Game", "Unlocked", "60 fps", "40 fps", "30 fps", "20 fps"],
                                          "90": ["Game", "Unlocked", "90 fps", "40 fps", "45 fps", "30 fps"],
                                          "120": ["Game", "Unlocked", "120 fps", "40 fps", "60 fps", "40 fps"]})
        # What Unlocked does, with a game that keeps its speed in other words; held, the reason stands alone.
        own = {o["value"]: o for o in self.row()["options"]}
        self.assertEqual(said["texts"].pop("unlocked"), [own["unlocked"]["description"], own["unlocked"]["description_keeps_speed"], "", ""])
        self.assertEqual(said["texts"], {k: [o["description"]] * 4 for k, o in own.items() if k != "unlocked"})
        self.assertEqual(said["nothing"], "")
        # Unlocked and 40 only where Kyty said that the screen can show them, or where they are chosen.
        self.assertEqual(said["none"], ["title", "0", "1", "2"])
        self.assertEqual(said["can"], ["title", "unlocked", "0", "40", "1", "2"])
        self.assertEqual(said["kept"], ["title", "unlocked", "0", "1", "2"])
        self.assertEqual(said["kept40"], ["title", "unlocked", "0", "40", "1", "2"])

    def test_the_page_uses_them(self):
        page = self.page()
        self.assertIn("capLabel(o.value, o.label, rates[0])", page)
        self.assertIn('row.key !== "fps_cap" || capOffered(o.value, value,', page)
        self.assertNotIn("Number(o.value)", page)
        # Its other text is for a game that Kyty says keeps its speed.
        self.assertIn("capText(selected, !!plan?.keeps_speed, !!po && (greyed(po) || !!po.note))", page)
        self.assertEqual([o["value"] for o in self.row()["options"] if "description_keeps_speed" in o], ["unlocked"])

    def test_the_backend_takes_it(self):
        self.assertEqual(main.FLIP_RATES, tuple(o["value"] for o in self.row()["options"]))
        self.assertIn("unlocked", main.IMAGE_KEYS["KYTY_FLIP_RATE"])


if __name__ == "__main__":
    unittest.main()
