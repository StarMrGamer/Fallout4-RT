#!/usr/bin/env python3
"""Names the shaders in a GPU-profile table (F4RHI_GPUPROF=2, docs/port/gpu_cost_4k.md).

Usage:
    python -I devtools/gpuprof_names.py <Shaders011.fxp> <f4rhi log> [--all]

The table's lines end in "sh <16 hex digits>" for passes told apart by their shader: the layer's key of the pixel or
compute shader, which is the 64-bit hash of its bytecode (n11::HashBytes in rhi/native/n11_core.h). This script walks the
game's shader package the way devtools/shader_inventory.py does, hashes every pixel and compute shader of the
image-space, deferred and compute blocks (--all: of every block, which takes a minute), and prints the log's "gpuprof:"
lines with the block's name, the shader's stage and its id in the block put after the key. A key it does not find is
one of the layer's own shaders (the ray-traced passes, the god rays) or a replacement shader, and is left as it is.

It only reads the two files and prints text: names, ids and hashes, never bytecode.
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import shader_inventory as inv  # noqa: E402


def layer_key(blob):
    """n11::HashBytes: FNV-1a over the bytes with the layer's starting value (not the standard one)."""
    h = 1469598103934665603
    for b in blob:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def main(argv):
    arguments = [a for a in argv[1:] if not a.startswith("--")]
    everything = "--all" in argv
    if len(arguments) != 2:
        print(__doc__)
        return 2
    data = open(arguments[0], "rb").read()
    blocks, problem = inv.walk(data)
    if problem:
        print("package: " + problem)
        return 1
    expected = inv.expected_blocks()
    if len(blocks) != len(expected):
        print("package: %d blocks, expected %d (not the 1.10.163 package?)" % (len(blocks), len(expected)))
        return 1
    names = {}
    for block, (group, name, _source) in zip(blocks, expected):
        wanted = everything or group in ("ImageSpace", "BSComputeShader") or name.startswith("DF")
        if not wanted:
            continue
        for record in block["records"]:
            if record["stage"] not in ("ps", "cs"):
                continue
            blob = data[record["blob_offset"]:record["blob_offset"] + record["size"]]
            names.setdefault(layer_key(blob), "%s %s 0x%x" % (name, record["stage"], record["id"]))
    found = missing = 0
    pattern = re.compile(r"sh ([0-9a-f]{16})")
    for line in open(arguments[1], "r", encoding="utf-8", errors="replace"):
        if "gpuprof:" not in line:
            continue
        line = line.rstrip("\n")
        match = pattern.search(line)
        if match:
            name = names.get(int(match.group(1), 16))
            if name:
                found += 1
                line += "  = " + name
            else:
                missing += 1
        print(line)
    print("%d shader keys named, %d not in the package's %s blocks; %d shaders hashed"
          % (found, missing, "" if everything else "image-space, deferred and compute", len(names)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
