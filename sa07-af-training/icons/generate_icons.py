#!/usr/bin/env python3
"""Generate clean, high-contrast Sony-style 70x60 transparent PNG icons for AFMI chunks.

Design rules aligned with `upstream/src/af_plugin/pack_afm.py` (`build_afmi_from_png`)
and `native/sa07-ai-subject-recognition/src/af_core.c`:
  - Pure white (255, 255, 255, alpha) anti-aliased glyphs on transparent (0, 0, 0, 0).
  - Do NOT bake black outlines into the PNG: `pack_afm.py` treats opaque dark pixels
    as foreground silhouette and automatically synthesizes Sony's 1px dark outline +
    AA halo (palette indices 1..4) around foreground pixels (`cov >= 36` -> indices 5..15).
  - `pack_afm.py` fits input PNG proportionally inside 64x54 centered on 70x60;
    `af_core.c` downsamples 70x60 -> 58x50 for EVF OSD using nearest-neighbor, so all
    strokes and negative-space cutouts are kept >= 3 px thick at 70x60.
"""
from __future__ import annotations

import math
from pathlib import Path
from typing import Iterable, Tuple

from PIL import Image, ImageDraw

OUT_DIR = Path(__file__).resolve().parent
W, H = 70, 60
S = 8  # 8x supersampling -> 560x480 -> LANCZOS downsample to 70x60

FG = (255, 255, 255, 255)
BG = (0, 0, 0, 0)


def _pt(x: float, y: float) -> Tuple[float, float]:
    return (x * S, y * S)


def _pts(coords: Iterable[Tuple[float, float]]) -> list[Tuple[float, float]]:
    return [_pt(x, y) for x, y in coords]


def _circle(draw: ImageDraw.ImageDraw, cx: float, cy: float, r: float, fill: Tuple[int, int, int, int]) -> None:
    draw.ellipse([((cx - r) * S, (cy - r) * S), ((cx + r) * S, (cy + r) * S)], fill=fill)


def _thick_line(
    draw: ImageDraw.ImageDraw,
    p0: Tuple[float, float],
    p1: Tuple[float, float],
    width: float,
    fill: Tuple[int, int, int, int],
) -> None:
    x0, y0 = p0
    x1, y1 = p1
    dx, dy = x1 - x0, y1 - y0
    length = math.hypot(dx, dy)
    if length < 1e-6:
        _circle(draw, x0, y0, width * 0.5, fill)
        return
    nx, ny = -dy / length * (width * 0.5), dx / length * (width * 0.5)
    poly = [
        (x0 + nx, y0 + ny),
        (x1 + nx, y1 + ny),
        (x1 - nx, y1 - ny),
        (x0 - nx, y0 - ny),
    ]
    draw.polygon(_pts(poly), fill=fill)
    _circle(draw, x0, y0, width * 0.5, fill)
    _circle(draw, x1, y1, width * 0.5, fill)


def render_motorcycle() -> Image.Image:
    """Sport/street motorcycle side profile facing right, bold Sony pictogram silhouette."""
    im = Image.new("RGBA", (W * S, H * S), BG)
    d = ImageDraw.Draw(im)

    # Rear & front wheel centers/radii (generous tire thickness >= 4.4 px for EVF clarity)
    rx, ry, r_out, r_in = 16.5, 42.5, 11.0, 6.0
    fx, fy = 54.0, 42.5

    # 1. Rear swingarm + sporty upswept exhaust pipe (drawn behind wheel cutouts)
    _thick_line(d, (rx, ry), (31.5, 40.5), 3.8, FG)
    _thick_line(d, (31.0, 41.5), (13.0, 31.0), 3.2, FG)

    # 2. Compact engine block / lower belly pan with clean clearance ahead of front wheel
    engine = [
        (28.5, 44.0),
        (39.0, 44.0),
        (42.2, 35.5),
        (39.0, 27.5),
        (27.5, 28.5),
        (26.2, 36.5),
    ]
    d.polygon(_pts(engine), fill=FG)

    # 3. Main upper body: sleek sport tail -> dipped saddle -> sculpted fuel tank -> nose cowl
    body = [
        (6.5, 22.0),    # sharp tail tip
        (19.5, 22.5),   # pillion -> saddle start
        (24.5, 26.8),   # dipped rider saddle
        (31.5, 26.5),   # saddle front
        (35.8, 19.0),   # fuel tank crest
        (43.5, 18.2),   # tank front / steering head
        (50.2, 20.0),   # upper fairing nose
        (55.5, 23.0),   # headlight tip
        (52.5, 27.2),   # under nose
        (44.2, 29.2),   # fairing lower edge (leaves clean gap behind front fork!)
        (33.0, 31.2),   # mid-frame
        (21.5, 29.2),   # subframe
        (10.0, 25.5),   # tail underside
    ]
    d.polygon(_pts(body), fill=FG)

    # 4. Sleek raked windscreen + raised handlebar grip (clean separation from tank)
    windscreen = [
        (43.8, 18.8),
        (46.8, 11.2),
        (50.2, 12.2),
        (52.2, 20.2),
        (48.2, 20.8),
    ]
    d.polygon(_pts(windscreen), fill=FG)
    # Handlebar stem + grip swept slightly back above tank with visible clear gap
    _thick_line(d, (45.2, 15.2), (38.0, 12.8), 3.0, FG)

    # 5. Crisp wheel well clearance halos around both tires before drawing tires & fork
    _circle(d, rx, ry, r_out + 2.8, BG)
    _circle(d, fx, fy, r_out + 3.0, BG)

    # Re-connect swingarm cleanly into rear axle hub
    _thick_line(d, (rx, ry), (31.0, 40.5), 3.6, FG)

    # 6. Front telescopic fork from steering head down to front axle (clean diagonal line!)
    _thick_line(d, (46.0, 19.8), (fx, fy), 3.8, FG)

    # 7. Front fender hugging upper arc of front wheel
    fender_pts = []
    for deg in range(215, 322, 8):
        rad = math.radians(deg)
        fender_pts.append((fx + (r_out + 4.2) * math.cos(rad), fy + (r_out + 4.2) * math.sin(rad)))
    for deg in range(318, 210, -8):
        rad = math.radians(deg)
        fender_pts.append((fx + (r_out + 1.8) * math.cos(rad), fy + (r_out + 1.8) * math.sin(rad)))
    d.polygon(_pts(fender_pts), fill=FG)

    # 8. Both circular tires + clean hollow rims + solid center hubs
    for wx, wy in ((rx, ry), (fx, fy)):
        _circle(d, wx, wy, r_out, FG)
        _circle(d, wx, wy, r_in, BG)
        _circle(d, wx, wy, 2.4, FG)

    # Re-attach fork & swingarm into center hubs (preserving hollow rim ring)
    _thick_line(d, (46.0, 19.8), (fx, fy), 3.6, FG)
    _thick_line(d, (rx, ry), (30.5, 40.5), 3.4, FG)

    # 9. Crisp negative-space frame/engine cutout window
    frame_cut = [
        (29.5, 32.5),
        (37.2, 31.8),
        (35.8, 37.8),
        (29.2, 37.2),
    ]
    d.polygon(_pts(frame_cut), fill=BG)

    return im.resize((W, H), Image.Resampling.LANCZOS)


def render_train() -> Image.Image:
    """Front-elevation electric/high-speed train with overhead pantograph & rails."""
    im = Image.new("RGBA", (W * S, H * S), BG)
    d = ImageDraw.Draw(im)

    cx = W * 0.5  # 35.0

    # 1. Overhead pantograph (horizontal collector bar + V/diamond arms onto roof)
    _thick_line(d, (cx - 12.0, 6.2), (cx + 12.0, 6.2), 3.0, FG)
    _thick_line(d, (cx - 6.5, 6.5), (cx - 2.2, 12.5), 2.8, FG)
    _thick_line(d, (cx + 6.5, 6.5), (cx + 2.2, 12.5), 2.8, FG)

    # 2. Tall rounded express-train cab body (distinct vertical proportions vs wide car)
    # Main body x=[17.5..52.5] (w=35), y=[12.0..45.5] (h=33.5)
    d.rounded_rectangle(
        [_pt(17.5, 12.5), _pt(52.5, 45.5)],
        radius=8.0 * S,
        fill=FG,
    )
    # Slightly square off lower skirt corners while keeping aerodynamic roof curve
    d.rounded_rectangle(
        [_pt(17.5, 29.0), _pt(52.5, 45.5)],
        radius=4.0 * S,
        fill=FG,
    )

    # 3. Roof destination indicator slit (cutout)
    d.rounded_rectangle(
        [_pt(cx - 6.0, 15.2), _pt(cx + 6.0, 18.2)],
        radius=1.4 * S,
        fill=BG,
    )

    # 4. Wide panoramic front cab windshield (large clean transparent cutout)
    d.rounded_rectangle(
        [_pt(22.0, 20.8), _pt(48.0, 32.8)],
        radius=3.2 * S,
        fill=BG,
    )
    # Subtle central windshield mullion pillar (gives classic railway cab look)
    d.rectangle([_pt(cx - 1.3, 20.5), _pt(cx + 1.3, 33.0)], fill=FG)

    # 5. Twin circular train headlights (clean transparent cutouts on lower front fascia)
    _circle(d, cx - 10.2, 39.2, 3.2, BG)
    _circle(d, cx + 10.2, 39.2, 3.2, BG)

    # 6. Front coupler / center bumper accent cutout between headlights
    d.rounded_rectangle(
        [_pt(cx - 4.0, 38.0), _pt(cx + 4.0, 40.6)],
        radius=1.2 * S,
        fill=BG,
    )

    # 7. Converging twin perspective railway tracks + horizontal cross-tie sleeper below cab
    # Left & right rails angled cleanly outward from beneath the train bogies
    _thick_line(d, (23.5, 47.0), (13.5, 55.2), 3.4, FG)
    _thick_line(d, (46.5, 47.0), (56.5, 55.2), 3.4, FG)
    # Horizontal railway cross-ties (sleepers)
    _thick_line(d, (21.0, 49.4), (49.0, 49.4), 2.8, FG)
    _thick_line(d, (16.5, 53.8), (53.5, 53.8), 3.0, FG)

    return im.resize((W, H), Image.Resampling.LANCZOS)


def main() -> None:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    moto = render_motorcycle()
    train = render_train()
    moto_path = OUT_DIR / "motorcycle_70x60.png"
    train_path = OUT_DIR / "train_70x60.png"
    moto.save(moto_path, format="PNG", optimize=True)
    train.save(train_path, format="PNG", optimize=True)
    print(f"[OK] Wrote {moto_path} ({moto_path.stat().st_size} B, {moto.size} {moto.mode})")
    print(f"[OK] Wrote {train_path} ({train_path.stat().st_size} B, {train.size} {train.mode})")


if __name__ == "__main__":
    main()
