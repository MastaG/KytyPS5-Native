"""The Patches tab's backend (main.py): the patches of the collection, of the file that comes with Kyty and of the player's own, listed and switched
beside each other. The files are the ones that the launch wrapper gives Kyty (tools/kytyps5-native/tests/patches-test.sh).

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import concurrent.futures
import hashlib
import json
import os
import shutil
import tempfile
import unittest
import unittest.mock

from test_settings import settings_file
from test_trophies import TMP, main

TID = "PPSA00001"
KYTYS = """<?xml version="1.0"?><Patch><TitleID><ID>PPSA00002</ID><ID>PPSA00001</ID></TitleID>
<!-- <Metadata Name="Not one" AppVer="01.000.000"> -->
<Metadata Title="x" Name="Start &amp; fix" Note="What it does" AppVer="01.000.000" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address="0x400000" Value="90"/></PatchList></Metadata>
<Metadata Name="Any" AppVer="mask" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address="0x400000" Value="90"/></PatchList></Metadata>
<Metadata Name="Any" AppVer="01.000.000" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address="0x400000" Value="90"/></PatchList></Metadata>
<Metadata Name="Older" AppVer="00.900.000" AppElf="eboot.bin"><PatchList><Line Type="bytes" Address="0x400000" Value="90"/></PatchList></Metadata></Patch>"""


class Patches(unittest.TestCase):
    def setUp(self):
        root = tempfile.mkdtemp(dir=TMP)
        self.addCleanup(shutil.rmtree, root, True)
        self.kyty, self.mine = os.path.join(root, "kyty"), os.path.join(root, "patches")
        os.makedirs(self.kyty)
        os.makedirs(self.mine)
        self.version = "01.000.000"
        self.collection = (None, {"state": "none", "others": [], "error": ""})

        async def version(_self, _tid):
            return self.version
        for name, value in (("_ids", lambda: (os.getuid(), os.getgid())), ("PATCHES_DIR", self.mine), ("_wrapper_dirs", lambda name: [self.kyty, "/nowhere"]),
                            ("_patch_read", lambda tid, version, again=False: self.collection)):
            p = unittest.mock.patch.object(main, name, value)
            p.start()
            self.addCleanup(p.stop)
        p = unittest.mock.patch.object(main.Plugin, "_version", version)
        p.start()
        self.addCleanup(p.stop)
        self.settings = settings_file(self, {})
        self.plugin = main.Plugin()
        self.write(os.path.join(self.kyty, "x.xml"), KYTYS)
        self.write(os.path.join(self.kyty, "x.xml.enabled"), "# on\nStart & fix\n")

    def write(self, path, text):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def read(self, *path):
        with open(os.path.join(self.mine, *path)) as f:
            return [line for line in f.read().splitlines() if not line.startswith("#")]

    def get(self):
        return asyncio.run(self.plugin.get_patches(TID))

    def set(self, *args):
        return asyncio.run(self.plugin.set_patch(TID, *args))

    def on(self, source):
        return {m["name"]: m["on"] for m in self.get()[source]}

    def test_kytys_are_listed_whatever_the_collection_says(self):
        for state in ("none", "offline"):
            self.collection = (None, {"state": state, "error": ""})
            got = self.get()
            self.assertEqual((got["state"], got["mods"], got["mine"]), (state, [], []))
            self.assertEqual(got["kyty"], [{"name": "Start & fix", "hint": "What it does", "on": True}, {"name": "Any", "hint": "", "on": False}])
        self.version = "00.900.000"
        self.assertEqual(self.on("kyty"), {"Any": False, "Older": False})
        shutil.rmtree(self.kyty)
        self.assertEqual(self.get()["kyty"], [])

    def test_a_switch_writes_its_own_file(self):
        self.assertEqual(self.set("Any", True, "kyty"), {"ok": True})
        self.assertEqual(self.read("kyty", TID + ".xml.enabled"), ["Start & fix", "Any"])  # (what is on from the start stays on)
        self.set("Start & fix", False, "kyty")
        self.set("Any", False, "kyty")
        self.assertEqual(self.read("kyty", TID + ".xml.enabled"), [])
        self.assertEqual(self.on("kyty"), {"Start & fix": False, "Any": False})  # (an empty choice is one)
        for args in (("Older", True, "kyty"), ("Any", True, "mine"), ("Any", True, "other")):
            self.assertFalse(self.set(*args)["ok"])
        self.assertFalse(os.path.exists(os.path.join(self.mine, TID + ".json")))

    def test_the_players_own_file(self):
        self.write(os.path.join(self.mine, TID + ".xml"), KYTYS.replace("Start &amp; fix", "Mine"))
        self.write(os.path.join(self.mine, TID + ".xml.enabled"), "Any\n")
        self.assertEqual((self.on("kyty"), self.on("mine")), ({"Start & fix": True}, {"Mine": False, "Any": True}))  # ("Any" is that file's)
        self.set("Mine", True, "mine")
        self.assertEqual(self.read(TID + ".xml.enabled"), ["Any", "Mine"])
        self.assertFalse(os.path.exists(os.path.join(self.mine, "kyty")))

    def test_the_copy_of_before(self):
        # The wrapper kept Kyty's file at <title id>.xml until 2026-12-31 and moves it at the next start.
        copy = KYTYS + "<!-- older -->"
        self.write(os.path.join(self.mine, TID + ".xml"), copy)
        self.write(os.path.join(self.mine, TID + ".xml.enabled"), "Any\n")
        self.write(os.path.join(self.mine, f".{TID}.xml.shipped"), hashlib.sha256(copy.encode()).hexdigest() + "\n")
        self.assertEqual((self.on("kyty"), self.on("mine")), ({"Start & fix": False, "Any": True}, {}))
        self.set("Start & fix", True, "kyty")  # (at the place that the wrapper takes it from, and one of before reads)
        self.assertEqual(self.read(TID + ".xml.enabled"), ["Any", "Start & fix"])
        self.assertFalse(os.path.exists(os.path.join(self.mine, "kyty")))
        self.assertEqual(self.on("kyty"), {"Start & fix": True, "Any": True})
        # a deploy has put Kyty's present file there, and the sum is an older one's
        self.write(os.path.join(self.mine, TID + ".xml"), KYTYS)
        self.assertEqual((self.on("kyty"), self.on("mine")), ({"Start & fix": True, "Any": True}, {}))
        self.write(os.path.join(self.mine, TID + ".xml"), KYTYS + "<!-- the player's -->")
        self.assertEqual((self.on("kyty"), self.on("mine")), ({}, {"Start & fix": True, "Any": True}))
        self.assertEqual([m["hint"] for m in self.get()["mine"]], ["What it does " + main.PATCH_REPLACES, main.PATCH_REPLACES])
        # or one before it, which the deploy kept beside it
        shutil.copy(os.path.join(self.mine, TID + ".xml"), os.path.join(self.kyty, "x.xml.pre-one"))
        self.assertEqual((self.on("kyty"), self.on("mine")), ({"Start & fix": True, "Any": True}, {}))
        # the copy alone is gone: what was on counts, and a switch keeps it
        os.remove(os.path.join(self.mine, TID + ".xml"))
        self.write(os.path.join(self.mine, TID + ".xml.enabled"), "Any\n")
        self.assertEqual(self.on("kyty"), {"Start & fix": False, "Any": True})
        self.set("Start & fix", True, "kyty")
        self.assertEqual(self.read(TID + ".xml.enabled"), ["Any", "Start & fix"])

    def test_switches_at_once_all_count(self):
        names = [f"P{i}" for i in range(8)]
        line = '<PatchList><Line Type="bytes" Address="0x400000" Value="90"/></PatchList>'
        self.write(os.path.join(self.mine, TID + ".xml"), f"<ID>{TID}</ID>" + "".join(f'<Metadata Name="{n}" AppVer="mask">{line}</Metadata>' for n in names))
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            for _ in range(20):
                for on in (True, False):
                    self.assertTrue(all(pool.map(lambda n: main._patch_choose(TID, self.version, "mine", n, on), names)))
                    self.assertEqual(sorted(self.read(TID + ".xml.enabled")), names if on else [])

    def test_a_patch_that_kyty_cannot_use_hides_none(self):
        for body in ('<PatchList/>', '<PatchList><Line Type="new" Address="0x400000" Value="90"/></PatchList>'):
            self.write(os.path.join(self.mine, TID + ".xml"), f'<ID>{TID}</ID><Metadata Name="Any" AppVer="mask">{body}</Metadata>')
            self.assertEqual((self.on("kyty"), self.on("mine")), ({"Start & fix": True, "Any": False}, {}))
        self.write(os.path.join(self.mine, TID + ".xml"), KYTYS.replace(TID, "PPSA00003"))  # another game's
        self.assertEqual((self.on("kyty"), self.on("mine")), ({"Start & fix": True, "Any": False}, {}))

    def own(self, line='<Line Type="bytes" Address="0x400000" Value="90"/>', more="", behind=""):
        self.write(os.path.join(self.mine, TID + ".xml"), f'<ID>{TID}</ID><Metadata Name="Any" AppVer="mask"{more}><PatchList>{line}</PatchList></Metadata>{behind}')
        return self.on("mine")

    def test_a_file_that_kyty_refuses_hides_none(self):
        self.assertEqual(self.own(), {"Any": False})
        for more in ({"behind": "<Metadata><PatchList/></Metadata>"}, {"behind": '<Metadata Name="Cut"'}, {"behind": '<Metadata Name="Open">'},
                     {"more": ' Switch="HOME"'}, {"more": ' CodeRoom="all"'}, {"line": '<Line Type="bytes" Address="0x1000" Value="90"/>'},
                     {"line": '<Line Type="bytes" Address="here" Value="90"/>'}, {"line": '<Line Type="mask" Address="4g 8b" Value="90"/>'},
                     {"line": '<Line Type="mask" Address="48 8b" Offset="x" Value="90"/>'}, {"line": '<Line Type="bytes" Address="0x400000" Value="9090" Expect="90"/>'}):
            with self.subTest(more):
                self.assertEqual((self.own(**more), self.on("kyty")), ({}, {"Start & fix": True, "Any": False}))

    def test_every_form_that_kyty_reads(self):
        for line in ("<Line Type='bytes' Address='0x0400000' Value='0x90 90' Expect='48 8b'/>", '<Line Type="mask" Address="48 ?? 8b" Offset="-0x10" Value="90"/>',
                     '<Line Type="mask" Address="48??8b" Value="90"/>', '<Line type = "Bytes32" ADDRESS="4194304" Value="-1" Expect="00000000"/>',
                     '<Line Type="float32" Address="0x400000" Value="1.5"/>', '<Line Type="utf8" Address="0x400000" Value=""/>'):
            with self.subTest(line):
                self.assertEqual(self.own(line, " Switch='KYTY_X' CodeRoom=''"), {"Any": False})
        self.assertEqual(self.own(more=' Switch=""'), {"Any": False})
        self.write(os.path.join(self.mine, TID + ".xml"), f"<ID>{TID.lower()}</ID><Metadata Name='A \"b\"' AppVer='mask'><Line Type='byte' Address='0x400000' Value='1'/></Metadata>")
        self.assertEqual(self.on("mine"), {'A "b"': False})

    def test_the_collection_beside_them(self):
        doc = {"credits": [], "mods": [{"name": "Any", "hint": "", "memory": []}, {"name": "Other", "hint": "", "memory": []}]}
        self.collection = (doc, {"state": "ready"})
        self.settings = settings_file(self, {"patches": {TID: {"version": "01.000.000", "on": []}}})
        self.assertEqual(self.set("Any", True), {"ok": True})
        with open(os.path.join(self.mine, TID + ".json")) as f:
            self.assertEqual([m["enabled"] for m in json.load(f)["mods"]], [True, False])
        self.assertEqual((self.on("mods"), self.on("kyty")), ({"Any": True, "Other": False}, {"Start & fix": True, "Any": False}))
        self.set("", False)  # all off: the collection's
        self.assertEqual((self.on("mods"), self.on("kyty")), ({"Any": False, "Other": False}, {"Start & fix": True, "Any": False}))


if __name__ == "__main__":
    unittest.main()
