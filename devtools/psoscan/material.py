"""Fallout 4 material files (BGSM lit, BGEM effect) in the order BSShaderData::LoadBinary 0x1427bf030 reads them, and
what BSShaderData::ApplyMaterialData 0x1427c4550 / SetupShaderFlags 0x1427be080 make of them: the shader property's
flag word and its alpha property."""
import json
import struct


class Reader:
    def __init__(self, data):
        self.d, self.at = data, 0

    def u8(self):
        v = self.d[self.at]; self.at += 1; return v

    def u32(self):
        v = struct.unpack_from("<I", self.d, self.at)[0]; self.at += 4; return v

    def f32(self, n=1):
        self.at += 4 * n

    def f(self):
        v = struct.unpack_from("<f", self.d, self.at)[0]; self.at += 4; return v

    def text(self):
        n = self.u32()
        s = self.d[self.at:self.at + n].split(b"\0")[0]
        self.at += n
        return s


FIELDS = ("blend src dst test ztest zwrite decal twosided nofade refraction refr_falloff envmap gray_color "
          "specular aniso msn ext_emit hide_secret cast_shadows dissolve glowmap hair tree facegen skin_tint tessellate skew "
          "blood effect_lighting falloff rgb_falloff gray_alpha soft base_tex gray_tex env_tex mask_tex influence_zero").split()


def parse(data, effect):
    """A material as a dictionary of the fields that reach a flag or a state; None when it does not read."""
    m = dict.fromkeys(FIELDS, 0)
    m["src"], m["dst"], m["ztest"], m["zwrite"] = 6, 7, 1, 1
    m["effect"] = effect
    try:
        if data[:1] == b"{":
            return parse_json(data, m)
        r = Reader(data)
        r.u32(); version = r.u32(); r.u32(); r.f32(4); r.f32()
        m["blend"] = r.u8(); m["src"] = r.u32() & 15; m["dst"] = r.u32() & 15; r.u8(); m["test"] = r.u8()
        m["zwrite"] = r.u8(); m["ztest"] = r.u8(); r.u8(); r.u8()
        m["decal"] = r.u8(); m["twosided"] = r.u8(); m["nofade"] = r.u8(); r.u8()
        m["refraction"] = r.u8(); m["refr_falloff"] = r.u8(); r.f32()
        m["envmap"] = r.u8(); r.f32(); m["gray_color"] = r.u8()
        if effect:
            tex = [r.text() for _ in range(5)]
            last = b""
            for i in range(5):            # an empty string keeps the slot before it (the reader's shared buffer)
                if not tex[i]:
                    tex[i] = last
                last = tex[i]
            m["base_tex"], m["gray_tex"], m["env_tex"], m["mask_tex"] = bool(tex[0]), bool(tex[1]), bool(tex[2]) or bool(tex[3]), bool(tex[4])
            m["blood"] = r.u8(); m["effect_lighting"] = r.u8(); m["falloff"] = r.u8(); m["rgb_falloff"] = r.u8(); m["gray_alpha"] = r.u8(); m["soft"] = r.u8()
            r.f32(3); r.f32(); r.f32(4)
            m["influence_zero"] = r.f() == 0.0
        else:
            for _ in range(9):
                r.text()
            r.u8(); r.u8(); r.f32(2); r.u8(); r.f32()
            spec = r.u8(); color = struct.unpack_from("<3f", r.d, r.at); r.f32(3); mult = r.f()
            m["specular"] = spec
            m["spec_black"] = (color[0] * mult == 0 and color[1] * mult == 0 and color[2] * mult == 0)
            r.f32(); r.f32(); r.f32(6); r.text()
            m["aniso"] = r.u8()
            if r.u8():
                r.f32(3)
            r.f32()
            m["msn"] = r.u8(); m["ext_emit"] = r.u8(); r.u8(); r.u8(); m["hide_secret"] = r.u8(); m["cast_shadows"] = r.u8()
            m["dissolve"] = r.u8(); r.u8(); m["glowmap"] = r.u8(); r.u8(); r.u8(); m["hair"] = r.u8(); r.f32(3)
            m["tree"] = r.u8(); m["facegen"] = r.u8(); m["skin_tint"] = r.u8(); m["tessellate"] = r.u8()
            r.f32(5); r.f32()
            if version >= 1 and r.at < len(r.d):
                m["skew"] = r.u8()
    except (IndexError, struct.error):
        return None
    return m


JSON_KEYS = {"bAlphaBlend": "blend", "bBlendState": "blend", "bAlphaTest": "test", "bZBufferWrite": "zwrite", "bZBufferTest": "ztest", "bDecal": "decal",
             "bTwoSided": "twosided", "bDecalNoFade": "nofade", "bRefraction": "refraction", "bRefractionFalloff": "refr_falloff",
             "bEnvironmentMapping": "envmap", "bGrayscaleToPaletteColor": "gray_color", "bSpecularEnabled": "specular", "bAnisoLighting": "aniso",
             "bModelSpaceNormals": "msn", "bExternalEmittance": "ext_emit", "bHideSecret": "hide_secret", "bCastShadows": "cast_shadows",
             "bDissolveFade": "dissolve", "bGlowmap": "glowmap", "bHair": "hair", "bTree": "tree", "bFacegen": "facegen", "bSkinTint": "skin_tint",
             "bTessellate": "tessellate", "bSkewSpecularAlpha": "skew", "bBloodEnabled": "blood", "bEffectLightingEnabled": "effect_lighting",
             "bFalloffEnabled": "falloff", "bFalloffColorEnabled": "rgb_falloff", "bGrayscaleToPaletteAlpha": "gray_alpha", "bSoftEnabled": "soft"}


def parse_json(data, m):
    try:
        j = json.loads(data.decode("utf-8", "replace"))
    except ValueError:
        return None
    for k, to in JSON_KEYS.items():
        if k in j:
            m[to] = 1 if j[k] else 0
    m["base_tex"] = bool(j.get("sBaseTexture") or j.get("sDiffuseTexture"))
    m["gray_tex"] = bool(j.get("sGrayscaleTexture") or j.get("sGreyscaleTexture"))
    m["env_tex"] = bool(j.get("sEnvmapTexture"))
    m["mask_tex"] = bool(j.get("sEnvmapMaskTexture"))
    return m


def bit(flags, n, on):
    return flags | (1 << n) if on else flags & ~(1 << n)


def apply(m, flags, alpha, has_skin, swap=False):
    """SetupShaderFlags + the alpha part of ApplyMaterialData. alpha: the NIF's NiAlphaProperty flags or None.
    Returns (flags, alpha)."""
    f = flags
    f = bit(f, 1, has_skin)
    for n, key in ((7, "envmap"), (10, "facegen"), (21, "skin_tint"), (12, "msn"), (15, "refraction"), (16, "refr_falloff"), (18, "hair"),
                   (31, "ztest"), (32, "zwrite"), (20, "hide_secret"), (35, "nofade"), (62, "effect_lighting"), (6, "falloff"), (8, "rgb_falloff"),
                   (61, "tree"), (49, "blood"), (30, "soft"), (4, "gray_color"), (5, "gray_alpha"), (53, "aniso"), (9, "cast_shadows"),
                   (19, "dissolve"), (38, "glowmap"), (36, "twosided"), (0, "specular"), (29, "ext_emit"), (25, "tessellate"), (54, "skew")):
        f = bit(f, n, m[key])
    f = bit(f, 47, 0); f = bit(f, 56, 0)
    if not swap:
        f = bit(f, 26, m["decal"]); f = bit(f, 27, m["decal"])
    if m["effect"]:
        f = bit(f, 29, f >> 62 & 1)
    blend = m["blend"]
    if blend and swap and not m["effect"] and not m["decal"]:
        blend = 0
    if not m["test"] and not blend:
        if alpha is not None and not alpha & 1:
            alpha = None
    else:
        a = 0xEC if alpha is None else alpha
        a = (a & 0xFFE1) | (m["src"] << 1)
        a = (a & 0xFE1F) | (m["dst"] << 5)
        a = (a & ~0x201) | (1 if blend else 0) | (0x200 if m["test"] else 0)
        alpha = a & 0xFFFF
    return f, alpha


def normal_name(name):
    """A property's name as a path under the Data folder, or None when it names no material file."""
    n = name.lower().replace("/", "\\").strip()
    if not n.endswith((".bgsm", ".bgem")):
        return None
    at = n.rfind("materials\\")
    n = n[at:] if at >= 0 else "materials\\" + n.lstrip("\\")
    return n
