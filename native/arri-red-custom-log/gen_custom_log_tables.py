#!/usr/bin/env python3
"""Standalone generator for native ISP frontend tables (custom_log_tables.h):
  - Mode 1: ARRI LogC3 (EI 800) + ARRI Wide Gamut 3 (AWG3, D65)
  - Mode 2: RED Log3G10 (IPP2)  + REDWideGamutRGB (RWG, D65)
  - Mode 3: Panasonic V-Log     + V-Gamut (D65)
  - Mode 4: FUJIFILM F-Log2     + F-Gamut (D65)
  - Mode 5: FUJIFILM F-Log2 C   + F-Gamut C (D65; shares exact 1D curve with Mode 4)

Read-only inputs (supplied via CLI from your local 6.02 A7M4 firmware backup):
  - Stock cpapp-b.bin Row 31 (S-Log3 7 contexts @ 0x00CB3F88..0x00CB4CF0, 7 x 572 B)
  - Stock nflasha6.bin IQ resource 0x02A4000D @ file 0x001A0C00:
      +0x6660: 13 x int32 descending mired_x2048 breakpoints (2000K..20000K)
      +0x66A0: Table 0 (S-Gamut3.Cine, 13 x 6 int16)
      +0x673C: Table 1 (S-Gamut3,      13 x 6 int16)

Self-checks enforced before writing custom_log_tables.h:
  1. Stock S-Log3 7 x 129 = 903 points match analytical curve to <= 1 LSB.
  2. Stock M_SG3Cine(k) * inv(M_SG3(k)) matches theoretical CIE XYZ SG3->SG3.Cine
     across all 13 illuminants to <= 0.0013 max abs element error.
  3. Target AWG3, RWG, V-Gamut, F-Gamut & F-Gamut C Q10 6-parameter matrices preserve
     exact unit row sum (AWB white-point invariant), stay strictly inside BIONZ XR signed
     14-bit Q10 HW clamp [-8192, +8191], and keep max Q10 quantization error < 0.001
     across all 13 illuminants.
  4. Target LogC3, Log3G10, V-Log & F-Log2 572-byte gamma records are strictly non-decreasing
     in [0..122879] (CV 64..1023) with +0x220 == Y[128] and +0x224 == Y[0] across all 7 ISO
     contexts (c0..c6).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

import numpy as np

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
DEFAULT_OUT_H = HERE / "custom_log_tables.h"

CP_BASE = 0x00108000
ROW31_VA = 0x00CB3F88
GAMMA_REC_BYTES = 572
GAMMA_CTXS = 7

IQ_OFF = 0x001A0C00
IQ_BP_OFF = IQ_OFF + 0x6660
IQ_SG3C_OFF = IQ_OFF + 0x66A0
IQ_SG3_OFF = IQ_OFF + 0x673C
MAT_ILLUMS = 13

# 11-segment piecewise-linear X grid from 0..32768 (129 sample points)
SEG_STARTS = (0, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768)
SEG_WIDTHS = (32, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768)

# CIE 1931 xy primaries (D65 white point: x=0.3127, y=0.3290)
D65_XY = (0.3127, 0.3290)
PRIMARIES = {
    "SG3":       ((0.730000, 0.280000), (0.140000, 0.855000), (0.100000, -0.050000)),
    "SG3.Cine":  ((0.766000, 0.275000), (0.225000, 0.800000), (0.089000, -0.087000)),
    "AWG3":      ((0.684000, 0.313000), (0.221000, 0.848000), (0.086100, -0.102000)),
    "RWG":       ((0.780308, 0.304253), (0.121595, 1.493994), (0.095612, -0.084589)),
    "V-Gamut":   ((0.730000, 0.280000), (0.165000, 0.840000), (0.100000, -0.030000)),
    "F-Gamut":   ((0.708000, 0.292000), (0.170000, 0.797000), (0.131000,  0.046000)),
    "F-Gamut C": ((0.734700, 0.265300), (0.026300, 0.973700), (0.117300, -0.022400)),
}


def rgb_to_xyz_matrix(primaries: tuple[tuple[float, float], ...], white_xy: tuple[float, float]) -> np.ndarray:
    """Compute exact 3x3 linear RGB -> CIE XYZ matrix from (R, G, B) and white xy."""
    m = np.zeros((3, 3), dtype=np.float64)
    for col, (x, y) in enumerate(primaries):
        m[0, col] = x / y
        m[1, col] = 1.0
        m[2, col] = (1.0 - x - y) / y
    wx, wy = white_xy
    w = np.array([wx / wy, 1.0, (1.0 - wx - wy) / wy], dtype=np.float64)
    s = np.linalg.solve(m, w)
    return m * s[np.newaxis, :]


def gamut_transform(src_name: str, dst_name: str) -> np.ndarray:
    """Compute exact 3x3 linear RGB src -> dst matrix via CIE XYZ (D65)."""
    m_src = rgb_to_xyz_matrix(PRIMARIES[src_name], D65_XY)
    m_dst = rgb_to_xyz_matrix(PRIMARIES[dst_name], D65_XY)
    t = np.linalg.solve(m_dst, m_src)
    row_sums = t.sum(axis=1)
    assert np.max(np.abs(row_sums - 1.0)) < 1e-12, (src_name, dst_name, row_sums)
    return t


def unpack_sony_mat6(params: tuple[int, ...], diag: float = 1024.0) -> np.ndarray:
    """Expand Sony 6-param (p,q,r,s,t,u) Q10 matrix (exact 0x006A4E22 formula)."""
    p, q, r, s, t, u = params
    return np.array([
        [diag + p + q, -p, -q],
        [-r, diag + r + s, -s],
        [-t, -u, diag + t + u],
    ], dtype=np.float64) / 1024.0


def pack_sony_mat6(m: np.ndarray) -> tuple[int, int, int, int, int, int]:
    """Quantize unit-row-sum 3x3 matrix into Sony 6-param Q10 (p,q,r,s,t,u) int16."""
    assert np.max(np.abs(m.sum(axis=1) - 1.0)) < 1e-9, m.sum(axis=1)
    p = int(round(-m[0, 1] * 1024.0))
    q = int(round(-m[0, 2] * 1024.0))
    r = int(round(-m[1, 0] * 1024.0))
    s = int(round(-m[1, 2] * 1024.0))
    t = int(round(-m[2, 0] * 1024.0))
    u = int(round(-m[2, 1] * 1024.0))
    vals = (p, q, r, s, t, u)
    for v in vals:
        assert -32768 <= v <= 32767, vals
    for d_val in (1024 + p + q, 1024 + r + s, 1024 + t + u):
        assert -32768 <= d_val <= 32767, (vals, d_val)
    return vals


def slog3_norm(x: float) -> float:
    if x >= 0.01125:
        return (420.0 + math.log10((x + 0.01) / (0.18 + 0.01)) * 261.5) / 1023.0
    return (95.0 + (x * (171.2102946929 - 95.0) / 0.01125)) / 1023.0


def logc3_ei800_norm(x: float) -> float:
    """Official ARRI Alexa LogC3 (EI 800) normalized transfer function."""
    cut = 0.010591
    a = 5.555556
    b = 0.052272
    c = 0.247190
    d = 0.385537
    e = 5.367655
    f = 0.092809
    if x > cut:
        return c * math.log10(a * x + b) + d
    return e * x + f


def log3g10_norm(x: float) -> float:
    """Official RED IPP2 Log3G10 normalized transfer function."""
    a = 0.224282
    b = 155.975327
    c = 0.01
    g = 15.1927
    xp = x + c
    if xp < 0.0:
        return xp * g
    return a * math.log10(xp * b + 1.0)


def vlog_norm(x: float) -> float:
    """Official Panasonic V-Log (V1.0) normalized transfer function."""
    cut1 = 0.01
    b = 0.00873
    c = 0.241514
    d = 0.598206
    if x >= cut1:
        return c * math.log10(x + b) + d
    return 5.6 * x + 0.125


def flog2_norm(x: float) -> float:
    """Official FUJIFILM F-Log2 / F-Log2 C normalized transfer function (shared by Modes 4 & 5)."""
    a = 5.555556
    b = 0.064829
    c = 0.245281
    d = 0.384316
    e = 8.799461
    f = 0.092864
    cut1 = 0.000889
    if x >= cut1:
        return c * math.log10(a * x + b) + d
    return e * x + f


def build_x_grid(divs: list[int]) -> list[float]:
    xs = [0.0]
    for s in range(11):
        n = 1 << divs[s]
        step = SEG_WIDTHS[s] / n
        for k in range(1, n + 1):
            xs.append(SEG_STARTS[s] + k * step)
    assert len(xs) == 129 and xs[0] == 0.0 and xs[-1] == 32768.0
    return xs


def generate(cp_path: Path, nf6_path: Path, out_header: Path = DEFAULT_OUT_H) -> dict:
    cp_raw = cp_path.read_bytes()
    nf6_raw = nf6_path.read_bytes()

    # 1. Self-check stock S-Log3 Row 31 (7 contexts x 129 points = 903 points)
    stock_recs = []
    slog3_max_err = 0
    for ctx in range(GAMMA_CTXS):
        off = (ROW31_VA - CP_BASE) + ctx * GAMMA_REC_BYTES
        rec = cp_raw[off:off + GAMMA_REC_BYTES]
        stock_recs.append(rec)
        ys = struct.unpack_from("<129I", rec, 0)
        divs = list(rec[0x204:0x210])
        xs = build_x_grid(divs)
        x18 = 496.0 * (2.0 ** ((6 - ctx) / 3.0))
        for i in range(129):
            x = 0.18 * (xs[i] / x18)
            y_pred = round(slog3_norm(x) * 131071.0 - 8192.0)
            slog3_max_err = max(slog3_max_err, abs(ys[i] - y_pred))
        m220, m224 = struct.unpack_from("<II", rec, 0x220)
        assert m220 == ys[128] and m224 == ys[0], (ctx, m220, ys[128], m224, ys[0])
    assert slog3_max_err <= 1, f"Stock S-Log3 self-check failed: max_err={slog3_max_err}"

    # 2. Build custom 7-context 572 B gamma records for LogC3, Log3G10, V-Log & F-Log2 (shared by F-Log2 C)
    gamma_tables: list[list[bytes]] = []
    gamma_stats: dict[str, dict] = {}
    gamma_specs = (
        ("ARRI_LogC3_EI800", logc3_ei800_norm),
        ("RED_Log3G10_IPP2", log3g10_norm),
        ("Panasonic_VLog",   vlog_norm),
        ("FUJIFILM_FLog2",   flog2_norm),
    )
    for label, fn in gamma_specs:
        ctx_recs: list[bytes] = []
        ctx_summary = []
        for ctx in range(GAMMA_CTXS):
            base_rec = stock_recs[ctx]
            divs = list(base_rec[0x204:0x210])
            xs = build_x_grid(divs)
            x18 = 496.0 * (2.0 ** ((6 - ctx) / 3.0))
            ys = []
            for i in range(129):
                x = 0.18 * (xs[i] / x18)
                y = int(round(fn(x) * 131071.0 - 8192.0))
                assert 0 <= y <= 122879, (label, ctx, i, y)
                if ys:
                    assert y >= ys[-1], f"Non-monotonic {label} ctx={ctx} i={i}: {ys[-1]} -> {y}"
                ys.append(y)
            rec = bytearray(base_rec)
            struct.pack_into("<129I", rec, 0, *ys)
            struct.pack_into("<II", rec, 0x220, ys[128], ys[0])
            assert len(rec) == GAMMA_REC_BYTES
            ctx_recs.append(bytes(rec))
            y18 = int(round(fn(0.18) * 131071.0 - 8192.0))
            ctx_summary.append(dict(ctx=ctx, y0=ys[0], y18_ref=y18, y128=ys[128]))
        gamma_tables.append(ctx_recs)
        gamma_stats[label] = dict(contexts=ctx_summary)

    # 3. Self-check stock SG3 -> SG3.Cine CIE XYZ transform across all 13 illuminants
    bps = struct.unpack_from("<13i", nf6_raw, IQ_BP_OFF)
    assert bps == (1024000, 819200, 638976, 583680, 512000, 475136, 409600, 370688, 313344, 290816, 219136, 145408, 102400), bps
    sg3c_raw = [struct.unpack_from("<6h", nf6_raw, IQ_SG3C_OFF + 12 * i) for i in range(MAT_ILLUMS)]
    sg3_raw = [struct.unpack_from("<6h", nf6_raw, IQ_SG3_OFF + 12 * i) for i in range(MAT_ILLUMS)]

    t_sg3_to_sg3c = gamut_transform("SG3", "SG3.Cine")
    sg3_to_sg3c_max_err = 0.0
    for k in range(MAT_ILLUMS):
        m_sg3 = unpack_sony_mat6(sg3_raw[k])
        m_sg3c = unpack_sony_mat6(sg3c_raw[k])
        t_emp = m_sg3c @ np.linalg.inv(m_sg3)
        err = float(np.max(np.abs(t_emp - t_sg3_to_sg3c)))
        sg3_to_sg3c_max_err = max(sg3_to_sg3c_max_err, err)
    assert sg3_to_sg3c_max_err <= 0.0013, f"Stock SG3->SG3.Cine CIE XYZ check failed: {sg3_to_sg3c_max_err}"

    # 4. Compute exact 13-illuminant Sony Q10 6-param matrices for AWG3, RWG, V-Gamut, F-Gamut, F-Gamut C
    mat_targets = ("AWG3", "RWG", "V-Gamut", "F-Gamut", "F-Gamut C")
    mat_tables: list[list[tuple[int, int, int, int, int, int]]] = []
    mat_stats: dict[str, dict] = {}
    for target in mat_targets:
        t = gamut_transform("SG3", target)
        rows = []
        max_q10_err = 0.0
        min_elem = 8191
        max_elem = -8192
        for k in range(MAT_ILLUMS):
            m_sg3 = unpack_sony_mat6(sg3_raw[k])
            m_tgt = t @ m_sg3
            p6 = pack_sony_mat6(m_tgt)
            p, q, r, s, tt, u = p6
            elems = (1024 + p + q, -p, -q, -r, 1024 + r + s, -s, -tt, -u, 1024 + tt + u)
            for e in elems:
                assert -8192 <= e <= 8191, f"{target} k={k} Q10 elem {e} exceeds BIONZ XR signed 14-bit clamp!"
            min_elem = min(min_elem, min(elems))
            max_elem = max(max_elem, max(elems))
            m_q10 = unpack_sony_mat6(p6)
            assert np.max(np.abs(m_q10.sum(axis=1) - 1.0)) < 1e-12
            err = float(np.max(np.abs(m_q10 - m_tgt)))
            max_q10_err = max(max_q10_err, err)
            rows.append(p6)
        assert max_q10_err < 0.001, (target, max_q10_err)
        mat_tables.append(rows)
        mat_stats[target] = dict(
            max_q10_err=round(max_q10_err, 6),
            min_q10_elem=min_elem,
            max_q10_elem=max_elem,
            d65_idx7_params=list(rows[7]),
            d65_idx8_params=list(rows[8]),
        )

    # 5. Emit custom_log_tables.h (pure const RO data in .rodata -> .cp_ext_stream RX)
    lines = [
        "/* AUTO-GENERATED by gen_custom_log_tables.py — DO NOT EDIT MANUALLY.",
        f" * Stock S-Log3 903-point self-check max_abs_err = {slog3_max_err} LSB.",
        f" * Stock SG3->SG3.Cine 13-illuminant CIE XYZ self-check max_abs_err = {sg3_to_sg3c_max_err:.6f}.",
        f" * Max Q10 err: AWG3={mat_stats['AWG3']['max_q10_err']:.6f}, "
        f"RWG={mat_stats['RWG']['max_q10_err']:.6f}, "
        f"V-Gamut={mat_stats['V-Gamut']['max_q10_err']:.6f}, "
        f"F-Gamut={mat_stats['F-Gamut']['max_q10_err']:.6f}, "
        f"F-Gamut C={mat_stats['F-Gamut C']['max_q10_err']:.6f}.",
        " */",
        "#ifndef CUSTOM_LOG_TABLES_H",
        "#define CUSTOM_LOG_TABLES_H",
        "",
        "#include <stdint.h>",
        "",
        "#define CUSTOM_LOG_MODE_ARRI_LOGC3      1u",
        "#define CUSTOM_LOG_MODE_RED_LOG3G10     2u",
        "#define CUSTOM_LOG_MODE_PANASONIC_VLOG  3u",
        "#define CUSTOM_LOG_MODE_FUJI_FLOG2      4u",
        "#define CUSTOM_LOG_MODE_FUJI_FLOG2C     5u",
        "#define CUSTOM_LOG_MODE_MAX             5u",
        "#define CUSTOM_LOG_GAMMA_PROFILES       4u",
        "#define CUSTOM_LOG_MAT_PROFILES         5u",
        "#define CUSTOM_LOG_GAMMA_CTXS           7u",
        "#define CUSTOM_LOG_GAMMA_REC_BYTES      572u",
        "#define CUSTOM_LOG_MAT_ILLUMS           13u",
        "",
        "/* [0]=ARRI LogC3 (EI 800), [1]=RED Log3G10 (IPP2), [2]=Panasonic V-Log, [3]=FUJIFILM F-Log2 (shared by Mode 4 & 5);",
        " * 4 profiles x 7 ISO contexts x 572 B = 16016 B. */",
        "static const uint8_t k_custom_log_gamma[CUSTOM_LOG_GAMMA_PROFILES][7][572] __attribute__((aligned(4))) = {",
    ]
    mode_names = (
        "ARRI LogC3 (EI 800)",
        "RED Log3G10 (IPP2)",
        "Panasonic V-Log",
        "FUJIFILM F-Log2 / F-Log2 C (shared)",
    )
    for m_idx, ctx_recs in enumerate(gamma_tables):
        lines.append(f"    {{ /* gamma[{m_idx}]: {mode_names[m_idx]} */")
        for ctx, rec in enumerate(ctx_recs):
            y0 = struct.unpack_from("<I", rec, 0)[0]
            y128 = struct.unpack_from("<I", rec, 128 * 4)[0]
            lines.append(f"        {{ /* ctx {ctx}: Y[0]={y0}, Y[128]={y128} */")
            for off in range(0, len(rec), 16):
                chunk = ", ".join(f"0x{b:02X}u" for b in rec[off:off + 16])
                lines.append(f"            {chunk},")
            lines.append("        },")
        lines.append("    },")
    lines.append("};")
    lines.append("")
    lines.append("/* [0]=AWG3, [1]=RWG, [2]=V-Gamut, [3]=F-Gamut, [4]=F-Gamut C (all D65); 5 x 13 x 6 int16 = 780 B. */")
    lines.append("static const int16_t k_custom_log_matrix[CUSTOM_LOG_MAT_PROFILES][13][6] __attribute__((aligned(4))) = {")
    mat_names = (
        "AWG3 (D65)",
        "REDWideGamutRGB (D65)",
        "V-Gamut (D65)",
        "F-Gamut (D65)",
        "F-Gamut C (D65)",
    )
    for m_idx, rows in enumerate(mat_tables):
        lines.append(f"    {{ /* mode {m_idx + 1}: {mat_names[m_idx]} */")
        for k, p6 in enumerate(rows):
            kelvin = 2048000000.0 / bps[k]
            vals_str = ", ".join(f"{v:6d}" for v in p6)
            lines.append(f"        {{ {vals_str} }}, /* idx {k:2d}: bp={bps[k]:7d} (~{kelvin:7.1f} K) */")
        lines.append("    },")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* CUSTOM_LOG_TABLES_H */")
    lines.append("")

    out_header.parent.mkdir(parents=True, exist_ok=True)
    out_header.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    out_sha = hashlib.sha256(out_header.read_bytes()).hexdigest()

    return dict(
        out_header=str(out_header),
        out_header_sha256=out_sha,
        cp_input_sha256=hashlib.sha256(cp_raw).hexdigest(),
        nf6_input_sha256=hashlib.sha256(nf6_raw).hexdigest(),
        slog3_903pt_max_abs_err_lsb=slog3_max_err,
        sg3_to_sg3c_13illum_max_abs_err=round(sg3_to_sg3c_max_err, 6),
        gamma_stats=gamma_stats,
        matrix_stats=mat_stats,
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Regenerate custom_log_tables.h (ARRI LogC3, RED Log3G10, Panasonic V-Log, FUJIFILM F-Log2 & F-Log2 C) from stock 6.02 cpapp-b.bin & nflasha6.bin."
    )
    ap.add_argument("--input-cp", required=True, type=Path, help="Path to local stock 6.02 cpapp-b.bin")
    ap.add_argument("--input-nflasha6", required=True, type=Path, help="Path to local stock 6.02 nflasha6.bin")
    ap.add_argument("--output", type=Path, default=DEFAULT_OUT_H, help="Output header path (default: custom_log_tables.h)")
    ap.add_argument("--report", type=Path, help="Optional JSON report path")
    args = ap.parse_args(argv)

    stats = generate(args.input_cp, args.input_nflasha6, args.output)
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(stats, indent=2) + "\n", encoding="utf-8")
    print("GENERATED", stats["out_header"], f"sha256={stats['out_header_sha256']}")
    print(f"  S-Log3 903-pt self-check max_abs_err = {stats['slog3_903pt_max_abs_err_lsb']} LSB")
    print(f"  SG3->SG3.Cine 13-illum CIE XYZ max_abs_err = {stats['sg3_to_sg3c_13illum_max_abs_err']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
