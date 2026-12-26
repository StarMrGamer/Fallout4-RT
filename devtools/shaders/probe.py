"""Finds the instruction at which a rebuilt shader first differs from the original, bit for bit.

    python -I devtools\\shaders\\probe.py <md5 or stable id> <seed> [--adapter NVIDIA] [--flags "-Gis"] [--all]

The original bytecode is cut after one top-level instruction, `mov o0.xyzw, rN.xyzw; ret` is appended (rN = the
temporary that instruction wrote) and the container is hashed again, so the original's own intermediate value comes
out of output register 0. The recovered HLSL is cut at the same instruction and built with dxc. Both run in the
harness on the inputs of the case `<md5>_<seed>` from cases_main.txt with zero tolerance. One probe per top-level
instruction that writes a temporary; the first few that differ are printed with the HLSL line.

Works for vertex shaders whose output register 0 is a four-component float (SV_Position) and for pixel shaders whose
output register 0 is a four-component float target. Probes inside flow control are not made.

Also usable as a module: checksum(blob), rebuild(blob, tag, body), truncate(blob, position, register).
"""
import csv
import concurrent.futures
import json
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dxbc  # noqa: E402
import decompile as dec  # noqa: E402
import pipeline  # noqa: E402

WORK = pipeline.WORK

_S = [7, 12, 17, 22] * 4 + [5, 9, 14, 20] * 4 + [4, 11, 16, 23] * 4 + [6, 10, 15, 21] * 4
_K = [int(abs(__import__("math").sin(i + 1)) * 2 ** 32) & 0xffffffff for i in range(64)]


def _md5_block(state, block):
    m = struct.unpack("<16I", block)
    a, b, c, d = state
    for i in range(64):
        if i < 16:
            f, g = (b & c) | (~b & d), i
        elif i < 32:
            f, g = (d & b) | (~d & c), (5 * i + 1) % 16
        elif i < 48:
            f, g = b ^ c ^ d, (3 * i + 5) % 16
        else:
            f, g = c ^ (b | ~d), (7 * i) % 16
        f = (f + a + _K[i] + m[g]) & 0xffffffff
        a, d, c = d, c, b
        b = (b + ((f << _S[i]) | (f >> (32 - _S[i])))) & 0xffffffff
    return [(x + y) & 0xffffffff for x, y in zip(state, (a, b, c, d))]


def checksum(blob):
    """The 16 bytes a DXBC container carries at offset 4: MD5's block function over everything from offset 20,
    with the container's own way of padding the last block."""
    data = blob[20:]
    state = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476]
    bits = (len(data) * 8) & 0xffffffff
    full = len(data) // 64 * 64
    for at in range(0, full, 64):
        state = _md5_block(state, data[at:at + 64])
    rest = data[full:]
    if len(rest) >= 56:
        state = _md5_block(state, rest + b"\x80" + bytes(63 - len(rest)))
        state = _md5_block(state, struct.pack("<I", bits) + bytes(56) + struct.pack("<I", (bits >> 2) | 1))
    else:
        block = struct.pack("<I", bits) + rest + b"\x80" + bytes(55 - len(rest))
        state = _md5_block(state, block + struct.pack("<I", (bits >> 2) | 1))
    return struct.pack("<4I", *state)


def rebuild(blob, tag, body):
    """The container with one chunk's body replaced, sizes and hash made right."""
    count = struct.unpack_from("<I", blob, 28)[0]
    chunks = []
    for offset in struct.unpack_from("<%dI" % count, blob, 32):
        name = blob[offset:offset + 4]
        size = struct.unpack_from("<I", blob, offset + 4)[0]
        chunks.append((name, body if name == tag.encode("ascii") else blob[offset + 8:offset + 8 + size]))
    at = 32 + 4 * count
    offsets = []
    data = b""
    for name, content in chunks:
        offsets.append(at + len(data))
        data += name + struct.pack("<I", len(content)) + content
    tail = struct.pack("<III", 1, at + len(data), count) + struct.pack("<%dI" % count, *offsets) + data
    out = b"DXBC" + bytes(16) + tail
    return out[:4] + checksum(out) + out[20:]


def truncate(blob, position, register, mask=15):
    """The shader cut after the instruction at token `position`, returning the components `mask` of temporary
    `register` in o0 and zero in the others (a component never written holds anything in the original)."""
    container = dxbc.parse_container(blob)
    tag = "SHEX" if "SHEX" in container["chunks"] else "SHDR"
    code = container["chunks"][tag]
    tokens = list(struct.unpack("<%dI" % (len(code) // 4), code))
    end = position + ((tokens[position] >> 24) & 0x7f)
    tokens = tokens[:end] + [0x08000036, 0x001020f2, 0, 0x00004002, 0, 0, 0, 0,
                             0x05000036, 0x00102002 | (mask << 4), 0, 0x00100e46, register, 0x0100003e]
    tokens[1] = len(tokens)
    return rebuild(blob, tag, struct.pack("<%dI" % len(tokens), *tokens))


def probe_points(shader):
    """(position, register, components of it written so far) of every top-level instruction that writes a
    temporary."""
    depth = 0
    out = []
    written = {}
    for ins in shader.instructions:
        op = ins.op
        if op.startswith("dcl_") or op in ("customdata", "hs_decls"):
            continue
        if op in ("if", "loop", "switch"):
            depth += 1
        elif op in ("endif", "endloop", "endswitch"):
            depth -= 1
        for o in ins.operands[:2 if op in dec.TWO_DESTINATIONS else 1]:
            if o.type == "temp" and o.mode == "mask":
                written[o.indices[0][0]] = written.get(o.indices[0][0], 0) | o.mask
        if depth == 0 and op not in dec.BOUNDARY and op not in ("endif", "endloop", "endswitch") and ins.operands:
            o = ins.operands[0]
            if o.type == "temp" and o.mode == "mask":
                out.append((ins.position, o.indices[0][0], written[o.indices[0][0]]))
    return out


def find_case(md5, seed, name="main"):
    block = []
    for line in open(os.path.join(WORK, "cases_%s.txt" % name)):
        block.append(line)
        if line.startswith("end"):
            if block[0].strip() == "case %s_%s" % (md5, seed):
                return block
            block = []
    raise SystemExit("no case %s_%s in cases_%s.txt" % (md5, seed, name))


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    adapter, flags, everything = "NVIDIA", ["-Gis"], False
    rest = argv[3:]
    while rest:
        word = rest.pop(0)
        if word == "--adapter":
            adapter = rest.pop(0)
        elif word == "--flags":
            flags = rest.pop(0).split()
        elif word == "--all":
            everything = True
    unique = pipeline.select(pipeline.load_unique(), argv[1])
    if len(unique) != 1:
        raise SystemExit("%d shaders match %s" % (len(unique), argv[1]))
    md5, stage = unique[0]["md5"], unique[0]["stage"]
    state = pipeline.load_state().get(md5, {})
    blob = open(os.path.join(WORK, "blobs", md5 + ".dxbc"), "rb").read()
    if checksum(blob) != blob[4:20]:
        raise SystemExit("checksum() does not reproduce this container's hash")
    shader = dxbc.Shader(blob)
    case = find_case(md5, argv[2])
    folder = os.path.join(WORK, "probe", md5)
    os.makedirs(folder, exist_ok=True)
    points = probe_points(shader)
    jobs = []
    lines = []
    texts = {}
    for position, register, mask in points:
        base = os.path.join(folder, "p%05d" % position)
        with open(base + ".dxbc", "wb") as handle:
            handle.write(truncate(blob, position, register, mask))
        text, _meta = dec.decompile(blob, typed=state.get("typed", True), probe=(position, register, mask))
        texts[position] = next((l.strip() for l in text.splitlines() if "// probe" in l), "")
        with open(base + ".hlsl", "w", encoding="ascii", newline="\n") as handle:
            handle.write(text)
        jobs.append([pipeline.sdk_tool("dxc.exe"), "-nologo", "-T", "%s_%s" % (stage, pipeline.DXC_MODEL), "-E", "main",
                     "-O3"] + flags + ["-Fo", base + ".dxil", base + ".hlsl"])
        for line in case:
            if line.startswith("case "):
                lines.append("case p%05d\n" % position)
            elif line.startswith("variant original"):
                lines.append("variant original %s.dxbc\nvariant dxc %s.dxil\n" % (base, base))
            elif line.startswith("variant "):
                continue
            elif line.startswith("so ") and line.split()[1].upper() != "SV_POSITION":
                continue
            elif line.startswith("rt ") and line.split()[1] != "0":
                continue
            else:
                lines.append(line)
    with concurrent.futures.ThreadPoolExecutor(16) as pool:
        failed = [j for j, r in zip(jobs, pool.map(lambda j: subprocess.run(j, capture_output=True), jobs))
                  if r.returncode]
    if failed:
        print("%d probe builds failed (first: %s)" % (len(failed), failed[0][-1]))
    with open(os.path.join(folder, "cases.txt"), "w", encoding="ascii", newline="\n") as handle:
        handle.writelines(lines)
    out = os.path.join(folder, "results.tsv")
    if os.path.exists(out):
        os.remove(out)
    run = subprocess.run([os.path.join(WORK, "harness", "f4shadertest.exe"), "--cases", os.path.join(folder, "cases.txt"),
                          "--out", out, "--adapter", adapter, "--abs", "0", "--rel", "0"],
                         capture_output=True, text=True)
    print((run.stdout.strip().splitlines() or ["no output"])[-1])
    status = {}
    for row in csv.reader(open(out), delimiter="\t"):
        if len(row) > 5 and row[1] == "dxc" and row[2] != "*":
            status[row[0]] = (row[3], row[5], row[7])
    shown = 0
    for position, register, _mask in points:
        what = status.get("p%05d" % position, ("not run", "", ""))
        if what[0] != "ok" and (everything or shown < 8):
            shown += 1
            print("token %5d r%d: %s, %s elements, max rel %s | %s" % (position, register, what[0], what[1], what[2],
                                                                       texts[position][:150]))
    print("%d probes, %d differ" % (len(points), sum(1 for p, _r, _m in points if status.get("p%05d" % p, ("",))[0] != "ok")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
