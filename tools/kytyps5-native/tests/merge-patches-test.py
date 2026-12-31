#!/usr/bin/env python3
"""beta/patches/merge.py: the title's patch file that the packages ship, made of made-up upstream files (the port's patch names, one line each), the real
port and Kyty's own patches (beta/patches/own). Usage: python3 tools/kytyps5-native/tests/merge-patches-test.py. Exit status 0 when every check passed."""
import json, os, shutil, subprocess, sys, tempfile
import xml.etree.ElementTree as ET

PATCHES = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../beta/patches')
fails = 0


def check(name, ok):
    global fails
    print(('ok   ' if ok else 'FAIL ') + name)
    fails += not ok


def lines(m):
    return [dict(l.attrib) for l in m.iter('Line')]


with tempfile.TemporaryDirectory() as t:
    shutil.copytree(PATCHES, t + '/p')
    port_file = t + '/p/PPSA38500-01.003.001.json'
    port = json.load(open(port_file))
    own_file = t + '/p/own/PPSA38500.xml'
    own = list(ET.parse(own_file).getroot().iter('Metadata'))

    def merge(names):
        up = []
        for v in ('01.002.001', '01.002.002'):
            root = ET.Element('Patch')
            for i, n in enumerate(names):
                m = ET.SubElement(root, 'Metadata', Title='x', Name=n, Note='', Author='', PatchVer='1.0', AppVer=v, AppElf='eboot.bin')
                ET.SubElement(ET.SubElement(m, 'PatchList'), 'Line', Type='bytes', Address=hex(0x400000 + i), Value='90')
            up.append('%s/%s.xml' % (t, v))
            ET.ElementTree(root).write(up[-1])
        r = subprocess.run([sys.executable, t + '/p/merge.py', port_file, t + '/out.xml'] + up, capture_output=True, text=True)
        return r.returncode, r.stderr

    names = list(port['patches']) + [n for n in port['leave_out'] if n not in port['patches']]
    code, err = merge(names)
    check('merges: ' + err.strip(), code == 0)
    out = ET.parse(t + '/out.xml').getroot()
    got = {(m.get('AppVer'), m.get('Name')): m for m in out.iter('Metadata')}
    check('no patch twice', len(got) == len(list(out.iter('Metadata'))))
    check('the title ids of the port', [i.text for i in out.iter('ID')] == port['title_ids'])
    left = {'Freecam', 'Unlock FPS', '60 FPS', '40 FPS'}
    check('left out for every version', left <= set(port['leave_out']) and not any(n in port['leave_out'] for _, n in got))
    kept = [n for n in names if n not in port['leave_out']]
    check('the others for each version', all((v, n) in got for n in kept for v in ('01.002.001', '01.002.002', port['version'])))
    check('own patches, line by line', own and all(lines(got[m.get('AppVer'), m.get('Name')]) == lines(m) and got[m.get('AppVer'), m.get('Name')].attrib == m.attrib for m in own))
    check('own lines say what they replace', all(len(l['Expect']) == len(l['Value']) > 0 for m in own for l in lines(m)))
    mine = [(int(l['Address'], 16), len(l['Value']) // 2) for m in own if m.get('AppVer') == port['version'] for l in lines(m)]
    ported = [(int(l['address'], 16), len(l['value']) // 2, n) for n, p in port['patches'].items() for l in p]
    clash = {n for a, k in mine for b, s, n in ported if a < b + s and b < a + k}
    check('no byte of an own patch in a ported one %s' % (sorted(clash) or ''), not clash)

    code, err = merge(names + ['Something new'])
    check('a new patch upstream stops it', code != 0 and 'Something new' in err)
    text = open(own_file).read()
    open(own_file, 'w').write(text.replace('<ID>PPSA29660</ID>', ''))
    check('an own file for other title ids stops it', merge(names)[0] != 0)
    open(own_file, 'w').write(text.replace('Name="%s"' % own[0].get('Name'), 'Name="%s"' % kept[0]))
    check('an own patch with a name that is there stops it', merge(names)[0] != 0)
    os.remove(own_file)
    check('no own patches: merges', merge(names)[0] == 0)
sys.exit(1 if fails else 0)
