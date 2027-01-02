#!/usr/bin/env python3
"""GPU throughput / VRAM / ETA profiler for train_aed2_v2.py (synthetic data, official 6.02 weights).

Measures the real per-step cost of every pipeline phase, then extrapolates wall-clock ETA per subject.
Usage:
  python profile_throughput.py [--batch-sizes 256 512] [--n-pure-neg 1500] [--va-n 7000] [--te-n 6500]
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

import numpy as np
import torch

V2_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(V2_DIR))
import train_aed2_v2 as T  # noqa: E402  (sets up sys.path for upstream + paths)

from aug_and_losses import (  # noqa: E402
    Stage1AugBank,
    compute_stage1_loss_v2,
    make_extreme_inputs_64_v2,
    make_extreme_inputs_9_v2,
    v2_gpu_stage1_aug,
    v2_gpu_stage2_aug_24_to_9,
)


def _sync() -> None:
    if torch.cuda.is_available():
        torch.cuda.synchronize()


def n_windows(H: int, W: int) -> int:
    md = min(H, W)
    tot = 0
    for ws in sorted(set(int(round(md * r)) for r in (0.18, 0.25, 0.34, 0.46, 0.62, 0.80, 0.96) if int(round(md * r)) >= 40)):
        st = max(16, int(round(ws * 0.24)))
        nx = len(range(0, max(1, W - ws + 1), st)) + 1
        ny = len(range(0, max(1, H - ws + 1), st)) + 1
        tot += nx * ny
    return tot


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--batch-sizes", type=int, nargs="+", default=[256, 512])
    ap.add_argument("--n-pure-neg", type=int, default=1500)
    ap.add_argument("--va-n", type=int, default=7000)
    ap.add_argument("--te-n", type=int, default=6500)
    ap.add_argument("--s2-va-n", type=int, default=3500)
    ap.add_argument("--s2-te-n", type=int, default=3500)
    ap.add_argument("--n-cal-imgs", type=int, default=280, help="gen + 0.5*gen nst + domain full frames")
    ap.add_argument("--json-out", type=Path, default=None)
    args = ap.parse_args()

    dev = torch.device("cuda")
    sab = T.OFFICIAL_SABIN_DIR
    d1 = (sab / "aed2_dic1.bin").read_bytes()
    d2 = (sab / "aed2_dic2.bin").read_bytes()
    rng = np.random.default_rng(0)
    res: dict = {"gpu": torch.cuda.get_device_name(0)}

    # ---------------- Stage-1 train step ----------------
    N = 60000
    tr_x = torch.from_numpy(rng.integers(0, 256, (N, 64, 64), dtype=np.uint8)).to(dev)
    y = np.zeros((N, 10), np.float32)
    y[:, 2:8] = 0.5
    y[:, 8] = 1.0
    y[:, 9] = -1.0
    y[: N // 2, 0] = 1.0
    y[: N // 4, 1] = 1.0
    y[: N // 2, 2:8] = [0.34, 0.53, 0.66, 0.53, 0.5, 0.44]
    tr_y = torch.from_numpy(y).to(dev)
    tr_t = torch.from_numpy(np.where(y[:, 0] > 0.5, 0, rng.choice([1, 2, 3, 4, 6], N)).astype(np.int8)).to(dev)
    bank = Stage1AugBank(dev)
    ext = torch.from_numpy(make_extreme_inputs_64_v2()[:, None].astype(np.float32)).to(dev)

    s1 = {}
    for bs in args.batch_sizes:
        model = T.TrueSA07Aed2Stage1(d1, d2, slot="dicA").to(dev)
        opt = torch.optim.AdamW(model.parameters(), lr=1.0, weight_decay=0.0)
        torch.cuda.reset_peak_memory_stats()
        times = []
        for it in range(25):
            _sync(); t0 = time.time()
            idx = torch.randint(0, N, (bs,), device=dev)
            xb = tr_x[idx].unsqueeze(1).float(); yb = tr_y[idx].clone(); tb = tr_t[idx]
            xa, isn, nb, yel, yer, vel, ver = v2_gpu_stage1_aug(xb, yb, bank, regime="road_night")
            out, pen = model(xa, shift_mode="round", return_sat_pen=True, sat_ratio=0.72)
            if it % 3 == 0:
                _, pe = model(ext, shift_mode="round", return_sat_pen=True, sat_ratio=0.66)
                pen = pen + 4.0 * pe
            loss = compute_stage1_loss_v2(out, yb, tb, isn, nb, yel, yer, vel, ver, pen)
            opt.zero_grad(set_to_none=True); loss.backward(); opt.step()
            _sync(); times.append(time.time() - t0)
        st = float(np.median(times[5:]))
        s1[bs] = {"sec_per_step": round(st, 4), "samples_per_sec": round(bs / st, 1),
                  "peak_vram_gib": round(torch.cuda.max_memory_allocated() / 2**30, 2)}
        print(f"[S1 train] bs={bs}: {st*1000:.1f} ms/step, {bs/st:.0f} samp/s, peak {s1[bs]['peak_vram_gib']} GiB", flush=True)
        del model, opt
        torch.cuda.empty_cache()
    res["stage1_train"] = s1

    # ---------------- Stage-1 eval / int64 ----------------
    model = T.TrueSA07Aed2Stage1(d1, d2, slot="dicA").to(dev).eval()
    va_x = rng.integers(0, 256, (args.va_n, 64, 64), dtype=np.uint8)
    va_y = y[: args.va_n].copy(); va_t = np.where(va_y[:, 0] > 0.5, 0, 3).astype(np.int8)
    _sync(); t0 = time.time()
    T.eval_stage1_gpu(model, dev, va_x, va_y, va_t, None, "round")
    _sync(); t_eval = time.time() - t0
    int64_x = rng.integers(0, 256, (256, 64, 64), dtype=np.uint8)
    t0 = time.time(); T.check_int64_stage1(d1, d2, int64_x, slot="dicA"); t_i64_256 = time.time() - t0
    t0 = time.time(); model.export_to_bins(d1, d2, target_slot="dicA"); t_export = time.time() - t0
    res["stage1_eval"] = {"gpu_eval_sec_per_1k": round(t_eval / args.va_n * 1000, 3),
                          "int64_sec_per_256": round(t_i64_256, 2), "export_sec": round(t_export, 3)}
    print(f"[S1 eval] GPU {t_eval/args.va_n*1000:.3f}s/1k | int64 {t_i64_256:.2f}s/256 | export {t_export:.3f}s", flush=True)

    # One validation checkpoint = (live+ema) x [va clean + va night + 300 dots + export + int64(~91)]
    per_val_ckpt = 2 * (2 * t_eval + 0.3 * t_eval / args.va_n * 1000 / 1000 + t_export + t_i64_256 * 91 / 256)
    # Final per-slot gate: VA 5-suite int64 (va + 400 + 400 + 500 + 11) + TE 5-suite int64 (te + 500+500+500+11) + 4 GPU evals
    va_gate_n = args.va_n + 400 + 400 + 500 + 11
    te_gate_n = args.te_n + 500 + 500 + 500 + 11
    final_gate = (va_gate_n + te_gate_n) / 256 * t_i64_256 + 4 * t_eval * args.te_n / args.va_n

    # ---------------- Mining (pure-neg sliding windows) ----------------
    nw = n_windows(480, 640)
    crops = torch.from_numpy(rng.integers(0, 256, (nw, 1, 64, 64), dtype=np.uint8).astype(np.float32)).to(dev)
    import cv2
    g = rng.integers(0, 256, (480, 640), dtype=np.uint8)
    t0 = time.time()
    for _ in range(3):
        md = 480
        for ws in sorted(set(int(round(md * r)) for r in (0.18, 0.25, 0.34, 0.46, 0.62, 0.80, 0.96))):
            st = max(16, int(round(ws * 0.24)))
            for y0 in range(0, 480 - ws + 1, st):
                for x0 in range(0, 640 - ws + 1, st):
                    cv2.resize(g[y0:y0 + ws, x0:x0 + ws], (64, 64), interpolation=cv2.INTER_AREA)
    t_crop = (time.time() - t0) / 3
    _sync(); t0 = time.time()
    with torch.no_grad():
        for i in range(0, nw, 512):
            model(crops[i:i + 512])
    _sync(); t_fw = time.time() - t0
    per_img = t_crop + t_fw + 0.02  # + jpeg decode
    res["mining"] = {"windows_per_640x480": nw, "sec_per_img": round(per_img, 3),
                     "sec_per_round": round(per_img * args.n_pure_neg, 1)}
    print(f"[Mining] {nw} windows/img, {per_img:.3f}s/img -> {per_img*args.n_pure_neg:.0f}s per round ({args.n_pure_neg} imgs)", flush=True)

    # ---------------- Stage-2 ----------------
    m2 = T.TrueSA07Stage2V2(d2, T.STAGE2_BASE_OFFSETS["aed2_dic2.bin"]).to(dev)
    opt2 = torch.optim.AdamW(m2.parameters(), lr=1.0)
    x24 = torch.from_numpy(rng.integers(0, 256, (256, 1, 24, 24), dtype=np.uint8)).to(dev)
    y24 = torch.zeros((256, 3), device=dev); y24[:128, 0] = 1.0
    times = []
    for it in range(25):
        _sync(); t0 = time.time()
        x9, isn = v2_gpu_stage2_aug_24_to_9(x24, y24.clone())
        fa, fb, pen = m2(x9 * 32.0, return_pen=True)
        loss = torch.nn.functional.binary_cross_entropy_with_logits(fa[:, 0] / 128.0, y24[:, 0]) + 5.0 * pen + fb.float().mean() * 0
        opt2.zero_grad(set_to_none=True); loss.backward(); opt2.step()
        _sync(); times.append(time.time() - t0)
    t_s2 = float(np.median(times[5:]))
    x9i = rng.integers(0, 256, (212, 9, 9), dtype=np.uint8)
    t0 = time.time(); T.check_int64_stage2(m2.export_to_dic2(d2), x9i, scales=(16, 24, 32, 48)); t_s2_i64 = time.time() - t0
    s2x = rng.integers(0, 256, (args.s2_va_n, 24, 24), dtype=np.uint8)
    s2y = np.zeros((args.s2_va_n, 3), np.float32); s2y[: args.s2_va_n // 2, 0] = 1.0
    _sync(); t0 = time.time(); T.eval_stage2_gpu(m2, dev, s2x, s2y, np.zeros(args.s2_va_n, np.int8)); _sync(); t_s2_eval = time.time() - t0
    res["stage2"] = {"sec_per_step": round(t_s2, 4), "int64_4scale_sec_per_212": round(t_s2_i64, 2), "eval_sec_va": round(t_s2_eval, 2)}
    print(f"[S2] {t_s2*1000:.1f} ms/step | int64 4-scale {t_s2_i64:.2f}s/212 | eval {t_s2_eval:.2f}s", flush=True)

    # ---------------- s2f calibration (dual full-frame scan) ----------------
    t_cal = args.n_cal_imgs * (t_crop + 2 * t_fw + 0.02 + 0.01)

    # ---------------- ETA tables ----------------
    def eta(r1, r2, r3, s2e, spe, s2spe, bs):
        st = s1[bs]["sec_per_step"] * (256.0 / bs if bs != 256 else 1.0) * 0  # placeholder
        st = s1[bs]["sec_per_step"]
        steps = r1 * spe + r2 * int(spe * 0.90) + r3 * int(spe * 0.85)
        n_ckpt = sum(1 + r // 2 for r in (r1, r2, r3))
        slot = steps * st + n_ckpt * per_val_ckpt + 2 * per_img * args.n_pure_neg + final_gate
        polish = 4 * int(spe * 0.75) * st + 3 * per_val_ckpt + va_gate_n / 256 * t_i64_256
        n_s2_ckpt = 1 + s2e // 6
        stage2 = s2e * s2spe * t_s2 + n_s2_ckpt * 2 * (2 * t_s2_eval + t_s2_i64) + (args.s2_te_n + 800 + 12) / 212 * t_s2_i64
        total = 2 * slot + stage2 + t_cal
        return {"per_slot_min": round(slot / 60, 1), "per_slot_with_1_polish_min": round((slot + polish) / 60, 1),
                "stage2_min": round(stage2 / 60, 1), "s2f_cal_min": round(t_cal / 60, 1),
                "total_h": round(total / 3600, 2), "total_with_polish_h": round((total + 2 * polish) / 3600, 2)}

    bs0 = args.batch_sizes[0]
    res["eta"] = {
        "xcsilent_equiv_R12_10_8_S2_36_steps170_s2_140": eta(12, 10, 8, 36, 170, 140, bs0),
        "v2_default_R14_12_10_S2_40_steps180_s2_150": eta(14, 12, 10, 40, 180, 150, bs0),
    }
    for bs in args.batch_sizes[1:]:
        res["eta"][f"v2_default_bs{bs}"] = eta(14, 12, 10, 40, 180, 150, bs)
    print(json.dumps(res, indent=2), flush=True)
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(res, indent=2), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
