#!/usr/bin/env python3
import struct, subprocess, sys, tempfile
from pathlib import Path
REQUIRED = {
    'icon_16x16.png': 16,
    'icon_16x16@2x.png': 32,
    'icon_32x32.png': 32,
    'icon_32x32@2x.png': 64,
    'icon_128x128.png': 128,
    'icon_128x128@2x.png': 256,
    'icon_256x256.png': 256,
    'icon_256x256@2x.png': 512,
    'icon_512x512.png': 512,
    'icon_512x512@2x.png': 1024,
}
def pngs(data):
    count = struct.unpack_from('<H', data, 4)[0]
    found = {}
    for i in range(count):
        w, h, c, r, p, b, nbytes, offset = struct.unpack_from('<BBBBHHII', data, 6 + i * 16)
        width = w or 256
        blob = data[offset:offset + nbytes]
        if blob.startswith(b'\x89PNG\r\n\x1a\n'):
            found[width] = blob
    return found
def main():
    src = Path(sys.argv[1])
    dest = Path(sys.argv[2])
    found = pngs(src.read_bytes())
    if 256 not in found:
        raise SystemExit('ico has no 256px png')
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        raw = root / 'raw'
        raw.mkdir()
        for size, blob in found.items():
            (raw / ('%d.png' % size)).write_bytes(blob)
        iconset = root / 'HarkenSearch.iconset'
        iconset.mkdir()
        for name, size in REQUIRED.items():
            target = iconset / name
            exact = raw / ('%d.png' % size)
            if exact.exists():
                target.write_bytes(exact.read_bytes())
                continue
            base = max(s for s in found if s <= size)
            subprocess.check_call(['sips', '-z', str(size), str(size), str(raw / ('%d.png' % base)), '--out', str(target)], stdout=subprocess.DEVNULL)
        subprocess.check_call(['iconutil', '-c', 'icns', str(iconset), '-o', str(dest)])
if __name__ == '__main__':
    main()
