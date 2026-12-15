"""Generate valid SM5 DXBC containers for Grim Dawn's 6 verbatim internal HLSL shaders."""

import hashlib
from pathlib import Path
import struct

REPO = Path(__file__).resolve().parents[1]

# SM4/SM5 opcodes matching native/runtime/oa_dxbc.c
S_ADD = 0
S_DP4 = 17
S_FTOI = 27
S_LD_MS = 46
S_MOV = 54
S_MUL = 56
S_RET = 62
S_SAMPLE = 69
S_DCL_RESOURCE = 88
S_DCL_CB = 89
S_DCL_SAMPLER = 90
S_DCL_INPUT = 95
S_DCL_INPUT_PS = 98
S_DCL_INPUT_PS_SIV = 100
S_DCL_OUTPUT = 101
S_DCL_OUTPUT_SIV = 103
S_DCL_TEMPS = 104

# Operand types
R_TEMP = 0
R_INPUT = 1
R_OUTPUT = 2
R_IMM32 = 4
R_SAMPLER = 6
R_RESOURCE = 7
R_CB = 8
R_DEPTH = 12

# Component selection & masks
NC_0 = 0
NC_1 = 1
NC_4 = 2
SEL_MASK = 0
SEL_SWIZZLE = 1

MASK_X = 0x1
MASK_XY = 0x3
MASK_XYZ = 0x7
MASK_XYZW = 0xF

SWZ_XXXX = 0x00
SWZ_YYYY = 0x55
SWZ_XYZW = 0xE4
SWZ_XYXX = 0x04
SWZ_XYZX = 0x24
SWZ_XYZZ = 0xA4


def f32(val: float) -> int:
    return struct.unpack("<I", struct.pack("<f", val))[0]


def op_tok(opcode: int, length: int, extra: int = 0) -> int:
    return (opcode & 0x7FF) | ((length & 0x7F) << 24) | extra


def opr_tok(ncomp: int, sel_mode: int, mask_or_swz: int, reg_type: int, idx_dim: int) -> int:
    return (
        (ncomp & 3)
        | ((sel_mode & 3) << 2)
        | ((mask_or_swz & 0xFF) << 4)
        | ((reg_type & 0xFF) << 12)
        | ((idx_dim & 3) << 20)
    )


def opr_1d(ncomp: int, sel_mode: int, mask_or_swz: int, reg_type: int, idx0: int) -> list[int]:
    return [opr_tok(ncomp, sel_mode, mask_or_swz, reg_type, 1), idx0]


def opr_2d(ncomp: int, sel_mode: int, mask_or_swz: int, reg_type: int, idx0: int, idx1: int) -> list[int]:
    return [opr_tok(ncomp, sel_mode, mask_or_swz, reg_type, 2), idx0, idx1]


def imm_f1(v: float) -> list[int]:
    return [opr_tok(NC_1, SEL_MASK, 0, R_IMM32, 0), f32(v)]


def imm_i1(v: int) -> list[int]:
    return [opr_tok(NC_1, SEL_MASK, 0, R_IMM32, 0), v & 0xFFFFFFFF]


def encode_shex(version: int, body: list[int]) -> bytes:
    total_dwords = 2 + len(body)
    words = [version, total_dwords] + body
    return struct.pack(f"<{len(words)}I", *words)


def encode_sig(elements: list[tuple[str, int, int, int, int, int, int]]) -> bytes:
    """elements: [(name, sem_idx, sysval, comp_type, reg, mask, rw_mask), ...]"""
    n = len(elements)
    header_size = 8 + 24 * n
    str_buf = bytearray()
    recs = bytearray()
    for name, sem_idx, sysval, comp_type, reg, mask, rw_mask in elements:
        name_off = header_size + len(str_buf)
        str_buf.extend(name.encode("ascii") + b"\x00")
        packed_mask = (mask & 0xFF) | ((rw_mask & 0xFF) << 8)
        recs.extend(struct.pack("<6I", name_off, sem_idx, sysval, comp_type, reg, packed_mask))
    pad = (4 - (len(str_buf) & 3)) & 3
    str_buf.extend(b"\x00" * pad)
    return struct.pack("<2I", n, 8) + bytes(recs) + bytes(str_buf)


def encode_rdef(
    is_pixel: bool,
    cbs: list[tuple[str, list[tuple[str, int, int, int, int, int]]]],
    resources: list[tuple[str, int, int, int, int, int, int]],
    flags: int = 0x9000,
) -> bytes:
    """
    cbs: [(cb_name, [(var_name, start_off, size, sv_class, sv_type, rows_cols_tup), ...])]
      rows_cols_tup encoded inside 36-byte SM5 type record; pass (rows, cols) via last param tuple?
      Simplified: var tuple = (var_name, start_off, size, sv_class, sv_type, (rows, cols), type_name)
    resources: [(name, sit_type, ret_type, dim, samples, bind_pt, bind_cnt)]
    """
    target = ((0xFFFF if is_pixel else 0xFFFE) << 16) | 0x0500
    strings = bytearray()

    def add_str(s: str) -> int:
        off = 28 + len(strings)
        strings.extend(s.encode("ascii") + b"\x00")
        return off

    # Reserve 28-byte RDEF header; append strings first? Easier: write tables right after header, strings after tables.
    # Precompute offsets accurately using two passes or fixed cursor!
    cb_size = 24 * len(cbs)
    res_size = 32 * len(resources)
    total_vars = sum(len(v) for _, v in cbs)
    var_size = 40 * total_vars
    type_size = 36 * total_vars

    cb_off = 28
    res_off = cb_off + cb_size
    vars_base = res_off + res_size
    types_base = vars_base + var_size
    str_base = types_base + type_size

    str_blob = bytearray()

    def intern(s: str) -> int:
        off = str_base + len(str_blob)
        str_blob.extend(s.encode("ascii") + b"\x00")
        return off

    creator_off = intern("Open Grim Dawn Internal Shader Table")

    cb_bytes = bytearray()
    var_bytes = bytearray()
    type_bytes = bytearray()
    v_idx = 0
    for cb_name, vlist in cbs:
        cb_str_off = intern(cb_name)
        first_var_off = (vars_base + v_idx * 40) if vlist else 0
        byte_sz = max((vo + vs for _, vo, vs, *_ in vlist), default=0)
        byte_sz = (byte_sz + 15) & ~15
        cb_bytes.extend(struct.pack("<6I", cb_str_off, len(vlist), first_var_off, byte_sz, 0, 0))
        for var_name, start_off, sz, sv_cls, sv_typ, rows, cols, tname in vlist:
            v_str_off = intern(var_name)
            t_str_off = intern(tname)
            type_off = types_base + v_idx * 36
            var_bytes.extend(struct.pack(
                "<6IiIiI",
                v_str_off, start_off, sz, 2, type_off, 0,
                -1, 0, -1, 0,
            ))
            # 36-byte SM5 shader type descriptor
            type_bytes.extend(struct.pack(
                "<2H2H2HIIIIII",
                sv_cls, sv_typ,
                rows, cols,
                0, 0,
                0, 0, 0, 0, 0, t_str_off,
            ))
            v_idx += 1

    res_bytes = bytearray()
    for rname, sit, ret_t, dim, smp, bp, bc in resources:
        res_bytes.extend(struct.pack("<8I", intern(rname), sit, ret_t, dim, smp, bp, bc, 0))

    while (len(str_blob) & 3) != 0:
        str_blob.append(0)

    hdr = struct.pack("<7I", len(cbs), cb_off, len(resources), res_off, target, flags, creator_off)
    return hdr + bytes(cb_bytes) + bytes(res_bytes) + bytes(var_bytes) + bytes(type_bytes) + bytes(str_blob)


def wrap_dxbc(chunks: list[tuple[str, bytes]]) -> bytes:
    n = len(chunks)
    header_len = 32 + 4 * n
    offsets = []
    body = bytearray()
    cur = header_len
    for tag, data in chunks:
        offsets.append(cur)
        body.extend(tag.encode("ascii"))
        body.extend(struct.pack("<I", len(data)))
        body.extend(data)
        cur += 8 + len(data)
    total = header_len + len(body)
    hdr = bytearray(b"DXBC")
    hdr.extend(b"\x00" * 16)
    hdr.extend(struct.pack("<III", 1, total, n))
    for off in offsets:
        hdr.extend(struct.pack("<I", off))
    # Fill 16-byte DXBC digest placeholder with SHA-1/MD5-like deterministic tag (ignored by D3D11)
    digest = hashlib.md5(bytes(hdr[20:]) + bytes(body)).digest()
    hdr[4:20] = digest
    return bytes(hdr) + bytes(body)


def build_all() -> list[tuple[str, bytes]]:
    VS5 = 0x00010050
    PS5 = 0x00000050

    # 1. SimpleVertexShader
    svs_body = [
        op_tok(S_DCL_CB, 4, 0), *opr_2d(NC_0, SEL_MASK, 0, R_CB, 0, 4),
        op_tok(S_DCL_INPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZ, R_INPUT, 0),
        op_tok(S_DCL_INPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_INPUT, 1),
        op_tok(S_DCL_INPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_INPUT, 2),
        op_tok(S_DCL_OUTPUT_SIV, 4, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0), 1,
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 1),
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_OUTPUT, 2),
        op_tok(S_DCL_TEMPS, 2, 0), 1,
        # mov r0.xyz, v0.xyzx
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZ, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZX, R_INPUT, 0),
        # mov r0.w, l(1.0)
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, 0x8, R_TEMP, 0), *imm_f1(1.0),
        # dp4 o0.{x,y,z,w}, r0, cb0[0..3]
        op_tok(S_DP4, 8, 0), *opr_1d(NC_4, SEL_MASK, 0x1, R_OUTPUT, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_TEMP, 0), *opr_2d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_CB, 0, 0),
        op_tok(S_DP4, 8, 0), *opr_1d(NC_4, SEL_MASK, 0x2, R_OUTPUT, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_TEMP, 0), *opr_2d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_CB, 0, 1),
        op_tok(S_DP4, 8, 0), *opr_1d(NC_4, SEL_MASK, 0x4, R_OUTPUT, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_TEMP, 0), *opr_2d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_CB, 0, 2),
        op_tok(S_DP4, 8, 0), *opr_1d(NC_4, SEL_MASK, 0x8, R_OUTPUT, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_TEMP, 0), *opr_2d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_CB, 0, 3),
        # mov o1.xyzw, v1.xyzw
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 1), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_INPUT, 1),
        # mov o2.xy, v2.xyxx
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_OUTPUT, 2), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYXX, R_INPUT, 2),
        op_tok(S_RET, 1, 0),
    ]
    svs = wrap_dxbc([
        ("RDEF", encode_rdef(
            False,
            [("internal", [("objectToScreenMatrix", 0, 64, 3, 3, 4, 4, "float4x4")])],
            [("internal", 0, 0, 0, 0, 0, 1)],
        )),
        ("ISGN", encode_sig([
            ("POSITION", 0, 0, 3, 0, MASK_XYZ, MASK_XYZ),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, MASK_XYZW),
            ("TEXCOORD", 0, 0, 3, 2, MASK_XY, MASK_XY),
        ])),
        ("OSGN", encode_sig([
            ("SV_Position", 0, 1, 3, 0, MASK_XYZW, 0),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, 0),
            ("TEXCOORD", 0, 0, 3, 2, MASK_XY, 0xC),
        ])),
        ("SHEX", encode_shex(VS5, svs_body)),
    ])

    # 2. SimplePixelShader
    sps_body = [
        op_tok(S_DCL_SAMPLER, 3, 0), *opr_1d(NC_0, SEL_MASK, 0, R_SAMPLER, 0),
        op_tok(S_DCL_RESOURCE, 4, (3 << 11)), *opr_1d(NC_0, SEL_MASK, 0, R_RESOURCE, 0), 0x5555,
        op_tok(S_DCL_INPUT_PS, 3, (2 << 11)), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_INPUT, 1),
        op_tok(S_DCL_INPUT_PS, 3, (2 << 11)), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_INPUT, 2),
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0),
        op_tok(S_DCL_TEMPS, 2, 0), 1,
        # sample r0.xyzw, v2.xyxx, t0.xyzw, s0
        op_tok(S_SAMPLE, 9, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_TEMP, 0),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYXX, R_INPUT, 2),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_RESOURCE, 0),
        *opr_1d(NC_0, SEL_MASK, 0, R_SAMPLER, 0),
        # mul o0.xyzw, r0.xyzw, v1.xyzw
        op_tok(S_MUL, 7, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_TEMP, 0),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_INPUT, 1),
        op_tok(S_RET, 1, 0),
    ]
    sps = wrap_dxbc([
        ("RDEF", encode_rdef(
            True, [],
            [("tex", 3, 0, 0, 0, 0, 1), ("tex", 2, 5, 4, 0, 0, 1)],
        )),
        ("ISGN", encode_sig([
            ("SV_Position", 0, 1, 3, 0, MASK_XYZW, 0),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, MASK_XYZW),
            ("TEXCOORD", 0, 0, 3, 2, MASK_XY, MASK_XY),
        ])),
        ("OSGN", encode_sig([
            ("SV_Target", 0, 64, 3, 0, MASK_XYZW, 0),
        ])),
        ("SHEX", encode_shex(PS5, sps_body)),
    ])

    # 3. InternalVertexShader
    ivs_body = [
        op_tok(S_DCL_INPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZ, R_INPUT, 0),
        op_tok(S_DCL_INPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_INPUT, 1),
        op_tok(S_DCL_INPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_INPUT, 2),
        op_tok(S_DCL_OUTPUT_SIV, 4, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0), 1,
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 1),
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_OUTPUT, 2),
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZ, R_OUTPUT, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZX, R_INPUT, 0),
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, 0x8, R_OUTPUT, 0), *imm_f1(1.0),
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 1), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_INPUT, 1),
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_OUTPUT, 2), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYXX, R_INPUT, 2),
        op_tok(S_RET, 1, 0),
    ]
    ivs = wrap_dxbc([
        ("RDEF", encode_rdef(False, [], [])),
        ("ISGN", encode_sig([
            ("POSITION", 0, 0, 3, 0, MASK_XYZ, MASK_XYZ),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, MASK_XYZW),
            ("TEXCOORD", 0, 0, 3, 2, MASK_XY, MASK_XY),
        ])),
        ("OSGN", encode_sig([
            ("SV_Position", 0, 1, 3, 0, MASK_XYZW, 0),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, 0),
            ("TEXCOORD", 0, 0, 3, 2, MASK_XY, 0xC),
        ])),
        ("SHEX", encode_shex(VS5, ivs_body)),
    ])

    # 4. TexturedPixelShader: float4(t.rgb, 1.0) * input.color
    tps_body = [
        op_tok(S_DCL_SAMPLER, 3, 0), *opr_1d(NC_0, SEL_MASK, 0, R_SAMPLER, 0),
        op_tok(S_DCL_RESOURCE, 4, (3 << 11)), *opr_1d(NC_0, SEL_MASK, 0, R_RESOURCE, 0), 0x5555,
        op_tok(S_DCL_INPUT_PS, 3, (2 << 11)), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_INPUT, 1),
        op_tok(S_DCL_INPUT_PS, 3, (2 << 11)), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_INPUT, 2),
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0),
        op_tok(S_DCL_TEMPS, 2, 0), 1,
        op_tok(S_SAMPLE, 9, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZ, R_TEMP, 0),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYXX, R_INPUT, 2),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_RESOURCE, 0),
        *opr_1d(NC_0, SEL_MASK, 0, R_SAMPLER, 0),
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, 0x8, R_TEMP, 0), *imm_f1(1.0),
        op_tok(S_MUL, 7, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_TEMP, 0),
        *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_INPUT, 1),
        op_tok(S_RET, 1, 0),
    ]
    tps = wrap_dxbc([
        ("RDEF", encode_rdef(
            True, [],
            [("tex", 3, 0, 0, 0, 0, 1), ("tex", 2, 5, 4, 0, 0, 1)],
        )),
        ("ISGN", encode_sig([
            ("SV_Position", 0, 1, 3, 0, MASK_XYZW, 0),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, MASK_XYZW),
            ("TEXCOORD", 0, 0, 3, 2, MASK_XY, MASK_XY),
        ])),
        ("OSGN", encode_sig([
            ("SV_Target", 0, 64, 3, 0, MASK_XYZW, 0),
        ])),
        ("SHEX", encode_shex(PS5, tps_body)),
    ])

    # 5. ColoredPixelShader
    cps_body = [
        op_tok(S_DCL_INPUT_PS, 3, (2 << 11)), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_INPUT, 1),
        op_tok(S_DCL_OUTPUT, 3, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0),
        op_tok(S_MOV, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XYZW, R_OUTPUT, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZW, R_INPUT, 1),
        op_tok(S_RET, 1, 0),
    ]
    cps = wrap_dxbc([
        ("RDEF", encode_rdef(True, [], [])),
        ("ISGN", encode_sig([
            ("SV_Position", 0, 1, 3, 0, MASK_XYZW, 0),
            ("COLOR", 0, 0, 3, 1, MASK_XYZW, MASK_XYZW),
        ])),
        ("OSGN", encode_sig([
            ("SV_Target", 0, 64, 3, 0, MASK_XYZW, 0),
        ])),
        ("SHEX", encode_shex(PS5, cps_body)),
    ])

    # 6. DSResolvePixelShader (Texture2DMS<float> 2-sample depth resolve)
    dsr_body = [
        op_tok(S_DCL_RESOURCE, 4, (7 << 11) | (2 << 16)), *opr_1d(NC_0, SEL_MASK, 0, R_RESOURCE, 0), 0x5555,
        op_tok(S_DCL_INPUT_PS_SIV, 4, (4 << 11)), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_INPUT, 0), 1,
        op_tok(S_DCL_OUTPUT, 2, 0), opr_tok(NC_0, SEL_MASK, 0, R_DEPTH, 0),
        op_tok(S_DCL_TEMPS, 2, 0), 1,
        # ftoi r0.xy, v0.xyxx
        op_tok(S_FTOI, 5, 0), *opr_1d(NC_4, SEL_MASK, MASK_XY, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYXX, R_INPUT, 0),
        # ldms r0.z, r0.xyzz, t0.xxxx, l(0)  (r0.zw zero? set r0.z=0 before/don't care, oa_dxbc extracts x,y only)
        op_tok(S_LD_MS, 9, 0), *opr_1d(NC_4, SEL_MASK, 0x4, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZZ, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XXXX, R_RESOURCE, 0), *imm_i1(0),
        # ldms r0.w, r0.xyzz, t0.xxxx, l(1)
        op_tok(S_LD_MS, 9, 0), *opr_1d(NC_4, SEL_MASK, 0x8, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XYZZ, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XXXX, R_RESOURCE, 0), *imm_i1(1),
        # add r0.x, r0.z, r0.w
        op_tok(S_ADD, 7, 0), *opr_1d(NC_4, SEL_MASK, MASK_X, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, 0xAA, R_TEMP, 0), *opr_1d(NC_4, SEL_SWIZZLE, 0xFF, R_TEMP, 0),
        # mul oDepth, r0.x, l(0.5)
        op_tok(S_MUL, 6, 0), opr_tok(NC_0, SEL_MASK, 0, R_DEPTH, 0), *opr_1d(NC_4, SEL_SWIZZLE, SWZ_XXXX, R_TEMP, 0), *imm_f1(0.5),
        op_tok(S_RET, 1, 0),
    ]
    dsr = wrap_dxbc([
        ("RDEF", encode_rdef(
            True, [],
            [("tex", 2, 5, 6, 2, 0, 1)],
        )),
        ("ISGN", encode_sig([
            ("SV_Position", 0, 1, 3, 0, MASK_XYZW, MASK_XY),
        ])),
        ("OSGN", encode_sig([
            ("SV_Depth", 0, 6, 3, 0, MASK_X, 0),
        ])),
        ("SHEX", encode_shex(PS5, dsr_body)),
    ])

    return [
        ("SimpleVertexShader", svs),
        ("SimplePixelShader", sps),
        ("InternalVertexShader", ivs),
        ("TexturedPixelShader", tps),
        ("ColoredPixelShader", cps),
        ("DSResolvePixelShader", dsr),
    ]


def main() -> None:
    shaders = build_all()
    out = REPO / "native/vulkan/ogd_internal_dxbc.h"
    lines = [
        "/* Generated by tools/gen_internal_dxbc.py: precompiled SM5 DXBC blobs for Grim Dawn internal shaders. */",
        "#ifndef OGD_INTERNAL_DXBC_H",
        "#define OGD_INTERNAL_DXBC_H",
        "",
        "#include <stdint.h>",
        "",
    ]
    for name, blob in shaders:
        lines.append(f"static const uint8_t k_dxbc_{name}[{len(blob)}] = {{")
        for i in range(0, len(blob), 16):
            lines.append("    " + ", ".join(f"0x{b:02x}" for b in blob[i : i + 16]) + ",")
        lines.append("};")
        lines.append("")
    lines.append("#endif /* OGD_INTERNAL_DXBC_H */")
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Generated {out} ({len(shaders)} shaders)")


if __name__ == "__main__":
    main()
