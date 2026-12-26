"""Relatório do perfilador (SLY_PROFILE): agrupa as amostras por função com o llvm-symbolizer.

Uso: python scripts/profile_report.py <arquivo do SLY_PROFILE> <sly_game.exe> [quantas] [--lines]
(--lines agrupa por linha de código em vez de função)
"""
import collections
import glob
import os
import subprocess
import sys


def main():
    prof, exe = sys.argv[1], sys.argv[2]
    top = int(sys.argv[3]) if len(sys.argv) > 3 and sys.argv[3].isdigit() else 40
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    sym = glob.glob(os.path.join(root, "toolchain", "llvm-mingw-*", "bin", "llvm-symbolizer.exe"))[0]
    counts, total, outside, callers, jit = {}, 0, {}, {}, {}
    for line in open(prof):
        if line.startswith("#"):
            total = int(line.split()[-1])
            continue
        a, n = line.rsplit(None, 1)
        if a.startswith("@"):
            outside[a[1:]] = int(n)
            continue
        if a.startswith("J"):
            jit[int(a[1:], 16)] = int(n)
            continue
        if a.startswith("C"):
            callers[int(a[1:], 16)] = int(n)
            continue
        counts[int(a, 16)] = int(n)
    objdump = sym.replace("llvm-symbolizer", "llvm-objdump")
    header = subprocess.run([objdump, "-p", exe], capture_output=True, text=True).stdout
    image_base = int(next(l.split()[1] for l in header.splitlines() if l.startswith("ImageBase")), 16)
    addrs = [a for a in counts if a]
    lines_mode = "--lines" in sys.argv
    out = subprocess.run([sym, "--obj=" + exe, "--functions=linkage", "--no-inlines", "--demangle"],
                         input="\n".join(hex(a + image_base) for a in addrs), capture_output=True, text=True).stdout
    blocks = [b.splitlines() for b in out.strip().split("\n\n")]
    by_func = collections.Counter()
    for a, b in zip(addrs, blocks):
        name = b[0] if b else "?"
        if lines_mode and len(b) > 1:
            name = name.split("(")[0][-40:] + "  " + b[1].replace("\\", "/").split("/")[-1]
        by_func[name] += counts[a]
    by_module = collections.Counter()
    for key, n in outside.items():
        by_module["[" + key.split("+")[0] + "]"] += n
    by_func.update(by_module)
    print(f"amostras: {total}")
    for name, n in by_func.most_common(top):
        print(f"{100.0 * n / max(total, 1):6.2f}%  {n:7d}  {name[:110]}")
    print("pontos quentes fora do exe (módulo+página de 256 bytes):")
    hot_outside(outside)
    if "--jit" in sys.argv and jit:
        jit_report(sys.argv[sys.argv.index("--jit") + 1], jit)
    if callers:
        caddrs = list(callers)
        out = subprocess.run([sym, "--obj=" + exe, "--functions=linkage", "--demangle"],
                             input="\n".join(hex(a - 1 + image_base) for a in caddrs), capture_output=True, text=True).stdout
        cblocks = [b.splitlines() for b in out.strip().split("\n\n")]
        by_caller = collections.Counter()
        for a, b in zip(caddrs, cblocks):
            # a função mais interna (com inlines) e a linha
            name = (b[0] if b else "?")[:70] + ("  " + b[1].replace("\\", "/").split("/")[-1] if len(b) > 1 else "")
            by_caller[name] += callers[a]
        print("chamadores das amostras fora do exe (estimativa pela pilha):")
        for name, n in by_caller.most_common(15):
            print(f"         {n:7d}  {name[:120]}")


def jit_report(map_path, jit):
    """Amostras no código do JIT da VU1 por par (SLY_JIT_MAP) e por opcode upper/lower."""
    import bisect
    entries = {}
    for line in open(map_path):
        parts = line.split()
        if len(parts) == 4:
            entries[int(parts[0], 16)] = (int(parts[1], 16), int(parts[2], 16), int(parts[3], 16))
    addrs = sorted(entries)
    by_upper, by_lower, by_pc = collections.Counter(), collections.Counter(), collections.Counter()
    total = sum(jit.values())
    mapped = 0
    for a, n in jit.items():
        i = bisect.bisect_right(addrs, a) - 1
        if i < 0 or a - addrs[i] > 4096:
            continue
        pc, lower, upper = entries[addrs[i]]
        mapped += n
        op = upper & 0x3F
        uk = f"upper 0x{op:02X}" if op < 0x3C else f"upper esp 0x{(((upper >> 6) & 0x1F) << 2) | (op & 3):02X}"
        by_upper[uk] += n
        l7 = lower >> 25
        if l7 == 0x40:
            lop = lower & 0x3F
            lk = f"lower esp 0x{(((lower >> 6) & 0x1F) << 2) | (lop & 3):02X}" if lop >= 0x3C else f"lower 0x40/0x{lop:02X}"
        else:
            lk = f"lower 0x{l7:02X}"
        by_lower[lk] += n
        by_pc[pc & ~0x3F] += n
    print(f"código do JIT: {total} amostras, {mapped} mapeadas a pares da VU1")
    for title, counter in (("por upper", by_upper), ("por lower", by_lower), ("por trecho de 8 pares (pc)", by_pc)):
        print("  " + title + ":")
        for k, n in counter.most_common(12):
            print(f"    {100.0 * n / max(total, 1):6.2f}%  {n:7d}  {k if isinstance(k, str) else hex(k)}")


def hot_outside(outside, top=15):
    for key, n in sorted(outside.items(), key=lambda kv: -kv[1])[:top]:
        print(f"         {n:7d}  {key}")


if __name__ == "__main__":
    main()
