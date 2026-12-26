#!/usr/bin/env python3
"""Round-trip verification of the recovered shaders (checks S2, S3).

Usage (after extract.py and pipeline.py decompile / compile):
    python -I devtools/shaders/verify.py static                 signatures and bindings: original vs fxc vs dxc
    python -I devtools/shaders/verify.py cases [--seeds 1-8] [--name main] [--weak-only]
                                                                writes cases_<name>.txt and the feeder shaders;
                                                                --weak-only: only shaders whose original output
                                                                had fewer than 10 distinct values so far
    python -I devtools/shaders/verify.py run --adapter WARP [--name main]   runs harness/f4shadertest.exe,
                         [--skip-lost-on WARP] [--label X]      results_<adapter or label>_<name>.tsv;
                                                                --skip-lost-on leaves out cases that timed out
                                                                on another adapter; --label names the result
                                                                set when the same adapter runs another build
                                                                (see F4SHADER_DXIL_DIR in pipeline.py)
    python -I devtools/shaders/verify.py report                 the statistics table and every failure class

Static check, per shader, original against each rebuild:
  * input, output and patch-constant signatures: semantic name (case-insensitive), index, register, mask,
    component type, system value, in order. The read/write ("used") masks are compared separately and only counted.
  * bindings: constant buffers (register, rows), samplers (register, comparison or not), textures and
    unordered-access views (register, dimension, component type), structure strides (fxc only: the dxc listing does
    not print them).
The original and the fxc build are read from the bytecode (SHEX declarations); the dxc build from the signature parts
of the DXIL container and from dxc's own listing.

Execution check: every variant of a shader runs in Direct3D 12 on the same generated inputs and the outputs are
compared with a tolerance (see harness/README.md). Hull and domain shaders are not run. A shader passes when every
seed matches. Inputs are pseudo-random, seeded per shader and seed; seed % 5 picks the value ranges: 0 and 3 mix
signs (logarithms and square roots of negative numbers give NaN), 1 and 2 are 0..1, 4 is 0.05..0.95 (no zero, one
or negative value among constants and attributes). Shapes:
  pixel    two triangles covering a 16x16 target, per-vertex attributes interpolated with perspective
  vertex   32 vertices x 2 instances, all outputs captured with stream output
  compute  one dispatch, every unordered-access view read back
Constant-buffer components the shader reads with integer instructions get small integers, the rest floats.
"""
import concurrent.futures
import json
import os
import random
import re
import struct
import subprocess
import sys
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dxbc  # noqa: E402
import pipeline  # noqa: E402

WORK = pipeline.WORK
HARNESS = os.path.join(WORK, "harness", "f4shadertest.exe")
SYSTEM_GENERATED = ("SV_ISFRONTFACE", "SV_PRIMITIVEID", "SV_SAMPLEINDEX", "SV_COVERAGE", "SV_VERTEXID",
                    "SV_INSTANCEID")
CTYPE = {1: "uint", 2: "sint", 3: "float"}


# ---- static -----------------------------------------------------------------------------------------------
SYSTEM_PIXEL_INPUTS = ("SV_ISFRONTFACE", "SV_PRIMITIVEID", "SV_SAMPLEINDEX", "SV_COVERAGE")


def signature_key(elements, system=False):
    """What links one stage to the next. Pixel outputs carry system value 0 in DXBC and 64.. in DXIL: left out.
    system=True gives only the elements the rasterizer generates for the pixel shader (register is free)."""
    out = []
    for e in elements:
        name = e["name"].upper()
        generated = name in SYSTEM_PIXEL_INPUTS
        if generated != system:
            continue
        sysvalue = 0 if e["sysvalue"] >= 64 else e["sysvalue"]
        out.append((name, e["index"], e["register"], e["mask"], e["ctype"], sysvalue))
    return out


def used_key(elements):
    return [e["rw"] for e in elements]


RET = {"float": "f32", "uint": "u32", "sint": "i32", "unorm": "unorm", "snorm": "snorm"}


def loose(bindings):
    """Bindings reduced to what both the bytecode and the dxc listing give."""
    out = []
    for b in bindings:
        if b[0] in ("t", "u"):
            fmt = b[3].split("/")[0] if isinstance(b[3], str) and b[3] else ""
            if b[2] in ("raw", "struct"):
                out.append((b[0], b[1], b[2], ""))
            else:
                out.append((b[0], b[1], b[2], RET.get(fmt, fmt)))
        else:
            out.append(tuple(b))
    return sorted(out)


def listing_bindings(text):
    sizes = {name: int(size) for name, size in re.findall(r"\} (\w+);\s+; Offset:\s+0 Size:\s+(\d+)", text)}
    out = []
    # the table does not say which samplers are comparison samplers; the resource metadata does
    compare = {int(r) for r in re.findall(r"SamplerComparisonState\* undef, !\"[^\"]*\", i32 0, i32 (\d+),", text)}
    block = text.split("; Resource Bindings:")
    if len(block) < 2:
        return out
    dims = {"buf": "buffer", "2dMS": "2dms", "1darray": "1darray"}
    for line in block[1].splitlines()[4:]:
        parts = line.lstrip("; ").split()
        if len(parts) < 7:
            break
        name, kind, fmt, dim, _id, bind = parts[:6]
        m = re.match(r"[a-z]+(\d+)$", bind)
        if not m:
            break
        register = int(m.group(1))
        if kind == "cbuffer":
            out.append(("cb", register, (sizes.get(name, 0) + 15) // 16))
        elif kind.startswith("sampler"):
            out.append(("s", register, "cmp" if register in compare else ""))
        else:
            cls = "u" if kind == "UAV" else "t"
            if fmt == "byte":
                out.append((cls, register, "raw", ""))
            elif fmt == "struct":
                out.append((cls, register, "struct", ""))
            else:
                out.append((cls, register, dims.get(dim, dim.lower()), fmt))
    return sorted(out)


def static_one(md5):
    result = {}
    original = dxbc.Shader(open(os.path.join(WORK, "blobs", md5 + ".dxbc"), "rb").read())
    for which, path in (("fxc", os.path.join(WORK, "fxc", md5 + ".dxbc")),
                        ("dxc", os.path.join(WORK, "dxil", md5 + ".dxil"))):
        if not os.path.exists(path):
            continue
        rebuilt = dxbc.Shader(open(path, "rb").read())
        problems = []
        for label, a, b in (("input", original.inputs, rebuilt.inputs), ("output", original.outputs, rebuilt.outputs),
                            ("patch", original.patch, rebuilt.patch)):
            if signature_key(a) != signature_key(b):
                problems.append(label + " signature")
            elif signature_key(a, True) != signature_key(b, True):
                problems.append(label + " system-generated element placed elsewhere (soft)")
            elif used_key(a) != used_key(b):
                problems.append(label + " used-mask")
        if which == "fxc":
            if original.bindings() != rebuilt.bindings():
                problems.append("bindings")
        else:
            listing = open(path[:-5] + ".txt", encoding="utf-8", errors="replace").read()
            if loose(original.bindings()) != listing_bindings(listing):
                problems.append("bindings")
        result[which] = problems
    return md5, result


def step_static(unique, state):
    for entry in state.values():
        if isinstance(entry, dict):
            entry.pop("static_fxc", None)
            entry.pop("static_dxc", None)
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        for md5, result in pool.map(static_one, [u["md5"] for u in unique if state.get(u["md5"], {}).get("fxc") == "ok"
                                                 or state.get(u["md5"], {}).get("dxc") == "ok"]):
            for which, problems in result.items():
                state[md5]["static_" + which] = problems
    # Hull and domain shaders are used in pairs (same id): what one writes the other must read at the same place.
    records = json.load(open(os.path.join(WORK, "manifest.json")))["records"]
    hull = {(r["family"], r["id"]): r["md5"] for r in records if r["stage"] == "hs"}
    domain = {(r["family"], r["id"]): r["md5"] for r in records if r["stage"] == "ds"}
    pairs = {}
    for which, folder, ext in (("original", "blobs", ".dxbc"), ("fxc", "fxc", ".dxbc"), ("dxc", "dxil", ".dxil")):
        good = total = 0
        for key in sorted(set(hull) & set(domain)):
            paths = [os.path.join(WORK, folder, m + ext) for m in (hull[key], domain[key])]
            if not all(os.path.exists(p) for p in paths):
                continue
            h, d = (dxbc.Shader(open(p, "rb").read()) for p in paths)
            total += 1
            good += signature_key(h.outputs) == signature_key(d.inputs) and signature_key(h.patch) == signature_key(d.patch)
        pairs[which] = [good, total]
    state["_tess_pairs"] = pairs
    print("hull/domain pairs by id whose control-point and patch-constant signatures agree: " + ", ".join(
        "%s %d of %d" % (w, g, t) for w, (g, t) in pairs.items()))
    for which in ("fxc", "dxc"):
        counts = Counter()
        total = 0
        for u in unique:
            problems = state.get(u["md5"], {}).get("static_" + which)
            if problems is None:
                continue
            total += 1
            hard = [p for p in problems if "used-mask" not in p and "(soft)" not in p]
            counts["identical signatures and bindings" if not hard else "DIFFERENT"] += 1
            for p in problems:
                counts["  " + p] += 1
        print("%s: %d checked; %s" % (which, total, ", ".join("%s %d" % kv for kv in sorted(counts.items()))))


# ---- cases ------------------------------------------------------------------------------------------------
MODES = 5       # input strategy = seed % MODES
NONNEGATIVE = (1, 2, 4)     # strategies without negative floats
BENIGN = (4,)               # floats in 0.05 .. 0.95: no zero, no one, no negative


SPECIAL_SEED = 1000     # seeds from here on: special values (strategy 5)
LITERAL_SEED = 2000     # seeds from here on: values around the shader's own constants (strategies 6 and 7)
SPECIALS = [0.0, -0.0, float("inf"), float("-inf"), float("nan"), 1e-40, -1e-40, 1.17549435e-38, 3.0e38, -3.0e38,
            1.0, -1.0, 0.5, 2.0, 1e-6, 255.0]


def mode_of(seed):
    if seed >= LITERAL_SEED:
        return 6 + seed % 2
    if seed >= SPECIAL_SEED:
        return 5
    return seed % MODES


def shader_literals(md5):
    """Float constants written in the recovered HLSL: thresholds of comparisons and discards among them."""
    import re
    text = open(os.path.join(WORK, "hlsl", md5 + ".hlsl")).read()
    body = text[text.find("void shader_body"):]
    found = set()
    for word in re.findall(r"(?<![\w.])\d+\.\d+(?:e[+-]?\d+)?|(?<![\w.])\d+e[+-]?\d+", body):
        value = float(word)
        if 1e-6 < value < 1e6:
            found.add(value)
    return sorted(found) or [0.5]


def floats(rng, count, constant=False):
    mode = rng.mode
    if mode == 5:       # one value in six is a special one
        return [rng.choice(SPECIALS) if rng.random() < 1 / 6 else rng.uniform(-2.0, 2.0) if rng.random() < 0.3
                else rng.random() for _ in range(count)]
    if mode in (6, 7):  # near one of the shader's constants, either side of it, or its multiple; else 0..1
        out = []
        for _ in range(count):
            pick = rng.random()
            c = rng.choice(rng.literals)
            if pick < 0.35:
                out.append(c * rng.uniform(0.8, 1.25))
            elif pick < 0.45:
                out.append(c * rng.choice((0.25, 0.5, 2.0, 4.0)))
            elif pick < 0.55 and mode == 6:
                out.append(-c * rng.uniform(0.8, 1.25))
            else:
                out.append(rng.random())
        return out
    if mode == 4:
        return [rng.uniform(0.05, 0.95) for _ in range(count)]
    if mode == 1 or (mode == 3 and constant):
        return [rng.random() for _ in range(count)]
    if mode == 2:
        scale = 0.1 if constant and rng.random() < 0.5 else 1.0
        return [rng.random() * scale for _ in range(count)]
    if rng.random() < 0.6:
        return [rng.random() for _ in range(count)]
    return [rng.uniform(-2.0, 2.0) for _ in range(count)]


def feeder_source(meta):
    """A vertex shader whose output struct is the pixel shader's input struct, fed from one attribute per element."""
    fields = [f for f in meta["input_fields"] if f[5] not in SYSTEM_GENERATED]
    lines = ["struct F4Input", "{"] + [f[0] for f in fields if f[0]] + ["};", "struct F4Attributes", "{"]
    ia = []
    for i, (_decl, _name, _register, _comps, kind, _upper) in enumerate(fields):
        lines.append("    %s4 a%d : ATTR%d;" % ({"f": "float", "u": "uint", "i": "int"}[kind], i, i))
        ia.append(("ATTR", i, {"f": "float", "u": "uint", "i": "sint"}[kind]))
    extra = not any(f[5] == "SV_POSITION" for f in fields)
    if extra:       # the pixel shader does not read the position: the feeder still has to output one
        lines.insert(2 + len([f for f in fields if f[0]]), "    float4 f4pos : SV_Position;")
        lines.append("    float4 a%d : ATTR%d;" % (len(fields), len(fields)))
        ia.append(("ATTR", len(fields), "float"))
        fields = fields + [["", "f4pos", -1, [0, 1, 2, 3], "f", "SV_POSITION"]]
    lines += ["};", "F4Input main(F4Attributes a)", "{", "    F4Input o;"]
    for i, (_decl, name, _register, comps, _kind, _upper) in enumerate(fields):
        lines.append("    o.%s = a.a%d.%s;" % (name, i, "xyzw"[:len(comps)]))
    lines += ["    return o;", "}"]
    return "\n".join(lines) + "\n", ia, fields


def resources_lines(meta, rng):
    lines = []
    skip = None
    for register, cb in sorted(meta["cbs"].items(), key=lambda kv: int(kv[0])):
        rows = cb["rows"]
        words = []
        for _row in range(rows):
            words += [struct.pack("<f", v) for v in floats(rng, 4, True)]
        for row, comp in cb["int"]:
            if row < rows:
                # compute shaders use such values as byte offsets into raw buffers: an offset that is not a
                # multiple of four is undefined there, and adapters do differ on it
                words[row * 4 + comp] = struct.pack("<I", 4 * rng.randrange(8) if meta["stage"] == "cs"
                                                    else rng.randrange(8))
        lines.append("cb %s %s" % (register, b"".join(words).hex()))
    for register, compare in sorted(meta["samplers"].items(), key=lambda kv: int(kv[0])):
        lines.append("smp %s %s" % (register, "cmp" if compare else "linear"))
    for register, r in sorted(meta["resources"].items(), key=lambda kv: int(kv[0])):
        seed = rng.randrange(1, 1 << 31)
        if r["kind"] == "raw":
            lines.append("rawbuf %s 4096 %d uint" % (register, seed))
        elif r["kind"] == "struct":
            lines.append("structbuf %s %d 64 %d float" % (register, r["stride"], seed))
        elif r["kind"] in ("2dmsarray", None):
            skip = "texture kind %s not in the harness" % r["kind"]
        else:
            kind = "depth" if r.get("cmp") else {"u": "uint", "i": "sint"}.get(r["ret"], "unorm" if r.get("norm") else "float")
            lines.append("tex %s %s %s %d" % (register, r["kind"], kind, seed))
    for register, r in sorted(meta["uavs"].items(), key=lambda kv: int(kv[0])):
        seed = rng.randrange(1, 1 << 31)
        if r["kind"] == "raw":
            lines.append("uav %s raw float 0 4096 %d" % (register, seed))
        elif r["kind"] == "struct":
            lines.append("uav %s struct float %d 256 %d" % (register, r["stride"], seed))
        elif r["kind"] in ("buffer", "1d", "2d", "2darray", "3d"):
            kind = {"u": "uint", "i": "sint"}.get(r["ret"], "unorm" if r.get("norm") else "float")
            lines.append("uav %s %s %s 0 256 %d" % (register, r["kind"], kind, seed))
        else:
            skip = "unordered-access kind %s not in the harness" % r["kind"]
    return lines, skip


def attribute_bytes(rng, kind, count):
    out = []
    for _ in range(count):
        if kind == "float":
            out.append(struct.pack("<4f", *floats(rng, 4)))
        elif kind == "uint":
            out.append(struct.pack("<4I", *[rng.randrange(8) for _ in range(4)]))
        else:
            out.append(struct.pack("<4i", *[rng.randrange(-4, 8) for _ in range(4)]))
    return out


def build_case(u, seed):
    """(case text or None, reason, feeder source or None)."""
    md5 = u["md5"]
    meta = json.load(open(os.path.join(WORK, "meta", md5 + ".json")))
    rng = random.Random("%s/%d" % (md5, seed))
    rng.mode = mode_of(seed)
    if rng.mode in (6, 7):
        rng.literals = shader_literals(md5)
    stage = meta["stage"]
    if stage not in ("ps", "vs", "cs"):
        return None, "stage %s is not run by the harness" % stage, None
    lines = ["case %s_s%d" % (md5, seed), "stage " + stage,
             "variant original " + os.path.join(WORK, "blobs", md5 + ".dxbc"),
             "variant fxc " + os.path.join(WORK, "fxc", md5 + ".dxbc"),
             "variant dxc " + os.path.join(WORK, pipeline.DXIL_DIR, md5 + ".dxil")]
    resources, skip = resources_lines(meta, rng)
    if skip:
        return None, skip, None
    lines += resources
    feeder = None
    if stage == "ps":
        feeder, ia, fields = feeder_source(meta)
        lines.append("feeder " + os.path.join(WORK, "feeder", md5 + ".dxbc"))
        lines.append("feeder " + os.path.join(WORK, "feeder", md5 + ".dxil"))
        corners = [(-1, -1), (1, -1), (-1, 1), (-1, 1), (1, -1), (1, 1)]
        columns = []
        for (semantic, index, kind), field in zip(ia, fields):
            lines.append("ia %s %d %s" % (semantic, index, kind))
            if field[5] == "SV_POSITION":
                column = []
                per_corner = {}
                for c in corners:
                    if c not in per_corner:
                        w = rng.uniform(0.5, 2.0)
                        per_corner[c] = struct.pack("<4f", c[0] * w, c[1] * w, rng.uniform(0.1, 0.9) * w, w)
                    column.append(per_corner[c])
            else:
                four = attribute_bytes(rng, kind, 4)
                column = [four[i] for i in (0, 1, 2, 2, 1, 3)]
            columns.append(column)
        data = b"".join(b"".join(column[v] for column in columns) for v in range(6))
        lines.append("vertices 6 " + data.hex())
        depth = 0
        for e in meta["outputs"]:
            upper = e["name"].upper()
            if upper == "SV_TARGET":
                lines.append("target %d %s" % (e["index"], CTYPE.get(e["ctype"], "float")))
            elif upper.startswith("SV_DEPTH"):
                depth = 1
        if not meta["outputs"]:
            depth = 1       # no outputs: what the shader discards shows in the depth buffer
        lines.append("depth %d" % depth)
        lines.append("size 16 16")
    elif stage == "vs":
        count = 32
        columns = []
        for e in meta["inputs"]:
            if e["name"].upper() in SYSTEM_GENERATED:
                continue
            kind = CTYPE.get(e["ctype"], "float")
            lines.append("ia %s %d %s" % (e["name"], e["index"], kind))
            columns.append(attribute_bytes(rng, kind, count))
        data = b"".join(b"".join(column[v] for column in columns) for v in range(count))
        lines.append(("vertices %d %s" % (count, data.hex())).rstrip())
        lines.append("instances 2")
        for e in meta["outputs"]:
            lines.append("so %s %d 0 %d %s" % (e["name"], e["index"], bin(e["mask"]).count("1"),
                                               CTYPE.get(e["ctype"], "float")))
    else:
        lines.append("dispatch 1 1 1")
    lines.append("end")
    return "\n".join(lines) + "\n", None, feeder


def compile_feeder(md5):
    source = os.path.join(WORK, "feeder", md5 + ".hlsl")
    results = []
    for command, target in (
            ([pipeline.sdk_tool("fxc.exe"), "/nologo", "/T", "vs_5_0", "/E", "main", "/Fo"], md5 + ".dxbc"),
            ([pipeline.sdk_tool("dxc.exe"), "-nologo", "-T", "vs_" + pipeline.DXC_MODEL, "-E", "main", "-Fo"],
             md5 + ".dxil")):
        target = os.path.join(WORK, "feeder", target)
        run = subprocess.run(command + [target, source], capture_output=True, text=True, errors="replace")
        results.append(run.returncode == 0)
    return md5, all(results)


def step_cases(unique, state, seeds, weak_only, name):
    os.makedirs(os.path.join(WORK, "feeder"), exist_ok=True)
    cases = []
    feeders = []
    weak = None
    if weak_only:
        merged = {}
        for adapter in ("WARP", "NVIDIA"):
            for md5, variants in read_results(adapter).items():
                merged[md5] = max(merged.get(md5, 0), variants.get("original", {}).get("distinct", 0))
        weak = {md5 for md5, distinct in merged.items() if distinct < 10}
    for u in unique:
        entry = state.get(u["md5"], {})
        if not (entry.get("fxc") == "ok" and entry.get(pipeline.DXC_KEY) == "ok"):
            continue
        if weak is not None and u["md5"] not in weak:
            continue
        if u["stage"] in ("hs", "ds"):      # run as pairs: step tess
            continue
        entry.pop("case", None)
        for seed in seeds:
            text, reason, feeder = build_case(u, seed)
            if text is None:
                entry["case"] = "no case: " + reason
                break
            cases.append((u["md5"], text))
        else:
            entry["case"] = "ok"
            if feeder:
                with open(os.path.join(WORK, "feeder", u["md5"] + ".hlsl"), "w", encoding="ascii", newline="\n") as h:
                    h.write(feeder)
                feeders.append(u["md5"])
    with concurrent.futures.ThreadPoolExecutor(16) as pool:
        for md5, ok in pool.map(compile_feeder, feeders):
            if not ok:
                state[md5]["case"] = "no case: feeder vertex shader did not compile"
    written = 0
    with open(os.path.join(WORK, "cases_%s.txt" % name), "w", encoding="ascii", newline="\n") as handle:
        for md5, text in cases:
            if state[md5]["case"] == "ok":
                handle.write(text)
                written += 1
    print("%d cases written for %d shaders (seeds %s); without a case: %s" % (
        written, len({m for m, _t in cases}), ",".join(map(str, seeds)),
        dict(Counter(state[u["md5"]]["case"] for u in unique
                     if state.get(u["md5"], {}).get("case", "ok") != "ok")) or "none"))


# ---- hull and domain shaders ------------------------------------------------------------------------------
def step_tess(unique, state, seeds, name):
    """Cases for every distinct hull/domain pair (records with the same family and id): `stage tess` of the
    harness, stream-out of the domain shader's outputs plus a small raster target. A case is named after the
    domain shader, or after the hull shader when that domain shader already has cases from another pair."""
    folder = os.path.join(WORK, "feeder")
    os.makedirs(folder, exist_ok=True)
    by_record = {}
    for u in unique:
        if u["stage"] in ("hs", "ds"):
            for record in u["records"]:
                family, stage, ident = record.rsplit("_", 2)
                by_record.setdefault((family, ident), {})[stage] = u["md5"]
    pairs = sorted({(v["hs"], v["ds"]) for v in by_record.values() if "hs" in v and "ds" in v})
    named = {}
    for hs, ds in pairs:
        for owner in (ds, hs):
            if owner not in named:
                named[owner] = (hs, ds)
    left_out = [p for p in pairs if p not in named.values()]

    def width(mask):
        return bin(mask).count("1")

    def struct_text(elements):
        return "struct V\n{\n" + "".join("    float%d v%d : %s%d;\n" % (width(e["mask"]), i, e["name"], e["index"])
                                          for i, e in enumerate(elements)) + "};\n"
    lines = []
    for owner, (hs, ds) in sorted(named.items()):
        if not all(state.get(m, {}).get(k) == "ok" for m in (hs, ds) for k in ("fxc", pipeline.DXC_KEY)):
            continue
        mh = json.load(open(os.path.join(WORK, "meta", hs + ".json")))
        md = json.load(open(os.path.join(WORK, "meta", ds + ".json")))
        sources = {"tessvs_" + owner: (struct_text(mh["inputs"]) + "V main(V i) { return i; }\n", "vs"),
                   "tessps_" + owner: (struct_text(md["outputs"]) + "float4 main(V i) : SV_Target "
                                       "{ return float4(i.v0.z, i.v0.w, i.v1.x, i.v1.y); }\n", "ps")}
        good = True
        for base, (text, profile) in sources.items():
            source = os.path.join(folder, base + ".hlsl")
            with open(source, "w", encoding="ascii", newline="\n") as handle:
                handle.write(text)
            for command in ([pipeline.sdk_tool("fxc.exe"), "/nologo", "/T", profile + "_5_0", "/E", "main", "/Fo",
                             os.path.join(folder, base + ".dxbc"), source],
                            [pipeline.sdk_tool("dxc.exe"), "-nologo", "-T", profile + "_" + pipeline.DXC_MODEL, "-E",
                             "main", "-Fo", os.path.join(folder, base + ".dxil"), source]):
                good = good and subprocess.run(command, capture_output=True).returncode == 0
        if not good:
            state[owner]["case"] = "no case: pass-through shaders for the pair did not compile"
            continue
        for seed in seeds:
            rng = random.Random("tess/%s/%s/%d" % (hs, ds, seed))
            mixed = seed % 2 == 1
            lines += ["case %s_s%d" % (owner, seed), "stage tess"]
            for variant, sub, ext in (("original", "blobs", "dxbc"), ("fxc", "fxc", "dxbc"),
                                      ("dxc", pipeline.DXIL_DIR, "dxil")):
                lines.append("variant %s %s | %s" % (variant, os.path.join(WORK, sub, hs + "." + ext),
                                                     os.path.join(WORK, sub, ds + "." + ext)))
            for base in ("tessvs_" + owner, "tessps_" + owner):
                word = "feeder" if "vs_" in base else "pixel"
                lines += ["%s %s" % (word, os.path.join(folder, base + ".dxbc")),
                          "%s %s" % (word, os.path.join(folder, base + ".dxil"))]
            lines.append("raster 64 64")
            for e in mh["inputs"]:
                lines.append("ia %s %d float" % (e["name"], e["index"]))
            patches = 4
            data = b""
            for patch in range(patches):
                for corner in range(3):
                    for e in mh["inputs"]:
                        v = [rng.uniform(-1, 1) if mixed else rng.random() for _ in range(4)]
                        if e["name"].upper() == "POSITION" and e["index"] == 0:
                            v[2], v[3] = rng.uniform(0.1, 0.9), 1.0
                        if e["name"].upper() == "TEXCOORD" and e["index"] == 7:
                            # the sign of this value at a control point selects the tessellation factor in three of
                            # the hull shaders; mixed within a patch, or the patch collapses to a point
                            negative = patch % 2 == 1 and (corner == 0 or rng.random() < 0.5)
                            v[0] = -abs(v[0]) - 0.01 if negative else abs(v[0]) + 0.01
                        data += struct.pack("<4f", *v)
            lines += ["vertices %d %s" % (patches * 3, data.hex()), "controlpoints 3", "topology triangle"]
            for e in md["outputs"]:
                lines.append("so %s %d 0 %d float" % (e["name"], e["index"], width(e["mask"])))
            cbs = dict(mh["cbs"])
            for register, cb in md["cbs"].items():
                if register not in cbs or cb["rows"] > cbs[register]["rows"]:
                    cbs[register] = cb
            for register, cb in sorted(cbs.items(), key=lambda kv: int(kv[0])):
                rows = [[rng.uniform(-1, 1) if mixed and rng.random() < 0.3 else rng.random() for _ in range(4)]
                        for _ in range(cb["rows"])]
                if register == "2":
                    rows[0][3] = rng.uniform(1.5, 14.0)     # the tessellation factor of the constant-driven shaders
                lines.append("cb %s %s" % (register, b"".join(struct.pack("<4f", *r) for r in rows).hex()))
            resources = dict(mh["resources"])
            resources.update(md["resources"])
            for register, r in sorted(resources.items(), key=lambda kv: int(kv[0])):
                lines.append("tex %s %s float %d" % (register, r["kind"], rng.randrange(1, 1 << 30)))
            for register in sorted(set(mh["samplers"]) | set(md["samplers"]), key=int):
                lines.append("smp %s linear" % register)
            lines.append("end")
        state[owner]["case"] = "ok"
    with open(os.path.join(WORK, "cases_%s.txt" % name), "w", encoding="ascii", newline="\n") as handle:
        handle.write("\n".join(lines) + "\n")
    state["_tess_cases"] = {owner: list(pair) for owner, pair in named.items()}
    print("%d distinct hull/domain pairs; cases for %d shaders (%d seeds each); pairs without their own cases: %d"
          % (len(pairs), len(named), len(seeds), len(left_out)))


# ---- run --------------------------------------------------------------------------------------------------
RANK = {"ok": 0, "mismatch": 1, "pso_failed": 2, "error": 3, "device_lost": 4}


def read_raw(adapter):
    """{case id: {variant: summary row}} from every results file of the adapter."""
    import glob
    out = defaultdict(dict)
    for path in sorted(glob.glob(os.path.join(WORK, "results_%s_*.tsv" % adapter))):
        for line in open(path, encoding="utf-8", errors="replace").read().splitlines()[1:]:
            parts = line.split("\t")
            if len(parts) < 12 or parts[3] != "summary":
                continue
            out[parts[0]][parts[1]] = {"result": parts[11].split(";")[0].strip(), "detail": parts[11],
                                       "distinct": int(float(parts[10] or 0)), "max_abs": parts[6],
                                       "max_rel": parts[7],
                                       "mismatches": parts[5], "elements": parts[4]}
    return out


def read_results(adapter):
    """Per shader and variant over all seeds: the worst result, the best signal of the original, and whether
    every seed without negative inputs matched."""
    out = defaultdict(dict)
    for case, variants in read_raw(adapter).items():
        md5, _, seed = case.partition("_s")
        seed = int(seed or 0)
        for variant, row in variants.items():
            merged = out[md5].setdefault(variant, {"result": "ok", "detail": "ok", "distinct": 0, "seeds": 0,
                                                   "bad": [], "nonnegative_ok": True, "benign_ok": True,
                                                   "max_rel": 0.0,
                                                   "fraction": 0.0})
            merged["seeds"] += 1
            merged["distinct"] = max(merged["distinct"], row["distinct"])
            if row["result"] != "ok":
                merged["bad"].append(seed)
                try:
                    merged["max_rel"] = max(merged["max_rel"], float(row["max_rel"]))
                    merged["fraction"] = max(merged["fraction"], float(row["mismatches"]) / max(1.0, float(row["elements"])))
                except ValueError:
                    merged["max_rel"] = float("inf")
                if mode_of(seed) in NONNEGATIVE:
                    merged["nonnegative_ok"] = False
                if mode_of(seed) in BENIGN:
                    merged["benign_ok"] = False
                if RANK.get(row["result"], 3) > RANK.get(merged["result"], 3):
                    merged["result"] = row["result"]
                    merged["detail"] = row["detail"]
    return out


def step_run(adapter, skip_lost_on, name, extra, label=None):
    label = label or adapter
    cases = os.path.join(WORK, "cases_%s.txt" % name)
    if skip_lost_on:
        lost = {case for case, variants in read_raw(skip_lost_on).items()
                if any(v["result"] == "device_lost" for v in variants.values())}
        blocks = open(cases).read().split("\nend\n")
        kept = [b for b in blocks if b.strip() and b.split()[1] not in lost]
        cases = os.path.join(WORK, "cases_%s_%s.txt" % (name, label))
        with open(cases, "w", encoding="ascii", newline="\n") as handle:
            handle.write("".join(b + "\nend\n" for b in kept))
        print("%d cases (%d left out: they lost the device on %s)" % (len(kept), len(blocks) - 1 - len(kept), skip_lost_on))
    out = os.path.join(WORK, "results_%s_%s.tsv" % (label, name))
    command = [HARNESS, "--cases", cases, "--out", out, "--adapter", adapter] + extra
    code = subprocess.run(command, stdout=subprocess.DEVNULL).returncode
    restarts = 0
    while code not in (0, 2, 4) and restarts < 200:
        # 3: a wait timed out; anything else: the process died (seen: access violation inside the driver).
        # --resume records the case it was on as an error and goes on with the next one.
        restarts += 1
        code = subprocess.run(command + ["--resume"], stdout=subprocess.DEVNULL).returncode
    if restarts:
        print("harness restarted %d times" % restarts)
    print("harness exit code %d, results in %s" % (code, out))
    return code


# ---- report -----------------------------------------------------------------------------------------------
def step_report(unique, state, adapters):
    records = json.load(open(os.path.join(WORK, "manifest.json")))["records"]
    by_md5 = {u["md5"]: u for u in unique}
    weight = Counter(r["md5"] for r in records)
    results = {a: read_results(a) for a in adapters}

    def count(predicate):
        chosen = [u["md5"] for u in unique if predicate(state.get(u["md5"], {}), u["md5"])]
        return len(chosen), sum(weight[m] for m in chosen)

    def static_ok(which):
        return lambda e, m: e.get("static_" + which) is not None and not [
            p for p in e["static_" + which] if "used-mask" not in p and "(soft)" not in p]

    def ran(adapter, variant, wanted):
        return lambda e, m: results[adapter].get(m, {}).get(variant, {}).get("result") in wanted and \
            results[adapter].get(m, {}).get("original", {}).get("result") == "ok"

    rows = [("shader records in the package", (len(unique), len(records))[1:] * 2),
            ("distinct blobs", count(lambda e, m: True)),
            ("recovered to HLSL", count(lambda e, m: e.get("decompile") == "ok")),
            ("compiled with fxc (5.0)", count(lambda e, m: e.get("fxc") == "ok")),
            ("compiled with dxc (%s)" % pipeline.DXC_MODEL.replace("_", "."), count(lambda e, m: e.get("dxc") == "ok")),
            ("fxc: signatures and bindings identical", count(static_ok("fxc"))),
            ("dxc: signatures and bindings identical", count(static_ok("dxc"))),
            ("has an execution case", count(lambda e, m: e.get("case") == "ok"))]
    for a in adapters:
        rows.append(("%s: original ran" % a, count(lambda e, m, a=a: results[a].get(m, {}).get("original", {}).get("result") == "ok")))
        rows.append(("%s: fxc build matches original" % a, count(ran(a, "fxc", ("ok",)))))
        rows.append(("%s: dxc build matches original" % a, count(ran(a, "dxc", ("ok",)))))
        rows.append(("%s: fxc build matches on every seed without negative inputs" % a, count(
            lambda e, m, a=a: results[a].get(m, {}).get("fxc", {}).get("nonnegative_ok") is True
            and results[a].get(m, {}).get("original", {}).get("result") == "ok")))
        rows.append(("%s: dxc build matches on every seed with inputs in 0.05..0.95" % a, count(
            lambda e, m, a=a: results[a].get(m, {}).get("dxc", {}).get("benign_ok") is True
            and results[a].get(m, {}).get("original", {}).get("result") == "ok")))
        rows.append(("%s: both match" % a, count(lambda e, m, a=a: ran(a, "fxc", ("ok",))(e, m) and ran(a, "dxc", ("ok",))(e, m))))
        rows.append(("%s: both match and the original's output varies (10+ distinct values)" % a, count(
            lambda e, m, a=a: ran(a, "fxc", ("ok",))(e, m) and ran(a, "dxc", ("ok",))(e, m)
            and results[a][m]["original"]["distinct"] >= 10)))
    pairs = state.get("_tess_pairs")
    if pairs:
        print("hull/domain pairs (same id) with agreeing signatures: " + ", ".join(
            "%s %d of %d" % (w, g, t) for w, (g, t) in pairs.items()))
    print("| | distinct blobs | package records |\n|---|---:|---:|")
    for label, (blobs, recs) in rows:
        print("| %s | %d | %d |" % (label, blobs, recs))
    print()
    stages = ("vs", "ps", "cs", "hs", "ds")
    print("per stage (distinct blobs): " + ", ".join("%s %d" % (s, sum(1 for u in unique if u["stage"] == s)) for s in stages))
    for a in adapters:
        for variant in ("fxc", "dxc"):
            print("%s %s matches by stage: %s" % (a, variant, ", ".join("%s %d/%d" % (
                s, sum(1 for u in unique if u["stage"] == s and ran(a, variant, ("ok",))({}, u["md5"])),
                sum(1 for u in unique if u["stage"] == s)) for s in stages)))
    print()
    print("failure classes (distinct blobs)")
    classes = Counter()
    example = defaultdict(list)

    def add(key, md5):
        classes[key] += 1
        example[key].append("%s %s" % (md5[:8], by_md5[md5]["name"]))
    for u in unique:
        md5 = u["md5"]
        e = state.get(md5, {})
        for step in ("decompile", "fxc", "dxc"):
            if e.get(step, "ok") != "ok":
                add("%s: %s" % (step, re.sub(r"\d+", "N", re.sub(r"^.*?\.hlsl\S*", "", e[step]))[:120]), md5)
        for which in ("fxc", "dxc"):
            for p in e.get("static_" + which) or []:
                add("static %s: %s differs" % (which, p), md5)
        if e.get("case", "ok") != "ok":
            add(e["case"], md5)
        for a in adapters:
            variants = results[a].get(md5, {})
            if e.get("case") == "ok" and not variants:
                add("%s: not run" % a, md5)
            for variant, r in variants.items():
                if r["result"] != "ok":
                    detail = re.sub(r"0x[0-9a-fA-F]+|\d+", "N", r["detail"])[:100]
                    if r["result"] == "mismatch":
                        detail += ", relative difference at most 2%" if r["max_rel"] <= 0.02 else \
                            ", larger than 2% somewhere"
                        detail += " (only on seeds with negative inputs)" if r["nonnegative_ok"] else \
                            " (without negative inputs too, but not with inputs in 0.05..0.95)" if r["benign_ok"] \
                            else " (also with inputs in 0.05..0.95)"
                    add("%s run, %s: %s" % (a, variant, detail), md5)
    for key, n in sorted(classes.items()):
        print("%5d  %s   (e.g. %s)" % (n, key, "; ".join(example[key][:3])))
    print()
    for a in adapters:
        weak = Counter()
        for md5, variants in results[a].items():
            r = variants.get("original")
            if r and r["result"] == "ok":
                distinct = r["distinct"]
                weak["original output has %s" % ("1 distinct value" if distinct <= 1 else "2-9 distinct values"
                                                 if distinct < 10 else "10 or more distinct values")] += 1
        print("%s signal quality: %s" % (a, ", ".join("%s: %d" % kv for kv in sorted(weak.items()))))
    families = sorted({u["family"] for u in unique if u["group"] != "ImageSpace"}) + ["(image space)"]
    for u in unique:
        if u["group"] == "ImageSpace":
            u["family"] = "(image space)"
    print()
    print("| family | distinct blobs | compiled fxc/dxc | static fxc/dxc | " + " | ".join(
        "%s fxc/dxc match (of those, original output varies)" % a for a in adapters) + " |")
    print("|---|---:|---|---|" + "---|" * len(adapters))
    for family in families:
        members = [u["md5"] for u in unique if u["family"] == family]
        cells = ["%d/%d" % (sum(1 for m in members if state.get(m, {}).get("fxc") == "ok"),
                            sum(1 for m in members if state.get(m, {}).get("dxc") == "ok")),
                 "%d/%d" % (sum(1 for m in members if static_ok("fxc")(state.get(m, {}), m)),
                            sum(1 for m in members if static_ok("dxc")(state.get(m, {}), m)))]
        for a in adapters:
            cells.append("%d/%d (%d)" % (
                sum(1 for m in members if ran(a, "fxc", ("ok",))({}, m)),
                sum(1 for m in members if ran(a, "dxc", ("ok",))({}, m)),
                sum(1 for m in members if ran(a, "fxc", ("ok",))({}, m) and ran(a, "dxc", ("ok",))({}, m)
                    and results[a][m]["original"]["distinct"] >= 10)))
        print("| %s | %d | %s |" % (family, len(members), " | ".join(cells)))


def main(argv):
    args = argv[1:]
    if not args:
        print(__doc__)
        return 2
    step = args.pop(0)
    options = {"--seeds": "1-8", "--adapter": "NVIDIA", "--skip-lost-on": None, "--name": "main", "--adapters": None,
               "--label": None}
    weak_only = "--weak-only" in args
    args = [a for a in args if a != "--weak-only"]
    extra = []
    while args:
        a = args.pop(0)
        if a in options:
            options[a] = args.pop(0)
        else:
            extra.append(a)
    unique = pipeline.load_unique()
    state = pipeline.load_state()
    if step == "static":
        step_static(unique, state)
    elif step == "cases":
        first, _, last = options["--seeds"].partition("-")
        step_cases(unique, state, list(range(int(first), int(last or first) + 1)), weak_only, options["--name"])
    elif step == "tess":
        first, _, last = options["--seeds"].partition("-")
        step_tess(unique, state, list(range(int(first), int(last or first) + 1)),
                  "tess" if options["--name"] == "main" else options["--name"])
    elif step == "run":
        return step_run(options["--adapter"], options["--skip-lost-on"], options["--name"], extra, options["--label"])
    elif step == "report":
        adapters = options["--adapters"].split(",") if options["--adapters"] else [
            a for a in sorted({os.path.basename(f)[8:].rsplit("_", 1)[0] for f in __import__("glob").glob(os.path.join(WORK, "results_*_*.tsv"))}, key=lambda a: (a.split("-")[-1] if "-" in a else "", a))]
        step_report(unique, state, adapters)
        return 0
    else:
        print(__doc__)
        return 2
    pipeline.save_state(state)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
