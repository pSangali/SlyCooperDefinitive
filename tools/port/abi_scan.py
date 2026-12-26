"""Procura no decomp gerado (build/decomp) as conversões de função para ponteiro de função cuja
lista de parâmetros só era compatível na ABI do PS2.

Na EABI do MIPS os argumentos inteiros/ponteiros e os float vão para bancos de registradores
separados: uma função f(int, int, float) pode ser chamada por um ponteiro do tipo
void (*)(int, float, int) e recebe tudo certo. No x86 de 32 bits tudo vai para a pilha na ordem
escrita, e a mesma chamada embaralha os argumentos. Também acusa o retorno de struct por valor
convertido para um ponteiro que devolve void (o ponteiro escondido do retorno).

Uso: python -I tools/port/abi_scan.py [build/decomp]   (só lê; imprime o relatório)
O mesmo módulo é usado por prepare_decomp.py para gerar os adaptadores.
"""
import pathlib
import re
import sys

FLOAT_TYPES = {"f32", "float"}
WIDE_TYPES = {"f64", "double", "s64", "u64", "long long", "unsigned long long", "s128", "u128",
              "PortQuad", "Quad", "Quadword"}


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
    return re.sub(r"//[^\n]*", lambda m: " " * len(m.group(0)), text)


def split_params(params):
    params = params.strip()
    if params in ("", "void"):
        return []
    out, depth, cur = [], 0, ""
    for ch in params:
        if ch in "(<[":
            depth += 1
        elif ch in ")>]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    out.append(cur.strip())
    return out


def param_type(param):
    """O tipo de um parâmetro, sem o nome (se houver) e sem valor padrão."""
    param = param.split("=")[0].strip()
    if param == "...":
        return "..."
    m = re.match(r"^(.*?[\s\*&])(\w+)(\s*\[[^\]]*\])?$", param)
    if m and m.group(1).strip() and not re.fullmatch(r"(const|volatile|unsigned|signed|struct|union|enum)", m.group(2)):
        base = m.group(1).strip()
        if m.group(3):
            base += "*"
        # "unsigned int" sem nome: o último token é parte do tipo
        if base in ("unsigned", "signed", "const", "struct", "union", "enum") or base.endswith((" unsigned", " signed")):
            return param
        return base
    return param


def classify(t):
    t = re.sub(r"\b(const|volatile|struct|union|enum)\b", "", t).strip()
    t = re.sub(r"\s+", " ", t)
    if t == "...":
        return "V"
    if "*" in t or "&" in t:
        return "I"
    if t in FLOAT_TYPES:
        return "F"
    if t in WIDE_TYPES:
        return "W"
    return "I"


def is_struct_return(ret):
    r = re.sub(r"\b(static|inline|extern|const|struct|union|virtual)\b|\"C\"", "", ret).strip()
    if r == "void" or "*" in r or "&" in r:
        return False
    scalars = {"s8", "u8", "s16", "u16", "s32", "u32", "f32", "f64", "s64", "u64", "int", "char",
               "short", "long", "float", "double", "bool", "unsigned", "signed", "size_t",
               "unsigned int", "unsigned char", "unsigned short", "long long", "u128", "s128",
               "PortQuad"}
    return r not in scalars and not r.startswith(("unsigned", "signed"))


DECL = re.compile(
    r"^[ \t]*((?:(?:static|inline|extern(?:\s+\"C\")?|virtual)\s+)*[\w:<>]+(?:\s+[\w:<>]+)*[\s\*&]+)"
    r"(\w+)\s*\(([^()]*)\)\s*(?:const\s*)?(?:throw\s*\([^)]*\)\s*)?[;{]", re.M)
TYPEDEF = re.compile(r"typedef\s+([\w\s\*&:]+?)\s*\(\s*\*\s*(\w+)\s*\)\s*\(([^()]*)\)\s*;")
KEYWORDS = {"if", "while", "for", "switch", "return", "sizeof", "do", "else", "case"}


def collect(root):
    files = sorted(list((root / "include").rglob("*.h")) + list((root / "src").rglob("*.c*")))
    funcs, typedefs = {}, {}
    texts = {}
    for p in files:
        text = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        texts[p] = text
        for m in DECL.finditer(text):
            ret, name, params = m.group(1).strip(), m.group(2), m.group(3)
            if name in KEYWORDS or ret.split()[-1] in KEYWORDS or ret.startswith(("return", "else")):
                continue
            plist = split_params(params)
            if any(x != "..." and x != "void" and not re.search(r"[\w\*&\]]\s*[\*&]?\s*\w+(\s*\[[^\]]*\])?\s*(=.*)?$", x) for x in plist):
                continue
            if plist and plist != ["void"] and any(param_type(x) == x.strip() and x.strip() not in ("...", "void") and " " not in x.strip() and "*" not in x and "&" not in x for x in plist):
                continue
            funcs.setdefault(name, set()).add((ret, tuple(param_type(x) for x in split_params(params))))
        for m in TYPEDEF.finditer(text):
            typedefs[m.group(2)] = (m.group(1).strip(), tuple(param_type(x) for x in split_params(m.group(3))))
    return files, texts, funcs, typedefs


INLINE_CAST = re.compile(r"\(\s*([\w\s\*&:]+?)\s*\(\s*\*\s*\)\s*\(([^()]*)\)\s*\)\s*&?\s*(\w+)\b(?!\s*\()?")
NAMED_CAST = re.compile(r"\(\s*(?:const\s+)?(\w+)\s*\)\s*&?\s*(\w+)\b")


def compare(target_ret, target_params, func_ret, func_params):
    """None se a chamada é a mesma no x86; senão um motivo e o tipo de adaptador."""
    if not target_params and target_ret.strip() == "void":
        return None  # ponteiro genérico (Fn_Table): só guarda a função; a chamada usa outro tipo
    tc = [classify(t) for t in target_params]
    fc = [classify(t) for t in func_params]
    if "V" in tc or "V" in fc:
        return None
    sret = is_struct_return(func_ret) and not is_struct_return(target_ret) and target_ret.strip() == "void"
    if sret:
        if not tc or tc[0] != "I":
            return ("sret-incompatível", None)
        tc_eff = tc[1:]
    else:
        tc_eff = tc
    # A função pode ler menos argumentos do que o ponteiro passa (a sobra é ignorada nas duas ABIs).
    if not sret and fc == tc_eff[:len(fc)]:
        return None
    ti = [i for i, c in enumerate(tc_eff) if c in "IW"]
    tf = [i for i, c in enumerate(tc_eff) if c == "F"]
    fi = [c for c in fc if c in "IW"]
    ff = [c for c in fc if c == "F"]
    if len(fi) > len(ti) or len(ff) > len(tf):
        return ("faltam-argumentos", None)
    if [tc_eff[i] for i in ti[:len(fi)]] != fi:
        return ("largura-diferente", None)
    mapping, ni, nf = [], 0, 0
    for c in fc:
        if c == "F":
            mapping.append(tf[nf]); nf += 1
        else:
            mapping.append(ti[ni]); ni += 1
    return ("sret" if sret else "reordenar", mapping)


def scan(root):
    files, texts, funcs, typedefs = collect(root)
    findings = []
    for p in files:
        if p.suffix not in (".c", ".cpp"):
            continue
        text = texts[p]
        for m in INLINE_CAST.finditer(text):
            tret, tparams, fname = m.group(1).strip(), tuple(param_type(x) for x in split_params(m.group(2))), m.group(3)
            if fname not in funcs:
                continue
            for fret, fparams in funcs[fname]:
                r = compare(tret, tparams, fret, fparams)
                if r:
                    findings.append((p, m.start(), m.end(), fname, (tret, tparams), (fret, fparams), r, None))
        for m in NAMED_CAST.finditer(text):
            tname, fname = m.group(1), m.group(2)
            if tname not in typedefs or fname not in funcs:
                continue
            tret, tparams = typedefs[tname]
            for fret, fparams in funcs[fname]:
                r = compare(tret, tparams, fret, fparams)
                if r:
                    findings.append((p, m.start(), m.end(), fname, (tret, tparams), (fret, fparams), r, tname))
    return findings


def top_level_insert_point(text, offset):
    """Início da construção de nível de arquivo que contém offset (para pôr um protótipo antes)."""
    clean = strip_comments(text)
    clean = re.sub(r'"(?:\\.|[^"\\\n])*"', lambda m: '"' + " " * (len(m.group(0)) - 2) + '"', clean)
    clean = re.sub(r"'(?:\\.|[^'\\\n])'", lambda m: " " * len(m.group(0)), clean)
    depth, last = 0, 0
    for i in range(offset):
        ch = clean[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        if depth == 0 and ch in ";}" and i + 1 < len(clean) and clean[i + 1] == "\n":
            last = i + 2
        elif depth == 0 and ch == "\n" and i + 1 < len(clean) and clean[i + 1] == "#":
            last = i + 1
    return last


def thunk_source(name, target, func, fname, kind, mapping):
    tret, tparams = target
    fret, fparams = func
    decl = "static %s %s(%s)" % (tret, name, ", ".join("%s a%d" % (t, i) for i, t in enumerate(tparams)) or "void")
    shift = 1 if kind == "sret" else 0
    args = []
    for j, (q, k) in enumerate(zip(fparams, mapping)):
        q = q.strip()
        if q.endswith("&"):
            args.append("*(%s*)(a%d)" % (q[:-1].strip(), k + shift))
        else:
            args.append("(%s)(a%d)" % (q, k + shift))
    call = "%s(%s)" % (fname, ", ".join(args))
    if kind == "sret":
        rt = re.sub(r"\b(static|inline|extern|const)\b", "", fret).strip()
        body = "*(%s*)(a0) = %s;" % (rt, call)
    elif tret.strip() == "void":
        body = "%s;" % call
    else:
        body = "return (%s)%s;" % (tret, call)
    return decl, body


def apply_thunks(root):
    """Troca cada conversão incompatível no x86 por um adaptador gerado no mesmo arquivo, que
    recebe os argumentos na ordem do ponteiro e chama a função na ordem dela. Devolve o número de
    adaptadores e a lista do que não pôde ser adaptado."""
    findings = scan(root)
    _files, _texts, funcs, _typedefs = collect(root)
    by_file, problems = {}, []
    for f in findings:
        p, start, end, fname, target, func, (kind, mapping), tname = f
        if mapping is None or len(funcs.get(fname, ())) != 1:
            problems.append(f)
            continue
        by_file.setdefault(p, []).append(f)
    count = 0
    for p, items in by_file.items():
        text = p.read_text(encoding="utf-8")
        items.sort(key=lambda f: f[1], reverse=True)
        defs, inserts = [], []
        # Fase 1: troca os nomes do fim para o começo (cada troca só mexe depois do seu início,
        # então os inícios dos anteriores continuam valendo).
        for n, (p_, start, end, fname, target, func, (kind, mapping), tname) in enumerate(items):
            name = "PortAbi_%s_%d" % (fname, len(items) - n)
            decl, body = thunk_source(name, target, func, fname, kind, mapping)
            seg = text[start:end]
            idx = seg.rfind(fname)
            text = text[:start] + seg[:idx] + name + seg[idx + len(fname):] + text[end:]
            inserts.append((start, "%s;  /* PORT: adaptador de ABI (tools/port/abi_scan.py) */\n" % decl))
            defs.append("%s\n{\n    %s\n}\n" % (decl, body))
            count += 1
        # Fase 2: os protótipos antes da construção de nível de arquivo de cada uso, inseridos do
        # fim para o começo.
        points = [(top_level_insert_point(text, start), proto) for start, proto in inserts]
        for at, proto in sorted(points, key=lambda x: x[0], reverse=True):
            text = text[:at] + proto + text[at:]
        text += "\n/* PORT: adaptadores de ABI (tools/port/abi_scan.py): a EABI do MIPS separa inteiros e\n" \
                " * floats em registradores, então estas conversões funcionavam no PS2; no x86 a ordem conta. */\n" + "\n".join(reversed(defs))
        p.write_text(text, encoding="utf-8")
    return count, problems


def main():
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "build/decomp")
    findings = scan(root)
    kinds = {}
    for p, start, _end, fname, target, func, (kind, _map), tname in findings:
        kinds[kind] = kinds.get(kind, 0) + 1
        line = texts_line(p, start)
        print("%s:%d %s %s <- %s%s" % (p.relative_to(root).as_posix(), line, kind, tname or "(cast)",
                                       fname, "(%s)" % ", ".join(func[1])))
    print("total:", len(findings), kinds)


def texts_line(p, offset):
    return p.read_text(encoding="utf-8", errors="replace").count("\n", 0, offset) + 1


if __name__ == "__main__":
    main()


# Slots de método chamados com uma ordem fixa de argumentos (a das chamadas no código), e funções
# guardadas neles com outra ordem (na EABI do EE as duas coincidiam; tools/port/slot_scan.py --slots).
# "float_only": o slot tem outro uso sem floats (receiveMessage no 27, setAlarmMode no 73), cujas
# funções não são tocadas.
SLOT_CALLS = {
    27: ("void", ("BaseObject*", "f32", "s32"), "float_only"),        # ->move(obj, dt, flag)
    35: ("void", ("PlacedObject*", "f32", "Mat3*", "Vec4*"), "all"),  # ->getRotationAt(obj, t, rot, spin)
    69: ("void", ("void*", "f32", "void*"), "all"),                   # TargetCaptureFn(target, dt, out)
    73: ("void", ("SwitchedCollider*", "f32", "PadRecord*"), "float_only"),  # ->control(obj, dt, pad)
}


def descriptor_entries(text):
    """(slot, início, fim, texto) de cada entrada das tabelas de métodos dos ClassDescriptor."""
    clean = strip_comments(text)
    for m in re.finditer(r"ClassDescriptor<\d+>\s+\w+\s*=\s*\{[^{]*\{", clean):
        depth, j, start, k = 1, m.end(), m.end(), 0
        while depth:
            ch = clean[j]
            if ch in "({":
                depth += 1
            elif ch in ")}":
                depth -= 1
            if (ch == "," and depth == 1) or depth == 0:
                yield k, start, j, clean[start:j]
                k += 1
                start = j + 1
            j += 1


def slot_adapters(root):
    """Troca, nas tabelas de class_descriptors.cpp, as funções dos SLOT_CALLS com outra ordem de
    argumentos por adaptadores na ordem da chamada. Devolve (quantidade, problemas)."""
    _, _, funcs, _ = collect(root)
    path = root / "src/game/class_descriptors.cpp"
    text = path.read_text(encoding="utf-8")
    edits, protos, bodies, problems, made = [], [], [], [], {}
    for k, a, b, entry in descriptor_entries(text):
        if k not in SLOT_CALLS:
            continue
        m = re.fullmatch(r"\s*(\(\s*\w+\s*\))?\s*&?\s*(\w+)\s*", entry)
        if not m or m.group(2) in ("NULL", "0"):
            continue
        fname = m.group(2)
        tret, tparams, policy = SLOT_CALLS[k]
        sigs = funcs.get(fname)
        if not sigs or len(sigs) != 1:
            problems.append("slot %d: %s sem protótipo único" % (k, fname))
            continue
        fret, fparams = next(iter(sigs))
        if policy == "float_only" and not any(classify(t) == "F" for t in fparams):
            continue
        res = compare(tret, tparams, fret, fparams)
        if res is None:
            continue
        kind, mapping = res
        if kind != "reordenar":
            problems.append("slot %d: %s (%s)" % (k, fname, kind))
            continue
        name = "PortSlot_%s_%d" % (fname, k)
        if name not in made:
            decl, body = thunk_source(name, (tret, tparams), (fret, fparams), fname, kind, mapping)
            made[name] = True
            protos.append(decl + ";  /* PORT: adaptador de slot (tools/port/abi_scan.py, slot_adapters) */\n")
            bodies.append(decl + "\n{\n    " + body + "\n}\n")
        edits.append((a, b, (m.group(1) or "") + name))
    for a, b, new in sorted(edits, reverse=True):
        lead = len(text[a:b]) - len(text[a:b].lstrip())
        text = text[:a] + text[a:a + lead] + new + text[b:]
    if edits:
        at = top_level_insert_point(text, text.index("ClassDescriptor<"))
        text = text[:at] + "".join(protos) + text[at:] + "\n" + "".join(bodies)
        path.write_text(text, encoding="utf-8")
    return len(edits), problems
