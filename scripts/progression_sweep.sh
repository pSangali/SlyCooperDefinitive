#!/bin/bash
# Varredura de progressão, dois testes por fase:
#   chave: coleta a chave no quadro 500 (depois da abertura) e espera a troca de mundo que o jogo faz sozinho;
#   saida: leva o jogador para cima de uma saída (classe 0x7D) para ela armar, e depois para dentro.
# uso: scripts/progression_sweep.sh <pasta de logs> [fase...]     (padrão: 0 a 45; Git Bash)
# Sem desenho (o GS não liga): só confere a lógica, e cabem várias em paralelo.
# SLY_ISO: caminho da ISO (padrão: Downloads). JOBS: em paralelo (2; mais que isso esquenta demais a CPU). EXIT_N: índice da saída (0).
# TESTS: "chave saida" (padrão) ou só um deles.
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -n "$1" ] || { echo "uso: $0 <pasta de logs> [fase...]"; exit 2; }
mkdir -p "$1" && OUT="$(cd "$1" && pwd)" || exit 2
shift
[ $# -gt 0 ] || set -- $(seq 0 45)
ISO="${SLY_ISO:-$(ls "$HOME"/Downloads/Sly*/*.iso | head -1)}"
export SLY_ISO="$(cygpath -w "$ISO")"
export PATH="$(ls -d "$ROOT"/toolchain/llvm-mingw-*/ | head -1)i686-w64-mingw32/bin:$PATH"
export SDL_AUDIO_DRIVER=dummy SLY_SKIP_MOVIES=1 SLY_WINDOW=0 SLY_INPUT_EXIT=1
export SLY_INPUT="$(cygpath -w "$ROOT/tests/input/wait_1100.txt")"
N="${EXIT_N:-0}"
export GOTO="500:7D:$N:${EXIT_UP:-600},650:7D:$N:100"
cd "$ROOT/build/game32" || exit 2

run_one() {
  local L=$1 T=$2 log="$OUT/fase_$1_$2.log" code first last n obj bad v
  export SLY_LEVEL=$L SLY_SAVES="$(cygpath -w "$OUT/saves_$L$T")"
  if [ $T = chave ]; then export SLY_COLLECT_KEY=500; else export SLY_GOTO="$GOTO"; fi
  timeout 120 ./sly_game.exe > "$log" 2>&1
  code=$?
  if [ $T = chave ]; then obj=$(grep -a '\[chave\]' "$log" | head -1 | cut -d: -f2-)
  else obj=$(grep -a '\[goto\]' "$log" | head -1 | cut -d: -f2- | grep -o 'objeto .*0x7D\|classe .*'); fi
  # trocas depois da carga da própria fase
  v=$(grep -a '\[mundo\]' "$log" | sed -n '2,$p' | sed -n 's/.*quadro \([0-9]*\):.*entrada \([0-9-]*\).*/\1→\2/p' | tr '\n' ' ')
  grep -aq 'roteiro terminou' "$log" || bad="NÃO TERMINOU"
  bad="$bad $(grep -a 'erro fatal\|exceção' "$log" | head -1)"
  echo "fase $L $T: código $code |${obj:- objeto não procurado (sem jogador)} | trocas: ${v:-nenhuma} $bad"
}
export -f run_one; export OUT
for T in ${TESTS:-chave saida}; do for L in "$@"; do echo "$L $T"; done; done \
  | xargs -P "${JOBS:-2}" -L1 bash -c 'run_one $0 $1' | tee "$OUT/resumo.txt"
