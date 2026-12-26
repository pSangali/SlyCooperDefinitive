"""Embute os ícones refeitos da interface (Bentley, os botões L1, R1, L2 e R2, os contornos dos símbolos da fase) e o logo.

As imagens de tools/port/icons são redesenhos em alta (8 pixels por texel), fiéis à arte do jogo. Gera src/port/icons_data.inc,
que gs_textures.cpp põe por cima do atlas HD ao carregar. Uso: python tools/port/make_icons.py. Precisa do Pillow.
"""
import io
import pathlib

from PIL import Image

SCALE = 8  # pixels por texel

# (hash dos dados do atlas, largura e altura dele, x e y do canto em texels com a imagem em pé, arquivo)
ICONS = [
    (0x81F7CC3AC575FE94, 512, 128, 307, 64, "bentley"),
    (0xD5617F6A7CA3FE47, 256, 128, 1, 39, "l1"),
    (0xD5617F6A7CA3FE47, 256, 128, 38, 39, "r1"),
    (0xD5617F6A7CA3FE47, 256, 128, 75, 34, "l2"),
    (0xD5617F6A7CA3FE47, 256, 128, 112, 34, "r2"),
    # contornos dos três símbolos ao lado do nome da fase
    (0x5D6896D35DDC5AB8, 512, 64, 317, 0, "contorno_chave"),
    (0x5D6896D35DDC5AB8, 512, 64, 442, 0, "contorno_cofre"),
    (0x81F7CC3AC575FE94, 512, 128, 428, 64, "contorno_ampulheta"),
    # o logo da tela de título, com "Definitive Edition": ocupa a imagem inteira
    (0x738F005710A6A15D, 256, 128, 0, 0, "logo"),
]


def main():
    root = pathlib.Path(__file__).resolve().parents[2]
    text = ["// Gerado por tools/port/make_icons.py: não editar.\n"]
    rows = []
    for i, (data, aw, ah, x, y, name) in enumerate(ICONS):
        im = Image.open(root / "tools/port/icons" / f"{name}.png").convert("RGBA")
        w, h = im.width // SCALE, im.height // SCALE
        png = io.BytesIO()
        im.transpose(Image.FLIP_TOP_BOTTOM).save(png, "PNG", optimize=True)  # os atlas ficam de cabeça para baixo na memória
        b = png.getvalue()
        text.append(f"const unsigned char kIcon{i}[] = {{\n")
        text += [",".join(map(str, b[k:k + 40])) + ",\n" for k in range(0, len(b), 40)]
        text.append("};\n")
        rows.append(f"    {{0x{data:016X}ull, {aw}, {ah}, {x}, {ah - y - h}, {w}, {h}, kIcon{i}, sizeof kIcon{i}}},\n")
    text += ["const Icon kIcons[] = {\n", *rows, "};\n"]
    (root / "src/port/icons_data.inc").write_text("".join(text), encoding="utf-8", newline="\n")
    print("icons_data.inc:", sum(map(len, text)) // 1024, "KB")


main()
