"""The engine's pre-created state objects as the layer hands them to Direct3D 12 (docs/port/renderer_layer.md section 3;
creators 0x141d4fe40 blend, 0x141d50340 depth-stencil, 0x141d50eb0 rasterizer; conversions rhi/native/n11_objects.h and
DeviceCom::CreateBlendState), the vertex layout of a descriptor (0x141d15e90) and the render target sets."""

# Direct3D values
ZERO, ONE, SRC_ALPHA, INV_SRC_ALPHA, DEST_COLOR = 1, 2, 5, 6, 9
KEEP, SZERO, REPLACE, INVERT, INCR = 1, 2, 3, 6, 7
NEVER, LESS, EQUAL, LEQUAL, GREATER, NOTEQUAL, GEQUAL, ALWAYS = 1, 2, 3, 4, 5, 6, 7, 8

_MODES = {0: (0, ONE, ZERO, ONE, ZERO), 1: (1, SRC_ALPHA, INV_SRC_ALPHA, SRC_ALPHA, INV_SRC_ALPHA), 2: (1, SRC_ALPHA, ONE, SRC_ALPHA, ONE),
          3: (1, DEST_COLOR, ZERO, ONE, ZERO), 4: (1, ONE, INV_SRC_ALPHA, ONE, INV_SRC_ALPHA), 5: (1, ONE, ONE, ONE, ONE)}
_MASKS = {0: 0, 1: 7, 2: 15, 3: 3, 4: 12, 5: 1, 6: 2, 7: 4, 8: 8}


def _rt(mode, mask):
    e, s, d, sa, da = _MODES[mode]
    return (e, 0, s, d, 1, sa, da, 1, 4, mask)


def blend(mode, write):
    """(alphaToCoverage, independent, eight targets) of DAT_14609cc20[mode][0][write]."""
    independent = mode == 6 or write >= 9
    if not independent:
        return (0, 0, (_rt(mode, _MASKS[write]),) * 8)
    masks = [(_MASKS[write] if write < 9 else 7) if i < 4 else 0 for i in range(8)]
    if write >= 9:
        masks[write - 9] = 8
    if mode == 6:
        targets = [_rt(3, masks[0])] + [_rt(1, masks[i]) for i in range(1, 8)]
    else:   # targets 1-7 still hold zeros when the table is built (mode 6 is the last): blending off there
        targets = [_rt(mode, masks[0])] + [_rt(0, masks[i]) for i in range(1, 8)]
    return (0, 1, tuple(targets))


_BIAS = {0: (0, 0.0), 1: (-3, -0.4), 2: (-6, -0.8), 3: (-9, -1.2), 4: (-9, -1.2), 5: (-3, -0.4), 6: (3, 0.4), 7: (6, 0.8), 8: (12, 6.0)}
_CULL = {0: 1, 1: 3, 2: 2}
_F32 = __import__("struct")


def raster(cull, bias, fill=0):
    b, s = _BIAS[bias]
    s = _F32.unpack("<f", _F32.pack("<f", s))[0]
    return (2 if fill else 3, _CULL[cull], 1, b, -100.0, s, 1, 0, 0, 0, 0)


_DEPTH = {0: (0, 0, ALWAYS), 1: (1, 0, LEQUAL), 2: (1, 1, ALWAYS), 3: (1, 1, LEQUAL), 4: (1, 0, EQUAL), 5: (1, 0, GEQUAL), 6: (1, 0, GREATER)}


def _stencil(mode):
    """(enable, read, write, func, pass op)"""
    if mode == 0: return (0, 0xff, 0, ALWAYS, KEEP)
    if mode == 1: return (1, 0xff, 0xff, ALWAYS, REPLACE)
    if 2 <= mode <= 9: return (1, 0xff, 1 << (mode - 2), ALWAYS, REPLACE)
    if mode == 10: return (1, 0xff, 0xff, ALWAYS, INCR)
    if mode == 11: return (1, 0xff, 0xff, GREATER, KEEP)
    if mode == 12: return (1, 0xff, 0xff, EQUAL, KEEP)
    if 13 <= mode <= 20: return (1, 1 << (mode - 13), 0xff, EQUAL, KEEP)
    if mode == 21: return (1, 0xff, 0xff, EQUAL, REPLACE)
    if 22 <= mode <= 28: return (1, 2 << (mode - 22), 0xff, EQUAL, REPLACE)
    if mode == 29: return (1, 1, 0xff, NOTEQUAL, REPLACE)
    if mode == 30: return (1, 0xff, 0xff, EQUAL, INCR)
    if 31 <= mode <= 37: return (1, 2 << (mode - 31), 0xff, EQUAL, INCR)
    return (1, 0xff, 0, EQUAL, REPLACE)


# extra modes: (depth enable, write, func, stencil enable, read, write, front (fail, depth fail, pass, func), back)
_EX = {
    1: (1, 0, LESS, 1, 0x7f, 0x7f, (KEEP, INVERT, KEEP, ALWAYS), (KEEP, INVERT, KEEP, ALWAYS)),
    2: (0, 0, LESS, 1, 0x7f, 0x7f, (KEEP, KEEP, INVERT, ALWAYS), (KEEP, KEEP, SZERO, EQUAL)),
    3: (1, 0, LESS, 1, 0x70, 0x0f, (KEEP, INVERT, KEEP, NOTEQUAL), (KEEP, INVERT, KEEP, NOTEQUAL)),
    4: (0, 0, LESS, 1, 0x0f, 0x7f, (KEEP, KEEP, INVERT, EQUAL), (KEEP, KEEP, INVERT, EQUAL)),
    5: (1, 0, GEQUAL, 1, 0x70, 0x7f, (SZERO, SZERO, SZERO, NOTEQUAL), (SZERO, SZERO, SZERO, NOTEQUAL)),
    6: (1, 0, GEQUAL, 0, 0x7f, 0x7f, (SZERO, SZERO, KEEP, EQUAL), (KEEP, KEEP, KEEP, NEVER)),
    7: (1, 0, GEQUAL, 1, 0x3f, 0x3f, (KEEP, KEEP, INVERT, NOTEQUAL), (KEEP, KEEP, INVERT, NEVER)),
    8: (1, 0, GEQUAL, 1, 0x3f, 0x40, (KEEP, KEEP, INVERT, NOTEQUAL), (KEEP, KEEP, INVERT, NEVER)),
    9: (1, 0, GEQUAL, 1, 0x40, 0x7f, (KEEP, KEEP, INVERT, EQUAL), (KEEP, KEEP, INVERT, NEVER)),
    10: (1, 0, GEQUAL, 1, 0x3f, 0x3f, (SZERO, KEEP, SZERO, NOTEQUAL), (SZERO, KEEP, SZERO, NEVER)),
    11: (0, 0, LEQUAL, 1, 0x80, 0xff, (SZERO, SZERO, SZERO, EQUAL), (SZERO, SZERO, SZERO, ALWAYS)),
    12: (1, 1, LEQUAL, 1, 0x80, 0x80, (REPLACE, KEEP, REPLACE, ALWAYS), (KEEP, KEEP, KEEP, ALWAYS)),
    13: (1, 0, LEQUAL, 1, 0x80, 0x80, (REPLACE, KEEP, REPLACE, ALWAYS), (KEEP, KEEP, KEEP, ALWAYS)),
    14: (0, 0, LEQUAL, 1, 0x7f, 0x7f, (SZERO, SZERO, SZERO, ALWAYS), (SZERO, SZERO, SZERO, ALWAYS)),
}


def depth(mode, stencil=0, ex=0, has_dsv=True, has_stencil=True):
    """The D3D12_DEPTH_STENCIL_DESC a pipeline gets (Context::Pipeline's edits for the bound depth target included)."""
    if ex:
        e, w, f, se, rm, wm, front, back = _EX[ex]
    else:
        e, w, f = _DEPTH[mode]
        se, rm, wm, func, op = _stencil(stencil)
        front = back = (KEEP, KEEP, op, func)
    if not e:
        f, w = ALWAYS, 0
    if not se:
        front = back = (KEEP, KEEP, KEEP, ALWAYS)
    if not has_dsv:
        e = se = 0
    elif not has_stencil:
        se = 0
    return (e, w, f, se, rm, wm) + front + back


def layout(key):
    """BSGraphics::CreateInputLayout 0x141d15e90 for key = geometry descriptor & vertex shader descriptor."""
    both = (1 << 44) | (1 << 54)
    full = (key & both) in (both, 0)
    out = [("POSITION", 0, 2 if full else 10, 0 if key >> 44 & 1 else 1, 0, 0, 0)]

    def add(bit, shift, items):
        if key >> bit & 1:
            slot = 0
        elif key >> (bit + 10) & 1:
            slot = 1
        else:
            return
        offset = (key >> shift) & 0x3c
        for name, index, fmt, plus, per_instance in items:
            out.append((name, index, fmt, slot, offset + plus, per_instance, per_instance))

    add(45, 6, (("TEXCOORD", 0, 34, 0, 0),))
    add(46, 10, (("TEXCOORD", 1, 10, 0, 0),))
    add(47, 14, (("NORMAL", 0, 28, 0, 0),))
    add(48, 18, (("BINORMAL", 0, 28, 0, 0),))
    add(49, 22, (("COLOR", 0, 28, 0, 0),))
    add(50, 26, (("BLENDWEIGHT", 0, 10, 0, 0), ("BLENDINDICES", 0, 28, 8, 0)))
    add(51, 30, (("TEXCOORD", 3, 28, 0, 0),))
    add(52, 34, (("TEXCOORD", 2, 41, 0, 0),))
    add(53, 38, (("TEXCOORD", 4, 10, 0, 1), ("TEXCOORD", 5, 10, 8, 1), ("TEXCOORD", 6, 10, 16, 1), ("TEXCOORD", 7, 10, 24, 1)))
    return tuple(out)


_SHIFT = {1: 8, 2: 12, 3: 16, 4: 20, 5: 24, 6: 28, 7: 32, 8: 36, 9: 40}   # attribute -> shift of its offset nibble (4-byte units)


def dynamic_desc(desc, eye=False):
    """A descriptor as the engine has it for a shape whose positions live in a second, rewritten stream (head parts
    under morphs): position out of stream 0 and into stream 1, every other offset eight bytes lower. (I)"""
    d = desc & ~(1 << 44) | (1 << 54)
    for a, shift in _SHIFT.items():
        if desc >> (44 + a) & 1:
            n = (desc >> shift) & 15
            d = d & ~(15 << shift) | (max(0, n - 2) << shift)
    if eye:
        d = d & ~(15 << 36) | (2 << 36) | (1 << 62)
    return d


def eye_desc(desc):
    """Eye data appended to stream 0 (dismembered pieces draw with the EYE bit). (I)"""
    return desc & ~(15 << 36) | ((desc & 15) << 36) | (1 << 52)


def instanced_desc(desc):
    return desc & ~(15 << 40) | (1 << 63)


# engine-built vertex streams seen with particle systems (stream 1 rewritten every frame). (I)
PARTICLE_DESCS = ((1 << 54) | (1 << 45) | (1 << 59) | (2 << 24) | (1 << 62) | (3 << 36),
                  (1 << 54) | (1 << 45) | (1 << 49) | (1 << 24))
# the land mesh the engine builds: position, uv 8, normal 12, tangent 16, colour 20, land data 24
LAND_DESC = (1 << 44) | (1 << 45) | (2 << 8) | (1 << 47) | (3 << 16) | (1 << 48) | (4 << 20) | (1 << 49) | (5 << 24) | (1 << 51) | (6 << 32)
# full-screen and immediate geometry: position + uv at 8; position + uv in a second stream; position alone (half and full)
FIXED_DESCS = ((1 << 44) | (1 << 45) | (2 << 8), (1 << 44) | (1 << 55), 1 << 44, (1 << 44) | (1 << 54),
               (1 << 44) | (1 << 45) | (2 << 8) | (1 << 49) | (5 << 24), (1 << 44) | (1 << 45) | (2 << 8) | (1 << 49) | (3 << 24),
               (1 << 44) | (1 << 45) | (2 << 8) | (1 << 49) | (4 << 24), (1 << 44) | (1 << 54) | (1 << 45) | (4 << 8) | (1 << 49) | (7 << 24),
               (1 << 44) | (1 << 54) | (1 << 45) | (4 << 8) | (1 << 49), (1 << 44) | (1 << 45) | (2 << 8) | (1 << 49),
               (1 << 54) | (1 << 59) | (2 << 24), (1 << 44) | (1 << 49) | (2 << 24))

# render target sets: (colour formats, depth format)
SRGB8, RG16, RGBA8, RG16F, HDR, D24S8, D16, R8, RGBA16F, R10, R32F = 29, 35, 28, 34, 26, 45, 55, 61, 10, 24, 41
GBUFFER = ((SRGB8, RG16, RGBA8, RGBA8, SRGB8, RG16F), D24S8)
GBUFFER2 = ((SRGB8, RG16), D24S8)
FORWARD = ((HDR,), D24S8)
SKY = ((HDR, RG16F), D24S8)
SHADOW = ((), D16)
SHADOW_R8 = ((R8,), D16)
LIGHTS = ((HDR, HDR), D24S8)
UI = ((RGBA8,), D24S8)
UI_FLAT = ((RGBA8,), 0)
