#!/usr/bin/env python3
"""Make a copy of the level editor jar whose "Test" button launches our recompiled game.

The original jar runs the (32-bit Intel, no longer runnable) executable
    TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame log level editorcache/test
This copies the jar and replaces that one string constant with the path of test_launch.sh.
usage: patch_editor_jar.py <original jar> <patched jar> <launcher path>
"""
import struct, sys, zipfile

OLD = b'TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame'
CLS = 'com/grip/gui/TIGEditor$13.class'

def patch_class(data, new):
    n = struct.unpack('>H', data[8:10])[0]
    i, k = 10, 1
    while k < n:
        t = data[i]
        if t == 1:
            l = struct.unpack('>H', data[i+1:i+3])[0]
            if data[i+3:i+3+l] == OLD:
                nb = new.encode('utf-8')
                return data[:i+1] + struct.pack('>H', len(nb)) + nb + data[i+3+l:]
            i += 3 + l
        elif t in (3, 4, 9, 10, 11, 12, 17, 18): i += 5
        elif t in (5, 6): i += 9; k += 1
        elif t in (7, 8, 16, 19, 20): i += 3
        elif t == 15: i += 4
        else: raise SystemExit('unknown constant pool tag %d' % t)
        k += 1
    raise SystemExit('launch string not found in %s (already patched, or a different editor version?)' % CLS)

def main():
    src, dst, launcher = sys.argv[1:4]
    with zipfile.ZipFile(src) as zin, zipfile.ZipFile(dst, 'w', zipfile.ZIP_DEFLATED) as zout:
        for item in zin.infolist():
            data = zin.read(item.filename)
            if item.filename == CLS: data = patch_class(data, launcher)
            zout.writestr(item, data)
    print('patched editor written to', dst)

main()
