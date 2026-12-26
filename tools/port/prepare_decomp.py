"""Gera a árvore de código do jogo para o port, a partir de third_party/sly1-decomp (que nunca é
alterado), em build/decomp/.

Transformações (todas mecânicas, documentadas em docs/TECHNICAL_ARCHITECTURE.md):
  1. valores de retorno nomeados do g++ 2.95 -> C++ padrão (função do próprio decomp);
  2. `a <? b` / `a >? b` -> `a <=> PortMin() <=> b` / `a <=> PortMax() <=> b` (port_prelude.h);
     `x >?= y;` -> `x = x <=> PortMax() <=> (y);`
  3. strings literais quebradas em linhas -> fechadas e reabertas (como o decomp faz para Clang);
  4. funções `inline` chamadas por outras unidades perdem o `inline` (docs/PORTING.md);
  5. os headers do PS2 (vu0.h, fpu.h, system.h, mul_wide.h) são trocados pelos de src/port/include.

Uso: python -I tools/port/prepare_decomp.py
"""
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DECOMP = ROOT / "third_party" / "sly1-decomp"
OUT = ROOT / "build" / "decomp"
PORT_INCLUDE = ROOT / "src" / "port" / "include"
REPLACED = ("vu0.h", "fpu.h", "system.h", "mul_wide.h")

sys.path.insert(0, str(DECOMP / "tools"))
import modern_check  # noqa: E402  (CC0, do próprio decomp: standard_returns, shared_inlines)
sys.path.insert(0, str(Path(__file__).resolve().parent))
import patches  # noqa: E402
import abi_scan  # noqa: E402

# Tipos locais de 128 bits (mode(TI)) -> PortQuad; asm_functions.h passa a usar o u128 de vu0.h.
MODE_TI = re.compile(r"typedef\s+[\w ]+?\s+(?P<name>\w+)\s+__attribute__\(\(mode\(TI\)\)\);")


def rewrite_mode_ti(text, is_cpp):
    def sub(m):
        if m.group("name") in ("u128", "s128"):
            return '#include "vu0.h"' if is_cpp else m.group(0)
        return "typedef PortQuad %s;" % m.group("name") if is_cpp else m.group(0)
    return MODE_TI.subn(sub, text)


COMPOUND = re.compile(r"^(?P<ind>\s*)(?P<lhs>[^;{}]+?)\s*(?P<op>[<>])\?=\s*(?P<rhs>[^;]+);", re.M)


IO_HEADERS = {"include/ee_registers.h", "include/gs_registers.h"}
IO_DEFINE = re.compile(r"^(#define (\w+) +)(0x1[0-2]00[0-9A-Fa-f]{4})\b", re.M)
IO_NOT_REGISTERS = {"DMA_TAG_CNT"}  # id de tag DMA com o mesmo formato, não um endereço


def rewrite_io_registers(rel, text):
    """Endereços de registradores do EE/GS/VU1 -> PortIoAddress(endereço) (src/port/io.cpp)."""
    if rel not in IO_HEADERS:
        return text, 0
    count = 0

    def sub(m):
        nonlocal count
        if m.group(2) in IO_NOT_REGISTERS:
            return m.group(0)
        count += 1
        return "%sPortIoAddress(%s)" % (m.group(1), m.group(3))
    text = IO_DEFINE.sub(sub, text)
    if count:
        guard = "#define EE_REGISTERS_H\n" if rel.endswith("ee_registers.h") else None
        decl = ("#ifdef __cplusplus\nextern \"C\"\n#endif\n"
                "unsigned int PortIoAddress(unsigned int ps2Address);  /* PORT: src/port/io.cpp */\n")
        lines = text.split("\n")
        # depois da linha do include guard
        for i, line in enumerate(lines):
            if line.startswith("#define ") and line.rstrip().endswith("_H"):
                lines.insert(i + 1, decl)
                break
        else:
            raise SystemExit("rewrite_io_registers: guard não achado em " + rel)
        text = "\n".join(lines)
    return text, count


QUAD_POINTER = re.compile(r"\b(u128|s128)(\s*)([*&])")


def rewrite_quad_casts(text):
    """Todo ponteiro/referência para quadword (u128* / s128* / u128&) vira PortQuadU, que não exige
    alinhamento de 16: o EE alinhava os dados, o PC nem sempre. Membros u128 de structs continuam
    PortQuad (alinhados), então o layout não muda; o alinhamento de um typedef não entra na
    assinatura mangled do C++."""
    count = 0

    def sub(m):
        nonlocal count
        count += 1
        return "PortQuadU" + m.group(2) + m.group(3)
    return QUAD_POINTER.sub(sub, text), count


# Funções não-void que terminam sem return. No EE o resultado já estava no lugar (o buffer de
# retorno era o próprio destino, ou v0 tinha algum valor); em C++ chegar ao fim delas é
# comportamento indefinido e o clang descarta o caminho (o código cai no que vier depois).
# Lista obtida compilando o decomp com -Wreturn-type: (arquivo, assinatura, expressão devolvida).
MISSING_RETURNS = [
    ("src/game/collider.cpp", "static inline Mat3 RotateRowsBy(const Mat3& r, const Mat3& m)", "out"),
    ("src/game/hover_blaster.cpp", "static inline Mat3 MulRotationValue(const Mat3& a, const Mat3& b)", "r"),
    ("src/game/hover_blaster.cpp", "static inline Mat3 MulRotationValue2(const Mat3& a, const Mat3& b)", "r"),
    ("src/game/hover_blaster.cpp", "static inline Mat3 RotatedRows(const Mat3& r, const Mat3& m)", "out"),
    ("src/game/matrix.cpp", "Mat3 MultiplyByTransposedMatrix3x3(const Mat3& a, const Mat3& b)", "out"),
    ("src/game/matrix.cpp", "Mat4A MultiplyMatrices(const Mat4A& second, const Mat4A& first)", "out"),
    ("src/game/player_aim.cpp", "static inline Mat3 RotateRowsBy(const Mat3& rotation, const Mat3& rows)", "out"),
    ("src/game/two_bone_chain.cpp", "static inline Mat3 MulRotationValue(const Mat3& outer, const Mat3& inner)", "product"),
    # Os dois abaixo devolvem s32 que nenhum chamador lê (movie_player.cpp).
    ("src/game/movie_player.cpp", "s32 StartMovieStream(MovieStream* self)\n{", "0"),
    ("src/sdk/mpeg_decoder.cpp", "s32 CreateMpegDecoder(MpegHandle* handle, u8* mem, u32 size)", "1"),
]


def add_missing_returns(rel, text):
    count = 0
    for path, signature, value in MISSING_RETURNS:
        if path != rel:
            continue
        start = text.find(signature)
        if start < 0 or text.find(signature, start + 1) >= 0:
            raise SystemExit("add_missing_returns: assinatura não encontrada uma única vez: " + signature)
        end = text.find("\n}\n", start)
        if end < 0:
            raise SystemExit("add_missing_returns: fim não encontrado: " + signature)
        text = text[:end] + "\n    return %s;  // PORT: o original terminava sem return" % value + text[end:]
        count += 1
    return text, count


ALIGNED_HEAD = re.compile(r"\b(struct|union|class)\s+__attribute__\(\(aligned\(16\)\)\)\s+(\w+)([^;{]*)\{")
ALIGNED_TAIL = re.compile(r"^\}\s*__attribute__\(\(aligned\(16\)\)\)\s*;", re.M)
ALIGN_MEMBER = "    PortAlignVec _portAlign16[0];  /* PORT: alinhamento 16 implícito (port_prelude.h) */\n"


def implicit_alignment(text):
    """struct __attribute__((aligned(16))) X {...}  ->  struct X {... PortAlignVec _portAlign16[0]; }
    O mesmo layout, mas o alinhamento deixa de ser explícito: com -fmax-type-align=4 um acesso por
    ponteiro ou referência não exige mais 16 (Mat4A& feito de um Mat4 local, por exemplo)."""
    count = 0
    clean = abi_scan.strip_comments(text)

    def close_of(open_pos):
        depth = 0
        for j in range(open_pos, len(clean)):
            if clean[j] == "{":
                depth += 1
            elif clean[j] == "}":
                depth -= 1
                if depth == 0:
                    return j
        raise SystemExit("implicit_alignment: chave sem par")

    def open_of(close_pos):
        depth = 0
        for j in range(close_pos, -1, -1):
            if clean[j] == "}":
                depth += 1
            elif clean[j] == "{":
                depth -= 1
                if depth == 0:
                    return j
        raise SystemExit("implicit_alignment: chave sem par")

    edits = []  # (pos, len_removed, inserted)
    for m in ALIGNED_HEAD.finditer(clean):
        close = close_of(m.end() - 1)
        attr = clean.index("__attribute__((aligned(16)))", m.start())
        edits.append((attr, len("__attribute__((aligned(16))) "), ""))
        line_start = clean.rfind("\n", 0, close) + 1
        if clean[line_start:close].strip():
            # Chave de fechamento na mesma linha do conteúdo (struct de uma linha): antes dela.
            edits.append((close, 0, " PortAlignVec _portAlign16[0]; "))
        else:
            edits.append((line_start, 0, ALIGN_MEMBER))
    for m in ALIGNED_TAIL.finditer(clean):
        open_of(m.start())  # confere o par
        edits.append((m.start(), 0, ALIGN_MEMBER))
        attr = m.start() + m.group(0).index("__attribute__")
        edits.append((attr, len("__attribute__((aligned(16)))"), ""))
    for pos, removed, inserted in sorted(edits, key=lambda e: e[0], reverse=True):
        text = text[:pos] + inserted + text[pos + removed:]
    count = len(edits) // 2
    return text, count


SCALAR_TYPES = {"u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f32", "f64", "u128", "s128", "char",
                "short", "int", "long", "float", "double", "bool", "size_t", "unsigned", "signed", "uintptr_t",
                "PortQuad", "Quad16"}


AGGREGATES = set()
SCALAR_SIZE = {"u8": 1, "s8": 1, "char": 1, "u16": 2, "s16": 2, "short": 2, "u32": 4, "s32": 4, "f32": 4,
               "int": 4, "float": 4, "u64": 8, "s64": 8, "f64": 8}
SHORT_VECTORS = {"Vec3", "Vec2"}


def collect_aggregate_names(root):
    """Nomes de struct/union/class (e typedefs de struct) definidos no decomp."""
    names = set()
    for p in list((root / "include").rglob("*.h")) + list((root / "src").rglob("*.c*")):
        t = p.read_text(encoding="utf-8", errors="replace")
        names.update(re.findall(r"\b(?:struct|union|class)\s+(?:__attribute__\(\([^)]*\)\)\s+)?(\w+)\s*(?::[^;{]*)?\{", t))
        names.update(re.findall(r"\}\s*(\w+)\s*;", t) if "typedef" in t else [])
    return names - SCALAR_TYPES


def code_mask(clean):
    """Para cada posição, se ela está dentro de um bloco de código (corpo de função) e não de um
    corpo de tipo, inicializador, namespace ou extern "C"."""
    inside = bytearray(len(clean))
    stack = []  # True = bloco de código
    stmt_start = 0
    for i, ch in enumerate(clean):
        if ch == "{":
            head = clean[stmt_start:i]
            prev = clean[:i].rstrip()[-1:] if clean[:i].rstrip() else ""
            code_now = bool(stack) and stack[-1]
            if re.search(r"\b(struct|union|class|enum|namespace)\b", head) or re.search(r'extern\s+"C"\s*$', head):
                kind = False
            elif prev in ("=", ",", "(", "[") or re.search(r"\breturn\s*$", head):
                kind = False
            elif prev == ")" or re.search(r"\b(else|do|try|const|noexcept|override)\s*$", head) or re.search(r"\)\s*throw\s*\([^)]*\)\s*$", head):
                kind = True
            elif code_now and prev in (";", "{", "}", ":", ""):
                kind = True
            else:
                kind = False
            stack.append(kind)
            stmt_start = i + 1
        elif ch == "}":
            if stack:
                stack.pop()
            stmt_start = i + 1
        elif ch == ";":
            stmt_start = i + 1
        if stack and stack[-1]:
            inside[i] = 1
    return inside


LOCAL_DECL = re.compile(
    r"^(?P<indent>[ \t]+)(?P<quals>(?:(?:static|const|volatile|struct|union|class)\s+)*)(?P<type>[A-Za-z_]\w*(?:::\w+)?)\s+"
    r"(?P<decls>[A-Za-z_]\w*(?:\s*\[[^\]\n]*\])*(?:\s*,\s*[A-Za-z_]\w*(?:\s*\[[^\]\n]*\])*)*)"
    r"(?P<rest>\s*(?:=[^\n]*|\([^\n]*\))?;[^\n]*)$", re.M)
LOCAL_KEYWORDS = {"return", "goto", "delete", "case", "else", "typedef", "using", "throw", "new", "sizeof", "extern",
                  "break", "continue", "default"}


def align_local_aggregates(text, aggregates, cpp=True):
    """O GCC do EE alinhava a 16 os agregados locais, e o jogo conta com isso (CloseGifTag completa o
    cursor pelo endereço; um Mat4 local visto como Mat4A). Locais de tipo agregado ou array ganham
    aligned(16): só custa pilha, e o layout dos tipos não muda (membros de struct não são tocados)."""
    clean = abi_scan.strip_comments(text)
    mask = code_mask(clean)
    count = 0
    out, last = [], 0
    for m in LOCAL_DECL.finditer(clean):
        if not mask[m.start("type")]:
            continue
        typ = m.group("type")
        if typ in LOCAL_KEYWORDS or "aligned" in m.group(0):
            continue
        decls = m.group("decls")
        is_array = "[" in decls
        if not (typ in aggregates or (is_array and (typ in SCALAR_TYPES or typ in aggregates))):
            continue
        if "," in decls and "=" in m.group("rest"):
            continue  # vários declaradores com inicializador: raro, deixa como está
        parts = [d.strip() for d in decls.split(",")]
        quals = m.group("quals")
        rest = m.group("rest").strip()
        padded = (typ in SHORT_VECTORS and not is_array) or (is_array and typ in SCALAR_SIZE)
        if padded and len(parts) == 1 and "static" not in quals and not rest.startswith("("):
            # No EE cada local alinhado ocupava um bloco de 16 bytes, e o jogo lê ou escreve o bloco
            # inteiro (um Vec3 escrito como Vec4, um u16[3] mandado como 8 bytes, f32[3] lido por lq).
            # Uma união anônima mantém o nome e o sizeof e dá o armazenamento de 16 em 16 bytes.
            name = re.match(r"\w+", parts[0]).group(0)
            dims = parts[0][len(name):].strip()
            if cpp:
                init = ""
                if rest.startswith("="):
                    init = (" { %s _portInit_%s%s %s; __builtin_memcpy((void*)&%s, (const void*)&_portInit_%s, sizeof(%s)); }"
                            % (typ, name, dims, rest.rstrip(";").strip(), name, name, name))
                elif rest != ";":
                    continue
                out.append(text[last:m.start("quals")])
                out.append("union { %s %s%s; PortAlignVec _portPad_%s[(sizeof(%s%s) + 15) / 16]; };%s"
                           "  /* PORT: bloco de 16 bytes como no EE */"
                           % (typ, name, dims, name, typ, dims, init))
                last = m.end("rest")
                count += 1
                continue
            # C: sem união anônima local; arredonda o número de elementos se o tamanho for literal e o
            # arquivo não pedir sizeof do array.
            lit = re.fullmatch(r"\[\s*(0x[0-9A-Fa-f]+|\d+)\s*\]", dims)
            if lit and ("sizeof(%s)" % name) not in text:
                n = int(lit.group(1), 0)
                per = 16 // SCALAR_SIZE[typ] if SCALAR_SIZE[typ] <= 16 else 1
                parts = ["%s[%d]" % (name, (n + per - 1) // per * per)]
        new_decls = ", ".join(d + " __attribute__((aligned(16)))" for d in parts)
        out.append(text[last:m.start("decls")])
        out.append(new_decls)
        last = m.end("decls")
        count += 1
    out.append(text[last:])
    return "".join(out), count


SPIN_LOOP = re.compile(r"\bwhile\s*\(((?:[^()]|\([^()]*\))*)\)\s*(\{\s*\}|;)", re.S)
DELAY_LOOP = re.compile(r"^\s*(--\s*\w+|\w+\s*--)\s*(>=\s*0|!=\s*0)?\s*$")


def spin_waits(text):
    """Laços while de corpo vazio esperam algo que uma interrupção ou outra thread muda: no kernel
    cooperativo do port recebem PortSpinWait() (entrega interrupções e troca de thread). Os laços
    de atraso puro (--n, n--) ficam como estão; do { } while (x); não é tocado."""
    count = 0
    out, last = [], 0
    for m in SPIN_LOOP.finditer(text):
        before = text[:m.start()].rstrip()
        if m.group(2) == ";" and before.endswith("}"):
            continue  # o while de um do { } while
        if DELAY_LOOP.match(m.group(1)):
            continue
        out.append(text[last:m.start(2)])
        out.append("{ PortSpinWait(); }")
        last = m.end(2)
        count += 1
    out.append(text[last:])
    return "".join(out), count


# Arquivos do vídeo (IPU e as cópias pelo scratchpad) cujas escritas em registradores precisam
# de efeito: no PC os registradores são memória, então cada escrita em CHCR, IPU_CMD ou IPU_CTRL
# ganha depois dela PortIoWritten(registrador) (src/port/ipu.cpp), e a escrita na FIFO de entrada do
# IPU vira PortIpuFifoWrite.
HOOKED_REGISTER_FILES = {
    "src/sdk/mpeg_decoder.cpp", "src/sdk/mpeg_ipu_decode.cpp", "src/sdk/ipu_reset.cpp",
    "src/sdk/ipu_transfer.cpp", "src/game/movie_player.cpp",
}
HOOKED_WRITE = re.compile(r"EE_REGISTER\(((?:DMA_[A-Z_]+_CHCR)|IPU_CMD|IPU_CTRL)\)\s*(=|&=|\|=)([^;]*);")
HOOK_DECL = ('#ifdef __cplusplus\nextern "C"\n#endif\n'
             'void PortIoWritten(unsigned int ps2Address);  /* PORT: src/port/ipu.cpp */\n'
             '#ifdef __cplusplus\nextern "C"\n#endif\n'
             'void PortIpuFifoWrite(const void* quadword);\n')


def hook_register_writes(rel, text):
    if rel not in HOOKED_REGISTER_FILES:
        return text, 0
    text, n = HOOKED_WRITE.subn(lambda m: "{ EE_REGISTER(%s) %s%s; PortIoWritten(%s); }" % (m.group(1), m.group(2), m.group(3), m.group(1)), text)
    old = "#define IPU_FIFO_WRITE(quadword) (*(volatile u128*)IPU_IN_FIFO = (quadword))"
    if old in text:
        text = text.replace(old, '#define IPU_FIFO_WRITE(quadword) PortIpuFifoWrite((const void*)&(quadword))')
        n += 1
    first_include = text.find("#include")
    text = text[:first_include] + HOOK_DECL + text[first_include:]
    return text, n


def portable_motion_compensation(rel, text):
    """src/asm/mpeg_motion_compensation.c: as instruções MMI (asm inline) viram src/port/include/port_mmi.h."""
    if rel != "src/asm/mpeg_motion_compensation.c":
        return text, 0
    typedef = "typedef unsigned int u128 __attribute__((mode(TI)));\n"
    start = text.index("// The multimedia instructions.")
    end = text.index("// Built from those.")
    if text.count(typedef) != 1:
        raise SystemExit("portable_motion_compensation: typedef de u128 não achado")
    text = text[:start] + "// PORT: as instruções estão em port_mmi.h.\n\n" + text[end:]
    return text.replace(typedef, '#include "port_mmi.h"  /* PORT: instruções MMI em C portável */\n'), 1


def pad_actuator_buffers(rel, text):
    """SetPadActuatorBytes (src/sdk/pad.c) lê sempre 6 bytes (PAD_ACTUATOR_BYTES), mas os três
    chamadores de chest_hunt.cpp passam um u8[2] local: no PS2 os 4 bytes seguintes vinham da pilha.
    Aqui o buffer passa a ter os 6 bytes, os 4 últimos zerados (o mesmo envio, sem ler fora dele)."""
    if rel != "src/game/chest_hunt.cpp":
        return text, 0
    n = text.count("u8 bytes[2];")
    if n != 3:
        raise SystemExit("pad_actuator_buffers: esperava 3 buffers u8 bytes[2] em chest_hunt.cpp, achei %d" % n)
    return text.replace("u8 bytes[2];", "u8 bytes[6] = {0};  /* PORT: a biblioteca lê 6 bytes */"), n


OVERLAY_GLOBALS = ["g_packetBufferMemory", "g_movieDataRingBuffer", "g_movieDecoderWork", "g_vifPacketMemory",
                   "g_movieVideoRingBuffer", "g_moviePictureBuffer", "g_movieUploadPacket", "g_movieDrawPacket",
                   "g_movieCrcTable", "g_lightCaptureMemory", "g_deferredRequests"]
OVERLAY_DEF = re.compile(r"^(?P<type>[A-Za-z_]\w*) (?P<name>%s)\[(?P<size>[^\]]+)\][^;\n]*;" % "|".join(OVERLAY_GLOBALS), re.M)
_overlay_seen = set()


def overlay_globals(text):
    """A região de sobreposição do PS2 (src/port/contiguous_globals.s): as definições viram extern."""
    def repl(m):
        _overlay_seen.add(m.group("name"))
        return "extern %s %s[%s];  /* PORT: src/port/contiguous_globals.s (região de sobreposição) */" % (
            m.group("type"), m.group("name"), m.group("size"))
    return OVERLAY_DEF.subn(repl, text)


# Globais vizinhas que o jogo lê como um bloco só (achadas pelo AddressSanitizer). Cada grupo vira um
# struct com os inicializadores originais; os nomes originais viram símbolos nos deslocamentos do
# PS2 (matching/include/names.h), conferidos por static_assert.
CONTIGUOUS_GROUPS = {
    "src/game/camera_zone.cpp": [["g_cameraZoneSettingsDefaults", "g_followCameraOrbitLimits"]],
}


def ps2_addresses():
    t = (DECOMP / "matching" / "include" / "names.h").read_text(encoding="utf-8")
    return {n: int(a, 16) for n, a in re.findall(r"#define\s+(\w+)\s+D_([0-9A-F]{8})\b", t)}


def find_array_definition(text, name):
    m = re.search(r"^(?P<type>[A-Za-z_][\w ]*?)\s+%s\s*\[(?P<size>[^\]]+)\][^=;\n]*" % re.escape(name), text, re.M)
    if not m or m.group("type").split()[0] in ("extern", "static", "const"):
        raise SystemExit("merge_contiguous_globals: definição de %s não achada (ou é extern/static/const)" % name)
    j = m.end()
    while text[j] in " \t":
        j += 1
    init = None
    if text[j] == "=":
        k = text.index("{", j)
        depth = 0
        for e in range(k, len(text)):
            depth += {"{": 1, "}": -1}.get(text[e], 0)
            if depth == 0:
                break
        init = text[k:e + 1]
        j = e + 1
    end = text.index(";", j) + 1
    return m.start(), end, m.group("type").strip(), m.group("size").strip(), init


def merge_contiguous_globals(rel, text, addresses):
    groups = CONTIGUOUS_GROUPS.get(rel)
    if not groups:
        return text, 0
    for names in groups:
        defs = [find_array_definition(text, n) for n in names]
        block = "PortBlock_" + names[0]
        fields = "".join("    %s %s[%s];\n" % (t, n, sz) for n, (_, _, t, sz, _) in zip(names, defs))
        inits = ", ".join(d[4] or "{}" for d in defs)
        asserts = "".join("static_assert(__builtin_offsetof(%sType, %s) == 0x%X, \"%s fora do lugar do PS2\");\n"
                          % (block, n, addresses[n] - addresses[names[0]], n) for n in names)
        sets = "".join(".globl _%s\\n.set _%s, _%s+0x%X\\n" % (n, n, block, addresses[n] - addresses[names[0]])
                       for n in names)
        decl = ("/* PORT: %s ficam juntas como no PS2, onde o jogo as lê como um bloco só\n"
                " * (tools/port/prepare_decomp.py, merge_contiguous_globals). */\n"
                "struct %sType {\n%s};\n%s"
                "extern \"C\" %sType %s;\n"
                "%sType %s __attribute__((aligned(16))) = { %s };\n"
                "asm(\"%s\");\n") % (", ".join(names), block, fields, asserts, block, block, block, block, inits, sets)
        decl += "".join("extern %s %s[%s];\n" % (t, n, sz) for n, (_, _, t, sz, _) in zip(names, defs))
        # tira as definições (de trás para a frente) e põe o bloco no lugar da primeira
        for k, d in sorted(enumerate(defs), key=lambda x: -x[1][0]):
            text = text[:d[0]] + (decl if k == 0 else "/* PORT: definida em %s */" % block) + text[d[1]:]
    return text, len(groups)


ELEMENT_BYTES = {"u8": 1, "s8": 1, "char": 1, "u16": 2, "s16": 2, "u32": 4, "s32": 4, "f32": 4, "float": 4,
                 "int": 4, "u64": 8, "s64": 8, "f64": 8, "double": 8}
GLOBAL_ARRAY = re.compile(
    r"^((?:static\s+|extern\s+)?(?:const\s+)?(u8|s8|char|u16|s16|u32|s32|f32|float|int|u64|s64|f64|double)\s+"
    r"(\w+)((?:\[\s*(?:0x[0-9A-Fa-f]+|\d+)\s*\])+))(\s*(?:=|;))", re.M)


def align_global_arrays(text):
    """Arrays globais de 16 bytes ou mais ficam alinhados em 16, como o compilador do EE os deixava
    (a lq e o DMA usam endereços de quadword)."""
    count = 0

    def sub(m):
        nonlocal count
        if "aligned" in m.group(0):
            return m.group(0)
        n = ELEMENT_BYTES[m.group(2)]
        for d in re.findall(r"\[\s*(0x[0-9A-Fa-f]+|\d+)\s*\]", m.group(4)):
            n *= int(d, 0)
        if n < 16:
            return m.group(0)
        count += 1
        return m.group(1) + " __attribute__((aligned(16)))" + m.group(5)
    return GLOBAL_ARRAY.sub(sub, text), count


def rewrite_compound(text):
    def sub(m):
        tag = "PortMin" if m.group("op") == "<" else "PortMax"
        lhs = m.group("lhs").strip()
        return f"{m.group('ind')}{lhs} = {lhs} <=> {tag}() <=> ({m.group('rhs').strip()});"
    return COMPOUND.subn(sub, text)


def rewrite_minmax(text):
    """Troca <? e >? fora de comentários, strings e caracteres; reabre strings quebradas."""
    out, i, n, state, count = [], 0, len(text), "code", 0
    while i < n:
        ch, nx = text[i], text[i + 1] if i + 1 < n else ""
        if state == "code":
            if ch == "/" and nx == "/":
                state = "line"
            elif ch == "/" and nx == "*":
                out.append("/*")
                i += 2
                state = "block"
                continue
            elif ch == '"':
                state = "string"
            elif ch == "'":
                state = "char"
            elif ch in "<>" and nx == "?" and text[i - 1:i] != ch:
                if text[i + 2:i + 3] == "=":
                    raise ValueError("forma composta não reescrita na linha %d" % (text.count("\n", 0, i) + 1))
                out.append(" <=> %s() <=> " % ("PortMin" if ch == "<" else "PortMax"))
                i += 2
                count += 1
                continue
        elif state == "line":
            if ch == "\n":
                state = "code"
        elif state == "block":
            if ch == "*" and nx == "/":
                out.append("*/")
                i += 2
                state = "code"
                continue
        else:
            if ch == "\\":
                out.append(ch + nx)
                i += 2
                continue
            if ch == "\n" and state == "string":
                out.append('"\n"')
                i += 1
                continue
            if (ch == '"' and state == "string") or (ch == "'" and state == "char"):
                state = "code"
        out.append(ch)
        i += 1
    return "".join(out), count


def extract_clear_packet(src_root, out_root):
    """FillClearSpritePacket de src/asm/graph.c (C sem assembly) num arquivo próprio; o resto do
    arquivo usa registradores de controle da VU e fica com src/port/gs_paths.cpp."""
    text = (src_root / "src/asm/graph.c").read_text(encoding="utf-8")
    start = text.index("/* The count of A+D register writes in a clear packet. */")
    body = text[start:]
    if body.count("FillClearSpritePacket(") != 1 or "__asm__" in body:
        raise SystemExit("extract_clear_packet: trecho inesperado em src/asm/graph.c")
    out = out_root / "src/port_gen/clear_packet.c"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("/* Gerado por tools/port/prepare_decomp.py a partir de src/asm/graph.c (CC0). */\n"
                   "#include \"common.h\"\n#include \"ee_registers.h\"\n#include \"gs_registers.h\"\n\n"
                   "/* PORT: o sync do MIPS (ordem de loads e stores) como barreira de memória. */\n"
                   "static __inline__ void SyncMemory(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }\n\n"
                   + body, encoding="utf-8")


def build_vu_section(src_root, out_root):
    """Monta os microprogramas da VU com tools/vu.py do decomp e gera, para o build i686:
    include/port_vu_labels.h: os pontos de entrada (.set) como endereços na memória da VU;
    src/port_gen/vu_section.s: os blocos de upload (VIF/DMA) como dados, numa seção só, com o
    prefixo _ dos símbolos C em 32 bits. Devolve os nomes dos pontos de entrada."""
    import subprocess
    work = out_root / "vu"
    work.mkdir(parents=True, exist_ok=True)
    subprocess.run([sys.executable, "-I", str(src_root / "tools/vu.py"), "asm", str(src_root / "src/vu/section.vsm"),
                    "--version", "us", "-o", str(work / "section.bin"), "--gas", str(work / "section.s")],
                   check=True)
    labels = {}
    data = ["# Gerado por tools/port/prepare_decomp.py a partir da saída de tools/vu.py (CC0).",
            "\t.section .data$vu,\"dw\""]
    for line in (work / "section.s").read_text(encoding="utf-8").splitlines():
        t = line.strip()
        m = re.match(r"\.set (\w+), (0x[0-9a-fA-F]+)$", t)
        if m:
            labels[m.group(1)] = m.group(2)
            continue
        if t.startswith("#") or t.startswith(".section"):
            continue
        m = re.match(r"\.globl (\w+)$", t)
        if m:
            data.append("\t.globl _" + m.group(1))
            continue
        m = re.match(r"(\w+):$", t)
        if m:
            data.append("_" + m.group(1) + ":")
            continue
        if not re.match(r"\.(word|balign) ", t):
            raise SystemExit("build_vu_section: diretiva inesperada: " + t)
        # .word do MIPS tem 32 bits; no assembler x86 é 16: vira .long
        data.append(re.sub(r"\.word\b", ".long", line))
    # os .globl de pontos de entrada (.set) não têm dado: tira os que não viraram rótulo
    defined = {l[1:-1] for l in data if l.startswith("_") and l.endswith(":")}
    data = [l for l in data if not (l.startswith("\t.globl _") and l[len("\t.globl _"):] not in defined)]
    gen = out_root / "src/port_gen"
    gen.mkdir(parents=True, exist_ok=True)
    (gen / "vu_section.s").write_text("\n".join(data) + "\n", encoding="utf-8")
    header = ["/* Gerado por tools/port/prepare_decomp.py: pontos de entrada dos microprogramas da VU",
              " * (endereços na memória de microprograma; WriteVifMscal os divide por 8). */",
              "#ifndef PORT_VU_LABELS_H", "#define PORT_VU_LABELS_H"]
    header += ["#define %s ((u8*)%s)" % (k, v) for k, v in sorted(labels.items())]
    header += ["#endif", ""]
    (out_root / "include/port_vu_labels.h").write_text("\n".join(header), encoding="utf-8")
    return set(labels)


def build_link_symbols(src_root, out_root):
    """Os símbolos do script de linker (link/sly1.ld) cujo endereço é um tamanho de checksum,
    calculados com o endereço de g_codeChecksumWords no executável US (matching/include/names.h)."""
    names = (src_root / "matching/include/names.h").read_text(encoding="utf-8")
    m = re.search(r"#define g_codeChecksumWords\s+D_([0-9A-Fa-f]{8})", names)
    if not m:
        raise SystemExit("build_link_symbols: g_codeChecksumWords não achado em names.h")
    words = int(m.group(1), 16)
    scripts = "".join(p.read_text(encoding="utf-8") for p in sorted((src_root / "link").glob("*.ld")))
    values = {}
    for name in ("g_codeChecksumLength", "g_codeChecksumSize", "g_memoryChecksumLength", "g_movieChecksumLength"):
        a = re.search(r"\b%s = g_codeChecksumWords \+ (0x[0-9A-Fa-f]+) - (0x[0-9A-Fa-f]+);" % name, scripts)
        if not a:
            raise SystemExit("build_link_symbols: fórmula de %s não achada em link/*.ld" % name)
        values[name] = words + int(a.group(1), 16) - int(a.group(2), 16)
    header = ["/* Gerado por tools/port/prepare_decomp.py: tamanhos das verificações de CRC-32, de",
              " * link/sly1.ld com g_codeChecksumWords em 0x%08X (matching/include/names.h). */" % words,
              "#ifndef PORT_LINK_SYMBOLS_H", "#define PORT_LINK_SYMBOLS_H"]
    header += ["#define %s ((u8*)0x%X)" % (k, v) for k, v in sorted(values.items())]
    header += ["#endif", ""]
    (out_root / "include/port_link_symbols.h").write_text("\n".join(header), encoding="utf-8")
    return set(values)


def rewrite_vu_label_externs(text, names, header="port_vu_labels.h"):
    count = 0

    def sub(m):
        nonlocal count
        if m.group(1) not in names:
            return m.group(0)
        count += 1
        return '#include "%s"  /* PORT: era extern u8 %s[]; */' % (header, m.group(1))
    return re.sub(r"^extern u8 (\w+)\[\];[^\n]*$", sub, text, flags=re.M), count


def main():
    if OUT.exists():
        shutil.rmtree(OUT)
    inlines = {}
    for path, line, _name in modern_check.shared_inlines():
        inlines.setdefault(path, []).append(line)
    stats = {"files": 0, "named": 0, "minmax": 0, "compound": 0, "inline": 0}
    (OUT / "include").mkdir(parents=True, exist_ok=True)
    global AGGREGATES
    AGGREGATES = collect_aggregate_names(DECOMP)
    vu_labels = build_vu_section(DECOMP, OUT)
    _overlay_seen.clear()
    global PS2_ADDRESSES
    PS2_ADDRESSES = ps2_addresses()
    link_symbols = build_link_symbols(DECOMP, OUT)
    for d in ("include", "src"):
        for path in (DECOMP / d).rglob("*"):
            if path.is_dir() or path.suffix not in (".h", ".c", ".cpp", ".inc"):
                continue
            rel = path.relative_to(DECOMP)
            dst = OUT / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            if d == "include" and path.parent == DECOMP / "include" and path.name in REPLACED:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            lines = inlines.get(rel.as_posix())
            if lines:
                ls = text.split("\n")
                for ln in lines:
                    assert ls[ln - 1].startswith("inline "), (rel, ln)
                    ls[ln - 1] = ls[ln - 1][len("inline "):]
                    stats["inline"] += 1
                text = "\n".join(ls)
            text, npatch = patches.apply(rel.as_posix(), text)
            text = patches.widescreen(rel.as_posix(), text)
            stats["patches"] = stats.get("patches", 0) + npatch
            text, nvu = rewrite_vu_label_externs(text, vu_labels)
            stats["vu_labels"] = stats.get("vu_labels", 0) + nvu
            text, nls = rewrite_vu_label_externs(text, link_symbols, "port_link_symbols.h")
            stats["link_symbols"] = stats.get("link_symbols", 0) + nls
            if rel.suffix in (".c", ".cpp"):
                text, nsp = spin_waits(text)
                stats["spin_waits"] = stats.get("spin_waits", 0) + nsp
            text, ncg = merge_contiguous_globals(rel.as_posix(), text, PS2_ADDRESSES)
            stats["contiguous"] = stats.get("contiguous", 0) + ncg
            text, nov = overlay_globals(text)
            stats["overlay"] = stats.get("overlay", 0) + nov
            text, nmc = portable_motion_compensation(rel.as_posix(), text)
            stats["mmi"] = stats.get("mmi", 0) + nmc
            text, nhook = hook_register_writes(rel.as_posix(), text)
            stats["register_hooks"] = stats.get("register_hooks", 0) + nhook
            text, npad = pad_actuator_buffers(rel.as_posix(), text)
            stats["pad_buffers"] = stats.get("pad_buffers", 0) + npad
            text, nr = add_missing_returns(rel.as_posix(), text)
            stats["returns"] = stats.get("returns", 0) + nr
            if rel.suffix in (".c", ".cpp"):
                text, nloc = align_local_aggregates(text, AGGREGATES, rel.suffix == ".cpp")
                stats["local_align"] = stats.get("local_align", 0) + nloc
            text, nal = implicit_alignment(text)
            stats["implicit_align"] = stats.get("implicit_align", 0) + nal
            text, nq = rewrite_quad_casts(text)
            stats["quad_casts"] = stats.get("quad_casts", 0) + nq
            if rel.suffix in (".c", ".cpp"):
                text, na = align_global_arrays(text)
                stats["aligned"] = stats.get("aligned", 0) + na
            text, nio = rewrite_io_registers(rel.as_posix(), text)
            stats["io"] = stats.get("io", 0) + nio
            text, nt = rewrite_mode_ti(text, path.suffix != ".c")
            stats["mode_ti"] = stats.get("mode_ti", 0) + nt
            text, named = modern_check.standard_returns(text)
            stats["named"] += len(named)
            text, nc = rewrite_compound(text)
            stats["compound"] += nc
            text, nm = rewrite_minmax(text)
            stats["minmax"] += nm
            dst.write_text(text, encoding="utf-8")
            stats["files"] += 1
    patches.check_widescreen()
    extract_clear_packet(DECOMP, OUT)
    for name in REPLACED + ("port_prelude.h", "port_varargs.h", "port_doubles.h", "port_video.h", "port_text.h", "port_captions.h", "port_input_menu.h", "port_key_hints.h", "port_ui_frame.h", "port_movies.h", "port_mouse.h", "port_overlay.h"):
        shutil.copy2(PORT_INCLUDE / name, OUT / "include" / name)
    # Conversões de função cuja ordem de parâmetros só servia na EABI do MIPS: adaptadores.
    if _overlay_seen != set(OVERLAY_GLOBALS):
        raise SystemExit("overlay_globals: definições não achadas: %s" % sorted(set(OVERLAY_GLOBALS) - _overlay_seen))
    nthunks, problems = abi_scan.apply_thunks(OUT)
    nslots, slot_problems = abi_scan.slot_adapters(OUT)
    stats["slot_adapters"] = nslots
    if slot_problems:
        raise SystemExit("slot_adapters:\n  " + "\n  ".join(slot_problems))
    stats["abi_thunks"] = nthunks
    if problems:
        for p, start, _e, fname, _t, func, (kind, _m), tname in problems:
            print("abi: sem adaptador: %s %s <- %s" % (p.relative_to(OUT).as_posix(), kind, fname), file=sys.stderr)
        raise SystemExit("prepare_decomp: %d conversões incompatíveis sem adaptador" % len(problems))
    left = abi_scan.scan(OUT)
    if left:
        raise SystemExit("prepare_decomp: ainda há %d conversões incompatíveis" % len(left))
    print("build/decomp:", ", ".join(f"{k}={v}" for k, v in stats.items()))


if __name__ == "__main__":
    main()
