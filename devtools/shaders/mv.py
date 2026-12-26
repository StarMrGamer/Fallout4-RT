#!/usr/bin/env python3
"""Motion vectors where the game's shaders write none or the wrong one (docs/port/motion_vectors.md, section 4).

A scripted edit of the recovered HLSL (.local/shaders/hlsl, pipeline.py), never a hand edit: the game's shaders stay
out of git; this script and rhi/mv/mv_game.hlsli are all that is kept.

    python -I devtools/shaders/mv.py list     [--sets dtree,tess]     which shaders, and why
    python -I devtools/shaders/mv.py write    [--sets ...]            mv/hlsl/<md5>.hlsl
    python -I devtools/shaders/mv.py compile  [--jobs 16]             mv/dxil (edited), mv/dxil_off (-DF4MV_OFF)
    python -I devtools/shaders/mv.py static                           signatures and bindings against the plain rebuild
    python -I devtools/shaders/mv.py verify   --adapter WARP|NVIDIA [--seeds 1-10]
                                                                      harness cases, run bit for bit, and the report

Then `package.py build --mv mv/dxil` takes the edited builds in place of the plain ones. Leaving `--mv` out is the
switch that turns the whole set off; `mv.py write --sets ...` chooses the sets; in the game F4RHI_DXIL_FAMILY
without the family's bit (DistantTree 0x800, DFPrepass 0x10) turns one family back to the game's own shaders.

Sets (the engine facts behind each are in the document):

  dtree   DistantTree, the tree-LOD shader. It is drawn while the G-buffer is bound, motion target included, and
          its pixel shader writes colour only, so its pixels keep whatever vector an earlier frame left there. The
          vertex shader gets two outputs (TEXCOORD8/9: x, y, w of the unjittered clip position now and a frame ago,
          from its own clip position and the per-frame matrices it already has), the pixel shader two inputs and
          SV_Target5. The trees do not move: the vector is the camera's.
  tess    DFPrepass pixel shaders of the tessellated permutations (technique bit 0x80000). They project the CURRENT
          world position (POSITION1) with both the current and the previous matrix; the previous position the domain
          shader hands over (POSITION2) is never read. The edit reads it. Not in the default set: these pipelines
          have hull and domain stages, which the package does not carry yet, so the edit cannot reach the game today.

Each rule checks what it relies on and refuses a shader that does not fit (listed by `write`), rather than guess.
The edited vertex shader computes its old outputs with the same statements: `verify` compares them bit for bit.
"""
import concurrent.futures
import json
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import dxbc  # noqa: E402
import pipeline  # noqa: E402
import verify  # noqa: E402

WORK = pipeline.WORK
OUT = os.path.join(WORK, "mv")
INCLUDE = os.path.join(REPO, "rhi", "mv")
DEFAULT_SETS = "dtree"
SETS = ("dtree", "tess")
NEW = (("TEXCOORD", 8), ("TEXCOORD", 9))      # the two interpolants of the dtree set
MV_TARGET = 5                                  # slot of render target 32 while the G-buffer is bound
OFF, ON = "#ifndef F4MV_OFF\n", "#endif\n"


def fields(source, struct_name):
    """[(type, name, semantic)] of a struct of the recovered source, and the text span of its body."""
    m = re.search(r"struct %s\n\{\n(.*?)\};\n" % struct_name, source, re.S)
    if not m:
        return None, None
    rows = re.findall(r"^\s*(\w+) (\w+) : (\w+);$", m.group(1), re.M)
    return rows, m


def selection(sets):
    """{md5: {"set", "stage", "names"}}"""
    out = {}
    for u in pipeline.load_unique():
        source = None
        if "dtree" in sets and u["family"] == "DistantTree" and u["stage"] in ("vs", "ps"):
            source = open(os.path.join(WORK, "hlsl", u["md5"] + ".hlsl"), encoding="ascii").read()
            rows, _ = fields(source, "F4Output" if u["stage"] == "vs" else "F4Input")
            # the colour pair only: the other pair of the family (TEXCOORD3) writes depth for another target
            if [r[2] for r in rows] == ["SV_POSITION", "TEXCOORD0", "TEXCOORD1"]:
                out[u["md5"]] = {"set": "dtree", "stage": u["stage"], "names": u["records"]}
        if "tess" in sets and u["family"] == "DFPrepass" and u["stage"] == "ps":
            source = open(os.path.join(WORK, "hlsl", u["md5"] + ".hlsl"), encoding="ascii").read()
            rows, _ = fields(source, "F4Input")
            if any(r[2] == "POSITION2" for r in rows) and "cb12[31]" in source:
                out[u["md5"]] = {"set": "tess", "stage": "ps", "names": u["records"]}
    return out


def add_include(text, vertex):
    marker = "struct F4Input"
    if text.count(marker) != 1:
        return None
    return text.replace(marker, ("#define F4MV_VERTEX\n" if vertex else "") + "#include \"mv_game.hlsli\"\n" + marker)


def edit_dtree_vs(source):
    rows, m = fields(source, "F4Output")
    if not re.search(r"cbuffer cb12 : register\(b12\) \{ float4 cb12\[(4[1-9]|[5-9]\d)\]; \}", source):
        return None, "the per-frame buffer is not declared with 41 rows or more"
    if "    output.o0 = o0.xyzw;\n" not in source or source.count("    return output;\n") != 1:
        return None, "the clip position is not output as o0, or main has no single return"
    body = m.group(1) + OFF + "    float3 mv0 : %s%d;\n    float3 mv1 : %s%d;\n" % (NEW[0] + NEW[1]) + ON
    text = source[:m.start(1)] + body + source[m.end(1):]
    text = text.replace("    return output;\n", OFF + "    F4MvStatic(output.o0, output.mv0, output.mv1);\n" + ON + "    return output;\n")
    text = add_include(text, True)
    return (text, 1) if text else (None, "no input struct")


def edit_dtree_ps(source):
    rows, m = fields(source, "F4Input")
    out_rows, mo = fields(source, "F4Output")
    if [r[2] for r in out_rows] != ["SV_Target0"]:
        return None, "the pixel shader does not write exactly SV_Target0"
    if re.search(r"register\(b12\)", source) and False:
        return None, ""
    if source.count("    return output;\n") != 1:
        return None, "main has no single return"
    text = source[:mo.start(1)] + mo.group(1) + OFF + "    float4 mv : SV_Target%d;\n" % MV_TARGET + ON + source[mo.end(1):]
    rows, m = fields(text, "F4Input")
    text = text[:m.start(1)] + m.group(1) + OFF + "    float3 mv0 : %s%d;\n    float3 mv1 : %s%d;\n" % (NEW[0] + NEW[1]) + ON + text[m.end(1):]
    text = text.replace("    return output;\n", OFF + "    output.mv = F4MvOut(input.mv0, input.mv1);\n" + ON + "    return output;\n")
    text = add_include(text, False)
    return (text, 1) if text else (None, "no input struct")


def edit_tess_ps(source):
    rows, _ = fields(source, "F4Input")
    field = [r[1] for r in rows if r[2] == "POSITION2"]
    current = [r[1] for r in rows if r[2] == "POSITION1"]
    if len(field) != 1 or len(current) != 1:
        return None, "no single POSITION1 / POSITION2 input"
    reg = re.search(r"^\s*(v\d+)\.xyzw = input\.%s;$" % field[0], source, re.M)
    cur = re.search(r"^\s*(v\d+)\.xyzw = input\.%s;$" % current[0], source, re.M)
    if not reg or not cur:
        return None, "POSITION1 / POSITION2 are not copied whole to a register"
    head, sep, body = source.partition("void shader_body()")
    # the shipped code: a register loaded from POSITION1 with w = 1, three dots of it with rows 37, 38, 40, then three
    # with rows 31, 32, 34
    def dots(rows):
        found = []
        for m in re.finditer(r"dot\(cb12\[(%s)\]\.xyzw, " % "|".join(rows), body):
            depth, i = 1, m.end()
            while depth:
                depth += {"(": 1, ")": -1}.get(body[i], 0)
                i += 1
            found.append((m.group(1), m.end(), i - 1, body[m.end():i - 1]))
        return found
    now, before = dots(("37", "38", "40")), dots(("31", "32", "34"))
    if sorted(d[0] for d in now) != ["37", "38", "40"] or sorted(d[0] for d in before) != ["31", "32", "34"]:
        return None, "not three dots each with rows 37, 38, 40 and 31, 32, 34"
    if len({d[3] for d in now + before}) != 1:
        return None, "the two projections do not take the same operand"
    lines_before = body[:now[0][1]].split("\n")[-7:-1]
    if not any(re.search(r"\b%s\.xyz?\b" % cur.group(1), l) for l in lines_before):
        return None, "the projected register is not loaded from POSITION1 just before"
    for row, start, end, arg in sorted(before, key=lambda d: -d[1]):
        body = body[:start] + "F4MV_PREV(%s, %s)" % (arg, reg.group(1)) + body[end:]
    text = add_include(head + sep + body, False)
    return (text, 3) if text else (None, "no input struct")


def transform(md5, entry):
    source = open(os.path.join(WORK, "hlsl", md5 + ".hlsl"), encoding="ascii").read()
    if entry["set"] == "dtree":
        return edit_dtree_vs(source) if entry["stage"] == "vs" else edit_dtree_ps(source)
    return edit_tess_ps(source)


def step_list(sel):
    for name in SETS:
        rows = [e for e in sel.values() if e["set"] == name]
        if rows:
            print("%s: %d distinct shaders (%s), %d records" % (
                name, len(rows), ", ".join("%s %d" % (s, sum(1 for e in rows if e["stage"] == s)) for s in ("vs", "ps")),
                sum(len(e["names"]) for e in rows)))
            for e in rows[:6]:
                print("   %s%s" % (e["names"][0], " (+%d)" % (len(e["names"]) - 1) if len(e["names"]) > 1 else ""))
    return 0


def step_write(sel):
    os.makedirs(os.path.join(OUT, "hlsl"), exist_ok=True)
    done, refused, edits = {}, {}, 0
    for md5, e in sorted(sel.items()):
        text, n = transform(md5, e)
        if text is None:
            refused.setdefault(n, []).append(e["names"][0])
            continue
        with open(os.path.join(OUT, "hlsl", md5 + ".hlsl"), "w", encoding="ascii", newline="\n") as handle:
            handle.write(text)
        done[md5] = {"set": e["set"], "stage": e["stage"], "names": e["names"], "edits": n}
        edits += n
    with open(os.path.join(OUT, "written.json"), "w", encoding="ascii", newline="\n") as handle:
        json.dump(done, handle, indent=0, sort_keys=True)
    for folder in ("hlsl", "dxil", "dxil_off"):                 # what an earlier, larger selection left behind
        for name in os.listdir(os.path.join(OUT, folder)) if os.path.isdir(os.path.join(OUT, folder)) else []:
            if name.split(".")[0] not in done:
                os.remove(os.path.join(OUT, folder, name))
    print("%d shaders written to %s (%d edits)" % (len(done), os.path.join(OUT, "hlsl"), edits))
    for reason in sorted(refused):
        print("not edited, %s: %d (%s)" % (reason, len(refused[reason]), ", ".join(refused[reason][:6])))
    return 0


def written():
    path = os.path.join(OUT, "written.json")
    if not os.path.exists(path):
        raise SystemExit("run `mv.py write` first")
    return json.load(open(path))


def compile_one(job):
    md5, stage, folder, defines = job
    source = os.path.join(OUT, "hlsl", md5 + ".hlsl")
    target = os.path.join(OUT, folder, md5 + ".dxil")
    command = [pipeline.sdk_tool("dxc.exe"), "-nologo", "-T", stage + "_" + pipeline.DXC_MODEL, "-E", "main", "-Od", "-I", INCLUDE] + defines + [
        "-Fo", target, "-Fc", target[:-5] + ".txt", source]
    if os.path.exists(target):
        os.remove(target)
    run = subprocess.run(command, capture_output=True, text=True, errors="replace")
    if run.returncode != 0 or not os.path.exists(target):
        return md5, folder, "failed: " + pipeline.first_error(run.stdout + "\n" + run.stderr)
    return md5, folder, "ok"


def step_compile(jobs):
    done = written()
    for folder in ("dxil", "dxil_off"):
        os.makedirs(os.path.join(OUT, folder), exist_ok=True)
    work = [(m, e["stage"], "dxil", []) for m, e in done.items()] + [(m, e["stage"], "dxil_off", ["-DF4MV_OFF"]) for m, e in done.items()]
    bad = 0
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for md5, folder, result in pool.map(compile_one, work):
            if result != "ok":
                bad += 1
                if bad <= 10:
                    print("%s %s (%s): %s" % (folder, md5, done[md5]["names"][0], result))
    print("%d of %d compiles ok (dxc -Od, %s)" % (len(work) - bad, len(work), pipeline.DXC_MODEL))
    return 1 if bad else 0


def element_key(e):
    sysvalue = 0 if e["sysvalue"] >= 64 else e["sysvalue"]
    return (e["name"].upper(), e["index"], e["register"], e["mask"], e["ctype"], sysvalue)


def superset(plain, edited, allowed):
    """Problems, if `edited` is not `plain` plus exactly the elements named in `allowed` [(name, index)]."""
    a, b = [element_key(e) for e in plain], [element_key(e) for e in edited]
    problems = []
    if b[:len(a)] != a:
        problems.append("an element of the plain rebuild is missing or moved")
    extra = sorted((k[0], k[1]) for k in b[len(a):])
    if extra != sorted(allowed):
        problems.append("extra elements %s, expected %s" % (extra, sorted(allowed)))
    return problems


def expected_extra(entry):
    """(inputs, outputs) an edited build may add to the plain rebuild's signatures."""
    if entry["set"] != "dtree":
        return [], []
    return ([], list(NEW)) if entry["stage"] == "vs" else (list(NEW), [("SV_TARGET", MV_TARGET)])


def step_static():
    """Off build: the same bytes as the plain rebuild, or at least the same signatures and bindings. Edited build:
    the plain rebuild's signatures plus exactly the new elements, at unchanged registers; no register the plain
    rebuild does not declare (the layer binds what the game's original declares); signed."""
    done = written()
    bad = same_bytes = 0
    for md5, entry in sorted(done.items()):
        plain_path = os.path.join(WORK, "dxil", md5 + ".dxil")
        plain_raw = open(plain_path, "rb").read()
        a = dxbc.Shader(plain_raw)
        base = verify.listing_bindings(open(plain_path[:-5] + ".txt", encoding="utf-8", errors="replace").read())
        for folder in ("dxil", "dxil_off"):
            path = os.path.join(OUT, folder, md5 + ".dxil")
            raw = open(path, "rb").read()
            b = dxbc.Shader(raw)
            add_in, add_out = expected_extra(entry) if folder == "dxil" else ([], [])
            problems = ["input: " + p for p in superset(a.inputs, b.inputs, add_in)] + [
                "output: " + p for p in superset(a.outputs, b.outputs, add_out)]
            mine = verify.listing_bindings(open(path[:-5] + ".txt", encoding="utf-8", errors="replace").read())
            if [x for x in mine if x not in base]:
                problems.append("a binding the plain rebuild does not have: %s" % [x for x in mine if x not in base])
            if raw[4:20] == bytes(16):
                problems.append("not signed")
            if folder == "dxil_off":
                same_bytes += raw == plain_raw
            if problems:
                bad += 1
                print("%s %s: %s" % (folder, entry["names"][0], "; ".join(problems)))
    print("static: %d shaders, %d builds with a problem; F4MV_OFF builds byte-identical to the plain rebuild: %d of %d" % (
        len(done), bad, same_bytes, len(done)))
    return 1 if bad else 0


# ---- harness ----------------------------------------------------------------------------------------------------

def case_lines(text):
    return text.rstrip("\n").split("\n")


def without_fxc(lines):
    return [l for l in lines if not l.startswith("variant fxc ")]


def add_variant(lines, name, path):
    at = max(i for i, l in enumerate(lines) if l.startswith("variant "))
    return lines[:at + 1] + ["variant %s %s" % (name, path)] + lines[at + 1:]


def feeder_with(base_feeder, extra):
    """The feeder vertex shader of verify.py with more outputs appended: [(type, semantic+index)]."""
    text = base_feeder
    n_attr = len(re.findall(r"^\s*float4 a\d+ : ATTR\d+;$", text, re.M))
    for k, (kind, semantic) in enumerate(extra):
        text = re.sub(r"(struct F4Input\n\{\n(?:.*\n)*?)(\};)", lambda m: m.group(1) + "    %s x%d : %s;\n" % (kind, k, semantic) + m.group(2), text, count=1)
        text = re.sub(r"(struct F4Attributes\n\{\n(?:.*\n)*?)(\};)", lambda m: m.group(1) + "    float4 a%d : ATTR%d;\n" % (n_attr + k, n_attr + k) + m.group(2), text, count=1)
        text = text.replace("    return o;", "    o.x%d = a.a%d.%s;\n    return o;" % (k, n_attr + k, "xyzw"[:int(kind[-1])]))
    return text, n_attr


def compile_feeder(name, source):
    folder = os.path.join(OUT, "feeder")
    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, name + ".hlsl")
    with open(path, "w", encoding="ascii", newline="\n") as handle:
        handle.write(source)
    out = []
    for command, target in (([pipeline.sdk_tool("fxc.exe"), "/nologo", "/T", "vs_5_0", "/E", "main", "/Fo"], name + ".dxbc"),
                            ([pipeline.sdk_tool("dxc.exe"), "-nologo", "-T", "vs_" + pipeline.DXC_MODEL, "-E", "main", "-Fo"], name + ".dxil")):
        target = os.path.join(folder, target)
        run = subprocess.run(command + [target, path], capture_output=True, text=True, errors="replace")
        if run.returncode:
            raise SystemExit("feeder %s: %s" % (name, pipeline.first_error(run.stdout + "\n" + run.stderr)))
        out.append(target)
    return out


def vertices_with(lines, n_attr, extra_floats=None, copy=None):
    """Appends attributes (16 bytes each, the same for every vertex) or copies attribute copy[0] over copy[1]."""
    out = []
    for l in lines:
        if not l.startswith("vertices "):
            out.append(l)
            continue
        _, count, blob = l.split(" ")
        raw, count = bytes.fromhex(blob), int(count)
        size = 16 * n_attr
        assert len(raw) == count * size
        new = b""
        for v in range(count):
            chunk = bytearray(raw[v * size:(v + 1) * size])
            if copy:
                chunk[16 * copy[1]:16 * copy[1] + 16] = chunk[16 * copy[0]:16 * copy[0] + 16]
            new += bytes(chunk) + b"".join(struct.pack("<4f", *f) for f in (extra_floats or []))
        out.append("vertices %d %s" % (count, new.hex()))
    return out


def set_feeders(lines, feeders, n_attr, extra):
    out = [l for l in lines if not l.startswith("feeder ")]
    at = max(i for i, l in enumerate(out) if l.startswith("ia "))
    out = out[:at + 1] + ["ia ATTR %d float" % (n_attr + k) for k in range(extra)] + out[at + 1:]
    at = min(i for i, l in enumerate(out) if l.startswith("ia "))
    return out[:at] + ["feeder " + f for f in feeders] + out[at:]


PS_CUR, PS_PREV = (0.25, -0.5, 2.0, 0.0), (0.75, 0.125, 4.0, 0.0)       # x, y, w of the two clip positions fed to F4MvOut
PS_EXPECT = ((PS_CUR[0] / PS_CUR[2] - PS_PREV[0] / PS_PREV[2]) * -0.5, (PS_CUR[1] / PS_CUR[2] - PS_PREV[1] / PS_PREV[2]) * 0.5, 0.0, 1.0)


def build_cases(seeds):
    done = written()
    unique = {u["md5"]: u for u in pipeline.load_unique()}
    cases, notes = [], {}
    for md5, entry in sorted(done.items()):
        edited = os.path.join(OUT, "dxil", md5 + ".dxil")
        off = os.path.join(OUT, "dxil_off", md5 + ".dxil")
        for seed in seeds:
            text, reason, feeder = verify.build_case(unique[md5], seed)
            if text is None:
                raise SystemExit("%s: %s" % (entry["names"][0], reason))
            lines = add_variant(add_variant(without_fxc(case_lines(text)), "mvoff", off), "mv", edited)
            if entry["set"] == "dtree" and entry["stage"] == "vs":
                # A: the old outputs, original first. B: the edited build alone, new outputs included, dumped.
                cases.append(lines)
                b = [l for l in lines if not l.startswith("variant ")]
                b[0] = "case %s_new_s%d" % (md5, seed)
                b = b[:2] + ["variant mv %s" % edited, "variant again %s" % edited] + b[2:]
                at = max(i for i, l in enumerate(b) if l.startswith("so "))
                b = b[:at + 1] + ["so %s %d 0 3 float" % n for n in NEW] + b[at + 1:]
                cases.append(b)
            elif entry["set"] == "dtree":
                source, n_attr = feeder_with(feeder, [("float3", "%s%d" % n) for n in NEW])
                feeders = compile_feeder("%s" % md5, source)
                lines = set_feeders(lines, feeders, n_attr, 2)
                lines = vertices_with(lines, n_attr, [PS_CUR, PS_PREV])
                at = max(i for i, l in enumerate(lines) if l.startswith("target "))
                lines = lines[:at + 1] + ["target %d float" % MV_TARGET] + lines[at + 1:]
                cases.append(lines)
            else:
                # A: random previous position (the edit must change target 5 only). B: previous = current in every
                # vertex (the edit must change nothing).
                cases.append(lines)
                source = open(os.path.join(WORK, "hlsl", md5 + ".hlsl"), encoding="ascii").read()
                rows, _ = fields(source, "F4Input")
                attr = [r for r in rows if not r[2].startswith("SV_Is")]
                p1 = [i for i, r in enumerate(attr) if r[2] == "POSITION1"][0]
                p2 = [i for i, r in enumerate(attr) if r[2] == "POSITION2"][0]
                n_attr = sum(1 for l in lines if l.startswith("ia "))
                notes[md5] = (p1, p2, n_attr, len(attr))
                b = vertices_with(lines, n_attr, copy=(p1, p2))
                b[0] = "case %s_same_s%d" % (md5, seed)
                cases.append(b)
        if entry["stage"] == "ps" and entry["set"] == "tess":
            with open(os.path.join(WORK, "feeder", md5 + ".hlsl"), "w", encoding="ascii", newline="\n") as h:
                h.write(feeder)
            verify.compile_feeder(md5)
    # the edited pair linked in one pipeline: the edited vertex shader feeds the edited pixel shader
    pair = {e["stage"]: m for m, e in done.items() if e["set"] == "dtree"}
    if len(pair) == 2:
        vs_text = case_lines(verify.build_case(unique[pair["vs"]], 1)[0])
        ps_text = case_lines(verify.build_case(unique[pair["ps"]], 1)[0])
        edited_ps = os.path.join(OUT, "dxil", pair["ps"] + ".dxil")
        keep_vs = [l for l in vs_text if l.startswith(("cb ", "ia "))]
        count = int([l for l in vs_text if l.startswith("vertices ")][0].split(" ")[1]) // 3 * 3
        blob = [l for l in vs_text if l.startswith("vertices ")][0].split(" ")[2][:count * 32 * sum(1 for l in keep_vs if l.startswith("ia "))]
        keep_ps = [l for l in ps_text if l.startswith(("cb ", "tex ", "smp "))]
        cases.append(["case %s_pair_s1" % pair["ps"], "stage ps", "variant mv " + edited_ps, "variant again " + edited_ps,
                      "feeder " + os.path.join(OUT, "dxil", pair["vs"] + ".dxil")]
                     + [l for l in keep_vs if l.startswith("cb ")] + [l for l in keep_ps if not any(l.split(" ")[:2] == k.split(" ")[:2] for k in keep_vs)]
                     + [l for l in keep_vs if l.startswith("ia ")] + ["vertices %d %s" % (count, blob), "target 0 float", "target %d float" % MV_TARGET, "depth 0", "size 16 16"])
    path = os.path.join(OUT, "cases.txt")
    with open(path, "w", encoding="ascii", newline="\n") as handle:
        handle.write("".join("\n".join(c) + "\nend\n" if c[-1] != "end" else "\n".join(c) + "\n" for c in cases))
    return path, len(cases)


def read_floats(path):
    raw = open(path, "rb").read()
    return struct.unpack("<%df" % (len(raw) // 4), raw)


def check_dtree_vs(md5, seed, dump, cb12):
    """The new outputs of the edited vertex shader against the same arithmetic in double precision, from the clip
    position the shader itself wrote. Returns (vertices, worst relative error)."""
    name = "%s_new_s%d_mv_" % (md5, seed)
    files = {f[len(name):-4]: os.path.join(dump, f) for f in os.listdir(dump) if f.startswith(name)}
    pos = read_floats([v for k, v in files.items() if "SV_POSITION" in k][0])
    cur = read_floats([v for k, v in files.items() if "TEXCOORD8" in k][0])
    prev = read_floats([v for k, v in files.items() if "TEXCOORD9" in k][0])
    row = lambda r: cb12[4 * r:4 * r + 4]
    dot = lambda a, b: sum(x * y for x, y in zip(a, b))
    worst, count = 0.0, len(pos) // 4
    for v in range(count):
        clip = pos[4 * v:4 * v + 4]
        world = [dot(row(16 + k), clip) for k in range(4)]
        if abs(world[3]) < 1e-3:
            continue                                         # ill-conditioned for random matrices: not compared
        now = [world[k] / world[3] for k in range(3)] + [1.0]
        before = [now[k] + row(35)[k] - row(36)[k] for k in range(3)] + [1.0]
        want = [dot(row(r), now) for r in (37, 38, 40)] + [dot(row(r), before) for r in (31, 32, 34)]
        got = list(cur[3 * v:3 * v + 3]) + list(prev[3 * v:3 * v + 3])
        scale = max(1.0, max(abs(x) for x in now), max(abs(x) for x in before))
        for w, g in zip(want, got):
            worst = max(worst, abs(w - g) / (scale * max(1.0, abs(w) / scale)))
    return count, worst


def step_verify(adapter, seeds):
    done = written()
    path, count = build_cases(seeds)
    out = os.path.join(OUT, "results_%s.tsv" % adapter)
    dump = os.path.join(OUT, "dump_%s" % adapter)
    os.makedirs(dump, exist_ok=True)
    for name in os.listdir(dump):
        os.remove(os.path.join(dump, name))
    command = [verify.HARNESS, "--cases", path, "--out", out, "--adapter", adapter, "--abs", "0", "--rel", "0", "--dump", dump]
    code = subprocess.run(command, stdout=subprocess.DEVNULL).returncode
    restarts = 0
    while code not in (0, 2, 4) and restarts < 20:
        restarts += 1
        code = subprocess.run(command + ["--resume"], stdout=subprocess.DEVNULL).returncode
    print("%d cases, harness exit code %d (%d restarts), bit for bit, %s" % (count, code, restarts, out))
    rows = {}
    for line in open(out, encoding="utf-8", errors="replace").read().splitlines()[1:]:
        p = line.split("\t")
        if len(p) >= 12:
            rows.setdefault(p[0], {}).setdefault(p[1], {})[p[2]] = (p[3], int(p[5] or 0), p[9], p[11])
    failures = []
    tally = {}

    def note(key, ok, what):
        t = tally.setdefault(key, [0, 0])
        t[0] += 1
        t[1] += bool(ok)
        if not ok and len(failures) < 20:
            failures.append(what)

    cb12 = {}
    for block in open(path, encoding="ascii").read().split("\nend\n"):
        m = re.search(r"^case (\S+)$", block, re.M)
        c = re.search(r"^cb 12 ([0-9a-f]+)$", block, re.M)
        if m and c:
            raw = bytes.fromhex(c.group(1))
            cb12[m.group(1)] = struct.unpack("<%df" % (len(raw) // 4), raw) + (0.0,) * 256
    for case, variants in sorted(rows.items()):
        md5 = case.split("_")[0]
        entry = done[md5]
        seed = int(case.rsplit("_s", 1)[1])
        status = lambda v, o: variants.get(v, {}).get(o, ("missing", 0, "", ""))[0]
        outputs = [o for o in variants.get("original", variants.get("mv", {})) if o not in ("*", "-")]
        if "_pair_" in case:
            summary = variants.get("mv", {}).get("*", ("missing", 0, "", "missing"))
            note("dtree: the edited vertex and pixel shader link in one pipeline and run", summary[3].startswith("ok"), "%s: %s" % (case, summary[3]))
            continue
        if entry["set"] == "dtree" and entry["stage"] == "vs" and "_new_" not in case:
            for v in ("dxc", "mvoff", "mv"):
                note("dtree vs: old outputs of `%s` equal the original's bits" % v, outputs and all(status(v, o) == "ok" for o in outputs),
                     "%s %s: %s" % (case, v, {o: status(v, o) for o in outputs}))
        elif entry["set"] == "dtree" and entry["stage"] == "vs":
            vertices, worst = check_dtree_vs(md5, seed, dump, cb12[case])
            note("dtree vs: new outputs equal the double-precision arithmetic within 1e-3", worst < 1e-3, "%s: worst %.3g" % (case, worst))
            note("dtree vs: new outputs repeatable", all(status("again", o) == "ok" for o in outputs), case)
        elif entry["set"] == "dtree":
            for v in ("dxc", "mvoff", "mv"):
                note("dtree ps: colour (rt0) of `%s` equals the original's bits" % v, status(v, "rt0") == "ok", "%s %s rt0 %s" % (case, v, status(v, "rt0")))
            for v in ("dxc", "mvoff"):
                note("dtree ps: `%s` leaves target %d alone" % (v, MV_TARGET), status(v, "rt%d" % MV_TARGET) == "ok", "%s %s" % (case, v))
            colour = read_floats(os.path.join(dump, "%s_original_rt0.bin" % case))
            got = read_floats(os.path.join(dump, "%s_mv_rt%d.bin" % (case, MV_TARGET)))
            covered = wrong = 0
            for p in range(len(got) // 4):
                if colour[4 * p:4 * p + 4] == (12345.0,) * 4:
                    wrong += got[4 * p:4 * p + 4] != (12345.0,) * 4          # no vector outside the triangles
                    continue
                covered += 1
                wrong += any(abs(a - b) > 1e-5 for a, b in zip(got[4 * p:4 * p + 4], PS_EXPECT))
            note("dtree ps: target %d holds the expected vector on every covered pixel, nothing elsewhere" % MV_TARGET, covered and not wrong,
                 "%s: %d covered, %d wrong" % (case, covered, wrong))
        else:
            same = "_same_" in case
            others = [o for o in outputs if o != "rt%d" % MV_TARGET]
            # the plain rebuild's own differences from the original (shaders_dxc.md, class 6: NVIDIA, a sample with
            # implicit gradients inside a branch) are not this edit's: counted, and the edit is held to the rebuild
            plain_ok = all(status("dxc", o) == "ok" for o in outputs)
            known = tally.setdefault("tess ps: (cases where the plain rebuild itself differs from the original: known, not a failure)", [0, 0])
            known[0] += not plain_ok
            known[1] += not plain_ok
            note("tess ps: the F4MV_OFF build behaves as the plain rebuild on every target", all(status("mvoff", o) == status("dxc", o) for o in outputs),
                 "%s mvoff: %s" % (case, {o: status("mvoff", o) for o in outputs}))
            reference = {o: status("dxc", o) for o in outputs}
            note("tess ps: the edit changes no target other than %d" % MV_TARGET, all(status("mv", o) == reference[o] for o in others),
                 "%s: %s" % (case, {o: status("mv", o) for o in others}))
            if same:
                note("tess ps: previous = current gives the original's vector", status("mv", "rt%d" % MV_TARGET) == reference["rt%d" % MV_TARGET],
                     "%s: rt%d %s" % (case, MV_TARGET, status("mv", "rt%d" % MV_TARGET)))
            else:
                changed = variants.get("mv", {}).get("rt%d" % MV_TARGET, ("", 0))[1] > 0
                drawn = set(read_floats(os.path.join(dump, "%s_original_rt%d.bin" % (case, MV_TARGET)))) != {12345.0}
                if drawn:
                    note("tess ps: a different previous position changes the vector", changed, "%s: no pixel of rt%d changed" % (case, MV_TARGET))
                else:
                    note("tess ps: (cases in which the original discards every pixel: nothing to compare)", True, case)
    worst = 0
    for key in sorted(tally):
        n, ok = tally[key]
        worst += n - ok
        print("   %-92s %d of %d" % (key, ok, n))
    for f in failures:
        print("   FAILED " + f)
    return 1 if worst or code else 0


def main(argv):
    args = argv[1:]
    if not args:
        print(__doc__)
        return 2
    step = args.pop(0)
    options = {"--sets": DEFAULT_SETS, "--seeds": "1-10", "--adapter": "WARP", "--jobs": "16"}
    while args:
        a = args.pop(0)
        if a not in options:
            raise SystemExit("unknown option " + a)
        options[a] = args.pop(0)
    if step in ("list", "write"):
        sets = set(options["--sets"].split(","))
        if sets - set(SETS):
            raise SystemExit("sets: %s (known: %s)" % (", ".join(sorted(sets - set(SETS))), ", ".join(SETS)))
        sel = selection(sets)
        return step_list(sel) if step == "list" else step_write(sel)
    if step == "compile":
        return step_compile(int(options["--jobs"]))
    if step == "static":
        return step_static()
    if step == "verify":
        first, _, last = options["--seeds"].partition("-")
        return step_verify(options["--adapter"], list(range(int(first), int(last or first) + 1)))
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
