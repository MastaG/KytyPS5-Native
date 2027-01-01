"""KytyLink's paired devices in the Decky plugin's backend (main.py): asked of the running Kyty, else read and changed in the file, never both.

    python3 -m unittest discover -s decky-plugin/tests"""
import asyncio
import fcntl
import os
import re
import shutil
import socket
import stat
import tempfile
import threading
import time
import unittest

from test_trophies import TMP, main

HERE = os.path.dirname(os.path.abspath(__file__))
KYTY = os.path.join(HERE, "..", "..", "src", "graphics", "presentation", "link")
A, B, C = "0a" * 32, "0b" * 32, "09" + "0" * 62
DAY = 86400


class FakeKyty:
    """Answers at the socket as link/control.cpp does, with what it is given."""

    def __init__(self, answers):
        self.answers, self.asked = answers, []
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.socket.bind(os.path.join(main.LINK_DIR, "control"))
        self.socket.listen(4)
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        while True:
            try:
                s, _ = self.socket.accept()
            except OSError:
                return
            with s:
                question = s.recv(1000).decode()
                if not question:
                    return
                self.asked.append(question)
                answer = self.answers.get(question)
                if answer is not None:
                    s.send(answer.encode())

    def end(self):  # as one that has crashed: the socket's file stays
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as s:
            s.connect(os.path.join(main.LINK_DIR, "control"))
        self.thread.join(5)
        self.socket.close()


class Link(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)
        self.saved = {n: getattr(main, n) for n in ("_ids", "LINK_DIR")}
        main._ids = lambda: (os.getuid(), os.getgid())
        main.LINK_DIR = os.path.join(self.dir, "kytylink.d")
        self.file = os.path.join(main.LINK_DIR, "devices")
        self.plugin = main.Plugin()

    def tearDown(self):
        for n, v in self.saved.items():
            setattr(main, n, v)
        shutil.rmtree(self.dir, ignore_errors=True)

    def write(self, *lines, end="end\n"):
        os.makedirs(main.LINK_DIR, mode=0o700, exist_ok=True)
        with open(self.file, "w", encoding="utf-8") as f:
            f.write("KytyLink devices 1\n" + "".join(line + "\n" for line in lines) + end)
        os.chmod(self.file, 0o600)
        return self.read()

    def read(self):
        with open(self.file, "rb") as f:
            return f.read()

    def state(self):
        return asyncio.run(self.plugin.get_link())

    def unpair(self, key):
        return asyncio.run(self.plugin.link_unpair(key))

    def allow(self, on):
        return asyncio.run(self.plugin.link_allow(on))

    def test_new_devices_without_a_game(self):
        self.assertEqual(self.allow(False)["may"], "blocked")  # no Kyty has made the folder yet
        new = os.path.join(main.LINK_DIR, "new-devices")
        self.assertEqual([stat.S_IMODE(os.stat(p).st_mode) for p in (main.LINK_DIR, new)], [0o700, 0o600])
        for on, word in ((True, "allowed"), (False, "blocked")):
            r = self.allow(on)
            self.assertEqual((r["ok"], r["running"], r["may"], self.state()["may"]), (True, False, word, word))
            with open(new, encoding="utf-8") as f:
                self.assertEqual(f.read(), word + "\n")
            self.assertEqual(os.listdir(main.LINK_DIR), ["new-devices"])
        for text, mode, may in (("allowed\n", 0o600, "allowed"), ("blocked\n", 0o600, "blocked"),  # Kyty's own (tests/LinkTests.cpp)
                                ("allowed\nwrong 37\n", 0o600, "allowed"), ("allowed\nwrong 99\n", 0o600, "allowed"), ("allowed\nwrong 100\n", 0o600, "blocked"),
                                ("allowed\nwrong 0\n", 0o600, "blocked"), ("allowed\nguessed\n", 0o600, "blocked"),
                                ("blocked\nguessed\n", 0o600, "blocked"), ("blocked\nguessed\ntold\n", 0o600, "blocked"),
                                ("", 0o600, "blocked"), ("allowed", 0o600, "blocked"), ("allowed\n" * 9, 0o600, "blocked"), ("allowed\n", 0o620, "blocked")):
            with open(new, "w", encoding="utf-8") as f:
                f.write(text)
            os.chmod(new, mode)
            self.assertEqual(self.state()["may"], may, (text, mode))
        self.assertEqual(self.allow(True)["may"], "allowed")  # and that is mended
        os.remove(new)
        os.symlink("elsewhere", new)
        self.assertEqual(self.state()["may"], "blocked")
        os.remove(new)
        os.makedirs(os.path.join(new, "full"))  # cannot be read, nor written
        self.assertEqual(self.state()["may"], "blocked")
        self.assertEqual(self.allow(True), {"ok": False, "log": "Cannot be saved"})
        shutil.rmtree(new)
        self.write(*("%064x 1 2 One" % i for i in range(main.LINK_MOST)))
        self.assertEqual(self.state()["may"], "full")
        self.unpair("%064x" % 1)
        self.assertEqual(self.state()["may"], "allowed")
        library = os.path.join(HERE, "..", "..", "3rdparty", "kytylink", "transport", "devices.h")
        if os.path.exists(library):
            with open(library, encoding="utf-8") as f:
                self.assertIn("MAX = %d;" % main.LINK_MOST, f.read())

    def test_an_answer_that_is_not_understood(self):
        """A game that was started before Kyty and the plugin were renewed: the page is there all the same."""
        self.write()
        kyty = FakeKyty({"list": "KytyLink 1\nnew now\nwhat\ndevice\ndevice x\ndevice %s 1 soon One\ndevice %s 1 0 Two\nend\n" % (A, B),
                         "new allowed": "KytyLink 1\nerror not a question\nend\n"})
        s = self.state()
        self.assertEqual((s["ok"], s["running"], s["may"], [d["name"] for d in s["devices"]]), (True, True, None, ["Two"]))
        self.assertEqual(self.allow(True), {"ok": False, "log": "not a question"})
        self.assertFalse(os.path.exists(os.path.join(main.LINK_DIR, "new-devices")))
        kyty.end()

    def test_nobody_was_ever_paired(self):
        empty = {"ok": True, "running": False, "may": "allowed", "guessed": False, "asks": None, "code": None, "devices": [], "saved": True}
        self.assertEqual(self.state(), {**empty, "service": False, "steam": None, "seen_by": None})
        self.assertEqual(self.unpair(A), empty)
        self.assertFalse(os.path.exists(main.LINK_DIR))
        os.mkdir(main.LINK_DIR)
        self.assertEqual(self.state(), {**empty, "service": False, "steam": None, "seen_by": None})

    def test_the_list_without_a_game(self):
        now = int(time.time())
        self.write("%s 1 %d Tablet" % (A, now), "%s 1 %d Living room  phone é" % (B, now - 3 * DAY), "%s 5 0 " % C)
        s = self.state()
        self.assertFalse(s["running"])
        self.assertEqual(s["devices"], [{"id": C, "name": "", "connected": False, "days": -1, "starts": None},
                                        {"id": B, "name": "Living room  phone é", "connected": False, "days": 3, "starts": None},
                                        {"id": A, "name": "Tablet", "connected": False, "days": 0, "starts": None}])
        self.assertEqual(main._link_days(now + 2 * DAY), -1)  # the clock was set back
        self.assertEqual(main._link_days(10 ** 18), -1)
        for wrong in (0, 5, 3 * DAY, 1577836800, main.LINK_FIRST - 1):  # a clock that began in 1970, or in the year of the firmware
            self.assertEqual(main._link_days(wrong), -1, wrong)
        self.assertGreater(main._link_days(main.LINK_FIRST), 365)
        saved = main.time.time
        try:
            main.time.time = lambda: 5  # and now
            self.assertEqual(main._link_days(5), -1)
        finally:
            main.time.time = saved
        library = os.path.join(HERE, "..", "..", "3rdparty", "kytylink", "session", "calendar.cpp")
        if os.path.exists(library):  # (Kyty is also built without it)
            with open(library, encoding="utf-8") as f:
                self.assertIn("FIRST_S = %d;" % main.LINK_FIRST, f.read())

    def test_the_file_as_kyty_writes_it(self):
        """The same lines as in Kyty's tests/LinkTests.cpp (WhoIsPaired), which has the library write them."""
        line = C + " 1700000000 1700086400 Living room  phone"
        self.write(line)
        self.assertEqual(self.state()["devices"][0]["name"], "Living room  phone")
        with open(os.path.join(HERE, "..", "..", "tests", "LinkTests.cpp"), encoding="utf-8") as f:
            text = f.read()
        self.assertIn('"KytyLink devices 1\\n" + one + " 1700000000 1700086400 Living room  phone\\nend\\n"', text)
        self.assertIn('one = "%s"' % C, text)

    def test_unpair_without_a_game(self):
        lines = ["%s 1 2 One" % A, "%s 3 4 Two two" % B, "%s 5 6 Three" % C]
        before = self.write(*lines)
        s = self.unpair(B)
        self.assertEqual([d["id"] for d in s["devices"]], [A, C])
        self.assertEqual(self.read(), before.replace((lines[1] + "\n").encode(), b""))
        self.assertEqual(stat.S_IMODE(os.stat(self.file).st_mode), 0o600)
        self.assertEqual(os.listdir(main.LINK_DIR), ["devices"])
        inode = os.stat(self.file).st_ino
        self.assertTrue(self.unpair(B)["ok"])  # again: nothing is written
        self.assertEqual(os.stat(self.file).st_ino, inode)
        self.unpair(A)
        self.unpair(C)
        self.assertEqual(self.read(), b"KytyLink devices 1\nend\n")
        for wrong in ("", "x", A[:-1], A + "\nend", A.upper()):
            self.assertFalse(self.unpair(wrong)["ok"], wrong)

    def test_one_writer(self):
        """Who has the folder's lock writes. A Kyty that starts or ends has it, and no socket."""
        before = self.write("%s 1 2 One" % A)
        folder = os.open(main.LINK_DIR, os.O_RDONLY)
        fcntl.flock(folder, fcntl.LOCK_EX)
        r = self.unpair(A)
        self.assertEqual((r["ok"], r["log"]), (False, "Kyty is busy: try again"))
        self.assertEqual(self.read(), before)
        self.assertEqual(self.allow(False), {"ok": False, "log": "Kyty is busy: try again"})
        self.assertEqual((len(self.state()["devices"]), self.state()["may"]), (1, "allowed"))  # reading needs none
        os.close(folder)
        self.assertEqual(self.unpair(A)["devices"], [])

    def test_a_damaged_list_is_left_alone(self):
        good = "%s 1 2 One" % A
        for lines, end in ((["rubbish"], "end\n"), ([good, ""], "end\n"), ([good], ""), ([good], "end"), ([good[1:]], "end\n")):
            before = self.write(*lines, end=end)
            self.assertIn("damaged", self.state()["error"])
            r = self.unpair(A)
            self.assertFalse(r["ok"])
            self.assertIn("damaged", r["log"])
            self.assertEqual(self.read(), before)

    def test_no_way_out_of_the_folder(self):
        """The plugin is root and the folder the user's: it follows no link that lies there."""
        secret = os.path.join(self.dir, "elsewhere")
        os.makedirs(secret)
        self.write("%s 1 2 One" % A)
        os.rename(self.file, os.path.join(secret, "devices"))
        os.symlink(os.path.join(secret, "devices"), self.file)
        self.assertIn("error", self.state())
        self.assertFalse(self.unpair(A)["ok"])
        os.remove(self.file)
        new, word = os.path.join(main.LINK_DIR, "new-devices"), os.path.join(secret, "new-devices")
        self.assertEqual(self.allow(True)["may"], "allowed")
        os.rename(new, word)
        os.symlink(word, new)
        self.assertEqual(self.state()["may"], "blocked")
        os.remove(new)
        os.rmdir(main.LINK_DIR)
        os.symlink(secret, main.LINK_DIR)
        self.assertIn("error", self.state())
        self.assertFalse(self.unpair(A)["ok"])

    def test_only_a_socket_is_spoken_to(self):
        self.write("%s 1 2 One" % A)
        control = os.path.join(main.LINK_DIR, "control")
        kyty = FakeKyty({"list": "KytyLink 1\nnew allowed\nend\n"})
        self.assertTrue(self.state()["running"])
        elsewhere = os.path.join(self.dir, "elsewhere")  # another program's, and a link to it
        os.rename(control, elsewhere)
        os.symlink(elsewhere, control)
        self.assertIn("not Kyty's", self.state()["error"])
        self.assertFalse(self.unpair(A)["ok"])
        self.assertEqual(kyty.asked, ["list"])
        os.remove(control)
        for make in (os.mkfifo, os.mkdir, lambda path: open(path, "w").close()):
            make(control)
            self.assertIn("not Kyty's", self.state()["error"])
            os.rmdir(control) if os.path.isdir(control) else os.remove(control)
        self.assertEqual([d["id"] for d in self.state()["devices"]], [A])
        os.rename(elsewhere, control)
        kyty.end()

    def test_with_a_game(self):
        """Then Kyty is asked, and the file is not touched."""
        before = self.write("%s 1 2 One" % A)
        both = "KytyLink 1\nnew allowed\nasks My  tablet\ndevice - 1 0 PC\ndevice %s 0 -1 One \ndevice %s 0 12 \nend\n" % (A, B)
        kyty = FakeKyty({"list": both, "new allowed": "KytyLink 1\nnew allowed\nend\n", "new blocked": "KytyLink 1\nnew blocked\nend\n", "turn-away": both,
                         "unpair " + A: "KytyLink 1\nnew full\nend\n", "unpair " + B: "KytyLink 1\nerror the file cannot be written\nend\n"})
        s = self.state()
        self.assertEqual((s["ok"], s["running"], s["may"], s["asks"]), (True, True, "allowed", "My  tablet"))
        self.assertEqual(s["devices"], [{"id": "", "name": "PC", "connected": True, "days": 0, "starts": True},
                                        {"id": A, "name": "One ", "connected": False, "days": -1, "starts": True},
                                        {"id": B, "name": "", "connected": False, "days": 12, "starts": True}])
        self.assertEqual(self.allow(True)["may"], "allowed")
        self.assertEqual(self.allow(False)["may"], "blocked")
        self.assertFalse(os.path.exists(os.path.join(main.LINK_DIR, "new-devices")))
        self.assertTrue(asyncio.run(self.plugin.link_turn_away())["ok"])
        self.assertEqual(self.unpair(A)["may"], "full")
        self.assertEqual(self.unpair(B), {"ok": False, "log": "the file cannot be written"})
        kyty.answers["list"] = "KytyLink 1\nnew locked 1766929380\nend\n"  # a game that was started before the update: it is left out
        s = self.state()
        self.assertIs(s["saved"], True)
        self.assertEqual((s["ok"], s["may"], kyty.asked.pop()), (True, None, "list"))
        kyty.answers["list"] = "KytyLink 1\nnew allowed\nnot-saved\nend\n"  # as long as its file cannot be written after Unpair
        s = self.state()
        self.assertEqual((s["ok"], s["devices"], s["saved"], kyty.asked.pop()), (True, [], False, "list"))
        self.assertEqual(kyty.asked, ["list", "new allowed", "new blocked", "turn-away", "unpair " + A, "unpair " + B])
        self.assertEqual(self.read(), before)
        kyty.answers = {}  # it hangs up
        self.assertEqual(self.state()["error"], "Kyty does not answer")
        self.assertFalse(self.unpair(A)["ok"])
        self.assertEqual(self.read(), before)
        kyty.end()  # a crash: the file is ours again
        self.assertEqual([d["id"] for d in self.state()["devices"]], [A])
        self.assertEqual(asyncio.run(self.plugin.link_turn_away()), {"ok": False, "log": "KytyLink not running"})
        self.assertEqual((self.allow(False)["may"], self.state()["may"]), ("blocked", "blocked"))
        self.assertEqual(self.unpair(A)["devices"], [])

    def test_a_block_by_kyty_stays_its_own(self):
        """Without a Kyty that answers: "blocked" by the player as well changes nothing, "allowed" sets back what was counted."""
        self.write()
        new = os.path.join(main.LINK_DIR, main.LINK_NEW)
        def has(text=None):
            if text is not None:
                with open(os.open(new, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w") as f:
                    f.write(text)
            with open(new) as f:
                return f.read()
        has("blocked\nguessed\ntold\n")
        self.assertEqual(self.allow(False)["may"], "blocked")
        self.assertEqual(has(), "blocked\nguessed\ntold\n")
        self.assertEqual(self.allow(True)["may"], "allowed")
        self.assertEqual(has(), "allowed\n")
        has("allowed\nwrong 37\n")
        self.allow(False)
        self.assertEqual(has(), "blocked\n")

    def test_the_words_are_kytys(self):
        with open(os.path.join(KYTY, "control.cpp"), encoding="utf-8") as f:
            text = f.read()
        for word in ("list", "new allowed", "new blocked", "turn-away", "unpair "):
            self.assertIn('"%s"' % word, text)
        self.assertIn('"not-saved\\n"', text)
        self.assertIn('"guessed\\n"', text)
        self.assertIn('"told"', text)
        for word in ("new allowed", "new blocked", "new full"):
            self.assertIn('"%s\\n"' % word, text)
        for word in ("asks ", "device ", "error "):
            self.assertIn('"%s' % word, text)
        self.assertIn('HEAD   = "%s\\n"' % main.LINK_HEAD, text)
        self.assertIn('folder + "/control"', text)
        with open(os.path.join(KYTY, "pairing.cpp"), encoding="utf-8") as f:
            text = f.read()
        for word in ('"%s"' % main.LINK_NEW, '"allowed\\n"', '"blocked\\n"'):
            self.assertIn(word, text)

    def test_the_entry_steam_is_kytys(self):
        """Switch, program and argument by the names that Kyty has for them."""
        src = os.path.join(HERE, "..", "..", "src")
        with open(os.path.join(src, "link_steam/entrySwitch.h"), encoding="utf-8") as f:
            self.assertIn('/ "%s"' % os.path.basename(main.LINK_STEAM), f.read())
        with open(os.path.join(src, "link_service/steamHere.cpp"), encoding="utf-8") as f:
            self.assertIn('"%s"' % main.LINK_STEAM_UNIT, f.read())
        with open(os.path.join(src, "link_steam/steamProgram.cpp"), encoding="utf-8") as f:
            self.assertIn('"%s"' % main.LINK_STEAM_MARK.decode(), f.read())
        with open(os.path.join(src, "link_steam/steamOff.cpp"), encoding="utf-8") as f:
            self.assertNotIn(main.LINK_STEAM_MARK.decode(), f.read())
        with open(os.path.join(src, "main.cpp"), encoding="utf-8") as f:
            text = f.read()
        for word in main.KYTY_NO_GAME:
            self.assertIn('== "%s"' % word.decode(), text)

    def test_the_page_calls_what_there_is(self):
        with open(os.path.join(HERE, "..", "src", "api.ts"), encoding="utf-8") as f:
            names = re.findall(r'"(get_link|link_\w+)"', f.read())
        self.assertEqual(names, ["get_link", "link_allow", "link_turn_away", "link_starts", "link_watch", "link_steam", "link_unpair"])
        for name in names:
            self.assertTrue(callable(getattr(self.plugin, name)))


if __name__ == "__main__":
    unittest.main()
