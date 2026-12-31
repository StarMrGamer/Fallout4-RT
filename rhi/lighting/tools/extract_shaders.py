#!/usr/bin/env python3
"""Writes the bytecode of one shader family of Shaders011.fxp as files, with a manifest, for the offline lighting test.

    python -I rhi/lighting/tools/extract_shaders.py <Shaders011.fxp> <out folder under .local> <family> [<family> ...]

Per record: <family>_<stage>_<id hex>.dxbc. manifest.tsv: family, stage, id, size, md5, fnv1a-64, constant table (hex),
file name. With --asm each shader is also disassembled (D3DDisassemble) next to it.

The output is game data. The folder must be under .local/ of this repository (ignored by git) or outside it.
"""
import hashlib
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(REPO, "devtools", name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def fnv1a64(blob):
    h = 0xcbf29ce484222325
    for b in blob:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


def main(argv):
    args = [a for a in argv[1:] if a != "--asm"]
    asm = "--asm" in argv
    if len(args) < 3:
        print(__doc__)
        return 2
    out = os.path.abspath(args[1])
    local = os.path.join(REPO, ".local")
    within = lambda folder: (os.path.normcase(out) + os.sep).startswith(os.path.normcase(folder).rstrip(os.sep) + os.sep)   # (os.path.commonpath raises for another drive)
    if within(REPO) and not within(local):
        raise SystemExit("the output folder is inside the repository but not under .local/")
    os.makedirs(out, exist_ok=True)
    inventory = load("shader_inventory")
    disasm = load("shader_disasm") if asm else None
    data = open(args[0], "rb").read()
    blocks, problem = inventory.walk(data)
    if problem:
        raise SystemExit(problem)
    expected = inventory.expected_blocks()
    lines = []
    for family in args[2:]:
        index = [i for i, e in enumerate(expected) if e[1].lower() == family.lower()]
        if not index:
            raise SystemExit("no block named %r" % family)
        name = expected[index[0]][1]
        for record in blocks[index[0]]["records"]:
            if "blob_offset" not in record or not record.get("size"):
                continue
            blob = data[record["blob_offset"]:record["blob_offset"] + record["size"]]
            file_name = "%s_%s_%x.dxbc" % (name, record["stage"], record["id"])
            open(os.path.join(out, file_name), "wb").write(blob)
            if asm:
                with open(os.path.join(out, file_name[:-5] + ".asm"), "w", encoding="ascii", errors="replace",
                          newline="\n") as handle:
                    handle.write(disasm.disassemble(blob))
            lines.append("\t".join([name, record["stage"], "0x%x" % record["id"], str(record["size"]),
                                    hashlib.md5(blob).hexdigest(), "%016x" % fnv1a64(blob), record["table"].hex(),
                                    file_name]))
    with open(os.path.join(out, "manifest.tsv"), "w", newline="\n") as handle:
        handle.write("\n".join(lines) + "\n")
    print("%d shaders -> %s" % (len(lines), out))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
