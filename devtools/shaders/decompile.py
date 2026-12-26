#!/usr/bin/env python3
"""DXBC (shader model 5) to HLSL, instruction by instruction.

Usage:
    python -I devtools/shaders/decompile.py <in.dxbc> <out.hlsl>      (out must not be tracked by git: game data)

The shipped shaders carry no reflection data, so there are no names to recover. The output keeps the registers of
the bytecode: temporaries r0.. are float4 locals, constant buffers are `cbuffer cbN : register(bN) { float4 cbN[rows]; }`,
textures tN, samplers sN, unordered-access views uN, inputs and outputs keep semantic, index, register and mask.
One statement per instruction. Registers are untyped in the bytecode; here they are float4 and integer instructions
go through asint / asuint / asfloat, which are bit casts, so integer values survive unchanged.

The same text compiles with fxc (shader model 5.0) and dxc (6.0); the few differences are behind F4_SEL.

decompile(blob) returns (hlsl text, meta): meta lists what the shader binds and which constant-buffer components
are read as integers (verify.py uses it to make test inputs).
"""
import struct
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dxbc  # noqa: E402

LET = "xyzw"
TYPE = {"f": "float", "i": "int", "u": "uint"}


class Unsupported(Exception):
    pass


def T(kind, n):
    return TYPE[kind] + (str(n) if n > 1 else "")


def conv(expr, have, want):
    if have == want or want is None:
        return expr
    return {"f": "asfloat", "i": "asint", "u": "asuint"}[want] + "(" + expr + ")"


def float_literal(bits):
    if bits == 0:
        return "0.0"
    exponent = (bits >> 23) & 0xff
    if exponent in (0, 255):
        return "asfloat(0x%08xu)" % bits
    value = struct.unpack("<f", struct.pack("<I", bits))[0]
    for precision in range(1, 10):
        text = "%.*g" % (precision, value)
        try:
            if struct.pack("<f", float(text)) == struct.pack("<I", bits):
                break
        except OverflowError:
            pass
    if "e" not in text and "." not in text:
        text += ".0"
    return "(" + text + ")" if value < 0 else text


def int_literal(bits):
    if bits == 0x80000000:
        return "(int)0x80000000"
    if bits & 0x80000000:
        return "(-%d)" % (0x100000000 - bits)
    return "%d" % bits


def uint_literal(bits):
    return "%du" % bits if bits < 65536 else "0x%08xu" % bits


def literal(values, want):
    kind = want or "f"
    one = {"f": float_literal, "i": int_literal, "u": uint_literal}[kind]
    if len(values) == 1:
        return one(values[0])
    return "%s(%s)" % (T(kind, len(values)), ", ".join(one(v) for v in values))


PRELUDE = """// Recovered from DXBC by devtools/shaders/decompile.py. Registers keep their bytecode numbers.
#ifdef __hlsl_dx_compiler
#define F4_SEL(c, a, b) select(c, a, b)
#else
#define F4_SEL(c, a, b) ((c) ? (a) : (b))
#endif
uint4 f4_ubfe(uint4 w, uint4 o, uint4 s)
{
    w &= 31u; o &= 31u;
    uint4 a = (s << ((32u - w - o) & 31u)) >> ((32u - w) & 31u);
    uint4 b = s >> o;
    return F4_SEL(w == 0u, uint4(0u, 0u, 0u, 0u), F4_SEL(w + o < 32u, a, b));
}
uint4 f4_bfi(uint4 w, uint4 o, uint4 ins, uint4 base)
{
    w &= 31u; o &= 31u;
    uint4 m = (((1u << w) - 1u) << o);
    return ((ins << o) & m) | (base & ~m);
}
"""

UNARY = {  # op: (source type, result type, format)
    "mov": ("f", "f", "{0}"), "sqrt": ("f", "f", "sqrt({0})"), "rsq": ("f", "f", "rsqrt({0})"),
    "exp": ("f", "f", "exp2({0})"), "log": ("f", "f", "log2({0})"), "frc": ("f", "f", "frac({0})"),
    "round_ne": ("f", "f", "round({0})"), "round_ni": ("f", "f", "floor({0})"),
    "round_pi": ("f", "f", "ceil({0})"), "round_z": ("f", "f", "trunc({0})"), "rcp": ("f", "f", "rcp({0})"),
    "deriv_rtx": ("f", "f", "ddx({0})"), "deriv_rty": ("f", "f", "ddy({0})"),
    "deriv_rtx_coarse": ("f", "f", "ddx_coarse({0})"), "deriv_rty_coarse": ("f", "f", "ddy_coarse({0})"),
    "deriv_rtx_fine": ("f", "f", "ddx_fine({0})"), "deriv_rty_fine": ("f", "f", "ddy_fine({0})"),
    "itof": ("i", "f", "({Tf})({0})"), "utof": ("u", "f", "({Tf})({0})"), "ftoi": ("f", "i", "({Ti})({0})"),
    "ftou": ("f", "u", "({Tu})({0})"), "ineg": ("i", "i", "(-{0})"), "not": ("u", "u", "(~{0})"),
    "f16tof32": ("u", "f", "f16tof32({0})"), "f32tof16": ("f", "u", "f32tof16({0})"),
}
BINARY = {
    "add": ("f", "f", "({0} + {1})"), "mul": ("f", "f", "({0} * {1})"), "div": ("f", "f", "({0} / {1})"),
    "min": ("f", "f", "min({0}, {1})"), "max": ("f", "f", "max({0}, {1})"),
    "iadd": ("i", "i", "({0} + {1})"), "and": ("u", "u", "({0} & {1})"), "or": ("u", "u", "({0} | {1})"),
    "xor": ("u", "u", "({0} ^ {1})"), "ishl": ("i", "i", "({0} << {1})"), "ishr": ("i", "i", "({0} >> {1})"),
    "ushr": ("u", "u", "({0} >> {1})"), "imax": ("i", "i", "max({0}, {1})"), "imin": ("i", "i", "min({0}, {1})"),
    "umax": ("u", "u", "max({0}, {1})"), "umin": ("u", "u", "min({0}, {1})"),
    "lt": ("f", "i", "(-({Ti})({0} < {1}))"), "ge": ("f", "i", "(-({Ti})({0} >= {1}))"),
    "eq": ("f", "i", "(-({Ti})({0} == {1}))"), "ne": ("f", "i", "(-({Ti})({0} != {1}))"),
    "ilt": ("i", "i", "(-({Ti})({0} < {1}))"), "ige": ("i", "i", "(-({Ti})({0} >= {1}))"),
    "ieq": ("i", "i", "(-({Ti})({0} == {1}))"), "ine": ("i", "i", "(-({Ti})({0} != {1}))"),
    "ult": ("u", "i", "(-({Ti})({0} < {1}))"), "uge": ("u", "i", "(-({Ti})({0} >= {1}))"),
}
TERNARY = {
    "mad": (("f", "f", "f"), "f", "mad({0}, {1}, {2})"), "imad": (("i", "i", "i"), "i", "({0} * {1} + {2})"),
    "umad": (("u", "u", "u"), "u", "({0} * {1} + {2})"),
    "movc": (("u", "f", "f"), "f", "F4_SEL({0} != {Z}, {1}, {2})"),
}
TEXTURE = {"buffer": ("Buffer", 1), "1d": ("Texture1D", 1), "2d": ("Texture2D", 2), "2dms": ("Texture2DMS", 2),
           "3d": ("Texture3D", 3), "cube": ("TextureCube", 3), "1darray": ("Texture1DArray", 2),
           "2darray": ("Texture2DArray", 3), "cubearray": ("TextureCubeArray", 4)}
SYNC = {1: "GroupMemoryBarrierWithGroupSync()", 2: "GroupMemoryBarrier()", 3: "GroupMemoryBarrierWithGroupSync()",
        4: "DeviceMemoryBarrier()", 5: "DeviceMemoryBarrierWithGroupSync()", 6: "AllMemoryBarrier()",
        7: "AllMemoryBarrierWithGroupSync()", 8: "DeviceMemoryBarrier()", 9: "DeviceMemoryBarrierWithGroupSync()",
        10: "AllMemoryBarrier()", 11: "AllMemoryBarrierWithGroupSync()"}
SPECIAL_INPUT = {"thread_id": "vThreadID", "thread_group_id": "vThreadGroupID",
                 "thread_id_in_group": "vThreadIDInGroup", "domain_point": "vDomain"}
SCALAR_INPUT = {"thread_id_in_group_flattened": "vThreadIDInGroupFlattened", "primitive_id": "vPrim",
                "fork_instance_id": "vForkInstanceID", "join_instance_id": "vJoinInstanceID",
                "output_control_point_id": "vOutputControlPointID", "input_coverage": "vCoverage"}
NO_INDEX_SEMANTICS = ("SV_DEPTH", "SV_ISFRONTFACE", "SV_PRIMITIVEID", "SV_VERTEXID", "SV_INSTANCEID",
                      "SV_SAMPLEINDEX", "SV_COVERAGE", "SV_POSITION", "SV_DEPTHGREATEREQUAL",
                      "SV_DEPTHLESSEQUAL", "SV_RENDERTARGETARRAYINDEX", "SV_VIEWPORTARRAYINDEX",
                      "SV_INSIDETESSFACTOR", "SV_DOMAINLOCATION", "SV_OUTPUTCONTROLPOINTID")


BOUNDARY = ("if", "else", "endif", "loop", "endloop", "break", "breakc", "continue", "continuec", "switch", "case",
            "default", "endswitch", "ret", "retc", "label", "call", "callc", "hs_control_point_phase",
            "hs_fork_phase", "hs_join_phase")
TWO_DESTINATIONS = ("sincos", "udiv", "imul", "umul", "swapc")


def fuse_plan(instructions):
    """Which float multiplies a driver contracts into the following add.

    Measured on the NVIDIA driver (docs/port/shaders_dxc.md, "Multiply-add contraction"): in DXBC a `mul` whose
    result component is read exactly once, by an `add`, is computed as one fused multiply-add, like `mad`; a
    product that is read more than once is not. In DXIL built with -Gis only dx.op.FMad is fused. To get the same
    bits the single-use product is therefore written as mad() in the HLSL. Only products that are defined, used
    and overwritten inside one basic block (or live to the end of the shader body) are taken; when both operands
    of an add qualify, the first is the fused one.
    Returns ({(position of add, destination component): (operand 1 or 2, position of mul, index into the mul's
    components, negated)}, {positions of mul whose operands have to be kept}).
    """
    live = {}           # (register, component) -> definition
    candidates = {}

    def finish(d):
        if d is not None and not d["other"] and len(d["users"]) == 1:
            at, comp, k, negated = d["users"][0]
            candidates.setdefault((at, comp), []).append((k, d["mul"], d["index"], negated))

    def selected(o, comps):
        if o.ncomp != 4:
            return [0]
        if comps is None:
            return sorted(set(mask_comps(o.mask) if o.mode == "mask" else o.swizzle))
        return [c if o.mode == "mask" else o.swizzle[c] for c in comps]

    def other_use(o, comps=None):
        if o.type == "temp":
            for c in selected(o, comps):
                d = live.get((o.indices[0][0], c))
                if d is not None:
                    d["other"] = True
        for _immediate, relative in o.indices:
            if relative is not None:
                other_use(relative)

    body = [ins for ins in instructions if not (ins.op.startswith("dcl_") or ins.op in ("customdata", "hs_decls"))]
    for number, ins in enumerate(body):
        op, ops = ins.op, ins.operands
        if op in BOUNDARY:
            for o in ops:
                other_use(o)
            if op == "ret" and number == len(body) - 1:
                for d in live.values():
                    finish(d)
            live.clear()
            continue
        count = 2 if op in TWO_DESTINATIONS else 1
        # a temporary that is not addressed by a write mask is read, not written (discard, store_*, sync ...)
        destinations = [o for o in ops[:count] if not (o.type == "temp" and o.mode != "mask")]
        sources = [o for o in ops if not any(o is d for d in destinations)]
        for o in destinations:
            for _immediate, relative in o.indices:
                if relative is not None:
                    other_use(relative)
        elementwise = op in UNARY or op in BINARY or op in TERNARY
        comps = None
        if elementwise and destinations and destinations[0].type != "null":
            comps = mask_comps(destinations[0].mask) if destinations[0].ncomp == 4 else [0]
        if op == "add" and comps is not None:
            for k, o in enumerate(sources, 1):
                for _immediate, relative in o.indices:
                    if relative is not None:
                        other_use(relative)
                if o.type != "temp":
                    continue
                if o.modifier not in (0, 1):
                    other_use(o, comps)
                    continue
                for c in comps:
                    d = live.get((o.indices[0][0], selected(o, [c])[0]))
                    if d is not None:
                        d["users"].append((ins.position, c, k, o.modifier == 1))
        else:
            for o in sources:
                other_use(o, comps if elementwise else None)
        for o in destinations:
            if o.type != "temp":
                continue
            written = mask_comps(o.mask) if o.ncomp == 4 else [0]
            for index, c in enumerate(written):
                key = (o.indices[0][0], c)
                finish(live.get(key))
                if op == "mul" and not ins.sat:
                    live[key] = {"mul": ins.position, "index": index, "users": [], "other": False}
                else:
                    live.pop(key, None)
    for d in live.values():
        finish(d)
    plan = {key: min(found) for key, found in candidates.items()}
    return plan, {entry[1] for entry in plan.values()}


def semantic(element, array=False):
    name = element["name"]
    if name.upper() in NO_INDEX_SEMANTICS and element["index"] == 0 or array:
        return name
    return "%s%d" % (name, element["index"])


def mask_comps(mask):
    return [c for c in range(4) if (mask >> c) & 1]


class Decompiler:
    def __init__(self, blob, storage=None, ctypes=None, contract=True):
        self.shader = dxbc.Shader(blob)
        self.contract = contract
        self.probe = None       # (token position, temporary, mask): return it in o0 after that instruction
        self.fuse, self.fuse_muls = {}, set()
        # Per component of a temporary register: "f" when it only ever holds float values (see component_types).
        # Register N is then two variables: float4 rN for those components and uint4 rNu for the others.
        self.ctypes = ctypes or {}
        self.track = ctypes is None
        self.t_int = set()
        self.t_edges = []
        self.typeless = False
        # Type of a temporary that is not known to hold only floats: uint. Registers are untyped in the bytecode,
        # and a float variable is not a safe place for an integer: fxc folds asfloat(x & 1) to 0.0 (it treats the
        # denormal as zero), and its checks on shared writes and loop exits do not see through a bit cast to float
        # and back. In a uint temporary integers never pass through a float; float values pass through asuint /
        # asfloat, which keep every bit.
        self.storage = storage or "u"
        self.vtypes = {}
        self.otypes = {}
        for table, elements in ((self.vtypes, self.shader.inputs), (self.otypes, self.shader.outputs)):
            for e in elements:
                if e["ctype"] != 3 or e["name"].upper() == "SV_ISFRONTFACE":
                    table[e["register"]] = "u"
        self.stage = self.shader.stage
        self.lines = []
        self.depth = 1
        self.unique = 0
        self.temps = 0
        self.indexable = {}
        self.cbs = {}
        self.cb_int = {}
        self.samplers = {}
        self.resources = {}
        self.uavs = {}
        self.tgsm = {}
        self.input_interp = {}
        self.specials = set()
        self.threads = None
        self.icb = None
        self.uses_depth = False
        self.cmp_textures = set()
        self.index_ranges = []
        self.hs = {}
        self.no_hint = False
        self.phase = None
        self.collect()

    # ---- declarations -------------------------------------------------------------------------------------
    def collect(self):
        for ins in self.shader.instructions:
            op = ins.op
            if op == "dcl_temps":
                self.temps = max(self.temps, ins.extra[0])
            elif op == "dcl_indexable_temp":
                self.indexable[ins.extra[0]] = ins.extra[1]
            elif op == "dcl_constantbuffer":
                o = ins.operands[0]
                self.cbs[o.indices[0][0]] = o.indices[1][0]
            elif op == "dcl_sampler":
                self.samplers[ins.operands[0].indices[0][0]] = (ins.token >> 11) & 15 == 1
            elif op in ("dcl_resource", "dcl_uav_typed"):
                kind = dxbc.DIMENSION.get((ins.token >> 11) & 31)
                ret = ins.extra[0] & 15
                entry = {"kind": kind, "ret": {3: "i", 4: "u"}.get(ret, "f"),
                         "norm": {1: "unorm ", 2: "snorm "}.get(ret, ""), "samples": (ins.token >> 16) & 0x7f}
                (self.resources if op == "dcl_resource" else self.uavs)[ins.operands[0].indices[0][0]] = entry
            elif op in ("dcl_resource_raw", "dcl_uav_raw"):
                (self.resources if op == "dcl_resource_raw" else self.uavs)[ins.operands[0].indices[0][0]] = {
                    "kind": "raw", "ret": "u"}
            elif op in ("dcl_resource_structured", "dcl_uav_structured"):
                (self.resources if op == "dcl_resource_structured" else self.uavs)[
                    ins.operands[0].indices[0][0]] = {"kind": "struct", "ret": "u", "stride": ins.extra[0]}
            elif op == "dcl_tgsm_raw":
                self.tgsm[ins.operands[0].indices[0][0]] = {"kind": "raw", "bytes": ins.extra[0]}
            elif op == "dcl_tgsm_structured":
                self.tgsm[ins.operands[0].indices[0][0]] = {"kind": "struct", "stride": ins.extra[0],
                                                           "count": ins.extra[1]}
            elif op == "dcl_thread_group":
                self.threads = tuple(ins.extra)
            elif op in ("dcl_input_ps", "dcl_input_ps_siv", "dcl_input_ps_sgv"):
                o = ins.operands[0]
                if o.type == "input":
                    self.input_interp[o.indices[0][0]] = (ins.token >> 11) & 15
                else:
                    self.specials.add(o.type)
            elif op in ("dcl_input", "dcl_input_sgv", "dcl_input_siv", "dcl_output"):
                if ins.operands[0].type not in ("input", "output"):
                    self.specials.add(ins.operands[0].type)
            elif op == "dcl_index_range":
                o = ins.operands[0]
                self.index_ranges.append((o.type, o.indices[-1][0], ins.extra[0]))
            elif op == "customdata" and ins.custom_class == 3:
                self.icb = ins.raw
        for kind, _first, _count in self.index_ranges:
            if kind not in ("output", "patch_constant"):
                raise Unsupported("dcl_index_range on %s" % kind)

    # ---- emit helpers -------------------------------------------------------------------------------------
    def emit(self, text):
        self.lines.append("    " * self.depth + text)

    def name(self, prefix):
        self.unique += 1
        return "%s%d" % (prefix, self.unique)

    def index_text(self, pair):
        immediate, relative = pair
        if relative is None:
            return "%d" % immediate
        text = self.src(relative, "i", [0])
        return text if immediate == 0 else "%s + %d" % (text, immediate)

    def base(self, o, want=None, sel=None):
        """(text, stored type, is scalar) of a register operand."""
        kind = o.type
        if kind == "temp":
            return "r%du" % o.indices[0][0], "u", False      # temporaries go through temp_read / store
        if kind == "input":
            if len(o.indices) == 2:      # hull shader control-point phase: v[control point][register]
                return "vicp%d[%s]" % (o.indices[1][0], self.index_text(o.indices[0])), "f", False
            if o.indices[0][1] is not None:
                raise Unsupported("dynamically indexed input register")
            return "v%d" % o.indices[0][0], self.vtypes.get(o.indices[0][0], "f"), False
        if kind == "output":
            if self.phase in ("fork", "join"):       # a hull shader's patch-constant outputs
                return "pc[%s]" % self.index_text(o.indices[0]), "f", False
            if o.indices[0][1] is not None:
                raise Unsupported("dynamically indexed output register")
            return "o%d" % o.indices[0][0], self.otypes.get(o.indices[0][0], "f"), False
        if kind == "indexable_temp":
            return "x%d[%s]" % (o.indices[0][0], self.index_text(o.indices[1])), self.storage, False
        if kind == "constant_buffer":
            register = o.indices[0][0]
            if want in ("i", "u") and o.indices[1][1] is None and sel is not None and not self.no_hint:
                self.cb_int.setdefault(register, set()).update((o.indices[1][0], c) for c in sel)
            return "cb%d[%s]" % (register, self.index_text(o.indices[1])), "f", False
        if kind == "icb":
            return "icb[%s]" % self.index_text(o.indices[0]), "u", False
        if kind == "input_control_point":
            return "vicp%d[%s]" % (o.indices[1][0], self.index_text(o.indices[0])), "f", False
        if kind == "output_control_point":
            return "vocp%d[%s]" % (o.indices[1][0], self.index_text(o.indices[0])), "f", False
        if kind == "patch_constant":
            if o.indices[0][1] is not None:
                raise Unsupported("dynamically indexed patch constant")
            return "pc[%d]" % o.indices[0][0], "f", False
        if kind in SPECIAL_INPUT:
            return SPECIAL_INPUT[kind], "f" if kind == "domain_point" else "u", False
        if kind in SCALAR_INPUT:
            return SCALAR_INPUT[kind], "u", True
        if kind == "output_depth":
            self.uses_depth = True
            return "oDepth", "f", True
        raise Unsupported("operand type " + kind)

    def src(self, o, want, comps):
        """Source operand as an expression with len(comps) components of type want."""
        n = len(comps)
        if o.type == "imm32":
            values = [o.values[c] if len(o.values) == 4 else o.values[0] for c in comps]
            if self.no_hint and want == "u" and any(values) and all(
                    v == 0 or 103 <= ((v >> 23) & 0xff) <= 151 for v in values):
                return "asuint(%s)" % literal(values, "f")      # a typeless move of what reads as float constants
            return literal(values, want)
        if o.ncomp == 4:
            sel = list(comps) if o.mode == "mask" else [o.swizzle[c] for c in comps]
        else:
            sel = None
        if o.type == "temp" and sel is not None:
            if self.track and not self.typeless and want in ("i", "u"):
                self.t_int.update((o.indices[0][0], c) for c in sel)
            text = self.temp_read(o.indices[0][0], sel, want or "f")
        else:
            text, have, scalar = self.base(o, want, sel)
            if scalar or sel is None:
                if n > 1:
                    text = "(%s)(%s)" % (T(have, n), text)
            else:
                text += "." + "".join(LET[c] for c in sel)
            text = conv(text, have, want)
        if o.modifier == 1:
            text = "(-%s)" % text
        elif o.modifier == 2:
            text = "abs(%s)" % text
        elif o.modifier == 3:
            text = "(-abs(%s))" % text
        return text

    def temp_name(self, register, bank):
        return "r%d%s" % (register, "u" if bank == "u" else "")

    def temp_read(self, register, sel, want):
        """Components of a temporary as one expression of type want; float and uint components come from two variables."""
        banks = [self.ctypes.get((register, c), self.storage) for c in sel]
        pieces = []
        start = 0
        for k in range(1, len(sel) + 1):
            if k == len(sel) or banks[k] != banks[start]:
                text = self.temp_name(register, banks[start]) + "." + "".join(LET[c] for c in sel[start:k])
                pieces.append(conv(text, banks[start], want))
                start = k
        return pieces[0] if len(pieces) == 1 else "%s(%s)" % (T(want, len(sel)), ", ".join(pieces))

    def dest_type(self, o, comps):
        if o.type == "temp":
            banks = {self.ctypes.get((o.indices[0][0], c), self.storage) for c in comps}
            return "f" if banks == {"f"} else "u"
        return self.base(o)[1]

    def dst(self, o):
        if o.type == "null":
            return None
        if o.ncomp == 4:
            return mask_comps(o.mask)
        return [0]

    def store(self, ins, o, expr, have, comps=None):
        if o.type == "temp":
            register = o.indices[0][0]
            comps = comps or self.dst(o)
            if self.track and not self.typeless and have in ("i", "u"):
                self.t_int.update((register, c) for c in comps)
            if ins.sat:
                expr = "saturate(%s)" % conv(expr, have, "f")
                have = "f"
            banks = [self.ctypes.get((register, c), self.storage) for c in comps]
            if len(set(banks)) == 1:
                self.emit("%s.%s = %s;" % (self.temp_name(register, banks[0]), "".join(LET[c] for c in comps),
                                           conv(expr, have, banks[0])))
                return
            v = self.name("m")
            self.emit("{")
            self.depth += 1
            self.emit("%s %s = %s;" % (T(have, len(comps)), v, expr))
            for bank in ("f", "u"):
                at = [k for k, b in enumerate(banks) if b == bank]
                self.emit("%s.%s = %s;" % (self.temp_name(register, bank), "".join(LET[comps[k]] for k in at),
                                           conv("%s.%s" % (v, "".join(LET[k] for k in at)), have, bank)))
            self.depth -= 1
            self.emit("}")
            return
        text, stored, scalar = self.base(o)
        if not scalar:
            text += "." + "".join(LET[c] for c in self.dst(o))
        if ins.sat:
            expr = "saturate(%s)" % conv(expr, have, "f")
            have = "f"
        expr = conv(expr, have, stored)
        self.emit("%s = %s;" % (text, expr))

    def swizzled(self, expr4, o, comps):
        """Applies a resource operand's swizzle and the destination mask to a 4-component expression."""
        sel = list(comps) if o.mode == "mask" or o.swizzle is None else [o.swizzle[c] for c in comps]
        return "(%s).%s" % (expr4, "".join(LET[c] for c in sel))

    def condition(self, ins, o):
        return "%s %s 0u" % (self.src(o, "u", [0]), "!=" if ins.test_nz else "==")

    def resource(self, o):
        register = o.indices[0][0]
        if o.type == "resource":
            return "t%d" % register, self.resources[register]
        if o.type == "uav":
            return "u%d" % register, self.uavs[register]
        if o.type == "tgsm":
            return "g%d" % register, self.tgsm[register]
        raise Unsupported("resource operand " + o.type)

    def words(self, o, index, offset, count_from):
        """lvalue texts of the 32-bit words of a structured or raw object starting at a byte offset."""
        name, info = self.resource(o)

        def word(k):
            if offset.type == "imm32":
                at = "%d" % (offset.values[0] // 4 + k)
            else:
                at = "(%s >> 2) + %d" % (self.src(offset, "u", [0]), k)
            if info["kind"] == "struct":
                if offset.type == "imm32" and offset.values[0] // 4 + k >= info["stride"] // 4:
                    return None
                return "%s[%s].w[%s]" % (name, self.src(index, "u", [0]), at)
            return "%s[%s]" % (name, at)        # raw thread-group memory: an array of uint
        return [word(k) for k in count_from]

    # ---- instructions -------------------------------------------------------------------------------------
    def componentwise(self, ins, comps):
        op = ins.op
        ops = ins.operands
        if True:
            n = len(comps)
            if op in UNARY:
                wants, result, form = UNARY[op]
                wants = (wants,)
            elif op in BINARY:
                wants, result, form = BINARY[op]
                wants = (wants, wants)
            else:
                wants, result, form = TERNARY[op]
            data = ops[-2:] if op == "movc" else ops[-1:]
            typeless = op in ("mov", "movc") and not ins.sat and not any(o.modifier for o in data)
            if typeless:
                # a typeless move stays in the type the destination is kept in
                kept = self.dest_type(ops[0], comps)
                self.note_move(ops[0], comps, data)
                wants = (("u",) if op == "movc" else ()) + (kept,) * len(data)
                result = kept
            args = []
            for k, (o, w) in enumerate(zip(ops[1:], wants)):
                self.no_hint = self.typeless = typeless and not (op == "movc" and k == 0)
                args.append(self.src(o, w, comps))
            self.no_hint = False
            self.typeless = typeless
            expr = form.format(*args, Tf=T("f", n), Ti=T("i", n), Tu=T("u", n), Z="0u")
            self.store(ins, ops[0], expr, result, comps)
            self.typeless = False

    def instruction(self, ins):
        op = ins.op
        ops = ins.operands
        if op == "mul" and ins.position in self.fuse_muls:
            comps = self.dst(ops[0])
            for letter, o in zip("ab", ops[1:]):
                self.emit("%s fm%d_%s = %s;" % (T("f", len(comps)), ins.position, letter, self.src(o, "f", comps)))
        if op == "add" and self.dst(ops[0]) is not None and any(
                (ins.position, c) in self.fuse for c in self.dst(ops[0])):
            comps = self.dst(ops[0])
            parts = []
            for c in comps:
                entry = self.fuse.get((ins.position, c))
                if entry is None:
                    parts.append("(%s + %s)" % (self.src(ops[1], "f", [c]), self.src(ops[2], "f", [c])))
                else:
                    k, mul, index, negated = entry
                    parts.append("mad(%sfm%d_a.%s, fm%d_b.%s, %s)" % ("-" if negated else "", mul, LET[index], mul,
                                                                    LET[index], self.src(ops[3 - k], "f", [c])))
            expr = parts[0] if len(parts) == 1 else "%s(%s)" % (T("f", len(parts)), ", ".join(parts))
            self.store(ins, ops[0], expr, "f", comps)
            return
        if op in UNARY or op in BINARY or op in TERNARY:
            comps = self.dst(ops[0])
            if comps is None:
                return
            if ops[0].type == "temp":
                # A destination with float and uint components is written as two statements when no source is the
                # same register (the statements could otherwise see each other's result).
                register = ops[0].indices[0][0]
                banks = [self.ctypes.get((register, c), self.storage) for c in comps]
                used = [o for o in ops[1:]] + [r for o in ops[1:] for _i, r in o.indices if r is not None]
                if len(set(banks)) == 2 and not any(o.type == "temp" and o.indices[0][0] == register for o in used):
                    for bank in ("f", "u"):
                        self.componentwise(ins, [c for c, b in zip(comps, banks) if b == bank])
                    return
            self.componentwise(ins, comps)
        elif op in ("dp2", "dp3", "dp4"):
            comps = self.dst(ops[0])
            if comps is None:
                return
            k = int(op[2])
            expr = "dot(%s, %s)" % (self.src(ops[1], "f", range(k)), self.src(ops[2], "f", range(k)))
            if len(comps) > 1:
                expr = "(%s)(%s)" % (T("f", len(comps)), expr)
            self.store(ins, ops[0], expr, "f")
        elif op == "sincos":
            name = self.name("sc")
            sin, cos = self.dst(ops[0]), self.dst(ops[1])
            self.emit("{")
            self.depth += 1
            if sin is not None:
                self.emit("%s %s_s = sin(%s);" % (T("f", len(sin)), name, self.src(ops[2], "f", sin)))
            if cos is not None:
                self.emit("%s %s_c = cos(%s);" % (T("f", len(cos)), name, self.src(ops[2], "f", cos)))
            if sin is not None:
                self.store(ins, ops[0], name + "_s", "f")
            if cos is not None:
                self.store(ins, ops[1], name + "_c", "f")
            self.depth -= 1
            self.emit("}")
        elif op in ("udiv", "imul", "umul"):
            first, second = self.dst(ops[0]), self.dst(ops[1])
            kind = "i" if op == "imul" else "u"
            if op != "udiv" and first is not None:
                raise Unsupported(op + " with a high result")
            name = self.name("d")
            self.emit("{")
            self.depth += 1
            if op == "udiv":
                if first is not None:
                    self.emit("%s %s_q = %s / %s;" % (T("u", len(first)), name, self.src(ops[2], "u", first),
                                                      self.src(ops[3], "u", first)))
                if second is not None:
                    self.emit("%s %s_r = %s %% %s;" % (T("u", len(second)), name, self.src(ops[2], "u", second),
                                                       self.src(ops[3], "u", second)))
                if first is not None:
                    self.store(ins, ops[0], name + "_q", "u")
                if second is not None:
                    self.store(ins, ops[1], name + "_r", "u")
            elif second is not None:
                self.store(ins, ops[1], "(%s * %s)" % (self.src(ops[2], kind, second),
                                                       self.src(ops[3], kind, second)), kind)
            self.depth -= 1
            self.emit("}")
        elif op in ("ubfe", "bfi"):
            comps = self.dst(ops[0])
            if comps is None:
                return
            padded = (comps + [comps[-1]] * 4)[:4]
            args = ", ".join(self.src(o, "u", padded) for o in ops[1:])
            self.store(ins, ops[0], "f4_%s(%s).%s" % (op, args, LET[:len(comps)]), "u")
        elif op in ("sample", "sample_l", "sample_b", "sample_d", "sample_c", "sample_c_lz"):
            comps = self.dst(ops[0])
            name, info = self.resource(ops[2])
            sampler = "s%d" % ops[3].indices[0][0]
            k = TEXTURE[info["kind"]][1]
            args = [sampler, self.src(ops[1], "f", range(k))]
            if op == "sample":
                method = "Sample"
            elif op == "sample_l":
                method = "SampleLevel"
                args.append(self.src(ops[4], "f", [0]))
            elif op == "sample_b":
                method = "SampleBias"
                args.append(self.src(ops[4], "f", [0]))
            elif op == "sample_d":
                method = "SampleGrad"
                grad = {"cube": 3, "cubearray": 3, "1darray": 1, "2darray": 2}.get(info["kind"], k)
                args += [self.src(ops[4], "f", range(grad)), self.src(ops[5], "f", range(grad))]
            else:
                method = "SampleCmp" if op == "sample_c" else "SampleCmpLevelZero"
                args.append(self.src(ops[4], "f", [0]))
                self.cmp_textures.add(ops[2].indices[0][0])
            if ins.offsets and any(ins.offsets):
                dims = {"1d": 1, "1darray": 1, "2d": 2, "2darray": 2, "3d": 3}.get(info["kind"])
                if dims is None:
                    raise Unsupported("texel offset on " + info["kind"])
                args.append(literal([v & 0xffffffff for v in ins.offsets[:dims]], "i"))
            call = "%s.%s(%s)" % (name, method, ", ".join(args))
            if comps is None:
                return
            if op in ("sample_c", "sample_c_lz"):
                expr = call if len(comps) == 1 else "(%s)(%s)" % (T("f", len(comps)), call)
                self.store(ins, ops[0], expr, "f")
            else:
                self.store(ins, ops[0], self.swizzled(call, ops[2], comps), info["ret"])
        elif op == "ld":
            comps = self.dst(ops[0])
            if comps is None:
                return
            name, info = self.resource(ops[2])
            k = TEXTURE[info["kind"]][1]
            if info["kind"] == "buffer":
                where = self.src(ops[1], "i", [0])
            else:
                where = self.src(ops[1], "i", list(range(k)) + [3])
            args = [where]
            if ins.offsets and any(ins.offsets):
                dims = {"1d": 1, "1darray": 1, "2d": 2, "2darray": 2, "3d": 3}.get(info["kind"])
                if dims is None:
                    raise Unsupported("texel offset on " + info["kind"])
                args.append(literal([v & 0xffffffff for v in ins.offsets[:dims]], "i"))
            self.store(ins, ops[0], self.swizzled("%s.Load(%s)" % (name, ", ".join(args)), ops[2], comps),
                       info["ret"])
        elif op == "gather4":
            comps = self.dst(ops[0])
            if comps is None:
                return
            name, info = self.resource(ops[2])
            k = TEXTURE[info["kind"]][1]
            method = "Gather" + ("Red", "Green", "Blue", "Alpha")[ops[3].swizzle[0]]
            args = ["s%d" % ops[3].indices[0][0], self.src(ops[1], "f", range(k))]
            if ins.offsets and any(ins.offsets):
                args.append(literal([v & 0xffffffff for v in ins.offsets[:2]], "i"))
            self.store(ins, ops[0], self.swizzled("%s.%s(%s)" % (name, method, ", ".join(args)), ops[2], comps),
                       info["ret"])
        elif op == "lod":
            comps = self.dst(ops[0])
            if comps is None:
                return
            name, info = self.resource(ops[2])
            k = {"cubearray": 3, "1darray": 1, "2darray": 2}.get(info["kind"], TEXTURE[info["kind"]][1])
            args = "s%d, %s" % (ops[3].indices[0][0], self.src(ops[1], "f", range(k)))
            expr = "float4(%s.CalculateLevelOfDetail(%s), %s.CalculateLevelOfDetailUnclamped(%s), 0.0, 0.0)" % (
                name, args, name, args)
            self.store(ins, ops[0], self.swizzled(expr, ops[2], comps), "f")
        elif op == "resinfo":
            comps = self.dst(ops[0])
            if comps is None:
                return
            name, info = self.resource(ops[2])
            mode = (ins.token >> 11) & 3
            v = self.name("ri")
            kind = info["kind"]
            outs = {"1d": ["x"], "2d": ["x", "y"], "3d": ["x", "y", "z"], "cube": ["x", "y"],
                    "1darray": ["x", "y"], "2darray": ["x", "y", "z"], "cubearray": ["x", "y", "z"]}.get(kind)
            if outs is None:
                raise Unsupported("resinfo on " + str(kind))
            self.emit("{")
            self.depth += 1
            self.emit("uint4 %s = uint4(0u, 0u, 0u, 0u);" % v)
            parts = ["%s.%s" % (v, c) for c in outs]
            if ops[2].type == "uav":
                self.emit("%s.GetDimensions(%s);" % (name, ", ".join(parts)))
            else:
                self.emit("%s.GetDimensions(%s, %s, %s.w);" % (name, self.src(ops[1], "u", [0]), ", ".join(parts), v))
            if mode == 2:
                self.store(ins, ops[0], self.swizzled(v, ops[2], comps), "u")
            else:
                if mode == 1:
                    n = {"1d": 1, "1darray": 1, "2d": 2, "2darray": 2, "cube": 2, "cubearray": 2, "3d": 3}[kind]
                    f = ["1.0 / (float)%s.%s" % (v, LET[c]) if c < n else "(float)%s.%s" % (v, LET[c])
                         for c in range(4)]
                    expr = "float4(%s)" % ", ".join(f)
                else:
                    expr = "(float4)%s" % v
                self.store(ins, ops[0], self.swizzled(expr, ops[2], comps), "f")
            self.depth -= 1
            self.emit("}")
        elif op in ("ld_structured", "ld_raw"):
            comps = self.dst(ops[0])
            if comps is None:
                return
            if op == "ld_structured":
                index, offset, source = ops[1], ops[2], ops[3]
            else:
                index, offset, source = None, ops[1], ops[2]
            name, info = self.resource(source)
            sel = list(comps) if source.mode == "mask" or source.swizzle is None else [source.swizzle[c] for c in comps]
            if info["kind"] == "raw" and source.type != "tgsm":
                address = self.src(offset, "u", [0])
                parts = ["%s.Load(%s + %du)" % (name, address, 4 * c) if c else "%s.Load(%s)" % (name, address)
                         for c in sel]
            else:
                parts = [w or "0u" for w in self.words(source, index, offset, sel)]
            expr = parts[0] if len(parts) == 1 else "uint%d(%s)" % (len(parts), ", ".join(parts))
            self.store(ins, ops[0], expr, "u")
        elif op in ("store_structured", "store_raw"):
            target = ops[0]
            if op == "store_structured":
                index, offset, value = ops[1], ops[2], ops[3]
            else:
                index, offset, value = None, ops[1], ops[2]
            name, info = self.resource(target)
            comps = mask_comps(target.mask)
            n = len(comps)
            if info["kind"] == "raw" and target.type != "tgsm":
                method = "Store" + (str(n) if n > 1 else "")
                self.emit("%s.%s(%s, %s);" % (name, method, self.src(offset, "u", [0]), self.src(value, "u", comps)))
            else:
                v = self.name("st")
                self.emit("{")
                self.depth += 1
                self.emit("%s %s = %s;" % (T("u", n), v, self.src(value, "u", comps)))
                for k, word in enumerate(self.words(target, index, offset, range(n))):
                    if word:
                        self.emit("%s = %s%s;" % (word, v, "." + LET[k] if n > 1 else ""))
                self.depth -= 1
                self.emit("}")
        elif op == "store_uav_typed":
            name, info = self.resource(ops[0])
            k = TEXTURE[info["kind"]][1]
            self.emit("%s[%s] = %s;" % (name, self.src(ops[1], "u", range(k)),
                                        self.src(ops[2], info["ret"], range(4))))
        elif op == "ld_uav_typed":
            comps = self.dst(ops[0])
            if comps is None:
                return
            name, info = self.resource(ops[2])
            k = TEXTURE[info["kind"]][1]
            self.store(ins, ops[0], self.swizzled("%s[%s]" % (name, self.src(ops[1], "u", range(k))), ops[2], comps),
                       info["ret"])
        elif op in ("imm_atomic_iadd", "atomic_umin", "atomic_umax", "atomic_iadd"):
            immediate = op.startswith("imm_")
            target = ops[1] if immediate else ops[0]
            address = ops[2] if immediate else ops[1]
            value = ops[3] if immediate else ops[2]
            name, info = self.resource(target)
            function = {"imm_atomic_iadd": "InterlockedAdd", "atomic_iadd": "InterlockedAdd",
                        "atomic_umin": "InterlockedMin", "atomic_umax": "InterlockedMax"}[op]
            if target.type == "uav" and info["kind"] == "raw":
                v = self.name("at")
                self.emit("{")
                self.depth += 1
                self.emit("uint %s = 0u;" % v)
                self.emit("%s.%s(%s, %s, %s);" % (name, function, self.src(address, "u", [0]),
                                                  self.src(value, "u", [0]), v))
                if immediate and self.dst(ops[0]) is not None:
                    self.store(ins, ops[0], v, "u")
                self.depth -= 1
                self.emit("}")
            else:
                if info["kind"] == "struct":
                    place = "%s[%s].w[%s >> 2]" % (name, self.src(address, "u", [0]), self.src(address, "u", [1]))
                elif info["kind"] == "raw":
                    place = "%s[%s >> 2]" % (name, self.src(address, "u", [0]))
                else:
                    place = "%s[%s]" % (name, self.src(address, "u", range(TEXTURE[info["kind"]][1])))
                v = self.name("at")
                self.emit("{")
                self.depth += 1
                self.emit("uint %s = 0u;" % v)
                self.emit("%s(%s, %s, %s);" % (function, place, self.src(value, "u", [0]), v))
                if immediate and self.dst(ops[0]) is not None:
                    self.store(ins, ops[0], v, "u")
                self.depth -= 1
                self.emit("}")
        elif op == "sync":
            self.emit(SYNC[(ins.token >> 11) & 15] + ";")
        elif op == "discard":
            self.emit("if (%s) discard;" % self.condition(ins, ops[0]))
        elif op == "if":
            self.emit("if (%s)" % self.condition(ins, ops[0]))
            self.emit("{")
            self.depth += 1
        elif op == "else":
            self.depth -= 1
            self.emit("}")
            self.emit("else")
            self.emit("{")
            self.depth += 1
        elif op in ("endif", "endloop"):
            self.depth -= 1
            self.emit("}")
        elif op == "loop":
            self.emit("while (true)")
            self.emit("{")
            self.depth += 1
        elif op == "breakc":
            self.emit("if (%s) break;" % self.condition(ins, ops[0]))
        elif op == "break":
            self.emit("break;")
        elif op == "continue":
            self.emit("continue;")
        elif op == "continuec":
            self.emit("if (%s) continue;" % self.condition(ins, ops[0]))
        elif op == "switch":
            self.emit("switch (%s)" % self.src(ops[0], "i", [0]))
            self.emit("{")
            self.depth += 1
        elif op == "case":
            self.depth -= 1
            self.emit("case %s:" % int_literal(ops[0].values[0]))
            self.depth += 1
        elif op == "default":
            self.depth -= 1
            self.emit("default:")
            self.depth += 1
        elif op == "endswitch":
            self.depth -= 1
            self.emit("}")
        elif op == "ret":
            self.emit("return;")
        elif op == "retc":
            self.emit("if (%s) return;" % self.condition(ins, ops[0]))
        elif op == "nop":
            pass
        else:
            raise Unsupported("instruction " + op)

    def note_move(self, dest, comps, data):
        """Records what a typeless move says about the destination's components (first pass only)."""
        if not self.track or dest.type != "temp":
            return
        register = dest.indices[0][0]
        for o in data:
            for c in comps:
                if o.type == "temp":
                    source = c if o.mode == "mask" else o.swizzle[c]
                    self.t_edges.append(((register, c), (o.indices[0][0], source)))
                elif o.type == "imm32":
                    v = o.values[c] if len(o.values) == 4 else o.values[0]
                    if v and not 1 <= ((v >> 23) & 0xff) <= 254:
                        self.t_int.add((register, c))       # not a normal float: an integer or a mask
                elif o.type == "input" and len(o.indices) == 1:
                    if self.vtypes.get(o.indices[0][0], "f") != "f":
                        self.t_int.add((register, c))
                elif o.type not in ("constant_buffer", "input", "input_control_point", "patch_constant",
                                    "domain_point"):
                    self.t_int.add((register, c))

    def component_types(self):
        """{(register, component): "f" or "u"}: "u" when the component ever holds an integer, that is when an integer
        instruction writes or reads it, or when a typeless move connects it to a component that does."""
        parent = {}

        def find(x):
            while parent.get(x, x) != x:
                parent[x] = parent.get(parent[x], parent[x])
                x = parent[x]
            return x
        for a, b in self.t_edges:
            a, b = find(a), find(b)
            if a != b:
                parent[a] = b
        integer = {find(x) for x in self.t_int}
        return {(r, c): "u" if find((r, c)) in integer else "f" for r in range(self.temps) for c in range(4)}

    def body(self, instructions, name, temps=None):
        """One void function from a run of instructions."""
        self.lines = []
        self.depth = 1
        self.fuse, self.fuse_muls = fuse_plan(instructions) if self.contract else ({}, set())
        for ins in instructions:
            if ins.op.startswith("dcl_") or ins.op in ("customdata", "hs_decls"):
                continue
            if self.probe and ins.position == self.probe[0]:
                at = len(self.lines)
                self.instruction(ins)
                self.lines[at] += "    // probe"
                kept = mask_comps(self.probe[2])
                self.emit("o0 = float4(0.0, 0.0, 0.0, 0.0);")
                self.emit("o0.%s = %s;" % ("".join(LET[c] for c in kept), self.temp_read(self.probe[1], kept, "f")))
                self.emit("return;")
                self.emit("")
                continue
            self.instruction(ins)
        while self.lines and self.lines[-1].strip() == "return;" and self.lines[-1].startswith("    r"):
            self.lines.pop()
        head = ["void %s()" % name, "{"]
        zeros = {"f": "float4(0.0, 0.0, 0.0, 0.0)", "u": "uint4(0u, 0u, 0u, 0u)"}
        zero = zeros[self.storage]
        for r in range(self.temps if temps is None else temps):
            banks = {self.ctypes.get((r, c), self.storage) for c in range(4)}
            for bank in sorted(banks):
                head.append("    %s %s = %s;" % (T(bank, 4), self.temp_name(r, bank), zeros[bank]))
        for register, count in sorted(self.indexable.items()):
            head.append("    %s x%d[%d];" % (T(self.storage, 4), register, count))
            head.append("    { for (int xi = 0; xi < %d; xi++) x%d[xi] = %s; }" % (count, register, zero))
        return head + self.lines + ["}"]

    # ---- whole shader -------------------------------------------------------------------------------------
    def declarations(self):
        out = []
        structs = {}
        for register, rows in sorted(self.cbs.items()):
            out.append("cbuffer cb%d : register(b%d) { float4 cb%d[%d]; }" % (register, register, register, rows))
        for register, compare in sorted(self.samplers.items()):
            out.append("%s s%d : register(s%d);" % ("SamplerComparisonState" if compare else "SamplerState",
                                                    register, register))
        for prefix, table in (("t", self.resources), ("u", self.uavs)):
            rw = "RW" if prefix == "u" else ""
            for register, info in sorted(table.items()):
                name = "%s%d" % (prefix, register)
                if info["kind"] == "raw":
                    kind = rw + "ByteAddressBuffer"
                elif info["kind"] == "struct":
                    words = info["stride"] // 4
                    if info["stride"] % 4:
                        raise Unsupported("structure stride not a multiple of 4")
                    if words not in structs:
                        structs[words] = "F4Words%d" % words
                        out.append("struct F4Words%d { uint w[%d]; };" % (words, words))
                    kind = "%sStructuredBuffer<%s>" % (rw, structs[words])
                else:
                    if info["kind"] not in TEXTURE:
                        raise Unsupported("resource dimension %s" % info["kind"])
                    kind = "%s%s<%s%s4>" % (rw, TEXTURE[info["kind"]][0], info["norm"], TYPE[info["ret"]])
                out.append("%s %s : register(%s);" % (kind, name, name))
        for register, info in sorted(self.tgsm.items()):
            if info["kind"] == "raw":
                out.append("groupshared uint g%d[%d];" % (register, info["bytes"] // 4))
            else:
                words = info["stride"] // 4
                if words not in structs:
                    structs[words] = "F4Words%d" % words
                    out.append("struct F4Words%d { uint w[%d]; };" % (words, words))
                out.append("groupshared %s g%d[%d];" % (structs[words], register, info["count"]))
        if self.icb is not None:
            rows = ["    uint4(%s)" % ", ".join("0x%08xu" % v for v in self.icb[i:i + 4])
                    for i in range(0, len(self.icb), 4)]
            out.append("static const uint4 icb[%d] = {\n%s\n};" % (len(rows), ",\n".join(rows)))
        return out

    def struct_fields(self, elements, prefix, pixel_input=False):
        """(field declarations, per element (field, register, comps, kind, sysvalue))."""
        fields = []
        info = []
        # Elements of one semantic in consecutive registers that fxc would otherwise have packed into one register
        # (one or two components each, starting at x) can only come from an array: declared as one again.
        run_of = {}
        i = 0
        while i < len(elements):
            j = i
            e = elements[i]
            while (j + 1 < len(elements) and e["mask"] in (1, 3) and e["register"] != 0xffffffff
                   and not e["name"].upper().startswith("SV_")
                   and all(elements[j + 1][k] == e[k] for k in ("name", "mask", "ctype", "sysvalue"))
                   and elements[j + 1]["index"] == e["index"] + (j + 1 - i)
                   and elements[j + 1]["register"] == e["register"] + (j + 1 - i)
                   and self.input_interp.get(elements[j + 1]["register"]) == self.input_interp.get(e["register"])):
                j += 1
            if j > i:
                for k in range(i, j + 1):
                    run_of[k] = (i, j - i + 1)
            i = j + 1
        for i, e in enumerate(elements):
            comps = mask_comps(e["mask"])
            kind = {1: "u", 2: "i", 3: "f"}.get(e["ctype"], "f")
            name = "%s%d" % (prefix, i)
            type_text = T(kind, len(comps))
            modifier = ""
            upper = e["name"].upper()
            if upper == "SV_ISFRONTFACE":
                type_text = "bool"
            elif pixel_input:
                mode = self.input_interp.get(e["register"])
                if mode is None:
                    mode = 2 if kind == "f" else 1
                if kind != "f":
                    mode = 1
                if upper == "SV_POSITION":
                    mode = {4: 0, 5: 3, 7: 6}.get(mode, 0)       # noperspective is implied for the position
                    modifier = {0: "", 3: "centroid ", 6: "sample "}[mode]
                else:
                    modifier = dxbc.INTERPOLATION.get(mode, "")
                    modifier = modifier.replace("linear", "").strip()
                    modifier = modifier + " " if modifier else ""
            if i in run_of:
                first, count = run_of[i]
                name = "%s%d[%d]" % (prefix, first, i - first)
                if i == first:
                    fields.append("    %s%s %s%d[%d] : %s;" % (modifier, type_text, prefix, first, count, semantic(e)))
                else:
                    fields.append(None)
            else:
                fields.append("    %s%s %s : %s;" % (modifier, type_text, name, semantic(e)))
            info.append((name, e["register"], comps, kind, upper))
        return fields, info

    def text(self):
        if self.stage in ("ps", "vs"):
            return self.text_raster()
        if self.stage == "cs":
            return self.text_compute()
        if self.stage == "ds":
            return self.text_domain()
        if self.stage == "hs":
            return self.text_hull()
        raise Unsupported("stage " + str(self.stage))

    # ---- tessellation -------------------------------------------------------------------------------------
    def tess_facts(self):
        facts = {}
        for ins in self.shader.instructions:
            value = (ins.token >> 11)
            if ins.op == "dcl_input_control_point_count":
                facts["in"] = value & 63
            elif ins.op == "dcl_output_control_point_count":
                facts["out"] = value & 63
            elif ins.op == "dcl_tess_domain":
                facts["domain"] = {1: "isoline", 2: "tri", 3: "quad"}[value & 3]
            elif ins.op == "dcl_tess_partitioning":
                facts["partitioning"] = {1: "integer", 2: "pow2", 3: "fractional_odd", 4: "fractional_even"}[value & 7]
            elif ins.op == "dcl_tess_output_primitive":
                facts["topology"] = {1: "point", 2: "line", 3: "triangle_cw", 4: "triangle_ccw"}[value & 7]
            elif ins.op == "dcl_hs_max_tessfactor":
                facts["max"] = float_literal(ins.extra[0])
        return facts

    def patch_struct(self):
        """(fields, [(lvalue, register, comps, kind)]) of the patch-constant signature."""
        elements = list(self.shader.patch)
        fields = []
        info = []
        for semantic_name, field in (("SV_TESSFACTOR", "edges"), ("SV_INSIDETESSFACTOR", "inside")):
            group = sorted((e for e in elements if e["name"].upper() == semantic_name), key=lambda e: e["index"])
            if not group:
                continue
            if len(group) == 1:
                fields.append("    float %s : %s;" % (field, group[0]["name"]))
                info.append((field, group[0]["register"], mask_comps(group[0]["mask"]), "f"))
            else:
                fields.append("    float %s[%d] : %s;" % (field, len(group), group[0]["name"]))
                for k, e in enumerate(group):
                    info.append(("%s[%d]" % (field, k), e["register"], mask_comps(e["mask"]), "f"))
            if semantic_name == "SV_TESSFACTOR":     # other constants follow the edge factors
                rest = [e for e in elements if e["name"].upper() not in ("SV_TESSFACTOR", "SV_INSIDETESSFACTOR")]
                more, more_info = self.struct_fields(rest, "c")
                fields += [f for f in more if f]
                info += [(n, r, c, k) for n, r, c, k, _u in more_info]
        return fields, info

    def control_point_struct(self, elements, prefix):
        fields, info = self.struct_fields(elements, prefix)
        return [f for f in fields if f], [(n, r, c, k) for n, r, c, k, _u in info]

    def text_domain(self):
        shader = self.shader
        facts = self.tess_facts()
        body = self.body(shader.instructions, "shader_body")
        out = [PRELUDE] + self.declarations()
        cp_fields, cp_info = self.control_point_struct(shader.inputs, "i")
        pc_fields, pc_info = self.patch_struct()
        out_fields, out_info = self.control_point_struct(shader.outputs, "o")
        out += ["struct F4ControlPoint", "{"] + cp_fields + ["};", "struct F4Patch", "{"] + pc_fields + ["};"]
        out += ["struct F4Output", "{"] + out_fields + ["};"]
        count = facts["in"]
        for r in sorted({r for _n, r, _c, _k in cp_info}):
            out.append("static float4 vicp%d[%d];" % (r, count))
        registers = max(r for _n, r, _c, _k in pc_info) + 1
        out.append("static float4 pc[%d];" % registers)
        out.append("static float4 vDomain = float4(0.0, 0.0, 0.0, 0.0);")
        for r in sorted({r for _n, r, _c, _k in out_info}):
            out.append("static float4 o%d = float4(0.0, 0.0, 0.0, 0.0);" % r)
        out += body
        n = 3 if facts["domain"] == "tri" else 2
        out.append('[domain("%s")]' % facts["domain"])
        out.append("F4Output main(F4Patch patch, float%d location : SV_DomainLocation, "
                   "const OutputPatch<F4ControlPoint, %d> points)" % (n, count))
        out.append("{")
        out += self.fill_inputs(cp_info, pc_info, count, "points", registers)
        out.append("    vDomain.%s = location;" % LET[:n])
        out.append("    shader_body();")
        out.append("    F4Output output;")
        for name, register, comps, kind in out_info:
            out.append("    output.%s = %s;" % (name, conv("o%d.%s" % (register, "".join(LET[c] for c in comps)), "f", kind)))
        out += ["    return output;", "}"]
        return "\n".join(out) + "\n"

    def fill_inputs(self, cp_info, pc_info, count, patch_name, registers):
        out = []
        for r in sorted({r for _n, r, _c, _k in cp_info}):
            out.append("    { for (int k = 0; k < %d; k++) vicp%d[k] = float4(0.0, 0.0, 0.0, 0.0); }" % (count, r))
        for name, register, comps, kind in cp_info:
            out.append("    { for (int k = 0; k < %d; k++) vicp%d[k].%s = %s; }" % (
                count, register, "".join(LET[c] for c in comps), conv("%s[k].%s" % (patch_name, name), kind, "f")))
        if registers:
            out.append("    { for (int k = 0; k < %d; k++) pc[k] = float4(0.0, 0.0, 0.0, 0.0); }" % registers)
        if pc_info is not None:
            for name, register, comps, kind in pc_info:
                out.append("    pc[%d].%s = %s;" % (register, "".join(LET[c] for c in comps),
                                                  conv("patch." + name, kind, "f")))
        return out

    def text_hull(self):
        shader = self.shader
        facts = self.tess_facts()
        phases = []
        for ins in shader.instructions:
            if ins.op in ("hs_decls", "hs_control_point_phase", "hs_fork_phase", "hs_join_phase"):
                phases.append([ins.op[3:].replace("_phase", ""), [], 1])
            elif phases:
                if ins.op in ("dcl_hs_fork_phase_instance_count", "dcl_hs_join_phase_instance_count"):
                    phases[-1][2] = ins.extra[0]
                phases[-1][1].append(ins)
        in_fields, in_info = self.control_point_struct(shader.inputs, "i")
        out_fields, out_info = self.control_point_struct(shader.outputs, "o")
        pc_fields, pc_info = self.patch_struct()
        registers = max(r for _n, r, _c, _k in pc_info) + 1
        functions = []
        calls = []
        control = None
        for number, (kind, instructions, instances) in enumerate(phases):
            if kind == "decls":
                continue
            self.phase = {"control_point": "cp"}.get(kind, kind)
            name = "phase%d_%s" % (number, kind)
            functions += self.body(instructions, name)
            if kind == "control_point":
                control = name
            else:
                variable = "vForkInstanceID" if kind == "fork" else "vJoinInstanceID"
                calls.append("    { for (uint k = 0u; k < %du; k++) { %s = k; %s(); } }" % (instances, variable, name))
        self.phase = None
        out = [PRELUDE] + self.declarations()
        out += ["struct F4ControlPointIn", "{"] + in_fields + ["};"]
        out += ["struct F4ControlPointOut", "{"] + out_fields + ["};"]
        out += ["struct F4Patch", "{"] + pc_fields + ["};"]
        count = facts["in"]
        for r in sorted({r for _n, r, _c, _k in in_info}):
            out.append("static float4 vicp%d[%d];" % (r, count))
        if any("vocp" in line for line in functions):
            raise Unsupported("hull shader reads its output control points")
        out.append("static float4 pc[%d];" % registers)
        for r in sorted({r for _n, r, _c, _k in out_info}):
            out.append("static float4 o%d = float4(0.0, 0.0, 0.0, 0.0);" % r)
        out.append("static uint vOutputControlPointID = 0u, vForkInstanceID = 0u, vJoinInstanceID = 0u;")
        out += functions
        out.append("F4Patch patch_constants(InputPatch<F4ControlPointIn, %d> points)" % count)
        out.append("{")
        out += self.fill_inputs(in_info, None, count, "points", registers)
        out += calls
        out.append("    F4Patch patch;")
        for name, register, comps, kind in pc_info:
            out.append("    patch.%s = %s;" % (name, conv("pc[%d].%s" % (register, "".join(LET[c] for c in comps)), "f", kind)))
        out += ["    return patch;", "}"]
        out += ['[domain("%s")]' % facts["domain"], '[partitioning("%s")]' % facts["partitioning"],
                '[outputtopology("%s")]' % facts["topology"], "[outputcontrolpoints(%d)]" % facts["out"],
                '[patchconstantfunc("patch_constants")]', "[maxtessfactor(%s)]" % facts.get("max", "64.0"),
                "F4ControlPointOut main(InputPatch<F4ControlPointIn, %d> points, uint id : SV_OutputControlPointID)" % count,
                "{", "    F4ControlPointOut output;"]
        if control is None:
            # no control-point phase in the bytecode: the control points are passed through unchanged
            for (name, _r, _c, _k), (in_name, _r2, _c2, _k2) in zip(out_info, in_info):
                out.append("    output.%s = points[id].%s;" % (name, in_name))
        else:
            out += self.fill_inputs(in_info, None, count, "points", 0)
            out.append("    vOutputControlPointID = id;")
            out.append("    %s();" % control)
            for name, register, comps, kind in out_info:
                out.append("    output.%s = %s;" % (name, conv("o%d.%s" % (register, "".join(LET[c] for c in comps)), "f", kind)))
        out += ["    return output;", "}"]
        return "\n".join(out) + "\n"

    def text_raster(self):
        shader = self.shader
        body = self.body(shader.instructions, "shader_body")
        out = [PRELUDE] + self.declarations()
        in_fields, in_info = self.struct_fields(shader.inputs, "i", self.stage == "ps")
        out_fields, out_info = self.struct_fields(shader.outputs, "o")
        self.input_fields = [[f] + list(i) for f, i in zip(in_fields, in_info)]
        in_fields = [f for f in in_fields if f]
        out_fields = [f for f in out_fields if f]
        in_regs = sorted({r for _n, r, _c, _k, _s in in_info if r != 0xffffffff})
        out_regs = sorted({r for _n, r, _c, _k, _s in out_info if r != 0xffffffff})
        if in_fields:
            out += ["struct F4Input", "{"] + in_fields + ["};"]
        if out_fields:
            out += ["struct F4Output", "{"] + out_fields + ["};"]
        zero = {"f": "float4(0.0, 0.0, 0.0, 0.0)", "u": "uint4(0u, 0u, 0u, 0u)"}
        for r in in_regs:
            t = self.vtypes.get(r, "f")
            out.append("static %s v%d = %s;" % (T(t, 4), r, zero[t]))
        for r in out_regs:
            t = self.otypes.get(r, "f")
            out.append("static %s o%d = %s;" % (T(t, 4), r, zero[t]))
        depth_out = any(r == 0xffffffff for _n, r, _c, _k, _s in out_info)
        if depth_out or self.uses_depth:
            out.append("static float oDepth = 0.0;")
        out += body
        out.append("%s main(%s)" % ("F4Output" if out_fields else "void", "F4Input input" if in_fields else ""))
        out.append("{")
        for name, register, comps, kind, upper in in_info:
            value = "input." + name
            if upper == "SV_ISFRONTFACE":
                value = "F4_SEL(%s, 0xffffffffu, 0u)" % value
            else:
                value = conv(value, kind, self.vtypes.get(register, "f"))
            out.append("    v%d.%s = %s;" % (register, "".join(LET[c] for c in comps), value))
        out.append("    shader_body();")
        if out_fields:
            out.append("    F4Output output;")
            for name, register, comps, kind, upper in out_info:
                if register == 0xffffffff:
                    if not upper.startswith("SV_DEPTH"):
                        raise Unsupported("output " + upper)
                    out.append("    output.%s = oDepth;" % name)
                else:
                    out.append("    output.%s = %s;" % (name, conv("o%d.%s" % (
                        register, "".join(LET[c] for c in comps)), self.otypes.get(register, "f"), kind)))
            out.append("    return output;")
        out.append("}")
        return "\n".join(out) + "\n"

    def text_compute(self):
        body = self.body(self.shader.instructions, "shader_body")
        out = [PRELUDE] + self.declarations()
        out.append("static uint4 vThreadID, vThreadGroupID, vThreadIDInGroup;")
        out.append("static uint vThreadIDInGroupFlattened;")
        out += body
        out.append("[numthreads(%d, %d, %d)]" % self.threads)
        out.append("void main(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, "
                   "uint gi : SV_GroupIndex)")
        out += ["{", "    vThreadID = uint4(tid, 0u);", "    vThreadGroupID = uint4(gid, 0u);",
                "    vThreadIDInGroup = uint4(gtid, 0u);", "    vThreadIDInGroupFlattened = gi;",
                "    shader_body();", "}"]
        return "\n".join(out) + "\n"

    def meta(self):
        shader = self.shader
        return {
            "stage": self.stage,
            "inputs": list(shader.inputs), "outputs": list(shader.outputs), "patch": list(shader.patch),
            "input_interp": {str(k): v for k, v in self.input_interp.items()},
            "cbs": {str(r): {"rows": rows, "int": sorted(self.cb_int.get(r, ()))} for r, rows in self.cbs.items()},
            "samplers": {str(r): c for r, c in self.samplers.items()},
            "resources": {str(r): dict(i, cmp=r in self.cmp_textures) for r, i in self.resources.items()},
            "uavs": {str(r): i for r, i in self.uavs.items()},
            "threads": self.threads, "input_fields": getattr(self, "input_fields", []),
            "storage": self.storage, "tgsm": {str(r): i for r, i in self.tgsm.items()},
            "bindings": shader.bindings(),
        }


def decompile(blob, storage=None, typed=True, contract=None, probe=None):
    """typed=False keeps every temporary as uint4 (rNu). contract=False writes single-use products as plain
    multiplies (see fuse_plan); the default follows the environment variable F4SHADER_NO_CONTRACT."""
    if contract is None:
        contract = not os.environ.get("F4SHADER_NO_CONTRACT")
    d = Decompiler(blob, storage, contract=contract)
    d.probe = probe
    text = d.text()
    if typed:
        d = Decompiler(blob, storage, d.component_types(), contract=contract)
        d.probe = probe
        text = d.text()
    return text, d.meta()


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    text, _meta = decompile(open(argv[1], "rb").read())
    with open(argv[2], "w", encoding="ascii", newline="\n") as handle:
        handle.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
