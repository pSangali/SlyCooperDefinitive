#!/usr/bin/env python3
"""Chamadas indiretas cujo tipo de ponteiro não bate com a função guardada no slot.

Na EABI do EE (MIPS) inteiros e floats vão em bancos de registradores separados: um tipo de ponteiro
(void*, f32, void*) e uma função (void*, void*, f32) são a mesma chamada. No x86 não. abi_scan.py
acha esses casos quando a função é convertida pelo nome; este script acha o outro lado: tipos de
função usados em chamadas indiretas (slot de tabela de métodos, campo de struct) que têm floats, e
as funções com o endereço tomado que têm os mesmos inteiros e floats em outra ordem.

É uma lista de suspeitos para revisão, não uma prova: a ligação slot → função não é resolvida aqui.
Uso: python -I tools/port/slot_scan.py build/decomp
"""
import re
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import abi_scan  # noqa: E402

# Ponteiros de função como campo de struct: ret (*name)(params);
FIELD_FN = re.compile(r"^[ \t]*([\w \t\*&:]+?)[ \t]*\([ \t]*\*[ \t]*(\w+)[ \t]*\)[ \t]*\(([^()\n]*)\)[ \t]*;", re.M)


def shape(params):
    cls = [abi_scan.classify(t) for t in params]
    return "".join(cls)


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "build/decomp")
    files, texts, funcs, typedefs = abi_scan.collect(root)
    # tipos indiretos: typedefs e campos de struct com float
    indirect = {}
    for name, (ret, params) in typedefs.items():
        s = shape(params)
        if "F" in s and "I" in s:
            indirect["typedef " + name] = s
    for p, text in texts.items():
        for m in FIELD_FN.finditer(text):
            params = tuple(abi_scan.param_type(x) for x in abi_scan.split_params(m.group(3)))
            s = shape(params)
            if "F" in s and "I" in s:
                indirect.setdefault("campo " + m.group(2), s)
    # funções com o endereço tomado (aparecem sem chamada: em tabelas, conversões, atribuições)
    taken = set()
    all_text = "\n".join(texts.values())
    candidates = {n for n in funcs if any("F" in shape(params) for _, params in funcs[n])}
    # endereço tomado: o nome seguido de algo que não é "(" (uma chamada) nem parte da declaração
    for tok in set(re.findall(r"\b(\w+)\s*[,})]", all_text)):
        if tok in candidates:
            taken.add(tok)
    by_counts = defaultdict(list)
    for n in sorted(taken):
        for _, params in funcs[n]:
            s = shape(params)
            by_counts[(s.count("I") + s.count("W"), s.count("F"))].append((n, s))
    report = 0
    for kind, s in sorted(indirect.items()):
        key = (s.count("I") + s.count("W"), s.count("F"))
        diff = sorted({(n, fs) for n, fs in by_counts.get(key, []) if fs != s})
        if not diff:
            continue
        report += 1
        print("%s [%s]: %d funções com outra ordem" % (kind, s, len(diff)))
        for n, fs in diff[:12]:
            print("    %s [%s]" % (n, fs))
    print("tipos com suspeitos:", report)


SLOT_FIELD = re.compile(r"^[ \t]*([\w \t\*&:]+?)[ \t]*\([ \t]*\*[ \t]*(\w+)[ \t]*\)[ \t]*\(([^()\n]*)\)[ \t]*;[ \t]*//[ \t]*0x[0-9A-Fa-f]+:[ \t]*slot[ \t]+(\d+)", re.M)


def descriptor_slots(root):
    """slot -> {função}: dos inicializadores de ClassDescriptor em class_descriptors.cpp."""
    text = abi_scan.strip_comments((root / "src/game/class_descriptors.cpp").read_text(encoding="utf-8", errors="replace"))
    slots = defaultdict(set)
    for m in re.finditer(r"ClassDescriptor<\d+>\s+\w+\s*=\s*\{[^{]*\{", text):
        depth, j = 1, m.end()
        while depth:
            depth += {"{": 1, "}": -1}.get(text[j], 0)
            j += 1
        body = text[m.end():j - 1]
        entries = [e.strip() for e in body.split(",")]
        for k, e in enumerate(entries):
            n = re.sub(r"^\(\w+\)\s*&?", "", e).strip()
            if re.fullmatch(r"\w+", n) and n not in ("NULL", "0"):
                slots[k].add(n)
    return slots


def precise(root):
    files, texts, funcs, typedefs = abi_scan.collect(root)
    fields = defaultdict(list)  # slot -> [(campo, params)]
    for p in sorted((root / "include").rglob("*.h")):
        text = p.read_text(encoding="utf-8", errors="replace")  # o número do slot está no comentário
        for m in SLOT_FIELD.finditer(text):
            params = tuple(abi_scan.param_type(x) for x in abi_scan.split_params(m.group(3)))
            fields[int(m.group(4))].append((m.group(2), shape(params)))
    slots = descriptor_slots(root)
    bad = []
    for k, names in sorted(slots.items()):
        for fname, fshape in fields.get(k, []):
            for n in sorted(names):
                n0 = re.sub(r"^PortAbi_(\w+)_\d+$", r"\1", n)
                for _, params in funcs.get(n, set()) or funcs.get(n0, set()):
                    s = shape(params)
                    if "F" not in s and "F" not in fshape:
                        continue
                    if s == fshape[:len(s)]:
                        continue
                    bad.append((k, fname, fshape, n, s))
    for b in sorted(set(bad)):
        print("slot %d campo %s [%s] <- %s [%s]" % b)
    print("pares slot/função com ordem diferente:", len(set(bad)))


if __name__ == "__main__" and len(sys.argv) > 2 and sys.argv[2] == "--slots":
    precise(Path(sys.argv[1]))
    sys.exit(0)


if __name__ == "__main__" and not (len(sys.argv) > 2 and sys.argv[2] == "--slots"):
    main()
