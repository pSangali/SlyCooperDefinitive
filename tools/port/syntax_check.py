"""Compila (só sintaxe) cada unidade de build/decomp com Clang i686-pc-windows-msvc e agrupa erros.
Uso: python -I tools/port/syntax_check.py <clang> [unidade ...]"""
import collections, concurrent.futures, re, subprocess, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[2]; D = ROOT / "build" / "decomp"
CLANG = sys.argv[1]
FLAGS = ["-fsyntax-only", "-w", "-ferror-limit=0", "--target=i686-w64-windows-gnu", "-mno-ms-bitfields", "-nostdinc",
         "-Iinclude", "-Isrc", "-fno-color-diagnostics", "-D__GNUC__=2", "-D__GNUC_MINOR__=9"]
ERR = re.compile(r"^(?P<f>[^\n]+?):(?P<l>\d+):\d+: error: (?P<m>.*)$", re.M)
def units():
    if len(sys.argv) > 2: return sys.argv[2:]
    return [str(p.relative_to(D)).replace("\\", "/") for d in ("src/game",) for p in sorted((D / d).glob("*.c*"))]
def one(u):
    lang = ["-x", "c", "-std=gnu99"] if u.endswith(".c") else ["-x", "c++", "-std=gnu++20", "-include", "port_prelude.h", "-Wno-register", "-Wno-c++11-narrowing"]
    r = subprocess.run([CLANG] + FLAGS + lang + [u], capture_output=True, text=True, cwd=D)
    return u, [(m["f"], int(m["l"]), m["m"]) for m in ERR.finditer(r.stderr)]
us = units(); by_msg = collections.Counter(); per = {}
with concurrent.futures.ThreadPoolExecutor(16) as ex:
    for u, errs in ex.map(one, us):
        per[u] = errs
        for f, l, m in errs: by_msg[re.sub(r"'[^']*'", "'X'", m)] += 1
bad = {u: e for u, e in per.items() if e}
print(f"unidades: {len(us)}  sem erro: {len(us)-len(bad)}  com erro: {len(bad)}  erros: {sum(len(e) for e in bad.values())}")
for m, c in by_msg.most_common(25): print(f"{c:5d}  {m[:150]}")
for u, e in sorted(bad.items(), key=lambda x: -len(x[1]))[:15]: print(f"  {len(e):4d} {u}  ex: {e[0][0]}:{e[0][1]} {e[0][2][:110]}")
