"""A recorded pipeline cache in terms of the game's shaders.

    python -I -m devtools.psoscan.recorded <Data folder> <f4rhi_shaders.bin or -> <cache file> [out.tsv]

Every pipeline of the file with its shaders named (family.stage.id, "dxil" or "orig" form, or "?" for bytecode that
is neither the game's nor the package's: the layer's own passes and the GGX replacements), layout, states and targets.
Checks on the way that the key arithmetic here is the layer's (every record must hash to its own key).
"""
import sys
from collections import Counter

from . import cachefile as cf
from . import shaderpkg


def load(data_dir, package_path, cache_path, rt=False):
    pkg = shaderpkg.Package(shaderpkg.load_fxp(data_dir))
    if package_path and package_path != "-":
        pkg.attach_replacements(package_path, rt)
    header, pipelines, shaders = cf.read(cache_path)
    by_key = {}
    for s in pkg.shaders:
        by_key.setdefault(s.key_orig[0], (s, "orig"))
        if s.key_dxil:
            by_key.setdefault(s.key_dxil[0], (s, "dxil"))
    sums = {k: cf.ShaderSum(v[1]) for k, v in shaders.items()}
    rows = []
    bad = 0
    for key, (check, desc, size) in pipelines.items():
        if len(desc) < cf.STORED:
            continue
        d = cf.unpack_desc(desc)
        if d["compute"]:
            names = [by_key.get(d["shaders"][0][0], (None, "?"))]
            rows.append((key, d, names, size))
            continue
        got = cf.stable_key(d, [sums.get(s[0]) if s[0] else None for s in d["shaders"]])
        if got != (key, check):
            bad += 1
        rows.append((key, d, [by_key.get(s[0], (None, "?")) if s[0] else None for s in d["shaders"]], size))
    return pkg, header, rows, shaders, bad


def name(n):
    if n is None:
        return "-"
    s, form = n
    return "?" if s is None else "%s.%s.%x:%s" % (s.family, s.stage, s.id, form)


def main(argv):
    if len(argv) < 4:
        print(__doc__)
        return 2
    pkg, header, rows, shaders, bad = load(argv[1], argv[2], argv[3])
    print("%d pipelines, %d shader records; %d descriptions do not hash to their key" % (len(rows), len(shaders), bad))
    fam = Counter()
    for key, d, names, size in rows:
        v = names[0]
        fam[("compute " if d["compute"] else "") + (v[0].family if v and v[0] else "?") + (" / " + (names[1][0].family if names[1] and names[1][0] else "?" if names[1] else "-") if not d["compute"] else "")] += 1
    for k, n in sorted(fam.items(), key=lambda x: -x[1]):
        print("%5d  %s" % (n, k))
    if len(argv) > 4:
        with open(argv[4], "w", newline="\n") as f:
            for key, d, names, size in sorted(rows, key=lambda r: [name(n) for n in r[2]]):
                f.write("\t".join(["%016x" % key] + [name(n) for n in names] + [
                    "L:" + ",".join("%s%d/%d/%d/%d" % (e[0], e[1], e[2], e[3], e[4]) for e in d["layout"]),
                    "B:%d,%d," % (d["a2c"], d["independent"]) + ";".join(",".join(str(x) for x in t) for t in d["blend"][:max(1, d["targets"])]),
                    "R:" + ",".join(str(x) for x in d["raster"]), "Z:" + ",".join(str(x) for x in d["depth"]),
                    "T:%d,%d,%d" % (d["topology"], d["strip"], d["sample_mask"]), "RT:" + ",".join(str(x) for x in d["rtv"][:d["targets"]]), "DS:%d" % d["dsv"], "blob:%d" % size]) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
