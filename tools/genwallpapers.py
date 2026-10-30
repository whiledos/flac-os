#!/usr/bin/env python3
"""Draws the FlacOS wallpapers (user/wallpapers/*.jpg, 1920x1200, baseline JPEG: the OS decodes them with user/lib/img.c).

    python tools/genwallpapers.py        # needs numpy and Pillow; the .jpg files are committed

All four are generated from formulas (no photos, nothing to license): Aurora (light ribbons on a night sky), Dunes (layered
hills at dusk), Silk (folds of a pastel cloth) and Glow (a dark screen lit from the corners, with faint arcs).
"""
from pathlib import Path

import numpy as np
from PIL import Image

W, H = 1920, 1200
OUT = Path(__file__).resolve().parent.parent / "user" / "wallpapers"
rng = np.random.default_rng(20)

x = np.linspace(0, 1, W, dtype=np.float32)[None, :].repeat(H, 0)
y = np.linspace(0, 1, H, dtype=np.float32)[:, None].repeat(W, 1)
ar = W / H


def col(*rgb):
    return np.array(rgb, dtype=np.float32)


def lerp(a, b, t):
    return a + (b - a) * t[..., None]


def ramp(t, stops):
    """A colour ramp: stops = [(position, rgb), ...] with increasing positions; t is an array."""
    t = np.clip(t, stops[0][0], stops[-1][0])
    out = np.zeros(t.shape + (3,), np.float32)
    for (p0, c0), (p1, c1) in zip(stops, stops[1:]):
        m = (t >= p0) & (t <= p1)
        f = ((t - p0) / max(p1 - p0, 1e-6))[..., None]
        out = np.where(m[..., None], np.array(c0, np.float32) + (np.array(c1, np.float32) - np.array(c0, np.float32)) * f, out)
    return out


def smooth(a, b, t):
    t = np.clip((t - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def finish(img, name, grain=1.6, vignette=0.0):
    if vignette:
        r = np.sqrt(((x - 0.5) * ar) ** 2 + (y - 0.5) ** 2)
        img = img * (1 - vignette * smooth(0.35, 1.0, r))[..., None]
    img = img + rng.normal(0, grain, img.shape).astype(np.float32)             # dither: no banding in the gradients
    img = np.clip(img, 0, 255).astype(np.uint8)
    OUT.mkdir(parents=True, exist_ok=True)
    path = OUT / (name + ".jpg")
    Image.fromarray(img).save(path, quality=90, optimize=False, progressive=False, subsampling=0)
    print("%-8s %6d KiB" % (name, path.stat().st_size // 1024))
    return img


def aurora():
    img = lerp(col(4, 7, 22), col(18, 10, 48), y)
    stops = [(0.0, (40, 225, 205)), (0.35, (60, 140, 255)), (0.68, (170, 95, 255)), (1.0, (255, 105, 190))]
    for k in range(6):
        ph = k * 1.3
        yc = 0.30 + 0.09 * k + 0.12 * np.sin(2 * np.pi * (x * (0.55 + 0.1 * k) + ph)) + 0.05 * np.sin(2 * np.pi * (x * 1.7 + ph * 0.7))
        width = 0.05 + 0.03 * np.sin(2 * np.pi * (x * 0.8 + ph)) ** 2 + 0.012 * k
        d = (y - yc) / width
        glow = np.exp(-d * d)
        core = np.exp(-(d / 0.28) ** 2)
        c = ramp(np.clip(x + 0.12 * np.sin(ph + y * 3) + 0.03 * k, 0, 1), stops)
        strength = (0.50 - 0.04 * k) * (0.6 + 0.4 * np.sin(2 * np.pi * (x * 0.6 - ph)) ** 2)
        img = img + c * (glow * strength)[..., None] + 255 * (core * 0.20 * strength)[..., None]
    star = rng.random((H, W)) > 0.9993                                          # a few faint stars in the upper sky
    img = img + (star * smooth(0.5, 0.0, y) * rng.random((H, W)) * 150)[..., None]
    return finish(img, "aurora", vignette=0.35)


def dunes():
    sky = ramp(y, [(0.0, (46, 26, 110)), (0.35, (158, 52, 140)), (0.55, (246, 100, 120)), (0.7, (255, 172, 96))])
    img = sky.copy()
    sun = np.exp(-(((x - 0.68) * ar) ** 2 + (y - 0.56) ** 2) / 0.012)            # a low sun behind the far hills
    img = img + col(255, 190, 120) * (sun * 0.55)[..., None]
    layers = [  # base height, amplitude, frequencies, colour at the crest, colour at the bottom
        (0.60, 0.050, (1.1, 2.3), (214, 92, 128), (160, 60, 130)),
        (0.68, 0.060, (0.9, 2.0), (168, 64, 134), (112, 44, 128)),
        (0.77, 0.065, (0.7, 1.7), (110, 46, 128), (66, 34, 112)),
        (0.86, 0.060, (0.6, 1.4), (62, 34, 110), (32, 24, 84)),
        (0.95, 0.050, (0.5, 1.1), (30, 24, 84), (14, 14, 52)),
    ]
    for i, (base, amp, (f1, f2), c_top, c_bot) in enumerate(layers):
        ph = 1.7 * i
        crest = base + amp * np.sin(2 * np.pi * (x * f1 + ph)) + 0.4 * amp * np.sin(2 * np.pi * (x * f2 + ph * 2.1))
        below = y - crest
        inside = below > 0
        t = np.clip(below / 0.30, 0, 1)
        body = lerp(col(*c_top), col(*c_bot), t)
        haze = np.exp(-np.clip(below, 0, None) / 0.07)[..., None]               # the air lifts the colour near the ridge
        body = body + (sky + 20 - body) * haze * (0.25 - 0.03 * i)
        edge = np.exp(-(below / 0.0035) ** 2)[..., None] * (inside | (below > -0.006))[..., None]
        body = body + col(255, 200, 150) * edge * (0.45 - 0.07 * i)
        a = smooth(-0.0012, 0.0012, below)[..., None]                           # soft edge
        img = img * (1 - a) + body * a
    return finish(img, "dunes", vignette=0.25)


def silk():
    px, py = x * ar, y
    wx = px + 0.18 * np.sin(py * 4.0 + 0.8) + 0.07 * np.sin(py * 9.0 + px * 2)
    h = np.sin(wx * 3.3 + py * 2.1) + 0.55 * np.sin(wx * 6.1 - py * 3.0 + 1.3) + 0.25 * np.sin(wx * 11.0 + py * 7.0)
    gy, gx = np.gradient(h)
    sx, sy = -gx * W * 0.045, -gy * H * 0.045                                    # the slope of the cloth
    nz = 1.0 / np.sqrt(sx * sx + sy * sy + 1.0)
    L = np.array([-0.45, -0.55, 0.70], np.float32)
    L = L / np.linalg.norm(L)
    lam = np.clip(sx * nz * L[0] + sy * nz * L[1] + nz * L[2], 0, 1)
    spec = lam ** 28
    tint = ramp(0.5 + 0.5 * np.sin(px * 1.3 + py * 1.7 + 0.6), [(0.0, (196, 186, 255)), (0.5, (255, 196, 196)), (1.0, (176, 232, 236))])
    base = lerp(col(250, 244, 255), col(255, 238, 232), y)
    img = base * 0.25 + tint * (0.42 + 0.62 * lam)[..., None] * 0.9 + 85 * spec[..., None]
    return finish(img, "silk", grain=1.2, vignette=0.10)


def glow():
    img = lerp(col(6, 8, 18), col(10, 10, 26), y)
    blobs = [  # centre x, centre y, radius, colour, strength
        (0.05, 1.02, 0.65, (255, 110, 70), 0.9), (0.30, 1.10, 0.55, (255, 70, 140), 0.55),
        (1.00, -0.05, 0.75, (70, 100, 255), 0.85), (0.78, 0.12, 0.40, (140, 80, 255), 0.35),
    ]
    for cx, cy, r, c, s in blobs:
        d = np.sqrt(((x - cx) * ar) ** 2 + (y - cy) ** 2) / r
        img = img + col(*c) * (np.exp(-d * d * 2.6) * s)[..., None]
    cx, cy = 0.86, 1.15                                                          # faint concentric arcs, like ripples
    d = np.sqrt(((x - cx) * ar) ** 2 + (y - cy) ** 2)
    for k in range(1, 9):
        r = 0.22 * k
        img = img + 255 * (np.exp(-((d - r) / 0.0016) ** 2) * (0.20 - 0.018 * k) * smooth(1.6, 0.4, d))[..., None]
    return finish(img, "glow", grain=1.8, vignette=0.30)


if __name__ == "__main__":
    for f in (aurora, dunes, silk, glow):
        f()
    tiles = [Image.open(OUT / (n + ".jpg")).resize((640, 400), Image.LANCZOS) for n in ("aurora", "dunes", "silk", "glow")]
    sheet = Image.new("RGB", (1300, 820), (20, 20, 20))
    for i, t in enumerate(tiles):
        sheet.paste(t, (10 + (i % 2) * 650, 10 + (i // 2) * 410))
    (Path(__file__).resolve().parent.parent / "build").mkdir(exist_ok=True)
    sheet.save(Path(__file__).resolve().parent.parent / "build" / "wallpapers_preview.png")
