#!/usr/bin/env python3
"""Disassembles shaders of Fallout 4's shader package (ShadersFX/Shaders011.fxp) with the system's D3DDisassemble.

Usage:
    python -I devtools/shader_disasm.py <Shaders011.fxp> --list <family> [stage]
    python -I devtools/shader_disasm.py <Shaders011.fxp> <family> <stage> <id> [<id> ...] --out <folder>

  family  a block name as devtools/shader_inventory.py prints it (DFLight, DFComposite, DFTiledLighting,
          AmbientOcclusion, ...), or a block number
  stage   vs, hs, ds, ps or cs
  id      the technique id the shader is stored under (hex with 0x, or decimal); 'all' for every id of the stage

--list prints one line per record: stage, id, size, MD5 of the bytecode, instruction count, declared buffers and
resources. Disassembly goes to <folder>/<family>_<stage>_<id>.asm.

The package is game data and so is the disassembly: --out must be a folder OUTSIDE this repository (the script
refuses a folder inside it). The package walk is shader_inventory.py's; the disassembler is d3dcompiler_47.dll
through ctypes, nothing to install. Windows only.
"""
import ctypes
import hashlib
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


def load_inventory():
    # 'python -I' leaves the script's folder off sys.path, so the sibling module is loaded by path.
    spec = importlib.util.spec_from_file_location("shader_inventory", os.path.join(HERE, "shader_inventory.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def disassemble(blob):
    """D3DDisassemble(blob) as text."""
    dll = ctypes.WinDLL("d3dcompiler_47.dll")
    function = dll.D3DDisassemble
    function.restype = ctypes.c_long
    function.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_char_p,
                         ctypes.POINTER(ctypes.c_void_p)]
    out = ctypes.c_void_p()
    result = function(blob, len(blob), 0, None, ctypes.byref(out))
    if result < 0 or not out.value:
        raise RuntimeError("D3DDisassemble failed: 0x%08x" % (result & 0xffffffff))
    # ID3DBlob: IUnknown (0..2), GetBufferPointer (3), GetBufferSize (4).
    vtable = ctypes.cast(ctypes.cast(out, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    get_pointer = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vtable[3])
    get_size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vtable[4])
    release = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtable[2])
    text = ctypes.string_at(get_pointer(out), get_size(out))
    release(out)
    return text.rstrip(b"\0").decode("ascii", "replace")


def find_block(inventory, blocks, family):
    expected = inventory.expected_blocks()
    if len(expected) != len(blocks):
        raise SystemExit("the package does not have the known %d blocks" % len(expected))
    if family.isdigit():
        return int(family), expected[int(family)][1]
    for index, (_group, name, _source) in enumerate(expected):
        if name.lower() == family.lower():
            return index, name
    raise SystemExit("no block named %r" % family)


def main(argv):
    arguments = argv[1:]
    out_folder = None
    if "--out" in arguments:
        at = arguments.index("--out")
        out_folder = arguments[at + 1]
        del arguments[at:at + 2]
    listing = "--list" in arguments
    arguments = [a for a in arguments if a != "--list"]
    if len(arguments) < 2:
        print(__doc__)
        return 2
    inventory = load_inventory()
    data = open(arguments[0], "rb").read()
    blocks, problem = inventory.walk(data)
    if problem:
        raise SystemExit(problem)
    index, name = find_block(inventory, blocks, arguments[1])
    records = blocks[index]["records"]

    def blob_of(record):
        return data[record["blob_offset"]:record["blob_offset"] + record["size"]]

    if listing:
        stage = arguments[2] if len(arguments) > 2 else None
        for record in records:
            if stage and record["stage"] != stage:
                continue
            blob = blob_of(record)
            info = inventory.parse_dxbc(blob)
            print("%s 0x%08x size %6d md5 %s instr %4s  %s  %s  table %s groups %s" % (
                record["stage"], record["id"], record["size"], hashlib.md5(blob).hexdigest()[:8],
                info["instructions"], inventory.format_cbuffers(info), inventory.format_resources(info),
                record["table"].hex(), "/".join(str(b) for b in record["groups"][:3])))
        return 0

    if len(arguments) < 4 or not out_folder:
        print(__doc__)
        return 2
    out_folder = os.path.abspath(out_folder)
    if (os.path.normcase(out_folder) + os.sep).startswith(os.path.normcase(REPO).rstrip(os.sep) + os.sep):   # (os.path.commonpath raises for another drive)
        raise SystemExit("--out is inside the repository; disassembly is game content and must stay outside it")
    os.makedirs(out_folder, exist_ok=True)
    stage = arguments[2]
    wanted = arguments[3:]
    chosen = [r for r in records if r["stage"] == stage and
              ("all" in wanted or r["id"] in {int(w, 0) for w in wanted if w != "all"})]
    if not chosen:
        raise SystemExit("no %s shader with id %s in %s" % (stage, " ".join(wanted), name))
    for record in chosen:
        blob = blob_of(record)
        header = ("// %s %s id 0x%x, %d bytes, md5 %s\n// constant table %s, group sizes %s\n" % (
            name, stage, record["id"], record["size"], hashlib.md5(blob).hexdigest(), record["table"].hex(),
            "/".join(str(b) for b in record["groups"][:3])))
        path = os.path.join(out_folder, "%s_%s_%x.asm" % (name, stage, record["id"]))
        with open(path, "w", encoding="ascii", errors="replace", newline="\n") as handle:
            handle.write(header + disassemble(blob))
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
