"""misses <Data folder> <miss file> [<scan file>] [--out out.tsv]

The miss file of a run with F4RHI_PSOPLAN=1 (<cache file>.plan.miss beside the game's executable; rhi/native/n11_plan.h):
every pipeline a draw needed that neither the cache file nor the plan's store had, in the plan's own form (shaders by
the hash of their original bytecode). Each is named by family and technique; with a scan file the plan is built again
and the part of the pipeline it lacks is worked out here in full (which of targets / blend / rasterizer / depth), the
form the generator's rules are written in. The DLL's own reason (0 to 5, see Miss in n11_plan.h) is printed beside it."""
import struct
import sys
from collections import Counter, defaultdict

from . import cachefile as cf
from . import plan as planner
from . import shaderpkg

DLL_REASON = ("planned, not there", "state", "layout", "shaders never together", "shader unknown to the plan", "before the plan was read")


def read(path):
    with open(path, "rb") as f:
        data = f.read()
    at, out = 0, []
    while at + 8 <= len(data):
        size, why = struct.unpack_from("<II", data, at)
        if size < cf.STORED or at + 8 + size > len(data):
            break
        out.append((why, data[at + 8:at + 8 + size]))
        at += 8 + size
    return out


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    rest = [a for a in argv[3:] if not a.startswith("--")]
    if "--out" in argv:
        rest.remove(argv[argv.index("--out") + 1])
    pkg = shaderpkg.Package(shaderpkg.load_fxp(argv[1]))
    by_fnv = {}
    for s in pkg.shaders:
        by_fnv.setdefault(s.fnv, s)
    per_set, vs_planned = None, set()
    if rest:
        records, _fp = planner.read_scan(rest[0])
        per_set = defaultdict(list)
        for (fn, state), _layer in planner.build(pkg, records).entries.items():
            if state != b"compute":
                per_set[fn].append(cf.unpack_desc(state))
        vs_planned = {fn[0] for fn in per_set}
    why_all, rows = Counter(), []
    for dll_why, desc in read(argv[2]):
        d = cf.unpack_desc(desc)
        fn = tuple(k[0] for k in d["shaders"])
        ss = [by_fnv.get(f) if f else None for f in fn]
        names = ["-" if not f else (s.family + "." + s.stage + "." + "/".join("%x" % x.id for x in pkg.by_fnv[s.fnv][:6])) if s else "?%016x" % f for f, s in zip(fn, ss)]
        if any(f and s is None for f, s in zip(fn, ss)):
            reason = "a shader that is not the game's (own pass, replaced by the lighting hook, Scaleform)"
        elif per_set is None:
            reason = DLL_REASON[dll_why] if dll_why < len(DLL_REASON) else "?"
        elif fn not in per_set:
            reason = "shaders never planned together" if fn[0] in vs_planned else "vertex shader never planned"
        else:
            same_layout = [x for x in per_set[fn] if x["layout"] == d["layout"]]
            if not same_layout:
                reason = "layout"
            else:
                parts = []
                for name, get in (("targets", lambda x: (x["rtv"], x["dsv"], x["targets"])), ("blend", lambda x: (x["blend"], x["independent"], x["a2c"])),
                                  ("raster", lambda x: x["raster"]), ("depth", lambda x: x["depth"]), ("topology", lambda x: (x["topology"], x["strip"], x["sample_mask"]))):
                    if not any(get(x) == get(d) for x in same_layout):
                        parts.append(name)
                reason = "state: " + ("+".join(parts) if parts else "combination") if parts or dll_why else "planned (not compiled when the draw came, a shader not live then, or refused)"
        family = ss[0].family if ss[0] is not None and ss[0].group != "ImageSpace" else "image space" if ss[0] is not None else "?"
        why_all[reason + " [" + family + "]"] += 1
        rows.append((reason, DLL_REASON[dll_why] if dll_why < len(DLL_REASON) else "?", names, d))
    print("%d misses" % len(rows))
    for k, n in sorted(why_all.items(), key=lambda x: -x[1]):
        print("  %4d  %s" % (n, k))
    if "--out" in argv:
        with open(argv[argv.index("--out") + 1], "w", newline="\n") as f:
            for reason, dll, names, d in sorted(rows, key=lambda r: (r[0], r[2])):
                f.write("\t".join([reason, dll] + names + [",".join("%s%d/%d/%d/%d" % e[:5] for e in d["layout"]),
                                                           "RT:" + ",".join(str(x) for x in d["rtv"][:d["targets"]]) + "/%d" % d["dsv"],
                                                           "B:%d " % d["independent"] + " ".join("%d:%d/%d,%d/%d,w%x" % (t[0], t[2], t[3], t[5], t[6], t[9]) for t in d["blend"][:max(1, d["targets"])]),
                                                           "R:cull%d,bias%d" % (d["raster"][1], d["raster"][3]), "Z:" + ",".join(str(x) for x in d["depth"]), "T:%d" % d["topology"]]) + "\n")
    return 0
