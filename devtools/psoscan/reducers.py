"""The engine's per-stage reductions of a technique number, as the code has them (addresses in the comments), and the
join they imply: which (vertex, pixel[, hull, domain]) shaders one technique number can select."""


def dfprepass_vs(f):          # 0x1428de4c0
    f &= 0xffff2fff
    if (f & 0x10000) and (f & 0x800):
        f &= 0xfffef7ff
    return f


def dfprepass_tess(f):        # 0x1428de4f0 (hull), 0x1428de520 (domain)
    if (f & 0x10000) and (f & 0x800):
        f &= 0xfffef7ff
    return f if (f & 0x180000) else None


def dfprepass_ps(f):          # 0x1428de550
    return f & 0xffffefe7


def utility_vs(f):            # 0x14291b990
    return f & 0xf7a5ffdf


def utility_ps(f):            # 0x14291b9a0
    f &= ~4
    if f & 0x20000000:
        f &= ~8
    f &= 0xfffffb8f
    if (f & 0x800000) and (f & 0x200000):
        f &= 0xff5fffff
    else:
        f &= 0xff7fffff
    return f


def lighting_vs(f):           # 0x1428bda90
    return f & 0x3f0f


def lighting_ps(f):           # 0x1428bdac0
    if not f & 4:
        f &= ~2
    return f | 1


def effect_vs(f):             # 0x1428df990
    return f & 0xb7ff1fff


def effect_ps(f):             # 0x1428df9a0
    if not f & 0x200:
        f &= 0xfffffffd
    return f & 0xdffbffff


def water_ps(f):              # 0x1428e01d0
    field = (f >> 13) & 0xF
    return field << 13 if field in (9, 10) else f


def particle_vs(f):           # 0x14291bdb0
    return 0 if 1 <= f <= 3 else f


def dflight_ps(f):            # 0x1428dbfc0
    if f & 0x140:
        f &= 0xf801257f
    if not f & 0x4003a:
        f &= 0xfc07ff7f
    return f


def same(f):
    return f


REDUCERS = {   # family: (vertex, pixel, hull/domain or None, bits to try both ways when joining)
    "DFPrepass": (dfprepass_vs, dfprepass_ps, dfprepass_tess, (0x10800, 0x800, 0x10000)),
    "Utility": (utility_vs, utility_ps, None, (0x4, 0x8, 0x800000, 0x200000)),
    "Lighting": (lighting_vs, lighting_ps, None, (0x1, 0x2)),
    "Effect": (effect_vs, effect_ps, None, (0x2,)),
    "Water": (same, water_ps, None, ()),
    "Sky": (same, same, None, ()),
    "Particle": (particle_vs, same, None, ()),
    "BloodSplatter": (same, same, None, ()),
    "DistantTree": (same, same, None, ()),
    "DFLight": (lambda f: 0, dflight_ps, None, ()),
    "DFComposite": (lambda f: f & 0xffe07011, lambda f: f & 0xfffffbe9, None, (0x10000,)),
    "FaceCustomization": (same, same, None, ()),
}


def technique_for(family, v, p):
    """A technique number that selects vertex id v and pixel id p, or None when the reducers cannot give both."""
    vs, ps, _t, soft = REDUCERS[family]
    tries = [v | p]
    for s in soft:
        tries += [t | s for t in tries] + [t & ~s for t in tries]
    for t in tries:
        if vs(t) == v and ps(t) == p:
            return t
    return None


def shaders_for(pkg, family, technique):
    """The shader objects a technique number selects in a family: (vs, ps, hs, ds), None where the package has none."""
    fam = pkg.families.get(family)
    if not fam or family not in REDUCERS:
        return None
    vs, ps, tess, _ = REDUCERS[family]
    v = fam["vs"].get(vs(technique))
    p = fam["ps"].get(ps(technique))
    h = d = None
    if tess:
        t = tess(technique)
        if t is not None:
            h, d = fam["hs"].get(t), fam["ds"].get(t)
    return v, p, h, d
