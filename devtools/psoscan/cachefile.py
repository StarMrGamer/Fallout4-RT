"""The pipeline cache file of rhi/native/n11_cache.h, read and hashed the way the layer does.

Holds the layer's own arithmetic (KeyHash, StableKey, ShaderKeyOf, HashBytes, HashWords) so that a generated
description gets the same key as the pipeline a draw would ask for.
"""
import struct

M = 0xFFFFFFFFFFFFFFFF
CACHE_VERSION = 4
STORED = 576          # sizeof(StoredPipeline)
ELEMENT = 56          # sizeof(StoredElement)


def fnv(blob):
    h = 1469598103934665603
    for b in blob:
        h = ((h ^ b) * 1099511628211) & M
    return h


def hash_words(blob, h=0x9e3779b97f4a7c15):
    for (w,) in struct.iter_unpack("<Q", blob[:len(blob) & ~7]):
        h = ((h ^ w) * 0xff51afd7ed558ccd) & M
        h ^= h >> 32
    return h


class KeyHash:
    def __init__(self):
        self.a = 0x9e3779b97f4a7c15
        self.b = 0xc2b2ae3d27d4eb4f

    def add(self, v):
        v &= M
        self.a = ((self.a ^ v) * 0xff51afd7ed558ccd) & M
        self.a ^= self.a >> 32
        self.b = ((self.b ^ v) * 0xc4ceb9fe1a85ec53) & M
        self.b ^= self.b >> 29

    def add_bytes(self, data):
        n = len(data)
        self.add(n)
        pad = data + b"\0" * (-n % 8)
        for (w,) in struct.iter_unpack("<Q", pad):
            self.add(w)


def has_dxil(c):
    if len(c) < 32:
        return False
    chunks = struct.unpack_from("<I", c, 28)[0]
    for i in range(chunks):
        if 32 + (i + 1) * 4 > len(c):
            break
        off = struct.unpack_from("<I", c, 32 + i * 4)[0]
        if off + 8 <= len(c) and c[off:off + 4] == b"DXIL":
            return True
    return False


def add_shader(h, code):
    """KeyHash::AddShader. `code`: the bytecode, or None for a stage without a shader."""
    if code is None:
        h.add(0)
        return
    h.add(len(code))
    if len(code) >= 20 and code[:4] == b"DXBC" and not has_dxil(code):
        h.add_bytes(code[4:20])
    else:
        h.add_bytes(code)


def shader_key(code):
    """ShaderKeyOf: (key, check) of a shader's bytecode; (0, 0) for none."""
    if not code:
        return (0, 0)
    h = KeyHash()
    h.add(0x736861646572)
    add_shader(h, code)
    return (h.a or 1, h.b)


class ShaderSum:
    """What AddShader feeds the hash for one shader, kept so a pipeline key needs no bytecode again."""
    __slots__ = ("size", "words")

    def __init__(self, code):
        self.size = len(code)
        part = code[4:20] if (len(code) >= 20 and code[:4] == b"DXBC" and not has_dxil(code)) else code
        self.words = (len(part),) + tuple(w for (w,) in struct.iter_unpack("<Q", part + b"\0" * (-len(part) % 8)))

    def feed(self, h):
        h.add(self.size)
        for w in self.words:
            h.add(w)


def unpack_desc(desc):
    """A StoredPipeline (+ elements) as a dictionary of plain values."""
    compute, elements = struct.unpack_from("<II", desc, 0)
    shaders = [struct.unpack_from("<QQ", desc, 8 + 16 * i) for i in range(5)]
    sample_mask, strip, topo, targets, dsv, samples, quality, _r = struct.unpack_from("<8I", desc, 88)
    rtv = struct.unpack_from("<8I", desc, 120)
    at = 152
    a2c, independent = struct.unpack_from("<II", desc, at)
    blend = []
    for i in range(8):
        blend.append(struct.unpack_from("<9IB", desc, at + 8 + 40 * i))   # enable, logic, src, dst, op, srcA, dstA, opA, logicOp, mask
    at += 328
    raster = struct.unpack_from("<IIIiffIIIII", desc, at)   # fill, cull, ccw, bias, clamp, slope, clip, ms, aaline, forced, conservative
    at += 44
    depth = struct.unpack_from("<IIIIBBxx4I4I", desc, at)   # enable, write, func, stencil, read, writeMask, front(4), back(4)
    at += 52
    layout = []
    for i in range(elements if not compute else 0):
        name, index, fmt, slot, offset, slot_class, step = struct.unpack_from("<32s6I", desc, STORED + ELEMENT * i)
        layout.append((name.split(b"\0")[0].decode("ascii"), index, fmt, slot, offset, slot_class, step))
    return {"compute": compute, "shaders": shaders, "sample_mask": sample_mask, "strip": strip, "topology": topo,
            "targets": targets, "dsv": dsv, "samples": samples, "quality": quality, "rtv": tuple(rtv),
            "a2c": a2c, "independent": independent, "blend": tuple(blend), "raster": raster, "depth": depth,
            "layout": tuple(layout)}


def pack_desc(d):
    """The inverse of unpack_desc: the stored description as bytes."""
    out = bytearray(STORED + ELEMENT * len(d["layout"]))
    struct.pack_into("<II", out, 0, d.get("compute", 0), len(d["layout"]))
    for i in range(5):
        struct.pack_into("<QQ", out, 8 + 16 * i, *d["shaders"][i])
    struct.pack_into("<8I", out, 88, d["sample_mask"], d["strip"], d["topology"], d["targets"], d["dsv"], d["samples"], d["quality"], 0)
    struct.pack_into("<8I", out, 120, *d["rtv"])
    at = 152
    struct.pack_into("<II", out, at, d["a2c"], d["independent"])
    for i in range(8):
        struct.pack_into("<9IB", out, at + 8 + 40 * i, *d["blend"][i])
    at += 328
    struct.pack_into("<IIIiffIIIII", out, at, *d["raster"])
    at += 44
    struct.pack_into("<IIIIBBxx4I4I", out, at, *d["depth"])
    for i, e in enumerate(d["layout"]):
        struct.pack_into("<32s6I", out, STORED + ELEMENT * i, e[0].encode("ascii"), *e[1:])
    return bytes(out)


def state_feed(h, d):
    """Everything StableKey adds after the shaders."""
    h.add(len(d["layout"]))
    for name, index, fmt, slot, offset, slot_class, step in d["layout"]:
        h.add_bytes(name.encode("ascii"))
        h.add(index); h.add(fmt); h.add(slot); h.add(offset); h.add(slot_class); h.add(step)
    h.add(d["a2c"] | d["independent"] << 1)
    for t in d["blend"]:
        h.add(t[0] | t[1] << 1 | t[2] << 8 | t[3] << 16 | t[4] << 24 | t[5] << 32 | t[6] << 40 | t[7] << 48 | t[8] << 56)
        h.add(t[9])
    h.add(d["sample_mask"])
    r = d["raster"]
    bits = struct.unpack("<II", struct.pack("<ff", r[4], r[5]))
    h.add(r[0] | r[1] << 8 | r[2] << 16 | r[6] << 17 | r[7] << 18 | r[8] << 19 | r[10] << 20 | r[9] << 32)
    h.add(r[3] & 0xFFFFFFFF)
    h.add(bits[0] | bits[1] << 32)
    z = d["depth"]
    h.add(z[0] | z[1] << 1 | z[2] << 8 | z[3] << 16 | z[4] << 24 | z[5] << 32)
    for f in (z[6:10], z[10:14]):
        h.add(f[0] | f[1] << 8 | f[2] << 16 | f[3] << 24)
    h.add(d["strip"] | d["topology"] << 8 | d["targets"] << 16 | d["samples"] << 24 | d["quality"] << 32)
    for f in d["rtv"]:
        h.add(f)
    h.add(d["dsv"])


def stable_key(d, sums):
    """StableKey of a graphics pipeline. sums: five ShaderSum or None (vertex, pixel, hull, domain, geometry)."""
    h = KeyHash()
    h.add(CACHE_VERSION)
    for s in sums:
        if s is None:
            h.add(0)
        else:
            s.feed(h)
    state_feed(h, d)
    return (h.a, h.b)


def read(path):
    """Returns (header, pipelines, shaders): pipelines {key: (check, desc bytes, blob size)}, shaders {key: (check, bytes)}."""
    data = open(path, "rb").read()
    header = struct.unpack_from("<8s6IQ", data, 0)
    at = 40
    pipelines, shaders = {}, {}
    while at + 32 <= len(data):
        key, check, size, total, kind, desc_size = struct.unpack_from("<QQIIII", data, at)
        padded = desc_size + ((size + 7) & ~7)
        if not size or kind not in (1, 2) or at + 32 + padded > len(data):
            break
        body = data[at + 32:at + 32 + padded]
        if hash_words(body) & 0xFFFFFFFF != total:
            break
        if kind == 2:
            shaders[key] = (check, body[:size])
        else:
            pipelines[key] = (check, body[:desc_size], size)
        at += 32 + padded
    return header, pipelines, shaders
