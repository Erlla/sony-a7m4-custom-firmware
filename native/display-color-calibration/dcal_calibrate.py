#!/usr/bin/env python3
"""Stage 1/2 Display Color Calibration CLI & Profile Builder for Sony ILCE-7M4 (Mainline 6.05+).

Builds CRC32-verified 712-byte 'DCL2' dcal.bin calibration files (for SD card auto-import at
PRIVATE/DCAL/dcal.bin OR live SSH upload/persistence to /setting/dcal.bin), imports ArgyllCMS /
DisplayCAL .cal & .icc profiles, fits D65 sRGB 3x3 MTX2 from measured panel xy chromaticities,
and controls live bypass (A/B compare & colorimeter measurement mode).

Hardware-verified (Stage 0) VPH P1 semantics:
  - Post-Blend (OSD + image calibrated uniformly), immediate effect (no extra latch).
  - RGB Gain (0xF42A7328): hardware BGR ([23:16]=B, [15:8]=G, [7:0]=R); CP takes RGB Q8 (256=1.0).
  - MTX2 (0xF42A7300..7310): RGB row-major 3x3 Q9 signed 11-bit (512=1.0).
  - Gamma SRAM (0x7400=R, 0x7480=G, 0x7C00=B): 49x3 11-bit (0..2047; i=40 is 1024=100% white, i=48 is 1280=125%).
"""
from __future__ import annotations

import argparse
import base64
import json
import math
import struct
import sys
import zlib
from pathlib import Path


DCAL_FILE_MAGIC = 0x324C4344  # 'DCL2'
DCAL_FILE_VERSION = 1
DCAL_FILE_SIZE = 712

DCAL_OP_SET_FLAGS = 10
DCAL_OP_SET_GAIN = 11
DCAL_OP_SET_MTX2 = 12
DCAL_OP_SET_GAMMA_PAIR = 13
DCAL_OP_COMMIT = 14
DCAL_OP_GET_STATUS = 15
DCAL_OP_RESET_PROFILE = 16

DCAL_AP_RELOAD_SETTING = 0x100
DCAL_AP_SAVE_TMP_SETTING = 0x101
DCAL_AP_DELETE_SETTING = 0x102
DCAL_AP_GET_STATE = 0x103
DCAL_AP_SET_BYPASS = 0x104

DCAL_F_ENABLE = 1 << 0
DCAL_F_MTX2 = 1 << 1
DCAL_F_GAMMA_DIRECT = 1 << 2
DCAL_F_GAMMA_SCALE = 1 << 3
DCAL_F_GAIN = 1 << 4
DCAL_F_BYPASS = 1 << 5

DCAL_STATUS_OK = 0xDC00F000


def default_profile(name: str = "stock") -> dict:
    return dict(
        flags=0,
        gain_q8=[256, 256, 256],
        mtx2=[512, 0, 0, 0, 512, 0, 0, 0, 512],
        gamma=[[1024] * 49 for _ in range(3)],
        name=name[:15],
    )


def pack_profile(p: dict) -> bytes:
    gain = [max(1, min(512, int(round(x)))) for x in p["gain_q8"]]
    mtx = [max(-1024, min(1023, int(round(x)))) for x in p["mtx2"]]
    gam_flat: list[int] = []
    for c in range(3):
        row = p["gamma"][c]
        assert len(row) == 49
        gam_flat.extend(max(0, min(2047, int(round(v)))) for v in row)
    name_b = p.get("name", "cal").encode("ascii", "ignore")[:15].ljust(16, b"\x00")
    out = struct.pack("<I3H9h147HH16s", p["flags"] & 0x3F, *gain, *mtx, *gam_flat, 0, name_b)
    assert len(out) == 340
    return out


def pack_dcal_file(lcd: dict, evf: dict, master_enable: int = 1) -> bytes:
    body = struct.pack("<4I", 1 if master_enable else 0, 0, 0, 0) + pack_profile(lcd) + pack_profile(evf)
    assert len(body) == DCAL_FILE_SIZE - 16
    crc = zlib.crc32(body) & 0xFFFFFFFF
    hdr = struct.pack("<4I", DCAL_FILE_MAGIC, DCAL_FILE_VERSION, DCAL_FILE_SIZE, crc)
    raw = hdr + body
    assert len(raw) == DCAL_FILE_SIZE
    return raw


def unpack_dcal_file(raw: bytes) -> dict:
    if len(raw) != DCAL_FILE_SIZE:
        raise ValueError(f"Expected {DCAL_FILE_SIZE} bytes, got {len(raw)}")
    magic, ver, sz, crc = struct.unpack_from("<4I", raw, 0)
    if magic != DCAL_FILE_MAGIC or ver != DCAL_FILE_VERSION or sz != DCAL_FILE_SIZE:
        raise ValueError(f"Bad header: magic={magic:#x} ver={ver} sz={sz}")
    calc = zlib.crc32(raw[16:]) & 0xFFFFFFFF
    if calc != crc:
        raise ValueError(f"CRC32 mismatch: file={crc:#010x} calc={calc:#010x}")
    master_en = struct.unpack_from("<I", raw, 16)[0]

    def _dec(off: int) -> dict:
        u = struct.unpack_from("<I3H9h147HH16s", raw, off)
        flags = u[0]
        gain = list(u[1:4])
        mtx = list(u[4:13])
        gam = [list(u[13 + c * 49:13 + (c + 1) * 49]) for c in range(3)]
        name = u[-1].split(b"\x00", 1)[0].decode("ascii", "replace")
        return dict(flags=flags, gain_q8=gain, mtx2=mtx, gamma=gam, name=name)

    return dict(master_enable=master_en, lcd=_dec(32), evf=_dec(372), crc32=f"0x{crc:08X}")


def _interp_1d(xs: list[float], ys: list[float], x: float) -> float:
    if x <= xs[0]:
        return ys[0]
    if x >= xs[-1]:
        return ys[-1]
    lo, hi = 0, len(xs) - 1
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if xs[mid] <= x:
            lo = mid
        else:
            hi = mid
    t = (x - xs[lo]) / (xs[hi] - xs[lo]) if xs[hi] > xs[lo] else 0.0
    return ys[lo] + t * (ys[hi] - ys[lo])


def parse_argyll_cal(path: Path) -> list[list[int]]:
    """Parse ArgyllCMS / DisplayCAL .cal (RGB_I, RGB_R, RGB_G, RGB_B) -> 49x3 11-bit direct LUT."""
    lines = path.read_text("utf-8", "replace").splitlines()
    in_data = False
    xs: list[float] = []
    rs: list[float] = []
    gs: list[float] = []
    bs: list[float] = []
    for ln in lines:
        s = ln.strip()
        if s == "BEGIN_DATA":
            in_data = True
            continue
        if s == "END_DATA":
            break
        if in_data and s and not s.startswith("#"):
            parts = s.split()
            if len(parts) >= 4:
                xs.append(float(parts[0]))
                rs.append(float(parts[1]))
                gs.append(float(parts[2]))
                bs.append(float(parts[3]))
    if len(xs) < 2:
        raise ValueError(f"No valid calibration rows in {path}")
    # Sony VPH P1 49-pt hardware knot grid (verified in CP 0x00AB2172):
    #   i =  0..16 -> X[i] = i * 16              (0.00..0.25, step 16/1024)
    #   i = 16..40 -> X[i] = 256 + (i - 16) * 32 (0.25..1.00, step 32/1024; i=40 -> 1024)
    #   i = 41..48 -> X[i] = 1024 + (i - 40) * 32 (super-white 1.00..1.25 up to 1280)
    out = [[], [], []]
    for i in range(49):
        if i <= 40:
            x_hw = (i * 16) if i <= 16 else (256 + (i - 16) * 32)
            u = x_hw / 1024.0
            for c, arr in enumerate((rs, gs, bs)):
                val = _interp_1d(xs, arr, u) * 1024.0
                out[c].append(max(0, min(2047, int(round(val)))))
        else:
            # Smoothly extend super-white preserving channel slope at white (i=40)
            ext = (i - 40) * 32.0
            for c, arr in enumerate((rs, gs, bs)):
                w100 = arr[-1] * 1024.0
                out[c].append(max(0, min(2047, int(round(w100 + ext * arr[-1])))))
    return out


def _mat3_inv(m: list[list[float]]) -> list[list[float]]:
    a, b, c = m[0]
    d, e, f = m[1]
    g, h, i = m[2]
    det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g)
    if abs(det) < 1e-12:
        raise ValueError("Singular 3x3 matrix")
    inv_det = 1.0 / det
    return [
        [(e * i - f * h) * inv_det, (c * h - b * i) * inv_det, (b * f - c * e) * inv_det],
        [(f * g - d * i) * inv_det, (a * i - c * g) * inv_det, (c * d - a * f) * inv_det],
        [(d * h - e * g) * inv_det, (b * g - a * h) * inv_det, (a * e - b * d) * inv_det],
    ]


def _mat3_mul(a: list[list[float]], b: list[list[float]]) -> list[list[float]]:
    return [
        [sum(a[r][k] * b[k][c] for k in range(3)) for c in range(3)]
        for r in range(3)
    ]


def fit_srgb_d65_mtx2(rx: float, ry: float, gx: float, gy: float, bx: float, by: float,
                      wx: float, wy: float) -> tuple[list[int], list[int]]:
    """Compute 3x3 sRGB/D65 gamut correction matrix (Q9, 512=1.0) + white-point gain (Q8, 256=1.0)
    from measured uncalibrated panel chromaticities (Rx,Ry,Gx,Gy,Bx,By,Wx,Wy)."""
    # Standard sRGB D65 RGB -> XYZ matrix
    M_srgb = [
        [0.4124564, 0.3575761, 0.1804375],
        [0.2126729, 0.7151522, 0.0721750],
        [0.0193339, 0.1191920, 0.9503041],
    ]
    # Measured panel primary matrix normalized to measured white (Y=1.0)
    P = [
        [rx / ry, gx / gy, bx / by],
        [1.0, 1.0, 1.0],
        [(1.0 - rx - ry) / ry, (1.0 - gx - gy) / gy, (1.0 - bx - by) / by],
    ]
    W_meas = [wx / wy, 1.0, (1.0 - wx - wy) / wy]
    P_inv = _mat3_inv(P)
    S = [sum(P_inv[r][k] * W_meas[k] for k in range(3)) for r in range(3)]
    M_panel = [[P[r][c] * S[c] for c in range(3)] for r in range(3)]
    # Total linear RGB_panel = inv(M_panel) * M_srgb * RGB_srgb
    M_corr = _mat3_mul(_mat3_inv(M_panel), M_srgb)
    # Factor out max row sum so white never clips > 1.0 (normalize peak channel to 1.0)
    row_sums = [sum(row) for row in M_corr]
    peak = max(row_sums)
    M_norm = [[v / peak for v in row] for row in M_corr]
    mtx_q9 = [max(-1024, min(1023, int(round(M_norm[r][c] * 512.0)))) for r in range(3) for c in range(3)]
    # Also report separate white-point gain if user wants gain-only white balance
    gain_q8 = [max(1, min(512, int(round((row_sums[c] / peak) * 256.0)))) for c in range(3)]
    return mtx_q9, gain_q8


def make_gamma_scale_curve(gamma_exp: float) -> list[list[int]]:
    """Generate a Q10 (1024=1.0) multiplicative curve applying (u ** (gamma_exp - 1.0))
    sampled on Sony's verified VPH P1 16/32 hardware knot grid."""
    row: list[int] = []
    for i in range(49):
        if i == 0:
            row.append(1024)
        elif i <= 40:
            x_hw = (i * 16) if i <= 16 else (256 + (i - 16) * 32)
            u = x_hw / 1024.0
            sc = (u ** (gamma_exp - 1.0)) * 1024.0
            row.append(max(64, min(2047, int(round(sc)))))
        else:
            row.append(1024)
    return [list(row), list(row), list(row)]


def parse_vec(s: str, n: int) -> list[float]:
    vals = [float(x.strip()) for x in s.split(",")]
    if len(vals) != n:
        raise ValueError(f"Expected {n} comma-separated numbers, got {len(vals)}")
    return vals


def push_file_over_ssh(cli, raw: bytes, persist: bool) -> dict:
    doc = unpack_dcal_file(raw)
    if persist:
        b32 = base64.b32encode(raw).decode("ascii")
        script = (
            f"echo -n '{b32}' | /bin/busybox base32 -d > /tmp_wbshd/dcal_save.bin.tmp || exit 21\n"
            "/bin/busybox mv /tmp_wbshd/dcal_save.bin.tmp /tmp_wbshd/dcal_save.bin || exit 22\n"
        )
        cli._ssh_script(script)
        rc = cli.batch([(DCAL_AP_SAVE_TMP_SETTING, 0)])[0]
        if rc != DCAL_STATUS_OK:
            raise RuntimeError(f"DCAL_AP_SAVE_TMP_SETTING failed: {rc:#x}")
        return dict(mode="persisted_/setting/dcal.bin", status=hex(rc), crc32=doc["crc32"])

    # Non-persistent live RAM preview push to CP
    def _push_slot(disp: int, prof: dict):
        slot = 1 if disp == 2 else 0
        eff = prof["flags"] if doc["master_enable"] else 0
        ops: list[tuple[int, int]] = []
        for c in range(3):
            ops.append((DCAL_OP_SET_GAIN, (disp << 24) | (c << 16) | (prof["gain_q8"][c] & 0xFFFF)))
        for idx in range(9):
            ops.append((DCAL_OP_SET_MTX2, (disp << 24) | (idx << 16) | (prof["mtx2"][idx] & 0xFFFF)))
        if eff & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE):
            for c in range(3):
                for i in range(0, 49, 2):
                    v0 = prof["gamma"][c][i] & 0x7FF
                    v1 = (prof["gamma"][c][i + 1] & 0x7FF) if (i + 1 < 49) else 0
                    arg = (slot << 30) | (c << 28) | (i << 22) | (v0 << 11) | v1
                    ops.append((DCAL_OP_SET_GAMMA_PAIR, arg))
        ops.append((DCAL_OP_SET_FLAGS, (disp << 24) | (eff & 0x3F)))
        for k in range(0, len(ops), 64):
            res = cli.batch(ops[k:k + 64])
            if any(r != DCAL_STATUS_OK for r in res):
                raise RuntimeError(f"CP upload error: {[hex(x) for x in res]}")

    _push_slot(0, doc["lcd"])
    _push_slot(2, doc["evf"])
    rc = cli.batch([(DCAL_OP_COMMIT, 3)])[0]
    if rc != DCAL_STATUS_OK:
        raise RuntimeError(f"CP COMMIT failed: {rc:#x}")
    return dict(mode="live_ram_preview_only", status=hex(rc), crc32=doc["crc32"])


def cmd_status(cli, decode_live_mmio):
    s0, s1, s2, ap_st = cli.batch([
        (DCAL_OP_GET_STATUS, 0),
        (DCAL_OP_GET_STATUS, 1),
        (DCAL_OP_GET_STATUS, 2),
        (DCAL_AP_GET_STATE, 0),
    ])
    mmio = decode_live_mmio(cli)
    out = dict(
        active_display="EVF (L=2)" if ((s0 >> 28) == 2) else "LCD (L=0)",
        lcd_flags=f"0x{(s0 >> 8) & 0xFF:02X}",
        evf_flags=f"0x{(s0 >> 16) & 0xFF:02X}",
        cp_hook_hits=dict(gain=(s1 >> 20) & 0x3FF, mtx2=(s1 >> 10) & 0x3FF, gamma=s1 & 0x3FF),
        cp_live_applies=s2,
        ap_state=dict(
            setting_loaded=bool(ap_st & (1 << 31)),
            boot_init_done=bool(ap_st & (1 << 30)),
            sd_imports=(ap_st >> 16) & 0x3F,
            sd_resets=(ap_st >> 8) & 0x3F,
            cp_pushes=ap_st & 0xFF,
        ),
        live_mmio_summary=dict(
            rgb_gain_bgr_hw=[mmio["rgb_gain_ch0_23_16"], mmio["rgb_gain_ch1_15_8"], mmio["rgb_gain_ch2_7_0"]],
            rgb_gain_rgb_logical=[mmio["rgb_gain_ch2_7_0"], mmio["rgb_gain_ch1_15_8"], mmio["rgb_gain_ch0_23_16"]],
            mtx2_s11=mmio["mtx2_s11"],
            gamma_mid24_rgb=[mmio["gamma_sram_7400"][24], mmio["gamma_sram_7480"][24], mmio["gamma_sram_7c00"][24]],
        ),
    )
    print(json.dumps(out, indent=2, ensure_ascii=False))


def main():
    p = argparse.ArgumentParser(description="A7M4 Stage 1/2 Display Color Calibration CLI")
    sub = p.add_subparsers(dest="cmd", required=True)

    def add_ssh(sp):
        sp.add_argument("--host", required=True)
        sp.add_argument("--port", type=int, default=22)
        sp.add_argument("--user", default="service")
        sp.add_argument("--key", default=None)

    sp_st = sub.add_parser("status", help="Inspect live CP/AP calibration state & VPH registers")
    add_ssh(sp_st)

    sp_b = sub.add_parser("build", help="Build CRC32-verified dcal.bin for SD card or SSH upload")
    sp_b.add_argument("--out", type=Path, required=True)
    sp_b.add_argument("--disable", action="store_true", help="Write master_enable=0")
    for prefix in ("lcd", "evf"):
        sp_b.add_argument(f"--{prefix}-name", default=f"{prefix}_cal")
        sp_b.add_argument(f"--{prefix}-gain", help="R,G,B float multipliers (e.g. 1.0,1.0,0.94)")
        sp_b.add_argument(f"--{prefix}-mtx2", help="9 comma-separated floats for 3x3 RGB matrix")
        sp_b.add_argument(f"--{prefix}-cal", type=Path, help="ArgyllCMS / DisplayCAL .cal file (1D LUT)")
        sp_b.add_argument(f"--{prefix}-gamma-exp", type=float, help="Gamma scale exponent adjustment (e.g. 1.05)")
        sp_b.add_argument(f"--{prefix}-gam-mode", choices=("scale", "direct"), default="scale")

    sp_fit = sub.add_parser("fit-xyz", help="Fit sRGB D65 3x3 MTX2 from measured xy chromaticities")
    sp_fit.add_argument("--disp", choices=("lcd", "evf"), default="lcd")
    sp_fit.add_argument("--red", required=True, help="Measured red x,y")
    sp_fit.add_argument("--green", required=True, help="Measured green x,y")
    sp_fit.add_argument("--blue", required=True, help="Measured blue x,y")
    sp_fit.add_argument("--white", required=True, help="Measured white x,y")
    sp_fit.add_argument("--cal", type=Path, help="Optional DisplayCAL .cal 1D LUT to include")
    sp_fit.add_argument("--out", type=Path, required=True)

    sp_app = sub.add_parser("apply", help="Push dcal.bin to camera over SSH (live preview or --persist)")
    add_ssh(sp_app)
    sp_app.add_argument("--file", type=Path, required=True)
    sp_app.add_argument("--persist", action="store_true", help="Save atomically to /setting/dcal.bin")

    sp_byp = sub.add_parser("bypass", help="Toggle raw hardware bypass for A/B compare or measurement")
    add_ssh(sp_byp)
    sp_byp.add_argument("state", choices=("on", "off"))

    sp_rst = sub.add_parser("reset", help="Delete /setting/dcal.bin and restore 100% factory color")
    add_ssh(sp_rst)

    sp_ins = sub.add_parser("inspect", help="Decode and validate a local dcal.bin file")
    sp_ins.add_argument("file", type=Path)

    args = p.parse_args()

    if args.cmd == "inspect":
        doc = unpack_dcal_file(args.file.read_bytes())
        print(json.dumps(dict(
            master_enable=doc["master_enable"], crc32=doc["crc32"],
            lcd=dict(name=doc["lcd"]["name"], flags=hex(doc["lcd"]["flags"]), gain_q8=doc["lcd"]["gain_q8"],
                     mtx2=doc["lcd"]["mtx2"], g24=[doc["lcd"]["gamma"][c][24] for c in range(3)]),
            evf=dict(name=doc["evf"]["name"], flags=hex(doc["evf"]["flags"]), gain_q8=doc["evf"]["gain_q8"],
                     mtx2=doc["evf"]["mtx2"], g24=[doc["evf"]["gamma"][c][24] for c in range(3)]),
        ), indent=2, ensure_ascii=False))
        return

    if args.cmd == "build":
        profs = {}
        for prefix in ("lcd", "evf"):
            pr = default_profile(getattr(args, f"{prefix}_name"))
            flags = 0
            g_str = getattr(args, f"{prefix}_gain")
            if g_str:
                r, g, b = parse_vec(g_str, 3)
                pr["gain_q8"] = [int(round(r * 256.0)), int(round(g * 256.0)), int(round(b * 256.0))]
                flags |= DCAL_F_ENABLE | DCAL_F_GAIN
            m_str = getattr(args, f"{prefix}_mtx2")
            if m_str:
                m = parse_vec(m_str, 9)
                pr["mtx2"] = [int(round(x * 512.0)) for x in m]
                flags |= DCAL_F_ENABLE | DCAL_F_MTX2
            cal_p = getattr(args, f"{prefix}_cal")
            gam_exp = getattr(args, f"{prefix}_gamma_exp")
            if cal_p:
                pr["gamma"] = parse_argyll_cal(cal_p)
                flags |= DCAL_F_ENABLE | DCAL_F_GAMMA_DIRECT
            elif gam_exp is not None:
                pr["gamma"] = make_gamma_scale_curve(gam_exp)
                flags |= DCAL_F_ENABLE | DCAL_F_GAMMA_SCALE
            pr["flags"] = flags
            profs[prefix] = pr
        raw = pack_dcal_file(profs["lcd"], profs["evf"], master_enable=0 if args.disable else 1)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(raw)
        print(f"Wrote {args.out} ({len(raw)} B, crc32={unpack_dcal_file(raw)['crc32']})")
        return

    if args.cmd == "fit-xyz":
        rx, ry = parse_vec(args.red, 2)
        gx, gy = parse_vec(args.green, 2)
        bx, by = parse_vec(args.blue, 2)
        wx, wy = parse_vec(args.white, 2)
        mtx_q9, gain_q8 = fit_srgb_d65_mtx2(rx, ry, gx, gy, bx, by, wx, wy)
        pr = default_profile(f"{args.disp}_srgb_d65")
        pr["mtx2"] = mtx_q9
        pr["flags"] = DCAL_F_ENABLE | DCAL_F_MTX2
        if args.cal:
            pr["gamma"] = parse_argyll_cal(args.cal)
            pr["flags"] |= DCAL_F_GAMMA_DIRECT
        lcd = pr if args.disp == "lcd" else default_profile("lcd_off")
        evf = pr if args.disp == "evf" else default_profile("evf_off")
        raw = pack_dcal_file(lcd, evf, master_enable=1)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(raw)
        print(json.dumps(dict(
            file=str(args.out), disp=args.disp, mtx2_q9=mtx_q9,
            equivalent_wp_gain_q8=gain_q8, crc32=unpack_dcal_file(raw)["crc32"],
        ), indent=2))
        return

    from stage0_vph_probe import CameraDCALClient, decode_live_mmio
    cli = CameraDCALClient(args.host, args.port, args.user, args.key)
    if args.cmd == "status":
        cmd_status(cli, decode_live_mmio)
    elif args.cmd == "apply":
        res = push_file_over_ssh(cli, args.file.read_bytes(), persist=args.persist)
        print(json.dumps(res, indent=2))
    elif args.cmd == "bypass":
        rc = cli.batch([(DCAL_AP_SET_BYPASS, 1 if args.state == "on" else 0)])[0]
        print(f"BYPASS {args.state.upper()} -> {rc:#x}")
    elif args.cmd == "reset":
        rc = cli.batch([(DCAL_AP_DELETE_SETTING, 0)])[0]
        print(f"RESET /setting/dcal.bin & CP -> {rc:#x}")


if __name__ == "__main__":
    main()
