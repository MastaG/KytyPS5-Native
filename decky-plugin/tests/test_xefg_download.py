import hashlib
import importlib.util
import os
import re
import shutil
import struct
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("kytyps5_xefg", os.path.join(HERE, "..", "kytyps5_xefg.py"))
xefg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xefg)


def made_up_carrier():
    image = bytearray(xefg.CODE + xefg.COUNT * 64)
    wanted, code = bytearray(), xefg.CODE
    for i in range(xefg.COUNT):
        name, size = b"%064x" % i, 20 + i % 5
        at, names = xefg.TABLE + i * xefg.ENTRY, 0x1000 + i * 64
        image[names:names + 64] = name
        struct.pack_into("<QI", image, at, names + xefg.IMAGE_BASE, 100 + i)
        struct.pack_into("<4I", image, at + 24, size, 8, i * 2, 2)
        struct.pack_into("<2I", image, xefg.BINDINGS + i * 8, i, i + 1)
        body = bytes([i + 1]) * size
        image[code:code + size] = body
        code = (code + size + 7) // 8 * 8
        wanted += name + struct.pack("<4I2I", 100 + i, size, 8, 2, i, i + 1) + body
    return bytes(image), bytes(wanted)


class Download(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.dir = os.path.join(self.tmp, "xefg")
        self.status = os.path.join(self.tmp, "xefg.result")
        names = ("FILES", "CARRIER_SHA", "PROGRAMS_SHA", "PROGRAMS_SIZE")
        self.kept = {n: getattr(xefg, n) for n in names}
        carrier, self.programs = made_up_carrier()
        package = os.path.join(self.tmp, "package.zip")
        with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr(xefg.CARRIER, carrier)
        with open(package, "rb") as f:
            zipped = f.read()
        self.data = {n: zipped if n == xefg.PACKAGE else n.encode() * 3000 for n in xefg.FILES}
        xefg.FILES = {n: (u, len(self.data[n]), hashlib.sha256(self.data[n]).hexdigest()) for n, (u, _, _) in xefg.FILES.items()}
        xefg.CARRIER_SHA = hashlib.sha256(carrier).hexdigest()
        xefg.PROGRAMS_SHA = hashlib.sha256(self.programs).hexdigest()
        xefg.PROGRAMS_SIZE = len(self.programs)

    def tearDown(self):
        for n, v in self.kept.items():
            setattr(xefg, n, v)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def get(self, bad=None, stop=None):
        names = {u: n for n, (u, _, _) in xefg.FILES.items()}

        def g(url, path, on_bytes):
            name = names[url]
            if name == stop:
                raise KeyboardInterrupt
            data = b"changed" if name == bad else self.data[name]
            with open(path, "wb") as f:
                f.write(data)
            on_bytes(len(data))
        return g

    def run_it(self, **how):
        return xefg.run_install(self.dir, self.status, "a test", get=self.get(**how))

    def last(self):
        with open(self.status) as f:
            return f.read().strip()

    def test_all_files(self):
        self.assertEqual(self.run_it(), 0)
        self.assertEqual(self.last(), "ok Intel XeFG downloaded")
        with open(os.path.join(self.dir, xefg.PROGRAMS), "rb") as f:
            self.assertEqual(f.read(), self.programs)
        self.assertEqual(sorted(os.listdir(self.dir)), sorted([n for n in xefg.FILES if n != xefg.PACKAGE] + [xefg.PROGRAMS, "SOURCE.txt"]))

    def test_a_wrong_file_keeps_the_old_folder(self):
        self.run_it()
        for name in xefg.FILES:
            self.assertEqual(self.run_it(bad=name), 1)
            self.assertTrue(self.last().startswith(f"error {name} is not the expected file"))
            self.assertTrue(xefg.status(self.dir)["ok"])
            self.assertFalse(os.path.exists(self.dir + ".new"))

    def test_another_carrier_is_refused(self):
        xefg.CARRIER_SHA = "0" * 64
        self.assertEqual(self.run_it(), 1)
        self.assertFalse(os.path.exists(self.dir))

    def test_cancel(self):
        self.assertEqual(self.run_it(stop="LICENSE"), 1)
        self.assertEqual(self.last(), "error cancelled: nothing changed")
        self.assertEqual(sorted(os.listdir(self.tmp)), ["package.zip", "xefg.result"])


class SameSizeAsTheMenu(unittest.TestCase):
    def test_bytes(self):
        with open(os.path.join(HERE, "..", "..", "src", "graphics", "presentation", "makoModel.h"), encoding="utf-8") as f:
            self.assertEqual(int(re.search(r"kXefgBytes\s*=\s*(\d+)", f.read()).group(1)), xefg.total_size())


if __name__ == "__main__":
    unittest.main()
