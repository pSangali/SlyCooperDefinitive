#!/usr/bin/env bash
# Diagnóstico: regenera o decomp, compila o build com AddressSanitizer (build/game32-asan) e roda o
# jogo contra a ISO; imprime o primeiro erro de memória resumido.
# Uso: tools/port/asan_run.sh "<caminho da ISO>" [segundos]
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ISO="${1:?caminho da ISO}"; SECS="${2:-60}"
CM="$(find /c/Users/*/AppData/Local/Microsoft/WinGet/Packages/Kitware.CMake* -name cmake.exe 2>/dev/null | head -1)"
python -I "$ROOT/tools/port/prepare_decomp.py" | tail -1
"$CM" --build "$ROOT/build/game32-asan" --target sly_game_exe 2>&1 | grep -E "error" | head -5
cd "$ROOT/build/game32-asan"
TC="$(ls -d "$ROOT"/toolchain/llvm-mingw-*/ | head -1)"
SLY_TRACE="${SLY_TRACE:-1}" PATH="${TC}i686-w64-mingw32/bin:$PATH" ASAN_OPTIONS="symbolize=1:detect_leaks=0" \
  ASAN_SYMBOLIZER_PATH="$(cygpath -w "${TC}bin/llvm-symbolizer.exe")" \
  timeout "$SECS" ./sly_game.exe "$ISO" > asan.out 2> asan.err
echo "saída: $?"
if grep -q "ERROR: AddressSanitizer" asan.err; then
  grep -m1 -A1 "ERROR: AddressSanitizer" asan.err | cut -c1-160
  grep -E "^\s+#[0-9]+ " asan.err | grep -v "asan_\|crtexe\|ntdll\|KERNEL" | head -8 | sed "s#$(cygpath -m "$ROOT")/##g" | cut -c1-170
  grep -m3 "is located" asan.err | sed "s#$(cygpath -m "$ROOT")/##g" | cut -c1-200
else
  tail -c 1500 asan.err
fi
