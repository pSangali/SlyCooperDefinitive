"""Monta distribuir/: a pasta para entregar a outras pessoas, e o .zip dela. Nunca a jogo/, que tem os saves e as opções de quem joga.

Uso: python tools/port/make_release.py [saída], depois de compilar build/game32. O que muda em relação a jogo/:
- o executável vai sem a informação de depuração (era a maior parte, e levava os caminhos deste computador). O completo, que traduz os
  endereços de falhas.txt em linhas do código, fica guardado em work/simbolos;
- vão as licenças do que é de outros autores (LICENCAS.txt).
No fim confere arquivo por arquivo: só o que está na lista, nada com o nome do usuário, nada do disco.
"""
import getpass
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import zipfile

root = pathlib.Path(__file__).resolve().parents[2]
out = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / "distribuir"
folder, archive = out / "Sly Cooper", out / "Sly Cooper.zip"
built = root / "build/game32"
llvm = next(root.glob("toolchain/llvm-mingw-*"))
FILES = {"Sly Cooper.exe", "SDL3.dll", "libc++.dll", "libunwind.dll", "LEIA-ME.txt", "LICENCAS.txt"}
TOOLS = {"LICENCAS.txt", "realesrgan-ncnn-vulkan.exe", "vcomp140.dll", "models/realesr-animevideov3-x3.bin", "models/realesr-animevideov3-x3.param",
         "models/realesrgan-x4plus.bin", "models/realesrgan-x4plus.param"}

if folder.exists():  # só apaga o que este roteiro mesmo cria: alguém pode ter jogado ali
    extra = {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()} - FILES - {"ferramentas/" + t for t in TOOLS}
    if extra:
        sys.exit(f"{folder} tem arquivos que não são daqui; tire-os antes: {sorted(extra)[:5]}")
    shutil.rmtree(folder)
(folder / "ferramentas/models").mkdir(parents=True)

whole = (built / "sly_game.exe").read_bytes()
version = hashlib.sha1(whole).hexdigest()[:10]
symbols = root / "work/simbolos" / f"sly_game_{version}.exe"
symbols.parent.mkdir(parents=True, exist_ok=True)
symbols.write_bytes(whole)
exe = folder / "Sly Cooper.exe"
exe.write_bytes(whole)
subprocess.run([llvm / "bin/llvm-strip.exe", "--strip-all", exe], check=True)

for dll in ("SDL3.dll", "libc++.dll", "libunwind.dll"):
    shutil.copyfile(built / dll, folder / dll)
for tool in TOOLS:
    shutil.copyfile(root / "third_party/realesrgan" / tool, folder / "ferramentas" / tool)
shutil.copyfile(root / "docs/LEIA-ME.txt", folder / "LEIA-ME.txt")

text = lambda p: (root / p).read_text(encoding="utf-8", errors="replace")
comment = lambda s: "\n".join(re.sub(r"^\s*(/\*!?|\*/|\*)? ?", "", line) for line in s.splitlines()).strip()
parts = [
    ("Este projeto", "Projeto de fã, gratuito e não oficial. Sly Cooper é marca da Sony Interactive Entertainment, dona do jogo original; nem ela nem a\n"
     "Sucker Punch Productions participam ou aprovam. As imagens, os sons, os vídeos e as fases não vêm aqui: saem do disco de quem joga, que\n"
     "precisa ter o seu.\n\n"
     "Fan-made, free and unofficial. Sly Cooper is a trademark of Sony Interactive Entertainment, which owns the original game; neither it nor\n"
     "Sucker Punch Productions is affiliated with or endorses this project. You need your own game disc.\n\n"
     "O código escrito para este port está sob a licença abaixo. Ela não vale para o que é da Sony: nome, logotipo, personagens e imagens.\n\n" + text("LICENSE")),
    ("Decompilação do jogo (sly1-decomp e sly1): CC0 1.0", "O texto da licença: https://creativecommons.org/publicdomain/zero/1.0/legalcode\n"
     "Ela cobre o trabalho de quem escreveu a decompilação, não o jogo original."),
    ("SDL3", text("third_party/SDL3/LICENSE.txt")),
    ("LLVM (libc++, libunwind, compiler-rt) e mingw-w64", (llvm / "LICENSE.TXT").read_text(encoding="utf-8", errors="replace")),
    ("xxHash", comment(text("src/port/libs/xxhash.h").split("*/")[0])),
    ("stb_image, stb_image_write e stb_dxt", "MIT License\nCopyright (c) 2017 Sean Barrett" + text("src/port/libs/stb_image.h").split("Copyright (c) 2017 Sean Barrett")[1].split("-----")[0].rstrip()),
    ("bcdec", "MIT License\n\nCopyright (c) 2022 Sergii Kudlai" + text("src/port/libs/bcdec.h").split("Copyright (c) 2022 Sergii Kudlai")[1].split("-----")[0].rstrip()),
    ("Real-ESRGAN, ncnn e o que eles usam", "Estão em ferramentas/LICENCAS.txt."),
]
(folder / "LICENCAS.txt").write_text("\n\n".join(f"{'=' * 80}\n{n}\n{'=' * 80}\n\n{t.strip()}" for n, t in parts) + "\n", encoding="utf-8-sig", newline="\r\n")

# A conferência.
got = {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()}
wanted = FILES | {"ferramentas/" + t for t in TOOLS}
problems = [f"a mais ou a menos: {sorted(got ^ wanted)}"] if got != wanted else []
names = {getpass.getuser().lower(), str(pathlib.Path.home()).lower(), os.environ.get("COMPUTERNAME", "").lower()} - {""}
for p in sorted(folder.rglob("*")):
    if not p.is_file():
        continue
    data = p.read_bytes().replace(b"pSangali", b"").replace("pSangali".encode("utf-16-le"), b"")  # o nome dos créditos, que é para aparecer
    low = data.lower()
    for n in names:
        if n.encode() in low or n.replace("\\", "/").encode() in low or n.encode("utf-16-le") in low:
            problems.append(f"{p.name}: tem o nome do usuário ou do computador")
if problems:
    sys.exit("NÃO distribuir:\n" + "\n".join(problems))
archive.unlink(missing_ok=True)
with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for name in sorted(got):
        z.write(folder / name, f"Sly Cooper/{name}")
print(f"{folder}: {sum(p.stat().st_size for p in folder.rglob('*') if p.is_file()) >> 20} MB; {archive.name}: {archive.stat().st_size >> 20} MB; símbolos: {symbols.name}")
