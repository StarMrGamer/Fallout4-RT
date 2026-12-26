"""Recovered HLSL with names: constant-buffer members, textures and samplers called what the engine calls them.

    python -I devtools\\shaders\\named.py write             # .local\\shaders\\named\\<record name>.hlsl
    python -I devtools\\shaders\\named.py check [--jobs N]  # builds each and compares it with the unnamed one
    python -I devtools\\shaders\\named.py cases [--seeds 1-3]   # harness cases: unnamed DXIL against named DXIL

Input: the HLSL that pipeline.py decompile wrote and the tables in devtools\\shaders\\names\\*.json (see
docs\\port\\shader_names.md). Only the families the tables cover are written. The change is textual and keeps the
layout: a buffer `float4 cbN[rows]` becomes one member per named parameter at the same `packoffset`, unnamed rows
stay as `cbN_r<row>`, and every `cbN[row].swizzle` in the body is rewritten to the member that holds those
components. A buffer that is indexed with a computed row anywhere in the shader keeps its array form (only the
cbuffer's name changes). Textures, samplers and unordered-access views are renamed. The helpers every file starts
with move to `f4_prelude.hlsli`.

check: (1) fxc and dxc compile the named file; (2) dxc -O3 -Gis output of the named file has the same `main` body,
instruction for instruction, as that of the unnamed file (resource and buffer names are not part of the body);
shaders for which the bodies differ are listed and are the ones the harness comparison has to settle.
cases: writes cases_named.txt with the unnamed -Od DXIL as the reference and the named -Od DXIL as the variant; run
it with `verify.py run --name named --label <adapter>-named --abs 0 --rel 0` (identical bits expected).

The output is game-derived and stays under .local.
"""
import concurrent.futures
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "names"))
import pipeline  # noqa: E402
import decompile as dec  # noqa: E402
import check_names  # noqa: E402

WORK = pipeline.WORK
OUT = os.path.join(WORK, "named")
LET = "xyzw"
RESERVED = {"float", "int", "uint", "bool", "half", "double", "sampler", "texture", "matrix", "vector", "line",
            "point", "triangle", "linear", "sample", "centroid", "precise", "static", "const", "in", "out", "inout",
            "main", "input", "output", "discard", "return", "register", "packoffset", "World", "Tiled"}


def layout_cells(cb, rows):
    """{(row, comp index): (member, row0)} for members that fit the declared rows and do not overlap."""
    cells = {}
    kept = []
    for m in cb["members"]:
        count = min(m["rows"], rows - m["row"])
        if count < 1 or not m["comps"]:
            continue
        comps = [LET.index(c) for c in (m["comps"] if m["rows"] == 1 else "xyzw")]
        if m["rows"] == 1 and comps != list(range(comps[0], comps[0] + len(comps))):
            continue
        mine = [(m["row"] + r, c) for r in range(count) for c in comps]
        if any(cell in cells for cell in mine):
            continue
        entry = dict(m, count=count, first_comp=comps[0], width=len(comps))
        kept.append(entry)
        for cell in mine:
            cells[cell] = entry
    return cells, kept


def name_shader(text, layout, used, shader=None):
    """(text with names, number of references rewritten, notes)."""
    notes = []

    def unique(name):
        name = re.sub(r"\W", "_", name)
        if name in RESERVED or name in used or re.match(r"^(r|v|o|t|s|u|cb|m|d|x|g)\d+u?$", name):
            k = 2
            while "%s_%d" % (name, k) in used:
                k += 1
            name = "%s_%d" % (name, k)
        used.add(name)
        return name
    dynamic = {int(n) for n in re.findall(r"\bcb(\d+)\[(?!\d+\])", text)}
    rewritten = 0
    for match in list(re.finditer(r"^cbuffer cb(\d+) : register\(b\d+\) \{ float4 cb\d+\[(\d+)\]; \}$", text, re.M)):
        register, rows = int(match.group(1)), int(match.group(2))
        cb = layout["cbuffers"].get("b%d" % register)
        if cb is None:
            continue
        buffer_name = unique(cb["name"])
        if register in dynamic:
            text = text.replace(match.group(0), "cbuffer %s : register(b%d) { float4 cb%d[%d]; }    // indexed with "
                                "a computed row: kept as rows" % (buffer_name, register, register, rows))
            notes.append("b%d kept as an array (computed index)" % register)
            continue
        cells, members = layout_cells(cb, rows)
        lines = ["cbuffer %s : register(b%d)" % (buffer_name, register), "{"]
        for m in members:
            m["hlsl"] = unique(m["name"])
        place = {}      # (row, comp) -> (expression for that component, key of the piece it belongs to)
        for row in range(rows):
            c = 0
            while c < 4:
                m = cells.get((row, c))
                if m is None:
                    end = c
                    while end < 4 and (row, end) not in cells:
                        end += 1
                    name = "cb%d_r%d" % (register, row) + ("" if (c, end) == (0, 4) else "_" + LET[c:end])
                    lines.append("    %s %s : packoffset(c%d%s);" % ("float%d" % (end - c) if end - c > 1 else "float",
                                                                   name, row, "" if c == 0 else "." + LET[c]))
                    for k in range(c, end):
                        place[(row, k)] = (name, LET[k - c] if end - c > 1 else None)
                    c = end
                    continue
                if m["count"] > 1 or m["rows"] > 1:
                    if row == m["row"]:
                        lines.append("    float4 %s[%d] : packoffset(c%d);%s" % (
                            m["hlsl"], m["count"], row, "    // %s" % m["type"] if m.get("type") else ""))
                    for k in range(4):
                        place[(row, k)] = ("%s[%d]" % (m["hlsl"], row - m["row"]), LET[k])
                    c = 4
                    continue
                width = m["width"]
                fields = ", ".join("%s = %s" % (f.get("comps", "xyzw"), f["name"]) for f in m.get("fields", [])
                                   if f.get("rows", 1) == 1 and not f.get("row")
                                   and (shader is None or check_names.holds(f.get("when"), shader)))
                lines.append("    %s %s : packoffset(c%d%s);%s" % (
                    "float%d" % width if width > 1 else "float", m["hlsl"], row,
                    "" if m["first_comp"] == 0 else "." + LET[m["first_comp"]], "    // " + fields if fields else ""))
                for k in range(width):
                    place[(row, m["first_comp"] + k)] = (m["hlsl"], LET[k] if width > 1 else None)
                c = m["first_comp"] + width
        lines.append("}")
        text = text.replace(match.group(0), "\n".join(lines))

        def reference(found):
            nonlocal rewritten
            row = int(found.group(1))
            pieces = []
            for letter in found.group(2):
                base, comp = place[(row, LET.index(letter))]
                if pieces and pieces[-1][0] == base and comp is not None:
                    pieces[-1][1] += comp
                else:
                    pieces.append([base, comp or ""])
            rewritten += 1
            texts = []
            for base, comps in pieces:
                texts.append(base + ("." + comps if comps else ""))
            if len(pieces) == 1:
                base, comps = pieces[0]
                if not comps and len(found.group(2)) > 1:       # a scalar member read several times
                    return "%s.%s" % (base, "x" * len(found.group(2)))
                return texts[0]
            if all(not comps for _b, comps in pieces) and len({b for b, _c in pieces}) == 1:
                return "%s.%s" % (pieces[0][0], "x" * len(pieces))
            return "float%d(%s)" % (len(found.group(2)), ", ".join(texts))
        if re.search(r"\bcb%d\[\d+\](?!\.)" % register, text):
            notes.append("b%d has a row read without a swizzle" % register)
        text = re.sub(r"\bcb%d\[(\d+)\]\.([xyzw]+)" % register, reference, text)
    renames = {}
    for kind, prefix in (("textures", "t"), ("samplers", "s"), ("uavs", "u")):
        for register, spec in layout[kind].items():
            renames[register] = unique(spec["name"])
    if renames:
        text = re.sub(r"register\((\w+)\)", lambda f: "register(\x01%s)" % f.group(1), text)
        text = re.sub(r"(?<![\w\x01.])([tsu]\d+)\b", lambda f: renames.get(f.group(1), f.group(1)), text)
        text = text.replace("\x01", "")
    return text, rewritten, notes


def families():
    tables = check_names.load_tables()
    return tables, [f for f in tables if f != "common"]


def step_write():
    tables, names = families()
    shaders, problems = check_names.load_shaders(names)
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "f4_prelude.hlsli"), "w", encoding="ascii", newline="\n") as handle:
        handle.write(dec.PRELUDE)
    index = {}
    total = 0
    arrays = 0
    for sh in shaders:
        text = open(os.path.join(WORK, "hlsl", sh.md5 + ".hlsl")).read()
        if dec.PRELUDE not in text:
            continue
        text = text.replace(dec.PRELUDE, '#include "f4_prelude.hlsli"\n')
        used = set(re.findall(r"\b[A-Za-z_]\w*\b", text))
        text, rewritten, notes = name_shader(text, check_names.resolve(tables, sh), used, sh)
        total += rewritten
        arrays += sum(1 for n in notes if "array" in n)
        with open(os.path.join(OUT, sh.name + ".hlsl"), "w", encoding="ascii", newline="\n") as handle:
            handle.write(text)
        index[sh.md5] = {"name": sh.name, "stage": sh.stage, "notes": notes}
    with open(os.path.join(OUT, "index.json"), "w", encoding="ascii", newline="\n") as handle:
        json.dump(index, handle, indent=0, sort_keys=True)
    print("%d files in %s; %d constant reads rewritten; %d buffers kept as arrays; %s" % (
        len(index), OUT, total, arrays, "; ".join(problems) or "no table problems"))


def main_body(listing):
    lines = listing.splitlines()
    try:
        start = next(i for i, l in enumerate(lines) if l.startswith("define void @main()"))
    except StopIteration:
        return None
    end = next(i for i in range(start, len(lines)) if lines[i] == "}")
    return "\n".join(l.split(";")[0].rstrip() for l in lines[start:end])


def check_one(job):
    md5, name, stage = job
    named = os.path.join(OUT, name + ".hlsl")
    plain = os.path.join(WORK, "hlsl", md5 + ".hlsl")
    dxc, fxc = pipeline.sdk_tool("dxc.exe"), pipeline.sdk_tool("fxc.exe")
    profile = "%s_%s" % (stage, pipeline.DXC_MODEL)
    result = {"md5": md5, "name": name}
    run = subprocess.run([fxc, "/nologo", "/T", stage + "_5_0", "/E", "main", "/O3", "/Fo",
                          os.path.join(OUT, "fxc", md5 + ".dxbc"), named], capture_output=True, text=True, errors="replace")
    result["fxc"] = run.returncode == 0
    run = subprocess.run([dxc, "-nologo", "-T", profile, "-E", "main"] + pipeline.DXC_FLAGS + [
        "-Fo", os.path.join(OUT, "dxil", md5 + ".dxil"), named], capture_output=True, text=True, errors="replace")
    result["dxc"] = run.returncode == 0
    if not result["dxc"]:
        result["error"] = pipeline.first_error(run.stdout + "\n" + run.stderr)
    bodies = []
    for source in (named, plain):
        run = subprocess.run([dxc, "-nologo", "-T", profile, "-E", "main", "-O3", "-Gis", source],
                             capture_output=True, text=True, errors="replace")
        bodies.append(main_body(run.stdout) if run.returncode == 0 else None)
    result["same_body"] = bodies[0] is not None and bodies[0] == bodies[1]
    return result


def step_check(jobs):
    index = json.load(open(os.path.join(OUT, "index.json")))
    for folder in ("fxc", "dxil"):
        os.makedirs(os.path.join(OUT, folder), exist_ok=True)
    work = [(md5, e["name"], e["stage"]) for md5, e in sorted(index.items())]
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        results = list(pool.map(check_one, work))
    for r in results:
        index[r["md5"]].update(fxc=r["fxc"], dxc=r["dxc"], same_body=r["same_body"])
    with open(os.path.join(OUT, "index.json"), "w", encoding="ascii", newline="\n") as handle:
        json.dump(index, handle, indent=0, sort_keys=True)
    by_family = {}
    for r in results:
        row = by_family.setdefault(r["name"].split("_")[0], [0, 0, 0, 0])
        row[0] += 1
        row[1] += r["fxc"]
        row[2] += r["dxc"]
        row[3] += r["same_body"]
    print("| family | named files | fxc compiles | dxc compiles | same main body as the unnamed build (dxc -O3 -Gis) |")
    print("|---|---:|---:|---:|---:|")
    for family, row in sorted(by_family.items()):
        print("| %s | %d | %d | %d | %d |" % (family, *row))
    bad = [r for r in results if not (r["fxc"] and r["dxc"])]
    for r in bad[:10]:
        print("  does not compile: %s %s" % (r["name"], r.get("error", "fxc")))
    different = [r["name"] for r in results if r["dxc"] and not r["same_body"]]
    if different:
        print("  body differs (%d): %s" % (len(different), ", ".join(different[:12])))


def step_cases(seeds):
    index = json.load(open(os.path.join(OUT, "index.json")))
    wanted = {"%s_s%d" % (md5, seed) for md5, e in index.items() if e.get("dxc") for seed in seeds}
    out = []
    block = []
    count = 0
    for line in open(os.path.join(WORK, "cases_main.txt")):
        block.append(line)
        if not line.startswith("end"):
            continue
        case = block[0].split()[1]
        if case in wanted and not any(l.startswith("stage tess") for l in block):
            md5 = case.split("_")[0]
            for l in block:
                if l.startswith("variant original"):
                    out.append("variant unnamed %s\n" % os.path.join(WORK, pipeline.DXIL_DIR, md5 + ".dxil"))
                    out.append("variant named %s\n" % os.path.join(OUT, "dxil", md5 + ".dxil"))
                elif not l.startswith("variant "):
                    out.append(l)
            count += 1
        block = []
    with open(os.path.join(WORK, "cases_named.txt"), "w", encoding="ascii", newline="\n") as handle:
        handle.writelines(out)
    print("%d cases in cases_named.txt" % count)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    if argv[1] == "write":
        step_write()
    elif argv[1] == "check":
        step_check(int(argv[argv.index("--jobs") + 1]) if "--jobs" in argv else 16)
    elif argv[1] == "cases":
        first, _, last = (argv[argv.index("--seeds") + 1] if "--seeds" in argv else "1-3").partition("-")
        step_cases(range(int(first), int(last or first) + 1))
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
