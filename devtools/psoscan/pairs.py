"""pairs <Data folder> [out: f4rhi_pso_pairs.txt]

The pairs of shaders one technique number can select, per family, with the engine's own reducers (reducers.py);
families without a reducer here (the image-space blocks, the renderer's own) pair vertex id n with pixel id n.
The optional output is the pair list F4RHI_PSOSPEC reads (hashes only; derived from the game's files: not for the
repository)."""
from . import shaderpkg
from .reducers import REDUCERS, technique_for


def pairs_of(pkg, name):
    fam = pkg.families[name]
    out = []
    if name in REDUCERS:
        tess = REDUCERS[name][2]
        for v in fam["vs"].values():
            for p in fam["ps"].values():
                t = technique_for(name, v.id, p.id)
                if t is None:
                    continue
                h = d = None
                if tess and tess(t) is not None:
                    h, d = fam["hs"].get(tess(t)), fam["ds"].get(tess(t))
                    if h is None or d is None:
                        h = d = None
                out.append((v, p, h, d, t))
    else:
        for i, v in fam["vs"].items():
            p = fam["ps"].get(i)
            if p is not None:
                out.append((v, p, None, None, i))
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    pkg = shaderpkg.Package(shaderpkg.load_fxp(argv[1]))
    if pkg.problem:
        print("the package does not read to its end: " + pkg.problem)
    lines = set()
    total = 0
    image = [0, 0, 0]
    for name, fam in pkg.families.items():
        ps = pairs_of(pkg, name)
        for v, p, h, d, t in ps:
            lines.add("%016x %016x %016x %016x" % (v.fnv, p.fnv, h.fnv if h else 0, d.fnv if d else 0))
        for v in fam["vs"].values():
            lines.add("%016x %016x %016x %016x" % (v.fnv, 0, 0, 0))
        total += len(ps)
        if fam["group"] == "ImageSpace":
            image[0] += len(fam["vs"]); image[1] += len(fam["ps"]); image[2] += len(ps)
        elif fam["vs"]:
            print("%-22s %4d vs %4d ps %3d hs %3d ds: %6d pairs of %7d combinations (%d with hull and domain)" % (
                name, len(fam["vs"]), len(fam["ps"]), len(fam["hs"]), len(fam["ds"]), len(ps), len(fam["vs"]) * len(fam["ps"]), sum(1 for x in ps if x[2])))
    print("%-22s %4d vs %4d ps: %6d pairs" % ("image space (all)", image[0], image[1], image[2]))
    print("%d pairs in all; %d distinct lines by bytecode (with each vertex shader alone)" % (total, len(lines)))
    if len(argv) > 2:
        with open(argv[2], "w", newline="\n") as f:
            f.write("# vertex pixel hull domain: FNV-1a 64 of each shader's original bytecode; 0: none\n")
            for line in sorted(lines):
                f.write(line + "\n")
    return 0
