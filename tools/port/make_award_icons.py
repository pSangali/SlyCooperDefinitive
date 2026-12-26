"""Desenha src/port/launcher/conquistas.png: uma medalha por conquista, lado a lado, na ordem de kPortAchievements (stats.cpp).
Aro de bronze, prata, ouro ou platina; louros nas mais difíceis. Precisa de Pillow e numpy.  Uso: make_award_icons.py [folha de conferência.png]"""
import math
import multiprocessing
import pathlib
import sys
import numpy as np
from PIL import Image, ImageDraw

S, K = 192, 4            # lado final e quantas vezes maior se desenha
N = S * K                # as medidas dos desenhos são de um quadro de 96 x 96
U = N / 96
MATERIALS = {            # do escuro ao claro
    "bronze": ((58, 24, 10), (164, 84, 38), (232, 148, 84), (255, 222, 180)), "silver": ((38, 44, 58), (122, 134, 154), (196, 206, 222), (255, 255, 255)),
    "gold": ((84, 40, 4), (214, 132, 16), (255, 200, 62), (255, 246, 196)), "platinum": ((34, 62, 92), (112, 168, 206), (196, 232, 248), (255, 255, 255)),
    "red": ((70, 4, 12), (182, 22, 34), (240, 70, 66), (255, 206, 190)), "blue": ((8, 22, 74), (28, 82, 196), (80, 150, 250), (214, 236, 255)),
    "green": ((6, 50, 26), (30, 134, 62), (96, 206, 104), (222, 255, 206)), "bone": ((92, 76, 58), (206, 192, 164), (246, 238, 220), (255, 255, 255)),
    "dark": ((6, 6, 12), (26, 26, 40), (54, 54, 76), (134, 138, 172)), "wood": ((44, 20, 8), (118, 62, 26), (174, 106, 54), (240, 196, 140)),
    "purple": ((36, 8, 60), (104, 42, 160), (166, 98, 226), (240, 214, 255)), "glass": ((8, 56, 50), (36, 142, 116), (108, 214, 176), (232, 255, 246)),
}
FIELDS = {"blue": ((44, 84, 178), (8, 14, 48)), "green": ((34, 118, 82), (4, 30, 26)), "red": ((160, 44, 48), (44, 6, 18)), "purple": ((110, 54, 168), (24, 8, 52)),
          "orange": ((196, 98, 26), (56, 18, 8)), "teal": ((30, 122, 142), (4, 28, 46)), "night": ((58, 74, 128), (6, 8, 26)), "white": ((92, 150, 206), (12, 26, 64))}
yy, xx = np.mgrid[0:N, 0:N] / U
freq = np.fft.fftfreq(N)[:, None] ** 2 + np.fft.rfftfreq(N)[None, :] ** 2


def blur(a, r):  # r em medidas do desenho
    return np.fft.irfft2(np.fft.rfft2(a) * np.exp(-2 * (math.pi * r * U) ** 2 * freq), s=(N, N))


class Medal:
    def __init__(self, tier, field, laurel=False):
        self.rgb, self.a = np.zeros((N, N, 3)), np.zeros((N, N))
        r = np.hypot(xx - 48, yy - 48)
        rim = "gold" if tier == "gold" else tier
        self.shape(self.disc(48, 48, 46), rim, 2.4)
        inner, outer = FIELDS[field]
        t = np.clip(np.hypot(xx - 40, yy - 32) / 52, 0, 1)[..., None]
        glow = np.array(inner) * (1 - t) + np.array(outer) * t
        shade = np.clip((38.5 - r) / 5, 0, 1)[..., None] * .55 + .45  # a borda do fundo fica na sombra do aro
        self.over(glow * shade, np.clip((38 - r) * U + .5, 0, 1))
        for i in range(48):  # serrilha do aro
            a = i * math.pi / 24
            self.dot(48 + 42 * math.cos(a), 48 + 42 * math.sin(a), .55, (0, 0, 0), .28)
        self.laurel = tier if laurel else None
        if laurel:
            self.wreath(tier)

    def mask(self, draw):
        im = Image.new("L", (N, N))
        draw(ImageDraw.Draw(im), lambda *v: [x * U for x in v])
        return np.asarray(im) / 255.0

    def disc(self, x, y, r):
        return np.clip((r - np.hypot(xx - x, yy - y)) * U + .5, 0, 1)

    def dot(self, x, y, r, color, alpha=1.0):
        self.over(np.array(color, float), self.disc(x, y, r) * alpha)

    def over(self, rgb, a):
        a = np.clip(a, 0, 1)
        out = a + self.a * (1 - a)
        self.rgb = (rgb * a[..., None] + self.rgb * (self.a * (1 - a))[..., None]) / np.maximum(out, 1e-6)[..., None]
        self.a = out

    def shape(self, m, material, bevel=1.5, shadow=True):
        """Uma peça de metal: contorno escuro, borda chanfrada com a luz vinda de cima à esquerda, e um brilho."""
        if shadow and self.a.max() > 0:
            self.over(np.zeros(3), np.roll(blur(m, 1.4), (int(1.5 * U), int(U)), (0, 1)) * .6 * self.a)
            self.over(np.array(MATERIALS[material][0]) * .45, np.clip(blur(m, .55) * 3.2, 0, 1) * self.a)
        h = blur(m, bevel * .45) + blur(m, bevel) * .9
        gy, gx = np.gradient(h)
        k = bevel * U * 1.5
        nz = 1 / np.sqrt(1 + (gx * k) ** 2 + (gy * k) ** 2)
        light = (gx * k * .55 + gy * k * .72) * nz + nz * .42
        v = np.clip(.43 + light * .5 - (yy - 48) * .0036, 0, 1)
        stops = np.array(MATERIALS[material], float)
        rgb = np.stack([np.interp(v, (0, .4, .74, 1), stops[:, c]) for c in range(3)], -1)
        self.over(rgb, m)

    def poly(self, pts, material, bevel=1.5):
        self.shape(self.mask(lambda d, p: d.polygon(p(*pts), fill=255)), material, bevel)

    def wreath(self, tier):
        def leaves(d, p):
            d.arc(p(48 - 32, 48 - 32, 48 + 32, 48 + 32), 103, 224, fill=255, width=int(1.1 * U))
            d.arc(p(48 - 32, 48 - 32, 48 + 32, 48 + 32), -44, 77, fill=255, width=int(1.1 * U))
            for side in (-1, 1):
                for i in range(9):  # cada par nasce no ramo e aponta para cima, um para dentro e um para fora
                    a = math.radians(160 - i * 13.5)
                    x, y = 48 + side * 32 * math.sin(a), 48 - 32 * math.cos(a)
                    for turn in (-.6, .6):
                        gx, gy = -side * math.cos(a) * math.cos(turn) + side * math.sin(a) * math.sin(turn), -math.sin(a) * math.cos(turn) - math.cos(a) * math.sin(turn)
                        lens = [(t, w * math.sin(math.pi * t ** .8)) for w in (2.1, -2.1) for t in (np.linspace(0, 1, 9) if w > 0 else np.linspace(1, 0, 9))]
                        d.polygon(p(*[c for t, w in lens for c in (x + gx * 8.4 * t - gy * w, y + gy * 8.4 * t + gx * w)]), fill=255)
        self.shape(self.mask(leaves), tier, .9)

    def image(self):
        g = np.clip(1 - np.hypot((xx - 36) / 34, (yy - 17) / 15), 0, 1) * self.disc(48, 48, 38)  # o reflexo do esmalte
        self.over(np.full(3, 255.0), g * .16)
        px = np.dstack([self.rgb * 1.0, self.a * 255])
        pre = np.dstack([px[..., :3] * self.a[..., None], px[..., 3]]).reshape(S, K, S, K, 4).mean((1, 3))
        pre[..., :3] /= np.maximum(pre[..., 3:] / 255, 1e-6)
        return Image.fromarray(np.clip(pre + .5, 0, 255).astype("uint8"), "RGBA")


def star_points(x, y, r, inner=.45, n=5, turn=0.0):
    return [c for i in range(2 * n) for c in (x + (r if i % 2 == 0 else r * inner) * math.sin(i * math.pi / n + turn), y - (r if i % 2 == 0 else r * inner) * math.cos(i * math.pi / n + turn))]


def rotated(pts, angle, cx, cy, scale=1.0, dx=0.0, dy=0.0):
    c, s = math.cos(math.radians(angle)) * scale, math.sin(math.radians(angle)) * scale
    return [v for x, y in zip(pts[::2], pts[1::2]) for v in (cx + (x - cx) * c - (y - cy) * s + dx, cy + (x - cx) * s + (y - cy) * c + dy)]


def key(m, metal, angle, scale=1.0, dx=0.0, dy=0.0):
    def part(d, p):
        def ring(x, y, r, fill):
            c = rotated([x, y], angle, 48, 48, scale, dx, dy)
            r *= scale
            d.ellipse(p(c[0] - r, c[1] - r, c[0] + r, c[1] + r), fill=fill)
        for x, y in ((26, 41), (26, 55), (19.5, 48)):
            ring(x, y, 7.6, 255)
        for x, y in ((26, 41), (26, 55), (19.5, 48)):
            ring(x, y, 3.4, 0)
        for box in ((32, 45, 78, 51), (34, 43, 37.5, 53), (62, 51, 66.5, 60), (70, 51, 77, 63)):
            x0, y0, x1, y1 = box
            d.polygon(p(*rotated([x0, y0, x1, y0, x1, y1, x0, y1], angle, 48, 48, scale, dx, dy)), fill=255)
    m.shape(m.mask(part), metal, 1.3)


def vault(m, metal, r):
    m.shape(m.disc(48, 48, r), metal, 2)
    m.shape(m.disc(48, 48, r * .8), "dark", 1.2)
    for i in range(8):
        a = i * math.pi / 4 + math.pi / 8
        m.shape(m.disc(48 + r * .9 * math.cos(a), 48 + r * .9 * math.sin(a), r * .06), "bone", .6, False)
    def wheel(d, p):
        for i in range(3):
            a = i * math.pi / 3
            x, y = r * .62 * math.cos(a), r * .62 * math.sin(a)
            d.line(p(48 - x, 48 - y, 48 + x, 48 + y), fill=255, width=int(r * .12 * U))
            for s in (-1, 1):
                q = r * .1
                d.ellipse(p(48 + s * x - q, 48 + s * y - q, 48 + s * x + q, 48 + s * y + q), fill=255)
        d.ellipse(p(48 - r * .42, 48 - r * .42, 48 + r * .42, 48 + r * .42), outline=255, width=int(r * .11 * U))
    m.shape(m.mask(wheel), metal, 1.1)
    m.shape(m.disc(48, 48, r * .19), metal, 1)


def clock(m, metal, r, cy=50):
    m.shape(m.mask(lambda d, p: (d.rectangle(p(48 - r * .13, cy - r * 1.28, 48 + r * .13, cy - r * .9), fill=255), d.rounded_rectangle(p(48 - r * .3, cy - r * 1.42, 48 + r * .3, cy - r * 1.2), 1.2 * U, fill=255),
                                 d.polygon(p(*rotated([48 - r * .12, cy - r * 1.2, 48 + r * .12, cy - r * 1.2, 48 + r * .12, cy - r * .9, 48 - r * .12, cy - r * .9], 42, 48, cy)), fill=255))), metal, 1)
    m.shape(m.disc(48, cy, r), metal, 1.8)
    m.shape(m.disc(48, cy, r * .77), "bone", .9)
    for i in range(12):
        a = i * math.pi / 6
        m.dot(48 + r * .64 * math.sin(a), cy - r * .64 * math.cos(a), r * (.07 if i % 3 == 0 else .04), (50, 40, 50))
    wedge = m.mask(lambda d, p: d.pieslice(p(48 - r * .54, cy - r * .54, 48 + r * .54, cy + r * .54), -90, 40, fill=255))
    m.over(np.array((226, 58, 50.0)), wedge * .85)
    m.over(np.array((34, 30, 46.0)), m.mask(lambda d, p: (d.line(p(48, cy, 48, cy - r * .56), fill=255, width=int(r * .1 * U)), d.line(p(48, cy, 48 + r * .4, cy + r * .34), fill=255, width=int(r * .1 * U)))))
    m.shape(m.disc(48, cy, r * .11), metal, .6, False)


def cane_points(flip=1):  # a bengala do Sly: cabo e gancho em C
    out = []
    cx, cy, r = 48, 31, 12.5
    for i in range(41):
        a = math.radians(178 + i * 5.6)
        out += [(cx + r * math.cos(a), cy + r * math.sin(a))]
    return out


def cane(m, angle, flip=1, scale=1.0):
    pts = cane_points()
    side = lambda v: [c if i % 2 else 48 + (c - 48) * flip for i, c in enumerate(v)]
    handle = side(rotated([32.5, 31, 38.5, 31, 38.5, 80, 32.5, 80], angle, 48, 48, scale))
    m.poly(handle, "wood", 1.3)
    def hook(d, p):
        for i, (x, y) in enumerate(pts):
            q = 3.6 * scale * (1 if i < 30 else 1 - (i - 30) * .055)
            c = side(rotated([x, y], angle, 48, 48, scale))
            d.ellipse(p(c[0] - q, c[1] - q, c[0] + q, c[1] + q), fill=255)
        d.polygon(p(*side(rotated([31.5, 30, 39.5, 30, 39.5, 42, 31.5, 42], angle, 48, 48, scale))), fill=255)
        d.polygon(p(*side(rotated([31.8, 74, 39.2, 74, 39.2, 81, 31.8, 81], angle, 48, 48, scale))), fill=255)
    m.shape(m.mask(hook), "gold", 1.4)


def star(m, x, y, r, metal):
    m.poly(star_points(x, y, r), metal, 1.1)


def trophy(m, metal, scale=1.0, cy=48.0):
    f = lambda v: [48 + (c - 48) * scale if i % 2 == 0 else cy + (c - 48) * scale for i, c in enumerate(v)]
    def handles(d, p):
        for x0, x1 in ((21, 43), (53, 75)):
            d.ellipse(p(*f([x0, 24, x1, 47])), outline=255, width=int(3.8 * scale * U))
    m.shape(m.mask(handles), metal, 1.2)
    m.poly(f([42, 66, 54, 66, 58, 73, 38, 73]), metal, 1.2)
    m.poly(f([45, 52, 51, 52, 52.5, 67, 43.5, 67]), metal, 1.2)
    cup = [30, 21, 66, 21] + [c for i in range(13) for c in (48 + 18 * math.cos(i * math.pi / 12) * (1 - .1 * math.sin(i * math.pi / 12)), 32 + 24 * math.sin(i * math.pi / 12))]
    m.poly(f(cup), metal, 2.4)
    m.shape(m.mask(lambda d, p: d.rounded_rectangle(p(*f([28, 18.5, 68, 24])), 2 * U, fill=255)), metal, 1)
    m.shape(m.mask(lambda d, p: d.rounded_rectangle(p(*f([34, 72, 62, 79])), 1.5 * U, fill=255)), "dark", 1)


def bottle(m):
    m.shape(m.mask(lambda d, p: d.rounded_rectangle(p(42.5, 17, 53.5, 26), 1.5 * U, fill=255)), "wood", 1)
    m.shape(m.mask(lambda d, p: (d.rectangle(p(42.5, 25, 53.5, 40), fill=255), d.ellipse(p(33, 34, 63, 60), fill=255), d.rounded_rectangle(p(33, 46, 63, 77), 5 * U, fill=255), d.rounded_rectangle(p(40.5, 25, 55.5, 29), U, fill=255))), "glass", 2.6)
    m.poly(rotated([39, 48, 57, 48, 57, 70, 39, 70], -9, 48, 59), "bone", 1)
    for i, w in enumerate((13, 11, 13, 8)):
        x0, y0 = 41.5, 53 + i * 4
        m.over(np.array((96, 62, 44.0)), m.mask(lambda d, p: d.line(p(*rotated([x0, y0, x0 + w, y0], -9, 48, 59)), fill=255, width=int(1.2 * U))))
    m.over(np.full(3, 255.0), m.mask(lambda d, p: d.rounded_rectangle(p(35.5, 47, 37.5, 68), U, fill=255)) * .45)


def cloud(m):
    m.poly((50, 50, 60, 50, 53, 61, 60, 61, 42, 80, 46.5, 66, 40, 66), "gold", 1.2)
    m.shape(m.mask(lambda d, p: ([d.ellipse(p(x - r, y - r, x + r, y + r), fill=255) for x, y, r in ((32, 45, 10), (45, 36, 14), (61, 41, 11.5), (67, 48, 7.5))], d.rounded_rectangle(p(24, 43, 73, 55), 6 * U, fill=255))), "silver", 3)
    for x in (30, 38, 64):
        m.over(np.array((150, 206, 255.0)), m.mask(lambda d, p: d.line(p(x, 60, x - 3.5, 70), fill=255, width=int(1.8 * U))) * .9)


def dice(m):
    def die(cx, cy, a, side, pips, material):
        h = side / 2
        q = rotated([cx - h, cy - h, cx + h, cy - h, cx + h, cy + h, cx - h, cy + h], a, cx, cy)
        im = m.mask(lambda d, p: d.polygon(p(*q), fill=255))
        m.shape(np.clip((blur(im, 1.1) - .42) * 6, 0, 1), material, 1.8)
        for x, y in pips:
            c = rotated([cx + x * side * .27, cy + y * side * .27], a, cx, cy)
            m.dot(c[0], c[1], side * .095, (255, 250, 240) if material == "red" else (120, 14, 24))
    die(38, 41, -14, 31, ((-1, -1), (1, -1), (0, 0), (-1, 1), (1, 1)), "red")
    die(59, 59, 18, 29, ((-1, -1), (-1, 0), (-1, 1), (1, -1), (1, 0), (1, 1)), "bone")


def skull(m):
    for x, c in ((29, "green"), (39, "red"), (48, "gold"), (57, "red"), (67, "green")):  # as penas do vodu
        a = (x - 48) * 2.1
        m.poly(rotated([48, 12, 52.4, 24, 50, 40, 46, 40, 43.6, 24], a, 48, 48), c, 1.2)
    m.shape(m.mask(lambda d, p: (d.ellipse(p(28, 28, 68, 64), fill=255), d.rounded_rectangle(p(37, 54, 59, 75), 4 * U, fill=255))), "bone", 3)
    ink = np.array((40, 12, 54.0))
    m.over(ink, m.mask(lambda d, p: (d.ellipse(p(33, 42, 45.5, 56), fill=255), d.ellipse(p(50.5, 42, 63, 56), fill=255), d.polygon(p(48, 55, 51, 62, 45, 62), fill=255), [d.line(p(x, 65, x, 75), fill=255, width=int(1.3 * U)) for x in (42, 46, 50, 54)])))
    for x in (39.2, 56.8):
        m.over(np.array((176, 90, 255.0)), blur(m.disc(x, 49.5, 3.4), .9))
        m.dot(x, 49.5, 1.7, (250, 232, 255))


def panda(m):
    m.poly(star_points(48, 48, 35, .72, 14), "gold", 1.4)  # os fogos
    m.poly(star_points(48, 48, 29, .76, 14, .22), "red", 1.2)
    for x in (31, 65):
        m.shape(m.disc(x, 34, 7.5), "dark", 1.8)
    m.shape(m.mask(lambda d, p: d.ellipse(p(26, 29, 70, 68), fill=255)), "bone", 3.4)
    m.over(np.array((26, 24, 36.0)), m.mask(lambda d, p: (d.polygon(p(*rotated([31, 41, 37, 38, 44, 45, 43, 53, 36, 55, 31, 49], 0, 48, 48)), fill=255), d.polygon(p(65, 41, 59, 38, 52, 45, 53, 53, 60, 55, 65, 49), fill=255), d.ellipse(p(43.5, 53, 52.5, 59), fill=255), d.arc(p(40, 54, 48.5, 64), 20, 130, fill=255, width=int(1.4 * U)), d.arc(p(47.5, 54, 56, 64), 50, 160, fill=255, width=int(1.4 * U)))))
    for x in (39.5, 56.5):
        m.dot(x, 47, 2.4, (255, 186, 40))
        m.dot(x, 47, 1.1, (20, 10, 10))


def owl(m):
    gear = m.mask(lambda d, p: (d.ellipse(p(20, 20, 76, 76), fill=255), [d.polygon(p(*rotated([44, 13.5, 52, 13.5, 54, 23, 42, 23], a, 48, 48)), fill=255) for a in range(0, 360, 36)]))
    m.shape(gear, "bronze", 1.8)
    m.shape(m.disc(48, 48, 23), "dark", 1.4)
    m.poly((25, 27, 41, 36, 48, 42, 55, 36, 71, 27, 68, 52, 60, 64, 48, 74, 36, 64, 28, 52), "silver", 2)
    for x in (38.5, 57.5):
        m.shape(m.disc(x, 48, 8.4), "dark", 1)
        m.over(np.array((255, 214, 30.0)), blur(m.disc(x, 48, 6.2), .5))
        m.over(np.array((255, 252, 190.0)), m.disc(x - .8, 47.2, 3))
        m.dot(x, 48, 2.1, (30, 10, 0))
    m.over(np.array((22, 24, 36.0)), m.mask(lambda d, p: (d.polygon(p(28, 35, 46, 43, 45, 46, 29, 41), fill=255), d.polygon(p(68, 35, 50, 43, 51, 46, 67, 41), fill=255))))
    m.poly((43.5, 52, 52.5, 52, 48, 66), "gold", 1.2)


def mask_emblem(m, cx, cy, s, material="blue"):  # a máscara de guaxinim
    pts = [(-20, -13), (-10, -7.5), (0, -9.5), (10, -7.5), (20, -13), (17, 1), (8, 8), (0, 11), (-8, 8), (-17, 1)]
    m.poly([c for x, y in pts for c in (cx + x * s, cy + y * s)], material, 1.1)
    for k in (-1, 1):
        m.over(np.array((255, 244, 206.0)), m.mask(lambda d, p: d.polygon(p(cx + k * 14 * s, cy - 4.5 * s, cx + k * 3.5 * s, cy + 1.5 * s, cx + k * 10 * s, cy + 2.6 * s), fill=255)))


def open_book(m):
    m.poly((17, 33, 48, 37, 79, 33, 79, 68, 48, 73, 17, 68), "wood", 1.4)
    for k in (-1, 1):
        edge = [(48 + k * 28 * t, 34 - 4.5 * math.sin(math.pi * min(t * 1.15, 1)) + 1.5 * t) for t in np.linspace(0, 1, 16)]
        pts = [c for x, y in edge for c in (x, y)] + [c for x, y in edge[::-1] for c in (x, y + 34)]
        m.poly(pts, "bone", 1.5)
    ink = np.array((112, 84, 66.0))
    for i in range(5):  # só a página da esquerda está escrita: metade do caminho
        m.over(ink, m.mask(lambda d, p: d.line(p(25, 39 + i * 5, 43 - (i == 4) * 8, 38.5 + i * 5), fill=255, width=int(1.4 * U))))
    m.over(ink, m.mask(lambda d, p: d.rounded_rectangle(p(54, 38, 71, 60), 2 * U, outline=255, width=int(.8 * U))) * .5)
    m.poly((45.8, 30, 50.2, 30, 50.2, 80, 48, 76, 45.8, 80), "red", .8)


def closed_book(m):
    m.poly((31, 22, 66, 22, 66, 74, 31, 74), "bone", 1)
    m.shape(m.mask(lambda d, p: d.rounded_rectangle(p(27, 20, 64, 72), 2.5 * U, fill=255)), "wood", 1.6)
    m.shape(m.mask(lambda d, p: (d.polygon(p(64, 20, 54, 20, 64, 30), fill=255), d.polygon(p(64, 72, 54, 72, 64, 62), fill=255), d.rectangle(p(27, 20, 32.5, 72), fill=255))), "gold", 1)
    m.shape(m.disc(48.3, 46, 13), "gold", 1.4)
    mask_emblem(m, 48.3, 46, .56)


def heart(m):
    pts = [c for i in range(160) for c in (48 + 1.78 * 16 * math.sin(i * math.pi / 80) ** 3, 45.5 - 1.78 * (13 * math.cos(i * math.pi / 80) - 5 * math.cos(i * math.pi / 40) - 2 * math.cos(3 * i * math.pi / 80) - math.cos(i * math.pi / 20)))]
    m.poly(pts, "red", 4)
    m.over(np.full(3, 255.0), blur(m.mask(lambda d, p: d.ellipse(p(*[29, 27, 40, 36]), fill=255)), .9) * .6)
    mask_emblem(m, 48, 47, .82)


def horseshoe(m, angle, scale, dx, dy, metal):
    f = lambda v: rotated(v, angle, 48, 48, scale, dx, dy)
    mid = [(48 + 17 * math.cos(math.radians(a)) * (1 - .22 * max(0, math.sin(math.radians(a)))), 44 + 21 * math.sin(math.radians(a))) for a in range(-232, 53, 4)]
    def shoe(d, p):
        for i, (x, y) in enumerate(mid):
            q = (5 + 1.2 * math.sin(i / (len(mid) - 1) * math.pi)) * scale
            c = f([x, y])
            d.ellipse(p(c[0] - q, c[1] - q, c[0] + q, c[1] + q), fill=255)
    m.shape(m.mask(shoe), metal, 1.9)
    for i in range(5, len(mid) - 4, 10):
        c = f(list(mid[i]))
        m.dot(c[0], c[1], 1.35 * scale, (34, 24, 20))


def coins(m):
    for x, y, n in ((35, 70, 4), (61, 70, 6)):
        for i in range(n):
            cy = y - i * 5
            m.shape(m.mask(lambda d, p: (d.ellipse(p(x - 12.5, cy - 5, x + 12.5, cy + 5), fill=255), d.rectangle(p(x - 12.5, cy - 4.4, x + 12.5, cy), fill=255), d.ellipse(p(x - 12.5, cy - 9.4, x + 12.5, cy + .6), fill=255))), "gold", .9)
    m.shape(m.disc(38, 37, 15.5), "gold", 1.8)
    m.shape(m.disc(38, 37, 12), "bronze", .8, False)
    star(m, 38, 37.5, 9.5, "gold")


def camera(m):
    m.poly((37, 34, 41, 25, 55, 25, 59, 34), "silver", 1.2)
    m.shape(m.mask(lambda d, p: d.rounded_rectangle(p(19, 31, 77, 69), 5 * U, fill=255)), "silver", 2)
    m.shape(m.mask(lambda d, p: d.rectangle(p(19.5, 41, 76.5, 60), fill=255)), "red", .8, False)
    m.shape(m.mask(lambda d, p: d.rounded_rectangle(p(64, 34, 72.5, 39), U, fill=255)), "bone", .7, False)
    m.shape(m.disc(48, 50, 16), "silver", 1.4)
    m.shape(m.disc(48, 50, 12.8), "dark", 1.4, False)
    m.shape(m.disc(48, 50, 9.4), "blue", 3.2, False)
    m.dot(44.6, 46.4, 2.3, (255, 255, 255), .9)
    m.dot(51.5, 53.4, 1.2, (255, 255, 255), .5)


def impact(m):
    m.poly(star_points(63, 33, 19, .52, 9, .2), "gold", 1)
    m.poly(star_points(63, 33, 11.5, .55, 9, .5), "red", .8)


def sparkle(m, x, y, r):
    m.over(np.array((214, 244, 255.0)), blur(m.disc(x, y, r * .5), r * .28) * .8)
    m.over(np.full(3, 255.0), m.mask(lambda d, p: d.polygon(p(*star_points(x, y, r, .13, 4)), fill=255)))


def one_key(m): key(m, "gold", -38)


def three_keys(m):
    m.shape(m.mask(lambda d, p: d.ellipse(p(37, 23, 59, 45), outline=255, width=int(2.8 * U))), "silver", .9)
    for a, metal in ((128, "bronze"), (52, "silver"), (90, "gold")):
        key(m, metal, a, .7, 0 if a == 90 else (7 if a < 90 else -7), 9)


def complete(m):
    trophy(m, "silver", .84, 53)
    for x, y, r in ((29, 28, 6.4), (48, 21.5, 8), (67, 28, 6.4)):
        star(m, x, y, r, "gold")


def raccoon_trophy(m):
    trophy(m, "platinum", .88, 50)
    mask_emblem(m, 48, 39.5, .74)
    for x, y, r in ((27, 27, 7.5), (71, 31, 5.5), (66, 62, 4.5), (31, 60, 3.6)):
        sparkle(m, x, y, r)


def two_canes(m):
    cane(m, -42, 1, .9)
    cane(m, -42, -1, .9)


def one_cane(m):
    impact(m)
    cane(m, 34, 1, .86)


def shoes(m):
    horseshoe(m, -16, .8, -8, -3, "silver")
    horseshoe(m, 14, .8, 8, 4, "gold")


ICONS = [("bronze", "blue", 0, one_key), ("gold", "blue", 1, three_keys), ("bronze", "teal", 0, lambda m: vault(m, "silver", 28)), ("gold", "teal", 1, lambda m: vault(m, "gold", 22.5)),
         ("bronze", "orange", 0, lambda m: clock(m, "silver", 23, 52)), ("gold", "orange", 1, lambda m: clock(m, "gold", 18.5, 51)), ("silver", "green", 0, complete), ("silver", "night", 0, bottle),
         ("silver", "green", 0, cloud), ("silver", "purple", 0, dice), ("silver", "purple", 0, skull), ("silver", "night", 0, panda), ("gold", "red", 0, owl), ("silver", "teal", 0, open_book),
         ("gold", "red", 1, closed_book), ("silver", "night", 0, heart), ("bronze", "green", 0, shoes), ("silver", "purple", 0, coins), ("bronze", "red", 0, one_cane), ("silver", "red", 0, two_canes),
         ("bronze", "teal", 0, camera), ("platinum", "white", 1, raccoon_trophy)]


def paint(i):
    tier, field, laurel, draw = ICONS[i]
    medal = Medal(tier, field, bool(laurel))
    draw(medal)
    return medal.image()


if __name__ == "__main__":
    atlas = Image.new("RGBA", (S * len(ICONS), S))
    with multiprocessing.Pool(4) as pool:
        for i, one in enumerate(pool.map(paint, range(len(ICONS)), 1)):
            atlas.paste(one, (i * S, 0))
    atlas.save(pathlib.Path(__file__).resolve().parents[2] / "src/port/launcher/conquistas.png", optimize=True)
    if len(sys.argv) > 1:
        sheet = Image.new("RGB", (S * 6, S * 4 + 70), (12, 16, 40))
        for i in range(len(ICONS)):
            one = atlas.crop((i * S, 0, i * S + S, S))
            sheet.paste(one, (i % 6 * S, i // 6 * S), one)
            small = one.resize((52, 52), Image.LANCZOS)
            sheet.paste(small, (i * 52 + 2, S * 4 + 10), small)
        sheet.save(sys.argv[1])
