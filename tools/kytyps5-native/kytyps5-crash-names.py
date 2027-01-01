#!/usr/bin/env python3
"""Names for Kyty's own places in a crash report.

  kytyps5-crash-names.py --table <link map> <emulator> <out.gz>   the table of a build, from the map its linker wrote
  kytyps5-crash-names.py <log> [<from byte>] [<emulator>]         the last call stack of the log, with names

The emulator carries no function names (it is stripped), so a report says kyty+0x141f136. The table lies beside the emulator as
kyty_emulator.names.gz and names the build it belongs to; with another build's table nothing is said.
"""
import bisect, gzip, os, re, struct, sys


def build_id(path):
    """The linker's id of an ELF file, '' without one."""
    with open(path, 'rb') as f:
        head = f.read(64)
        if head[:4] != b'\x7fELF' or head[4] != 2: return ''
        at, size, count = struct.unpack_from('<Q', head, 32)[0], *struct.unpack_from('<HH', head, 54)
        for i in range(count):
            f.seek(at + i * size)
            kind, _, offset, _, _, length = struct.unpack('<IIQQQQ', f.read(40))
            if kind != 4: continue # PT_NOTE
            f.seek(offset)
            notes, n = f.read(length), 0
            while n + 12 <= len(notes):
                owner, data, what = struct.unpack_from('<III', notes, n)
                begin = n + 12 + (owner + 3 & ~3)
                if what == 3 and notes[n + 12:n + 12 + owner] == b'GNU\0': return notes[begin:begin + data].hex()
                n = begin + (data + 3 & ~3)
    return ''


def read_map(lines):
    """(address, size, name) of each function in an lld link map."""
    inside, found = False, {}
    for line in lines:
        m = re.match(r'^ *([0-9a-f]+) +[0-9a-f]+ +([0-9a-f]+) +\d+( +)(\S.*)$', line)
        if not m: continue
        indent, name = len(m.group(3)), m.group(4)
        if indent == 1: inside = name == '.text' # an output section
        elif inside and indent > 9 and int(m.group(2), 16): found[int(m.group(1), 16)] = (int(m.group(2), 16), name[:300])
    return [(a, *found[a]) for a in sorted(found)]


def write_table(link_map, emulator, out):
    with open(link_map, encoding='utf-8', errors='replace') as f: rows = read_map(f)
    if not rows or not build_id(emulator): raise SystemExit('no functions in %s, or no build id in %s' % (link_map, emulator))
    with open(out, 'wb') as raw, gzip.GzipFile(fileobj=raw, mode='wb', compresslevel=9, mtime=0) as f:
        f.write(('build %s\n' % build_id(emulator)).encode())
        for a, size, name in rows: f.write(('%x %x %s\n' % (a, size, name)).encode())
    print('%d functions' % len(rows))


def read_table(path, emulator):
    with gzip.open(path, 'rt', encoding='utf-8') as f:
        if f.readline().strip() != 'build ' + build_id(emulator): return None
        return [(int(a, 16), int(size, 16), name) for a, size, name in (line.rstrip('\n').split(' ', 2) for line in f)]


def name_at(rows, starts, address):
    i = bisect.bisect_right(starts, address) - 1
    return rows[i][2] if i >= 0 and address - rows[i][0] < rows[i][1] else ''


def last_stack(text):
    """(number, place, ' (a guess)' or '') of each frame of the last call stack."""
    at = text.rfind('\ncall stack (')
    return re.findall(r'^  \[ *(\d+)\] [0-9a-f]+ (\S+?\+0x[0-9a-f]+)( \(a guess\))?', text[at:].split('\n--- ', 1)[0], re.M) if at >= 0 else []


def main(args):
    if args[:1] == ['--table'] and len(args) == 4: return write_table(*args[1:])
    if not args or args[0].startswith('-'): raise SystemExit(__doc__)
    emulator = args[2] if len(args) > 2 else os.path.join(os.path.dirname(os.path.realpath(__file__)), 'kyty_emulator')
    with open(args[0], 'rb') as f:
        f.seek(max(int(args[1]) if len(args) > 1 else 0, os.path.getsize(args[0]) - 4000000))
        frames = last_stack(f.read().decode('utf-8', 'replace'))
    table = emulator + '.names.gz'
    if not any(place.startswith('kyty+') for _, place, _ in frames) or not os.path.exists(table): return
    rows = read_table(table, emulator)
    if rows is None: return print('== the crash: no names, %s is of another build' % os.path.basename(table))
    starts = [r[0] for r in rows]
    print('== the crash, with names:')
    for number, place, guess in frames:
        # (a return address is the instruction behind the call, which may be the next function's first)
        name = name_at(rows, starts, int(place[7:], 16) - (number != '0')) if place.startswith('kyty+') else ''
        print('   [%2s] %s%s%s' % (number, place, guess, '  ' + name if name else ''))


if __name__ == '__main__': main(sys.argv[1:])
