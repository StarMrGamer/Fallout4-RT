"""testblob <Data folder> <out file>

For the offline measurement only (rhi\\hitch\\test\\hitch_test.cpp, phase "plan" with -shaders): every distinct shader of
the game's package in one file, so that a test program can create them as the game does at start-up. Layout: "F4SHDRS1",
uint32 count, then for each shader uint32 stage (0 vertex, 1 pixel, 2 hull, 3 domain, 4 compute), uint32 size, bytes.
THE OUTPUT IS THE GAME'S BYTECODE: it stays in a private folder (.local) and is never committed or sent anywhere."""
import struct

from . import shaderpkg

STAGES = {"vs": 0, "ps": 1, "hs": 2, "ds": 3, "cs": 4}


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    pkg = shaderpkg.Package(shaderpkg.load_fxp(argv[1]))
    seen, out = set(), bytearray()
    for s in pkg.shaders:
        if s.fnv in seen or s.stage not in STAGES:
            continue
        seen.add(s.fnv)
        out += struct.pack("<II", STAGES[s.stage], s.size) + pkg.blob(s)
    with open(argv[2], "wb") as f:
        f.write(b"F4SHDRS1" + struct.pack("<I", len(seen)))
        f.write(out)
    print("%d distinct shaders, %.1f MB written to %s (the game's bytecode: keep it private)" % (len(seen), len(out) / 1048576.0, argv[2]))
    return 0
