#!/usr/bin/env python3
"""DXBC container and shader-model-4/5 token stream parser (no dependencies).

Used by decompile.py and verify.py. As a script it prints an opcode / operand-type histogram over a folder of
.dxbc files:   python -I devtools/shaders/dxbc.py <folder>

Numbering follows d3d11TokenizedProgramFormat.hpp of the Windows SDK (opcodes, operand types, system-value names).
"""
import struct
import sys

OPCODES = """add and break breakc call callc case continue continuec cut default deriv_rtx deriv_rty discard div dp2
dp3 dp4 else emit emitthencut endif endloop endswitch eq exp frc ftoi ftou ge iadd if ieq ige ilt imad imax imin
imul ine ineg ishl ishr itof label ld ld_ms log loop lt mad min max customdata mov movc mul ne nop not or resinfo ret
retc round_ne round_ni round_pi round_z rsq sample sample_c sample_c_lz sample_l sample_d sample_b sqrt switch sincos
udiv ult uge umul umad umax umin ushr utof xor dcl_resource dcl_constantbuffer dcl_sampler dcl_index_range
dcl_gs_output_primitive_topology dcl_gs_input_primitive dcl_max_output_vertex_count dcl_input dcl_input_sgv
dcl_input_siv dcl_input_ps dcl_input_ps_sgv dcl_input_ps_siv dcl_output dcl_output_sgv dcl_output_siv dcl_temps
dcl_indexable_temp dcl_global_flags reserved0 lod gather4 sample_pos sample_info reserved1 hs_decls
hs_control_point_phase hs_fork_phase hs_join_phase emit_stream cut_stream emitthencut_stream interface_call bufinfo
deriv_rtx_coarse deriv_rtx_fine deriv_rty_coarse deriv_rty_fine gather4_c gather4_po gather4_po_c rcp f32tof16
f16tof32 uaddc usubb countbits firstbit_hi firstbit_lo firstbit_shi ubfe ibfe bfi bfrev swapc dcl_stream
dcl_function_body dcl_function_table dcl_interface dcl_input_control_point_count dcl_output_control_point_count
dcl_tess_domain dcl_tess_partitioning dcl_tess_output_primitive dcl_hs_max_tessfactor
dcl_hs_fork_phase_instance_count dcl_hs_join_phase_instance_count dcl_thread_group dcl_uav_typed dcl_uav_raw
dcl_uav_structured dcl_tgsm_raw dcl_tgsm_structured dcl_resource_raw dcl_resource_structured ld_uav_typed
store_uav_typed ld_raw store_raw ld_structured store_structured atomic_and atomic_or atomic_xor atomic_cmp_store
atomic_iadd atomic_imax atomic_imin atomic_umax atomic_umin imm_atomic_alloc imm_atomic_consume imm_atomic_iadd
imm_atomic_and imm_atomic_or imm_atomic_xor imm_atomic_exch imm_atomic_cmp_exch imm_atomic_imax imm_atomic_imin
imm_atomic_umax imm_atomic_umin sync dadd dmax dmin dmul deq dge dlt dne dmov dmovc dtof ftod eval_snapped
eval_sample_index eval_centroid dcl_gs_instance_count abort debug_break""".split()
OP = {name: number for number, name in enumerate(OPCODES)}

OPERAND_TYPES = """temp input output indexable_temp imm32 imm64 sampler resource constant_buffer icb label
primitive_id output_depth null rasterizer output_coverage stream function_body function_table interface
function_input function_output output_control_point_id fork_instance_id join_instance_id input_control_point
output_control_point patch_constant domain_point this_pointer uav tgsm thread_id thread_group_id
thread_id_in_group input_coverage thread_id_in_group_flattened gs_instance_id output_depth_ge output_depth_le
cycle_counter""".split()

PROGRAM_TYPE = {0: "ps", 1: "vs", 2: "gs", 3: "hs", 4: "ds", 5: "cs"}
DIMENSION = {1: "buffer", 2: "1d", 3: "2d", 4: "2dms", 5: "3d", 6: "cube", 7: "1darray", 8: "2darray",
             9: "2dmsarray", 10: "cubearray", 11: "raw", 12: "struct"}
RETURN_TYPE = {1: "unorm", 2: "snorm", 3: "sint", 4: "uint", 5: "float", 6: "mixed", 7: "double"}
SYSTEM_VALUE = {0: "", 1: "POS", 2: "CLIPDST", 3: "CULLDST", 4: "RTINDEX", 5: "VPINDEX", 6: "VERTID", 7: "PRIMID",
                8: "INSTID", 9: "FFACE", 10: "SAMPLE", 11: "QUADEDGE", 12: "QUADEDGE", 13: "QUADEDGE",
                14: "QUADEDGE", 15: "QUADINT", 16: "QUADINT", 17: "TRIEDGE", 18: "TRIEDGE", 19: "TRIEDGE",
                20: "TRIINT", 21: "LINEDET", 22: "LINEDEN"}
COMPONENT_TYPE = {0: "unknown", 1: "uint", 2: "int", 3: "float"}
INTERPOLATION = {0: "", 1: "nointerpolation", 2: "linear", 3: "centroid", 4: "noperspective",
                 5: "noperspective centroid", 6: "sample", 7: "noperspective sample"}

# Declarations: how the tokens after the opcode token are laid out. o = an operand, d = one raw dword.
DCL_LAYOUT = {
    "dcl_resource": "od", "dcl_constantbuffer": "o", "dcl_sampler": "o", "dcl_index_range": "od",
    "dcl_input": "o", "dcl_input_sgv": "od", "dcl_input_siv": "od", "dcl_input_ps": "o", "dcl_input_ps_sgv": "od",
    "dcl_input_ps_siv": "od", "dcl_output": "o", "dcl_output_sgv": "od", "dcl_output_siv": "od", "dcl_temps": "d",
    "dcl_indexable_temp": "ddd", "dcl_global_flags": "", "dcl_thread_group": "ddd", "dcl_uav_typed": "od",
    "dcl_uav_raw": "o", "dcl_uav_structured": "od", "dcl_tgsm_raw": "od", "dcl_tgsm_structured": "odd",
    "dcl_resource_raw": "o", "dcl_resource_structured": "od", "dcl_input_control_point_count": "",
    "dcl_output_control_point_count": "", "dcl_tess_domain": "", "dcl_tess_partitioning": "",
    "dcl_tess_output_primitive": "", "dcl_hs_max_tessfactor": "d", "dcl_hs_fork_phase_instance_count": "d",
    "dcl_hs_join_phase_instance_count": "d", "hs_decls": "", "hs_control_point_phase": "", "hs_fork_phase": "",
    "hs_join_phase": "", "dcl_stream": "o", "dcl_max_output_vertex_count": "d", "dcl_gs_input_primitive": "",
    "dcl_gs_output_primitive_topology": "", "dcl_gs_instance_count": "d",
}


class Operand:
    __slots__ = ("type", "ncomp", "mode", "mask", "swizzle", "indices", "modifier", "values", "minprec")

    def __repr__(self):
        return "<%s %s %s>" % (self.type, self.indices, self.values)


class Instruction:
    __slots__ = ("op", "token", "operands", "extra", "sat", "test_nz", "offsets", "res_dim", "res_ret", "raw",
                 "custom_class", "position")


def parse_operand(tokens, at):
    """Returns (Operand, next position)."""
    token = tokens[at]
    at += 1
    o = Operand()
    o.modifier = 0
    o.minprec = 0
    extended = token >> 31
    while extended:
        ext = tokens[at]
        at += 1
        if ext & 63 == 1:
            o.modifier = (ext >> 6) & 0xff
            o.minprec = (ext >> 14) & 7
        extended = ext >> 31
    count = token & 3
    o.ncomp = {0: 0, 1: 1, 2: 4, 3: -1}[count]
    o.mode = None
    o.mask = None
    o.swizzle = None
    if count == 2:
        mode = (token >> 2) & 3
        if mode == 0:
            o.mode = "mask"
            o.mask = (token >> 4) & 15
        elif mode == 1:
            o.mode = "swizzle"
            o.swizzle = [(token >> (4 + 2 * i)) & 3 for i in range(4)]
        else:
            o.mode = "select"
            o.swizzle = [(token >> 4) & 3] * 4
    o.type = OPERAND_TYPES[(token >> 12) & 0xff]
    dims = (token >> 20) & 3
    o.indices = []
    o.values = None
    if o.type == "imm32":
        n = 4 if count == 2 else 1
        o.values = list(tokens[at:at + n])
        at += n
        return o, at
    if o.type == "imm64":
        n = 4 if count == 2 else 1
        o.values = [tokens[at + 2 * i] | (tokens[at + 2 * i + 1] << 32) for i in range(n)]
        at += 2 * n
        return o, at
    for d in range(dims):
        representation = (token >> (22 + 3 * d)) & 7
        immediate = 0
        relative = None
        if representation in (0, 3):
            immediate = tokens[at]
            at += 1
        elif representation in (1, 4):
            immediate = tokens[at] | (tokens[at + 1] << 32)
            at += 2
        if representation in (2, 3, 4):
            relative, at = parse_operand(tokens, at)
        o.indices.append((immediate, relative))
    return o, at


def parse_program(body):
    """The code chunk as (stage, (major, minor), [Instruction])."""
    tokens = struct.unpack_from("<%dI" % (len(body) // 4), body, 0)
    version = tokens[0]
    stage = PROGRAM_TYPE.get(version >> 16, "?")
    model = ((version >> 4) & 15, version & 15)
    if tokens[1] != len(tokens):
        raise ValueError("length token differs from the chunk size")
    out = []
    at = 2
    while at < len(tokens):
        token = tokens[at]
        number = token & 0x7ff
        ins = Instruction()
        ins.position = at
        ins.op = OPCODES[number] if number < len(OPCODES) else "op%d" % number
        ins.token = token
        ins.operands = []
        ins.extra = []
        ins.offsets = None
        ins.res_dim = None
        ins.res_ret = None
        ins.custom_class = None
        ins.sat = bool((token >> 13) & 1)
        ins.test_nz = bool((token >> 18) & 1)
        if ins.op == "customdata":
            length = tokens[at + 1]
            ins.custom_class = token >> 11
            ins.raw = tokens[at + 2:at + length]
            at += length
            out.append(ins)
            continue
        length = (token >> 24) & 0x7f
        if length == 0:
            raise ValueError("zero-length instruction at token %d" % at)
        end = at + length
        cursor = at + 1
        extended = token >> 31
        while extended:
            ext = tokens[cursor]
            cursor += 1
            kind = ext & 63
            if kind == 1:
                def s4(v):
                    return v - 16 if v & 8 else v
                ins.offsets = (s4((ext >> 9) & 15), s4((ext >> 13) & 15), s4((ext >> 17) & 15))
            elif kind == 2:
                ins.res_dim = ((ext >> 6) & 31, (ext >> 11) & 0xfff)
            elif kind == 3:
                ins.res_ret = [(ext >> (6 + 4 * i)) & 15 for i in range(4)]
            extended = ext >> 31
        layout = DCL_LAYOUT.get(ins.op)
        if layout is None and ins.op.startswith("dcl_"):
            raise ValueError("declaration %s not handled" % ins.op)
        if layout is not None:
            for item in layout:
                if item == "o":
                    operand, cursor = parse_operand(tokens, cursor)
                    ins.operands.append(operand)
                else:
                    ins.extra.append(tokens[cursor])
                    cursor += 1
        else:
            while cursor < end:
                operand, cursor = parse_operand(tokens, cursor)
                ins.operands.append(operand)
        if cursor != end:
            raise ValueError("%s at token %d: parsed to %d, length says %d" % (ins.op, at, cursor, end))
        ins.raw = None
        at = end
        out.append(ins)
    return stage, model, out


def cstring(data, start):
    end = data.find(b"\0", start)
    return data[start:end].decode("ascii", "replace")


def parse_signature(tag, body):
    """Signature elements as dicts: name, index, sysvalue, ctype, register, mask, rw, stream."""
    count = struct.unpack_from("<I", body, 0)[0]
    size, lead = {"ISGN": (24, 0), "OSGN": (24, 0), "PCSG": (24, 0), "OSG5": (28, 4), "ISG1": (32, 4),
                  "OSG1": (32, 4), "PSG1": (32, 4)}[tag]
    elements = []
    for i in range(count):
        base = 8 + size * i
        stream = struct.unpack_from("<I", body, base)[0] if lead else 0
        name, index, sysvalue, ctype, register, mask, rw = struct.unpack_from("<IIIIIBB", body, base + lead)
        elements.append({"name": cstring(body, name), "index": index, "sysvalue": sysvalue, "ctype": ctype,
                         "register": register, "mask": mask, "rw": rw, "stream": stream})
    return elements


def parse_container(blob):
    """{'chunks': {tag: body}, 'order': [tags]}; raises ValueError when the blob is not a container."""
    if len(blob) < 32 or blob[:4] != b"DXBC":
        raise ValueError("not a DXBC container")
    total, count = struct.unpack_from("<II", blob, 24)
    if total != len(blob):
        raise ValueError("container size field differs from the blob size")
    chunks = {}
    order = []
    for offset in struct.unpack_from("<%dI" % count, blob, 32):
        tag = blob[offset:offset + 4].decode("ascii", "replace")
        size = struct.unpack_from("<I", blob, offset + 4)[0]
        chunks[tag] = blob[offset + 8:offset + 8 + size]
        order.append(tag)
    return {"chunks": chunks, "order": order}


class Shader:
    """A parsed DXBC shader: stage, model, signatures and instructions."""

    def __init__(self, blob):
        container = parse_container(blob)
        chunks = container["chunks"]
        self.chunks = container["order"]
        self.inputs = self.outputs = self.patch = ()
        for tag in ("ISGN", "ISG1"):
            if tag in chunks:
                self.inputs = parse_signature(tag, chunks[tag])
        for tag in ("OSGN", "OSG5", "OSG1"):
            if tag in chunks:
                self.outputs = parse_signature(tag, chunks[tag])
        for tag in ("PCSG", "PSG1"):
            if tag in chunks:
                self.patch = parse_signature(tag, chunks[tag])
        self.is_dxil = "DXIL" in chunks
        self.stage = self.model = None
        self.instructions = []
        code = chunks.get("SHEX") or chunks.get("SHDR")
        if code:
            self.stage, self.model, self.instructions = parse_program(code)

    def bindings(self):
        """Resource declarations of the code chunk as a sorted list of tuples (what the shader binds)."""
        out = []
        for ins in self.instructions:
            op = ins.op
            if op == "dcl_constantbuffer":
                o = ins.operands[0]
                out.append(("cb", o.indices[0][0], o.indices[1][0]))
            elif op == "dcl_sampler":
                out.append(("s", ins.operands[0].indices[0][0], "cmp" if (ins.token >> 11) & 15 == 1 else ""))
            elif op == "dcl_resource":
                ret = "/".join(RETURN_TYPE.get((ins.extra[0] >> (4 * i)) & 15, "?") for i in range(4))
                out.append(("t", ins.operands[0].indices[0][0], DIMENSION.get((ins.token >> 11) & 31, "?"), ret))
            elif op == "dcl_resource_raw":
                out.append(("t", ins.operands[0].indices[0][0], "raw", ""))
            elif op == "dcl_resource_structured":
                out.append(("t", ins.operands[0].indices[0][0], "struct", ins.extra[0]))
            elif op == "dcl_uav_typed":
                ret = "/".join(RETURN_TYPE.get((ins.extra[0] >> (4 * i)) & 15, "?") for i in range(4))
                out.append(("u", ins.operands[0].indices[0][0], DIMENSION.get((ins.token >> 11) & 31, "?"), ret))
            elif op == "dcl_uav_raw":
                out.append(("u", ins.operands[0].indices[0][0], "raw", ""))
            elif op == "dcl_uav_structured":
                out.append(("u", ins.operands[0].indices[0][0], "struct", ins.extra[0]))
        return sorted(out, key=lambda b: (b[0], b[1]))


def main(argv):
    import glob
    import os
    from collections import Counter
    ops = Counter()
    shaders_with = Counter()
    operand_types = Counter()
    failures = 0
    paths = sorted(glob.glob(os.path.join(argv[1], "*.dxbc")))
    for path in paths:
        try:
            shader = Shader(open(path, "rb").read())
        except ValueError as error:
            failures += 1
            print("%s: %s" % (os.path.basename(path), error))
            continue
        seen = set()
        for ins in shader.instructions:
            ops[ins.op] += 1
            seen.add(ins.op)
            if not ins.op.startswith("dcl_"):
                for o in ins.operands:
                    operand_types[o.type] += 1
                    for _imm, rel in o.indices:
                        if rel is not None:
                            operand_types["[relative:%s]" % rel.type] += 1
            if ins.op == "customdata":
                seen.add("customdata:%d" % ins.custom_class)
        shaders_with.update(seen)
    print("%d files, %d not parsed" % (len(paths), failures))
    for name, n in sorted(ops.items(), key=lambda kv: -kv[1]):
        print("%-34s %8d  in %4d shaders" % (name, n, shaders_with[name]))
    print("operand types: " + ", ".join("%s %d" % kv for kv in sorted(operand_types.items(), key=lambda kv: -kv[1])))
    print("customdata classes: " + ", ".join("%s in %d" % (k, v) for k, v in shaders_with.items() if ":" in k))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
