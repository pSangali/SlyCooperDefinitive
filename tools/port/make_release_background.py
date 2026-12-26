"""Desenha src/port/launcher/fundo_livre.jpg: a noite de lua do launcher na versão para distribuir (make_release.py).

É desenho nosso, sem nada do jogo; o fundo.jpg de sempre é uma cena da abertura. Uso: python tools/port/make_release_background.py.
Precisa do Pillow e do numpy.
"""
import pathlib
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

W, H, S = 1600, 900, 2
rng = np.random.default_rng(7)
root = pathlib.Path(__file__).resolve().parents[2]


def noise(first, octaves, w=W, h=H):
    out = np.zeros((h, w))
    for o in range(octaves):
        n = first * 2 ** o
        grid = Image.fromarray(np.float32(rng.random((max(n * h // w, 2) + 1, n + 1))))
        out += np.asarray(grid.resize((w, h), Image.BICUBIC)) / 2 ** o
    return (out - out.min()) / (out.max() - out.min())


y, x = np.mgrid[0:H, 0:W].astype(float)
t = (y / H)[..., None]
sky = np.array([10, 16, 44]) * (1 - t) + np.array([38, 52, 104]) * t
sky += (noise(4, 5)[..., None] - 0.5) * np.array([18, 20, 34])
for _ in range(260):
    sx, sy, power, size = rng.random() * W, rng.random() * H * 0.85, rng.random() ** 3 * 190 + 30, rng.random() * 0.9 + 0.6
    a, b, c, d = int(max(sy - 6, 0)), int(sy + 7), int(max(sx - 6, 0)), int(sx + 7)
    sky[a:b, c:d] += (np.exp(-((x[a:b, c:d] - sx) ** 2 + (y[a:b, c:d] - sy) ** 2) / (2 * size ** 2)) * power)[..., None] * np.array([0.85, 0.92, 1])
cx, cy, r = 1135, 355, 330
d = np.hypot(x - cx, y - cy)
sky += (np.exp(-np.maximum(d - r, 0) / 85) * 62)[..., None] * np.array([0.8, 0.85, 1.15])
moon = np.array([176, 176, 206]) - (np.clip(noise(5, 5) - 0.48, 0, 1) * 190)[..., None] * np.array([1, 0.95, 0.7])
for _ in range(46):  # crateras
    a, q, k = rng.random() * 6.283, np.sqrt(rng.random()) * r * 0.93, rng.random() ** 2 * 25 + 5
    e = np.hypot(x - cx - q * np.cos(a), y - cy - q * np.sin(a)) / k
    moon += (np.exp(-((e - 1) / 0.22) ** 2) * 13 - np.clip(1 - e, 0, 1) * 15)[..., None]
moon *= (0.72 + 0.28 * np.sqrt(np.clip(1 - (d / r) ** 2, 0, 1)))[..., None]
edge = np.clip(r - d + 0.5, 0, 1)[..., None]
sky = sky * (1 - edge) + moon * edge

image = Image.fromarray(np.uint8(np.clip(sky, 0, 255))).resize((W * S, H * S), Image.BICUBIC)
for layer, (color, base, low, high) in enumerate((((26, 32, 68), 700, 30, 150), ((14, 17, 40), 800, 30, 170))):  # duas fileiras de telhados
    draw = ImageDraw.Draw(image)
    at = -40
    while at < W:
        wide, top = int(rng.integers(90, 210)), int(base - rng.integers(low, high) * 0.7)
        roof = int(rng.integers(30, 75))
        box = lambda *p: [(a * S, b * S) for a, b in p]
        draw.polygon(box((at - 8, top), (at + wide * 0.22, top - roof), (at + wide * 0.78, top - roof), (at + wide + 8, top)), fill=color)
        draw.rectangle(box((at, top), (at + wide, H)), fill=color)
        chimney = at + int(wide * rng.uniform(0.3, 0.6))
        draw.rectangle(box((chimney, top - roof - 24), (chimney + 15, top)), fill=color)
        draw.rectangle(box((chimney - 3, top - roof - 28), (chimney + 18, top - roof - 22)), fill=color)
        for wy in range(top + 18, H, 46):
            for wx in range(at + 16, at + wide - 24, 36):
                if rng.random() < (0.16 if layer else 0.1):
                    warm = rng.uniform(0.6, 1)
                    draw.rectangle(box((wx, wy), (wx + 13, wy + 20)), fill=tuple(int(v * warm) for v in (226, 158, 74)))
                    draw.line(box((wx + 6.5, wy), (wx + 6.5, wy + 20)), fill=color, width=S)
                    draw.line(box((wx, wy + 9), (wx + 13, wy + 9)), fill=color, width=S)
        at += wide + int(rng.integers(-6, 14))
    if not layer:
        image = image.filter(ImageFilter.GaussianBlur(1.4 * S))
image = image.resize((W, H), Image.LANCZOS)
image.save(root / "src/port/launcher/fundo_livre.jpg", quality=80, optimize=True)
