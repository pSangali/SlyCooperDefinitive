"""Gera src/port/app.ico a partir de tools/port/icons/app_original.jpeg (imagem do usuário: quadrado azul em fundo branco).

Uso: python tools/port/make_app_icon.py. Precisa do Pillow.
"""
import io
import pathlib
import struct

from PIL import Image, ImageDraw

BOX, RADIUS = (298, 298, 1302, 1302), 164  # o quadrado na imagem, já sem a linha clara da borda, e o raio dos cantos
CLOSE = (435, 435, 1195, 1195)             # nos tamanhos pequenos, só a máscara e o cajado
SIZES = (256, 128, 64, 48, 40, 32, 24, 20, 16)

root = pathlib.Path(__file__).resolve().parents[2]
art = Image.open(root / "tools/port/icons/app_original.jpeg").convert("RGB")


def picture(size):
    im = art.crop(CLOSE if size <= 32 else BOX)
    side = im.width
    mask = Image.new("L", (side * 2, side * 2))
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, side * 2 - 1, side * 2 - 1), RADIUS * side * 2 // (BOX[2] - BOX[0]), fill=255)
    im = im.resize((size, size), Image.LANCZOS)
    im.putalpha(mask.resize((size, size), Image.LANCZOS))
    return im


entries, data = b"", b""
for size in SIZES:
    im = picture(size)
    out = io.BytesIO()
    if size == 256:
        im.save(out, "PNG", optimize=True)
    else:  # BMP de 32 bits com a máscara de 1 bit: todo programa lê
        out.write(struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0))
        out.write(im.transpose(Image.FLIP_TOP_BOTTOM).tobytes("raw", "BGRA"))
        out.write(bytes((size + 31) // 32 * 4 * size))
    b = out.getvalue()
    entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(b), 6 + 16 * len(SIZES) + len(data))
    data += b
(root / "src/port/app.ico").write_bytes(struct.pack("<HHH", 0, 1, len(SIZES)) + entries + data)
print("app.ico:", (6 + len(entries) + len(data)) // 1024, "KB")
