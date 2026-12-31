#!/usr/bin/env python3
"""Merges VI-Patch's files for 01.002.001 and 01.002.002 with their port to 01.003.001 into one PS Patch System file.

usage: merge.py PORT.json OUT.xml UPSTREAM.xml...

The upstream files (github.com/ZiZc3/VI-Patch, fetched at build time) are taken as they are: each patch keeps its name,
note and AppVer. For the port, every patch of the first file gets a copy with AppVer = the port's version and the lines of
PORT.json. The file is for all of the port's title ids; Kyty applies a patch only to the version in its AppVer
(src/loader/gamePatch.cpp). Patches in the port's "leave_out" are dropped for every version. A patch name the port does not
have stops the build: a newer upstream release needs its new patches ported first."""
import json
import sys
import xml.etree.ElementTree as ET


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding='utf-8') as f:
        port = json.load(f)
    roots = [ET.parse(p).getroot() for p in sys.argv[3:]]
    out = ET.Element('Patch')
    ids = ET.SubElement(out, 'TitleID')
    for i in port['title_ids']:
        ET.SubElement(ids, 'ID').text = i
    skip, first = port['leave_out'], []
    for n, root in enumerate(roots):
        for m in root.iter('Metadata'):
            if m.get('Name') not in skip:
                out.append(m)
                if n == 0:
                    first.append(m)
    names = {m.get('Name') for m in first}
    ported = set(port['patches']) - set(skip)
    if names != ported:
        sys.exit('merge.py: patches differ from the port: %s' % ', '.join(sorted(names ^ ported)))
    for m in first:
        c = ET.SubElement(out, 'Metadata', dict(m.attrib, AppVer=port['version']))
        lines = ET.SubElement(c, 'PatchList')
        for l in port['patches'][m.get('Name')]:
            ET.SubElement(lines, 'Line', Type='bytes', Address=l['address'], Value=l['value'])
    ET.indent(out)
    with open(sys.argv[2], 'wb') as f:
        f.write(b'<?xml version="1.0" encoding="utf-8"?>\n')
        f.write(('<!-- %s Port: %s -->\n' % (port['credits'], port['version'])).encode())
        f.write(ET.tostring(out, encoding='utf-8') + b'\n')


main()
