#!/usr/bin/env python3
"""Takes ShadersFX/Shaders011.fxp out of "Fallout4 - Shaders.ba2" (a general BA2 archive with one file).

    python -I rhi/lighting/tools/extract_fxp.py "<game>/Data/Fallout4 - Shaders.ba2" .local/ggx/Shaders011.fxp

The output is game data: it must go under .local/ (ignored by git) or outside the repository.
"""
import struct
import sys
import zlib


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    data = open(argv[1], "rb").read()
    magic, _version, kind, count, _names = struct.unpack_from("<4sI4sIQ", data, 0)
    if magic != b"BTDX" or kind != b"GNRL":
        raise SystemExit("not a general BA2 archive")
    best = None
    for i in range(count):
        _nh, _ext, _dh, _flags, offset, packed, unpacked, _pad = struct.unpack_from("<I4sIIQIII", data, 24 + 36 * i)
        if best is None or unpacked > best[2]:
            best = (offset, packed, unpacked)
    offset, packed, unpacked = best
    blob = zlib.decompress(data[offset:offset + packed]) if packed else data[offset:offset + unpacked]
    if len(blob) != unpacked:
        raise SystemExit("size mismatch")
    open(argv[2], "wb").write(blob)
    print("%s: %d bytes (%d file(s) in the archive)" % (argv[2], len(blob), count))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
