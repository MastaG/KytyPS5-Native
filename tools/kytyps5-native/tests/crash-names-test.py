#!/usr/bin/env python3
"""kytyps5-crash-names.py: the table from a link map, and names for the last call stack of a log."""
import importlib.util, io, os, shutil, sys, tempfile, unittest
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('names', os.path.join(HERE, '../kytyps5-crash-names.py'))
names = importlib.util.module_from_spec(spec)
spec.loader.exec_module(names)

MAP = '''             VMA              LMA     Size Align Out     In      Symbol
             2e0              2e0       1c     1 .interp
            1000             1000      300    16 .text
            1000             1000      100    16         a.o:(.text._Z5firstv)
            1000             1000      100     1                 first(int, std::vector<int>&)
            1100             1100       80    16         b.o:(.text._Z6secondv)
            1100             1100       80     1                 second()
            1200             1200        0     1                 a_label
            2000             2000       40     8 .data
            2000             2000       40     8         a.o:(.data.x)
            2000             2000       40     1                 not_a_function
'''
LOG = '''call stack (2):
  [ 0] 0000556fae299136 kyty+0x1190
--- Error ---
old run
call stack (5):
  [ 0] 0000556fae299100 kyty+0x1100
  [ 1] 00000009100cf2f9 libc.prx+0x62f9
       rbx=1 r12=2
  [ 2] 0000556fae299100 kyty+0x1100
  [ 3] 0000556fae299190 kyty+0x1190 (a guess)
  [ 4] 00000009100cf2f9 eboot+0x10
--- Error ---
'''


class CrashNames(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.emulator = self.path('kyty_emulator')
        shutil.copy(sys.executable, self.emulator) # (any program with a build id)
        with open(self.path('map'), 'w') as f: f.write(MAP)
        with open(self.path('log'), 'w') as f: f.write(LOG)
        if not names.build_id(self.emulator): self.skipTest('this python has no build id')

    def path(self, name): return os.path.join(self.dir, name)

    def said(self, *args):
        out = io.StringIO()
        with redirect_stdout(out): names.main(list(args))
        return out.getvalue()

    def table(self): self.said('--table', self.path('map'), self.emulator, self.emulator + '.names.gz')

    def test_map(self):
        self.assertEqual(names.read_map(MAP.splitlines()), [(0x1000, 0x100, 'first(int, std::vector<int>&)'), (0x1100, 0x80, 'second()')])

    def test_names(self):
        self.table()
        self.assertEqual(self.said(self.path('log'), '0', self.emulator).splitlines(), [
            '== the crash, with names:',
            '   [ 0] kyty+0x1100  second()',
            '   [ 1] libc.prx+0x62f9',
            '   [ 2] kyty+0x1100  first(int, std::vector<int>&)', # (behind a call at the end of the function before)
            '   [ 3] kyty+0x1190 (a guess)', # (between two functions)
            '   [ 4] eboot+0x10'])

    def test_nothing_to_say(self):
        self.assertEqual(self.said(self.path('log'), '0', self.emulator), '') # no table
        self.table()
        self.assertEqual(self.said(self.path('log'), str(len(LOG)), self.emulator), '') # no crash in this run
        with open(self.emulator, 'rb') as f: program = f.read()
        build = bytes.fromhex(names.build_id(self.emulator))
        with open(self.emulator, 'wb') as f: f.write(program.replace(build, build[::-1]))
        self.assertIn('of another build', self.said(self.path('log'), '0', self.emulator))


if __name__ == '__main__': unittest.main()
