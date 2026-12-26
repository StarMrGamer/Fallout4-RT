"""Fallout 4 NIF files (20.2.0.7, stream 130), read only as far as the pipeline list needs: every shape with its vertex
descriptor, its shader property (kind, flag word, name = material file, texture presence) and its alpha property."""
import struct

SHAPES = {b"BSTriShape": "tri", b"BSSubIndexTriShape": "subindex", b"BSMeshLODTriShape": "meshlod", b"BSDynamicTriShape": "dynamic",
          b"BSCombinedTriShape": "combined", b"BSMultiStreamInstanceTriShape": "instance"}
PARTICLES = {b"NiParticleSystem": "particles", b"BSStripParticleSystem": "strip", b"NiMeshParticleSystem": "particles", b"BSMasterParticleSystem": None}
PROPS = {b"BSLightingShaderProperty": "L", b"BSEffectShaderProperty": "E", b"BSWaterShaderProperty": "W", b"BSSkyShaderProperty": "S"}


def shapes(data):
    """Yields a dictionary for every shape of the file. Raises ValueError for a file that is not this format."""
    end = data.find(b"\n")
    if end < 0 or not data.startswith((b"Gamebryo File Format", b"NetImmerse File Format")):
        raise ValueError("no header line")
    at = end + 1
    version, _endian, user, blocks = struct.unpack_from("<IBII", data, at)
    at += 13
    if version != 0x14020007:
        raise ValueError("version")
    stream = struct.unpack_from("<I", data, at)[0]
    at += 4
    if stream < 100:
        raise ValueError("stream %d" % stream)
    n = data[at]; at += 1 + n                       # author
    if stream > 130:
        at += 4
    if stream < 131:
        n = data[at]; at += 1 + n                   # process script
    n = data[at]; at += 1 + n                       # export script
    if stream >= 103:
        n = data[at]; at += 1 + n                   # max file path
    types_n = struct.unpack_from("<H", data, at)[0]; at += 2
    types = []
    for _ in range(types_n):
        n = struct.unpack_from("<I", data, at)[0]
        types.append(data[at + 4:at + 4 + n]); at += 4 + n
    index = struct.unpack_from("<%dH" % blocks, data, at); at += 2 * blocks
    sizes = struct.unpack_from("<%dI" % blocks, data, at); at += 4 * blocks
    strings_n, _longest = struct.unpack_from("<II", data, at); at += 8
    strings = []
    for _ in range(strings_n):
        n = struct.unpack_from("<I", data, at)[0]
        strings.append(data[at + 4:at + 4 + n]); at += 4 + n
    groups = struct.unpack_from("<I", data, at)[0]; at += 4 + 4 * groups
    offsets = []
    for s in sizes:
        offsets.append(at); at += s

    def text(i):
        return strings[i].decode("latin-1") if 0 <= i < len(strings) else ""

    def net(o, lead=0):
        """NiObjectNET: (name, extra data references, offset after the controller reference)."""
        o += lead
        name, extras = struct.unpack_from("<iI", data, o)
        refs = struct.unpack_from("<%di" % extras, data, o + 8) if extras else ()
        return text(name), refs, o + 8 + 4 * extras + 4

    def sized(o):
        n = struct.unpack_from("<I", data, o)[0]
        return data[o + 4:o + 4 + n].split(b"\0")[0], o + 4 + n

    for b in range(blocks):
        t = types[index[b] & 0x7fff]
        kind = SHAPES.get(t) or PARTICLES.get(t)
        if not kind:
            continue
        try:
            name, extras, o = net(offsets[b])
            o += 4 + 12 + 36 + 4 + 4      # flags, translation, rotation, scale, collision object
            o += 16                        # bounding sphere
            skin, shader, alpha = struct.unpack_from("<3i", data, o); o += 12
            desc = struct.unpack_from("<Q", data, o)[0]
            out = {"kind": kind, "desc": desc, "skin": 0 <= skin < blocks, "prop": None, "flags": 0, "material": "", "alpha": None,
                   "tex": 0, "bted": False, "influence_zero": False}
            for e in extras:
                if 0 <= e < blocks:
                    en = struct.unpack_from("<i", data, offsets[e])[0]
                    if text(en) == "BTED":
                        out["bted"] = True
            if 0 <= shader < blocks:
                pt = PROPS.get(types[index[shader] & 0x7fff])
                out["prop"] = pt
                if pt in ("L", "E"):
                    pname, _x, po = net(offsets[shader], 4 if (pt == "L" and stream <= 130 and stream >= 83) else 0)
                    out["material"] = pname
                    out["flags"] = struct.unpack_from("<Q", data, po)[0]
                    if pt == "E":
                        po += 8 + 16
                        base, po = sized(po)
                        influence = data[po + 1]
                        po += 4 + 16 + 16 + 4 + 4
                        gray, po = sized(po)
                        env, po = sized(po)
                        normal, po = sized(po)
                        mask, po = sized(po)
                        out["tex"] = (1 if base else 0) | (2 if gray else 0) | (4 if env else 0) | (8 if mask else 0)
                        out["influence_zero"] = influence == 0
            if 0 <= alpha < blocks and types[index[alpha] & 0x7fff] == b"NiAlphaProperty":
                _n, _x, ao = net(offsets[alpha])
                out["alpha"] = struct.unpack_from("<H", data, ao)[0]
            yield out
        except struct.error:
            continue
