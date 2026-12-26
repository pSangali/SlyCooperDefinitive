// SlyCooperDefinitive — recompilador da VU1 para x86 de 32 bits + SSE2 (incluído em vu1.cpp, dentro
// do namespace anônimo: usa o estado e as funções do interpretador).
//
// Um bloco começa num endereço e vai até um desvio (mais o slot de atraso), até o par com bit E (mais
// o seguinte) ou até 256 pares. O código lê e escreve o estado da VU1 direto nas globais (endereços
// absolutos). Mesmas regras do interpretador, com três atalhos:
//  - Esperas resolvidas na compilação: um campo escrito no bloco há N pares, com N >= latência, não
//    pode estar no pipeline (cada par leva pelo menos um ciclo); um campo vindo de antes do bloco só
//    é conferido na primeira leitura. As demais leituras conferem g_vfReady/g_viReady como sempre.
//  - O relógio só é somado quando alguém o lê (k pares pendentes, conhecidos na compilação).
//  - Q, P e flags visíveis só são atualizados (Sync) nos pares que os usam e no fim do programa: as
//    funções CommitQ/CommitP/UpdateVisibleFlags aplicam tudo que já ficou pronto, então aplicar mais
//    tarde dá o mesmo resultado para quem lê.
// Upper aritmético e as instruções lower mais comuns são geradas em linha; o resto chama o
// interpretador (ExecUpper/ExecLower). SLY_VU1_VERIFY=1 compara cada programa com a referência.

namespace jit {
uint32_t g_coldEntries = 0, g_outSlowCalls = 0;  // caminho frio da conta vetorial; subnormais (OutSlow)
alignas(16) uint32_t g_coldVals[4];
uint32_t g_coldWhy[4];  // por motivo: expoente 255, 254, 0 (zero inexato/subnormal), nenhum (pista fora do dest?)
void ClassifyCold(uint32_t destLanes)
{
    bool any = false;
    for (int l = 0; l < 4; l++) {
        if (!(destLanes & (1u << l))) continue;
        const uint32_t ex = (g_coldVals[l] >> 23) & 0xFF;
        if (ex == 255) { g_coldWhy[0]++; any = true; }
        else if (ex == 254) { g_coldWhy[1]++; any = true; }
        else if (ex == 0) { g_coldWhy[2]++; any = true; }
    }
    if (!any) g_coldWhy[3]++;
}

using namespace x86;

constexpr size_t kCodeBytes = 32u << 20;
constexpr uint32_t kPairs = kMicroBytes / 8;
constexpr unsigned kMaxBlockPairs = 256;

struct Block {
    void* code;
    uint32_t start;
    uint32_t pairs;
    bool macMode;
    std::vector<uint8_t> words;  // os pares como foram compilados (para reaproveitar o bloco)
};

uint8_t* g_code = nullptr;
size_t g_codeUsed = 0;
// Diagnóstico: SLY_JIT_MAP=<arquivo> grava, para cada par compilado, o endereço do código gerado e o
// par da VU1 (scripts/profile_report.py --jit cruza com as amostras do perfilador).
// SLY_JIT_STATS=início-fim (hex, diagnóstico): para cada bloco compilado que começa na faixa, o que o
// compilador gerou: pares, esperas dinâmicas, flags empilhadas (vivas/mortas), operandos corrigidos,
// chamadas ao interpretador (lower/upper), Syncs e caminhos frios.
struct EmitStats { int waits, pushLive, pushDead, fixes, lowerCalls, upperCalls, syncs, colds; size_t bWait, bUpper, bLower, bCommit; };
EmitStats g_es;
bool JitStatsRange(uint32_t pc)
{
    static uint32_t lo = 1, hi = 0;
    static const bool on = [] {
        const char* v = std::getenv("SLY_JIT_STATS");
        if (!v) return false;
        std::sscanf(v, "%x-%x", &lo, &hi);
        return true;
    }();
    return on && pc >= lo && pc < hi;
}

// SLY_JIT_SECTIONS=<arquivo> (diagnóstico): "início fim parte" de cada trecho gerado (endereços
// absolutos; parte W = esperas/sincronização, U = upper, L = lower, C = commit), para cruzar com o perfil.
FILE* JitSections()
{
    static FILE* f = [] { const char* v = std::getenv("SLY_JIT_SECTIONS"); return v && *v ? std::fopen(v, "w") : nullptr; }();
    return f;
}
void Section(const uint8_t* base, size_t from, size_t to, char kind)
{
    if (FILE* f = JitSections())
        if (to > from) std::fprintf(f, "%08X %08X %c\n", unsigned(reinterpret_cast<uintptr_t>(base + from)),
                                    unsigned(reinterpret_cast<uintptr_t>(base + to)), kind);
}

FILE* JitMap()
{
    static FILE* f = [] { const char* v = std::getenv("SLY_JIT_MAP"); return v && *v ? std::fopen(v, "w") : nullptr; }();
    return f;
}
std::vector<Block> g_blocks;
int32_t g_at[kPairs];                    // índice+1 em g_blocks do bloco que começa no par; 0 nenhum
std::vector<int32_t> g_cover[kPairs];    // blocos que incluem o par (invalidados se ele muda)
bool g_noCompile[kPairs];                // começo que não compila (volta ao interpretador)
std::vector<int32_t> g_dormant[kPairs];  // blocos invalidados que começam no par (o MPG pode trazer de volta)
uint8_t g_shadow[kMicroBytes];           // memória de microprograma como foi compilada
bool g_checkShadow = true;
bool g_macMode = true;
std::vector<UpperInfo*> g_infos;
uint64_t g_compiled = 0, g_fallbacks = 0, g_revived = 0;
struct StatusBits {
    uint8_t bits[256];
    constexpr StatusBits() : bits() { for (int i = 0; i < 256; i++) bits[i] = uint8_t(((i & 15) ? 1 : 0) | ((i >> 4) ? 2 : 0)); }
};
const StatusBits kStatusBits;
// Índice: zero (bits 0-3) e sinal (4-7) das pistas, x no bit mais baixo -> MAC (x no mais alto do grupo) e o que ele
// põe no status: Z/S e os pegajosos deles.
struct ZsBits {
    uint8_t mac[256], status[256];
    constexpr ZsBits() : mac(), status()
    {
        for (int i = 0; i < 256; i++) {
            for (int b = 0; b < 8; b++)
                if (i >> b & 1) mac[i] = uint8_t(mac[i] | 1 << ((b & 4) + 3 - (b & 3)));
            const int st = (i & 15 ? 1 : 0) | (i >> 4 ? 2 : 0);
            status[i] = uint8_t(st | st << 6);
        }
    }
};
const ZsBits kZsBits;
const bool g_noDeadReady = std::getenv("SLY_VU1_JIT_ALL_READY") != nullptr;  // grava todos os tempos de pronto
const bool g_noSingle = std::getenv("SLY_VU1_JIT_NO_SINGLE") != nullptr;  // só contas em double
bool g_vecArith = true;  // SLY_VU1_JIT_SCALAR=1: só a versão campo a campo

// Rascunho do código gerado.
uint32_t g_tmp[4];
uint8_t g_taken;
uint32_t g_flagBit;  // SETcc escreve só o byte baixo: os outros ficam 0
uint32_t g_target;
double g_v;
uint32_t g_macBits;
UpperResult g_ur;

// Constantes do caminho vetorial (alinhadas: usadas como operando de memória do SSE2).
struct alignas(16) Vec4 { uint32_t v[4]; };
const Vec4 kExp = {{0x7F800000u, 0x7F800000u, 0x7F800000u, 0x7F800000u}};
const Vec4 kMant = {{0x007FFFFFu, 0x007FFFFFu, 0x007FFFFFu, 0x007FFFFFu}};
const Vec4 kMaxFinite = {{0x7F7FFFFFu, 0x7F7FFFFFu, 0x7F7FFFFFu, 0x7F7FFFFFu}};
const Vec4 kBit23 = {{0x00800000u, 0x00800000u, 0x00800000u, 0x00800000u}};
const Vec4 kAbs = {{0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu}};
const Vec4 kExp254 = {{0x7F000000u, 0x7F000000u, 0x7F000000u, 0x7F000000u}};
alignas(16) const uint32_t kExp253[4] = {0x7E800000u, 0x7E800000u, 0x7E800000u, 0x7E800000u};  // acima disto: expoente 254 ou 255
const Vec4 kSign = {{0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u}};
// Em double (duas pistas): |x| e o maior float finito (3.4028234663852886e38 = 0x47EFFFFFE0000000).
const Vec4 kAbsD = {{0xFFFFFFFFu, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x7FFFFFFFu}};
const Vec4 kMaxD = {{0xE0000000u, 0x47EFFFFFu, 0xE0000000u, 0x47EFFFFFu}};
const bool g_noOverflowVec = std::getenv("SLY_VU1_JIT_NO_OVERFLOW_VEC") != nullptr;
// ITOF/FTOI: 2^-s e 2^s (s = 0..15) em float, nas 4 pistas.
struct ScaleTables {
    Vec4 down[16], up[16];
    ScaleTables()
    {
        for (int s = 0; s < 16; s++)
            for (int f = 0; f < 4; f++) {
                const float dn = 1.0f / float(1 << s), u = float(1 << s);
                std::memcpy(&down[s].v[f], &dn, 4);
                std::memcpy(&up[s].v[f], &u, 4);
            }
    }
};
const ScaleTables kScale;
const bool g_noConvInline = std::getenv("SLY_VU1_JIT_NO_CONV") != nullptr;
// CLIP: máscara de pistas x,y,z (bits 0..2) -> bits do clip (+x bit 0, +y bit 2, +z bit 4).
const uint8_t kClipSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
uint32_t g_clipBits = 0;
const bool g_noClipInline = std::getenv("SLY_VU1_JIT_NO_CLIP") != nullptr;
const bool g_noDivInline = std::getenv("SLY_VU1_JIT_NO_DIV") != nullptr;
const bool g_noCrossInline = std::getenv("SLY_VU1_JIT_NO_CROSS") != nullptr;
// OPMULA/OPMSUB (produto vetorial) no caminho aritmético: ACC = fs.yzx * ft.zxy (Mul para o ACC) ou
// fd = ACC - fs.yzx * ft.zxy (Msub). Só sem o campo w no dest (o interpretador só calcula x, y, z).
Decoded CrossAsArith(const Decoded& d)
{
    Decoded x = d;
    const UpperInfo& u = d.info;
    if (g_noCrossInline || (u.kind != UpperInfo::Opmula && u.kind != UpperInfo::Opmsub) || (d.dest & 1)) return x;
    x.info.kind = UpperInfo::Arith;
    x.info.op = u.kind == UpperInfo::Opmula ? ArithOp::Mul : ArithOp::Msub;
    x.info.toAcc = u.kind == UpperInfo::Opmula;
    x.info.src = Src::Reg;
    x.info.cross = true;
    return x;
}
const bool g_noQWaitInline = std::getenv("SLY_VU1_JIT_NO_QWAIT") != nullptr;  // bits do CLIP do par, entre o cálculo (antes do lower) e o commit
Vec4 kDestMask[16];                      // campos de dest (x na pista 0) em pistas cheias
alignas(16) uint8_t kReverse4[16];       // bits de pista (x = bit 0) -> bits de MAC (x = bit 3)
struct InitVecConstants {
    InitVecConstants()
    {
        for (uint32_t d = 0; d < 16; d++) {
            for (int f = 0; f < 4; f++) kDestMask[d].v[f] = (d & (8u >> f)) ? ~0u : 0u;
            kReverse4[d] = uint8_t(((d & 1) << 3) | ((d & 2) << 1) | ((d & 4) >> 1) | ((d & 8) >> 3));
        }
    }
} g_initVecConstants;

// ---- funções chamadas pelo código gerado (cdecl)

uint32_t OutSlow(uint32_t f)
{
    g_outSlowCalls++;
    FieldFlags fl;
    const uint32_t b = OutF(g_v, fl);
    g_macBits = 0;
    SetMacBits(g_macBits, int(f), fl);
    return b;
}

// Contadores do SLY_VU1_PROF (vu1.cpp): saídas do código gerado para o interpretador e para Sync.
bool g_countCalls = false;
uint32_t g_lowerCallsAt[kMicroBytes / 8];
uint32_t g_lowerWordAt[kMicroBytes / 8];  // a palavra na hora da chamada (o microcódigo muda)
uint32_t g_upperOtherOp[2048];
uint32_t g_syncCalls = 0;

uint32_t UpperKey(uint32_t w)
{
    const uint32_t op = w & 0x3F;
    return op >= 0x3C ? op | (((w >> 6) & 0x1F) << 6) : op;
}

void Sync(uint32_t waits)
{
    if (g_countCalls) g_syncCalls++;
    if ((waits & 1) && g_qReady) g_now = std::max(g_now, g_qReady);
    if ((waits & 2) && g_pReady) g_now = std::max(g_now, g_pReady);
    CommitQ();
    CommitP();
    UpdateVisibleFlags();
}

void UpperOther(uint32_t w, const UpperInfo* u)
{
    if (g_countCalls) g_upperOtherOp[UpperKey(w)]++;
    g_ur = ExecUpper(w, *u);
}
void CommitOther() { CommitUpper(g_ur); }
int32_t LowerCall(uint32_t w, uint32_t pc)
{
    if (g_countCalls) { g_lowerCallsAt[(pc & (kMicroBytes - 1)) / 8]++; g_lowerWordAt[(pc & (kMicroBytes - 1)) / 8] = w; }
    return int32_t(ExecLower(w, pc));
}

// ---- compilação

struct FieldState {
    int16_t writtenAt = -1;  // par do bloco que escreveu por último (-1: veio de antes)
    uint8_t latency = 0;
    bool checked = false;    // veio de antes e já foi conferido neste bloco
};

bool IsBranch(uint32_t w)
{
    const uint32_t op7 = w >> 25;
    return op7 == 0x20 || op7 == 0x21 || op7 == 0x24 || op7 == 0x25 || op7 == 0x28 || op7 == 0x29 ||
           (op7 >= 0x2C && op7 <= 0x2F);
}

// Lower gerado em linha? E se lê ou escreve VF (o upper então guarda o resultado num rascunho).
bool LowerInline(uint32_t w, bool* touchesVf)
{
    const uint32_t op7 = w >> 25;
    *touchesVf = true;
    if (op7 != 0x40) {
        switch (op7) {
        case 0x00: case 0x01: return true;
        case 0x04: case 0x05: case 0x08: case 0x09: *touchesVf = false; return true;
        // Leituras de flags (FCEQ FCAND FCOR FSEQ FSAND FSOR FMEQ FMAND FMOR FCGET): em linha, depois
        // do Sync que atualiza as flags visíveis (ReadsFlags).
        case 0x10: case 0x12: case 0x13: case 0x14: case 0x16: case 0x17: case 0x18: case 0x1A: case 0x1B: case 0x1C:
            *touchesVf = false; return true;
        default: break;
        }
        if (IsBranch(w)) { *touchesVf = false; return true; }
        return false;
    }
    const uint32_t op = w & 0x3F;
    if (op < 0x3C) {
        *touchesVf = false;
        return op == 0x30 || op == 0x31 || op == 0x32 || op == 0x34 || op == 0x35;
    }
    const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (op & 3);
    switch (idx) {
    case 0x30: case 0x31: *touchesVf = Dest(w) != 0; return true;
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x3C: case 0x3D: return true;
    case 0x68: case 0x69: *touchesVf = false; return true;
    case 0x3B: case 0x7B: *touchesVf = false; return true;  // waitq/waitp: a espera é o Sync do par (waitQ/waitP)
    case 0x38: return !g_noDivInline;  // div (lê VF): a espera do Q anterior é o Sync do par (waitQ)
    default: return false;
    }
}

// Só o CLIP: não veem MAC nem status, e uma entrada de conta a menos não muda o CLIP visível (só o CLIP o muda, e a
// entrada dele sempre vai para a fila).
bool ReadsClipOnly(uint32_t w)
{
    const uint32_t op7 = w >> 25;
    return op7 == 0x10 || op7 == 0x12 || op7 == 0x13 || op7 == 0x1C;
}

bool ReadsFlags(uint32_t w)
{
    switch (w >> 25) {
    case 0x10: case 0x12: case 0x13: case 0x14: case 0x16: case 0x17: case 0x18: case 0x1A: case 0x1B: case 0x1C: return true;
    default: return false;
    }
}

class Compiler {
public:
    explicit Compiler(Emitter& e) : e(e) {}

    Emitter& e;
    int k = 0;  // pares ainda não somados a g_now
    int j = 0;  // par atual dentro do bloco
    FieldState vf[32][4];
    FieldState vi[16];
    // Campos que com certeza já estão no formato do PS2 (saída do FMAC neste bloco): a leitura não
    // precisa corrigir expoente 0/255.
    bool clean[32][4] = {{true, true, true, true}};
    bool accClean[4] = {};

    void Materialize()
    {
        if (!k) return;
        e.AluMI(ADD, Abs(&g_now), uint32_t(k));
        e.AluMI(ADC, Abs(reinterpret_cast<uint8_t*>(&g_now) + 4), 0);
        k = 0;
    }

    void NowPlus(int latency)  // eax:edx = relógio atual + latency
    {
        e.MovRM(EAX, Abs(&g_now));
        e.MovRM(EDX, Abs(reinterpret_cast<uint8_t*>(&g_now) + 4));
        e.AluRI(ADD, EAX, uint32_t(k + latency));
        e.AluRI(ADC, EDX, 0);
    }

    // O que o gerador sabe de cada par antes de emitir: quem espera o quê e onde o bloco pode sair.
    struct PairUse { uint8_t nvf = 0, nvi = 0; uint8_t vfReg[6] = {}, vfMask[6] = {}, vi[3] = {}; bool leaves = false; };
    std::vector<PairUse> uses;

    // Alguém ainda pode ver o tempo de pronto escrito no par j? Só um par a menos de `latency` do atual (os
    // outros já o acham vencido, NeedsWait) ou uma saída do bloco nessa janela: cada par leva >= 1 ciclo, então
    // depois dela o valor não gravado (mais antigo) e o certo já passaram, e a espera é zero com os dois.
    bool ReadyNeeded(int latency, uint32_t vfReg, uint32_t vfMask, uint32_t viReg)
    {
        if (g_noDeadReady) return true;
        for (int m = j; m < j + latency; m++) {
            if (m >= int(uses.size()) - 1 || uses[size_t(m)].leaves) return true;
            if (m == j) continue;
            const PairUse& u = uses[size_t(m)];
            for (unsigned n = 0; n < u.nvf; n++)
                if (vfMask && u.vfReg[n] == vfReg && (u.vfMask[n] & vfMask)) return true;
            for (unsigned n = 0; n < u.nvi; n++)
                if (viReg && u.vi[n] == viReg) return true;
        }
        return false;
    }

    // Tempos de pronto (4 ciclos) dos campos de `dest` de um VF.
    void VfReady(uint32_t reg, uint32_t dest)
    {
        uint32_t live = 0;
        for (int f = 0; f < 4; f++)
            if (Has(dest, f) && ReadyNeeded(4, reg, FieldMask(f), 0)) live |= 1u << f;
        if (!live) return;
        NowPlus(4);
        for (int f = 0; f < 4; f++)
            if (live & (1u << f)) StoreReady(&g_vfReady[reg][f]);
    }

    void StoreReady(uint64_t* r)
    {
        e.MovMR(Abs(r), EAX);
        e.MovMR(Abs(reinterpret_cast<uint8_t*>(r) + 4), EDX);
    }

    // g_now = max(g_now, *ready)
    void DynamicWait(uint64_t* ready)
    {
        // Diferença de 32 bits com sinal (PortVu1Run mantém os "pronto" a menos de 2^31 do relógio).
        g_es.waits++;
        Materialize();
        e.MovRM(EAX, Abs(ready));
        e.AluRM(SUB, EAX, Abs(&g_now));
        // O sinal da diferença (TEST zera OF): JLE logo depois do SUB compararia os valores como inteiros
        // com sinal e erraria quando os dois ficam em lados opostos de 2^31 (pulava a espera).
        e.TestRR(EAX, EAX);
        const size_t skip = e.Jcc8(kLE);
        e.MovRM(EAX, Abs(ready));
        e.MovRM(EDX, Abs(reinterpret_cast<uint8_t*>(ready) + 4));
        e.MovMR(Abs(&g_now), EAX);
        e.MovMR(Abs(reinterpret_cast<uint8_t*>(&g_now) + 4), EDX);
        e.Bind8(skip);
    }

    bool NeedsWait(FieldState& s)
    {
        if (s.writtenAt >= 0) {
            if (j - s.writtenAt >= s.latency) return false;
            s.writtenAt = -1;  // depois desta espera já está pronto
            s.checked = true;
            return true;
        }
        if (s.checked) return false;
        s.checked = true;
        return true;
    }

    void Written(FieldState& s, int latency)
    {
        s.writtenAt = int16_t(j);
        s.latency = uint8_t(latency);
        s.checked = false;
    }

    void WrittenVf(uint32_t reg, uint32_t dest, int latency = 4)
    {
        if (!reg) return;
        for (int f = 0; f < 4; f++)
            if (Has(dest, f)) Written(vf[reg][f], latency);
    }

    void SetClean(uint32_t reg, uint32_t dest, bool value)
    {
        if (!reg) return;
        for (int f = 0; f < 4; f++)
            if (Has(dest, f)) clean[reg][f] = value;
    }

    // PushMac + PushFlags em linha: mac em ebx, o que ele põe no status em esi (MacZs ou StatusOfMac), relógio
    // g_now + k. Sem queue, só o pipeline (MAC e status com os pegajosos): a entrada da fila seria substituída antes
    // de alguém ler as flags.
    void FlagsPush(bool queue)
    {
        (queue ? g_es.pushLive : g_es.pushDead)++;
        e.MovMR(Abs(&g_pipeMac), EBX);
        e.MovRM(EAX, Abs(&g_pipeStatus));
        e.AluRI(AND, EAX, ~0xFu);
        e.AluRR(OR, EAX, ESI);
        e.MovMR(Abs(&g_pipeStatus), EAX);
        if (queue) FlagsQueue();
    }

    // esi = o que o MAC em ebx põe no status: um bit por grupo de 4 (Z, S, U, O) e os pegajosos. Para os caminhos
    // com U/O; usa ecx, edx.
    void StatusOfMac()
    {
        e.MovRR(EDX, EBX);
        e.AluRI(AND, EDX, 0xFF);
        e.Movzx8(ECX, At(EDX, kStatusBits.bits));
        e.MovRR(EDX, EBX);
        e.AluRI(AND, EDX, 0xFF00);
        e.Shift(SHR, EDX, 8);
        e.Movzx8(EDX, At(EDX, kStatusBits.bits));
        e.Shift(SHL, EDX, 2);
        e.AluRR(OR, ECX, EDX);
        e.MovRR(ESI, ECX);
        e.Shift(SHL, ESI, 6);
        e.AluRR(OR, ESI, ECX);
    }

    // CLIP antes do lower (lê fs.xyz e ft.w como estavam): bits em g_clipBits. Comparações em float
    // valem o mesmo que em double (os dois lados são floats exatos depois de InF).
    void ClipCompute(const Decoded& d)
    {
        e.MovupsXM(0, Abs(&g_s.vf[d.fs][0]));
        if (!(clean[d.fs][0] && clean[d.fs][1] && clean[d.fs][2])) FixVec(0, 6, 7);
        e.MovRM(EAX, Abs(&g_s.vf[d.ft][3]));
        e.MovdXR(1, EAX);
        e.Pshufd(1, 1, 0);
        if (!clean[d.ft][3]) FixVec(1, 6, 7);
        e.PandM(1, Abs(&kAbs));          // lim = |ft.w|
        e.MovapsXM(2, Abs(&kSign));
        e.Por(2, 1);                     // -lim
        e.Cmpps(1, 0, 1);                // lim < v  -> +
        e.Cmpps(0, 2, 1);                // v < -lim -> -
        e.Movmskps(EAX, 1);
        e.AluRI(AND, EAX, 7);
        e.Movzx8(ECX, At(EAX, kClipSpread));
        e.Movmskps(EAX, 0);
        e.AluRI(AND, EAX, 7);
        e.Movzx8(EAX, At(EAX, kClipSpread));
        e.AluRR(ADD, EAX, EAX);
        e.AluRR(OR, EAX, ECX);
        e.MovMR(Abs(&g_clipBits), EAX);
    }

    // ITOF/FTOI antes do lower: resultado (as 4 pistas) em g_tmp. ITOF: int -> float arredonda como o
    // double do interpretador e a escala por 2^-s é exata (sem subnormal: |i| >= 1). FTOI: x * 2^s em
    // float é exato (estouro vira infinito, fora da faixa como em double); truncado; positivo fora da
    // faixa satura em 0x7FFFFFFF (cvttps2dq dá 0x80000000).
    void ConvVec(uint32_t w, const UpperInfo& u)
    {
        const uint32_t fs = (w >> 11) & 0x1F, dest = (w >> 21) & 0xF;
        e.MovupsXM(0, Abs(&g_s.vf[fs][0]));
        if (u.kind == UpperInfo::Itof) {
            e.Cvtdq2ps(0, 0);
            if (u.shift) {
                e.MovapsXM(1, Abs(&kScale.down[u.shift]));
                e.Mulps(0, 1);
            }
        } else {
            bool isClean = true;
            for (int f = 0; f < 4; f++) isClean = isClean && (!Has(dest, f) || clean[fs][f]);
            if (!isClean) FixVec(0, 6, 7);
            if (u.shift) {
                e.MovapsXM(1, Abs(&kScale.up[u.shift]));
                e.Mulps(0, 1);
            }
            e.Movaps(2, 0);
            e.PsradI(2, 31);                 // xmm2 = negativo
            e.Cvttps2dq(0, 0);
            e.MovapsXM(1, Abs(&kSign));
            e.Pcmpeqd(1, 0);                 // xmm1 = deu 0x80000000
            e.Pandn(2, 1);                   // ... e não negativo
            e.Pxor(0, 2);                    // 0x80000000 ^ ~0 = 0x7FFFFFFF
        }
        e.MovupsMX(Abs(g_tmp), 0);
    }

    // Commit do ITOF/FTOI depois do lower: campos do dest em ft, prontos em 4 ciclos.
    void ConvCommit(uint32_t w, const UpperInfo& u)
    {
        const uint32_t ft = (w >> 16) & 0x1F, dest = (w >> 21) & 0xF;
        if (!ft) return;
        e.MovupsXM(6, Abs(g_tmp));
        DestWrite(dest, g_s.vf[ft]);
        VfReady(ft, dest);
        WrittenVf(ft, dest);
        SetClean(ft, dest, u.kind == UpperInfo::Itof);  // ITOF dá float no formato; FTOI, inteiro
    }

    // Commit do CLIP depois do lower (como CommitUpper): clip encadeado e PushFlags.
    void ClipCommit()
    {
        e.MovRM(EAX, Abs(&g_pipeClip));
        e.Shift(SHL, EAX, 6);
        e.AluRM(OR, EAX, Abs(&g_clipBits));
        e.AluRI(AND, EAX, 0xFFFFFFu);
        e.MovMR(Abs(&g_pipeClip), EAX);
        e.MovRM(EBX, Abs(&g_pipeMac));
        e.MovRM(EAX, Abs(&g_pipeStatus));
        FlagsQueue();
    }

    // PushFlags: a entrada {g_now + k + 4, mac (ebx), status (eax), clip} passa a ser a mais nova.
    void FlagsQueue()
    {
        static_assert(sizeof(FlagEntry) == 16 && sizeof g_flagQueue == 256, "FlagEntry");
        uint8_t* const queue = reinterpret_cast<uint8_t*>(g_flagQueue);
        e.MovRM(ECX, Abs(&g_flagAt));
        e.AluRI(ADD, ECX, 16);
        e.AluRI(AND, ECX, sizeof g_flagQueue - 1);
        e.MovMR(Abs(&g_flagAt), ECX);
        e.MovRM(EDX, Abs(&g_now));
        e.AluRI(ADD, EDX, uint32_t(k + 4));
        e.MovMR(At(ECX, queue), EDX);
        e.MovMR(At(ECX, queue + 4), EBX);
        e.MovMR(At(ECX, queue + 8), EAX);
        e.MovRM(EDX, Abs(&g_pipeClip));
        e.MovMR(At(ECX, queue + 12), EDX);
    }

    // Espera do Q em linha (par sem outro motivo para o Sync): agora = max(agora, pronto do Q) e o Q
    // pendente entra. Com I/D no Q ou no status, CommitQ (atualiza status e fila de flags).
    void QWait() { QCommit(true); }

    // CommitQ em linha; com `wait`, antes espera o Q (agora = max(agora, pronto)); sem, só efetiva se
    // já estiver pronto.
    void QCommit(bool wait)
    {
        Materialize();  // fora do desvio: o relógio tem de andar nos dois caminhos
        e.MovRM(EAX, Abs(&g_qReady));
        e.AluRM(OR, EAX, Abs(reinterpret_cast<uint8_t*>(&g_qReady) + 4));
        const size_t none = e.Jcc32(kE);
        size_t notReady = 0;
        if (wait) {
            DynamicWait(&g_qReady);
        } else {
            e.MovRM(EAX, Abs(&g_qReady));
            e.AluRM(SUB, EAX, Abs(&g_now));
            e.TestRR(EAX, EAX);  // sinal da diferença (ver DynamicWait)
            notReady = e.Jcc32(kG);
        }
        e.MovRM(ECX, Abs(&g_pipeStatus));
        e.AluRM(OR, ECX, Abs(&g_s.status));
        e.AluRI(AND, ECX, 0x30);
        e.AluRM(OR, ECX, Abs(&g_qStatus));
        const size_t slow = e.Jcc8(kNE);
        e.MovRM(EAX, Abs(&g_qPending));
        e.MovMR(Abs(&g_s.q), EAX);
        e.MovMI(Abs(&g_qReady), 0);
        e.MovMI(Abs(reinterpret_cast<uint8_t*>(&g_qReady) + 4), 0);
        const size_t done = e.Jmp8();
        e.Bind8(slow);
        e.Call(reinterpret_cast<const void*>(&CommitQ));
        e.Bind8(done);
        e.Bind32(none);
        if (!wait) e.Bind32(notReady);
    }

    // UpdateVisibleFlags em linha: a entrada mais nova que já ficou pronta.
    void FlagsVisible()
    {
        uint8_t* const queue = reinterpret_cast<uint8_t*>(g_flagQueue);
        Materialize();
        e.MovRM(ECX, Abs(&g_flagAt));
        e.MovRM(EDX, Abs(&g_now));
        const size_t top = e.Size();
        e.MovRM(EAX, At(ECX, queue));
        e.AluRR(SUB, EAX, EDX);
        e.TestRR(EAX, EAX);  // sinal da diferença (ver DynamicWait)
        const size_t ready = e.Jcc8(kLE);
        e.AluRI(SUB, ECX, 16);
        e.AluRI(AND, ECX, sizeof g_flagQueue - 1);
        e.Jmp32To(top);
        e.Bind8(ready);
        e.MovRM(EAX, At(ECX, queue + 4));
        e.MovMR(Abs(&g_s.mac), EAX);
        e.MovRM(EAX, At(ECX, queue + 8));
        e.MovMR(Abs(&g_s.status), EAX);
        e.MovRM(EAX, At(ECX, queue + 12));
        e.MovMR(Abs(&g_s.clip), EAX);
    }

    void Waits(const Decoded& d)
    {
        for (unsigned n = 0; n < d.nvf; n++)
            for (int f = 0; f < 4; f++)
                if ((d.vfMask[n] & FieldMask(f)) && NeedsWait(vf[d.vfReg[n]][f])) DynamicWait(&g_vfReady[d.vfReg[n]][f]);
        for (unsigned n = 0; n < d.nvi; n++)
            if (d.vi[n] != 0 && NeedsWait(vi[d.vi[n]])) DynamicWait(&g_viReady[d.vi[n]]);
    }

    // eax: bits de um float do PS2 -> eax corrigido (expoente 0 vira zero, 255 vira o maior finito)
    void FixIn()
    {
        e.MovRR(ECX, EAX);
        e.AluRI(AND, ECX, 0x7F800000u);
        e.AluRI(SUB, ECX, 0x00800000u);
        e.AluRI(CMP, ECX, 0x7E800000u);
        const size_t ok = e.Jcc8(kBE);
        e.AluRI(AND, EAX, 0x80000000u);
        e.AluRI(CMP, ECX, 0x7F000000u);
        const size_t ok2 = e.Jcc8(kNE);
        e.AluRI(OR, EAX, 0x7F7FFFFFu);
        e.Bind8(ok);
        e.Bind8(ok2);
    }

    void LoadF(const uint32_t* p, int x, bool isClean = false)  // xmm[x] = double(InF(*p))
    {
        e.MovRM(EAX, Abs(p));
        if (!isClean) FixIn();
        e.MovdXR(x, EAX);
        e.Cvtss2sd(x, x);
    }

    // eax = OutF(xmm[x]); com flags, os bits MAC do campo vão para ebx (Z 1<<(3-f), S <<4, U <<8, O <<12).
    void Out(int x, int f, bool flags)
    {
        e.Cvtsd2ss(3, x);
        e.MovdRX(EAX, 3);
        if (!flags) {  // sem flags, OutF é a mesma correção da entrada (estouro dá o maior finito)
            FixIn();
            return;
        }
        const uint32_t z = 1u << (3 - f), sign = z << 4, o = z << 12;
        size_t done[6];
        int nDone = 0;
        auto signBit = [&] {
            e.TestRR(EAX, EAX);
            const size_t pos = e.Jcc8(kNS);
            e.AluRI(OR, EBX, sign);
            e.Bind8(pos);
        };
        e.MovRR(ECX, EAX);
        e.AluRI(AND, ECX, 0x7F800000u);
        e.AluRI(SUB, ECX, 0x00800000u);
        e.AluRI(CMP, ECX, 0x7E000000u);  // expoente 1..253: normal, sem estouro possível
        const size_t special = e.Jcc32(kA);
        signBit();
        done[nDone++] = e.Jmp32();
        e.Bind32(special);
        // Expoente 255 (estouro para infinito): o maior finito com o sinal, O e S.
        e.AluRI(CMP, ECX, 0x7F000000u);
        const size_t notInf = e.Jcc8(kNE);
        e.AluRI(AND, EAX, 0x80000000u);
        e.AluRI(OR, EAX, 0x7F7FFFFFu);
        e.AluRI(OR, EBX, o);
        signBit();
        done[nDone++] = e.Jmp32();
        e.Bind8(notInf);
        // Expoente 254: finito; O se o valor exato passou do maior finito (arredondou para ele).
        e.AluRI(CMP, ECX, 0x7E800000u);
        const size_t notBig = e.Jcc8(kNE);
        static const double kMax = 3.4028234663852886e38, kMin = -3.4028234663852886e38;
        e.UcomisdM(x, Abs(&kMax));
        const size_t over1 = e.Jcc8(kA);
        e.UcomisdM(x, Abs(&kMin));
        const size_t over2 = e.Jcc8(kB);
        const size_t noOver = e.Jmp8();
        e.Bind8(over1);
        e.Bind8(over2);
        e.AluRI(OR, EBX, o);
        e.Bind8(noOver);
        signBit();
        done[nDone++] = e.Jmp32();
        e.Bind8(notBig);
        // Expoente 0: zero exato (v == 0) dá Z e S; o resto (subnormal, U) vai ao interpretador.
        e.TestRI(EAX, 0x7FFFFFFFu);
        const size_t slow1 = e.Jcc8(kNE);
        e.Xorpd(4, 4);
        e.Ucomisd(x, 4);
        const size_t slow2 = e.Jcc8(kNE);
        const size_t slow3 = e.Jcc8(Cond(0xA));  // paridade: não ordenado
        e.AluRI(OR, EBX, z);
        signBit();
        done[nDone++] = e.Jmp32();
        e.Bind8(slow1);
        e.Bind8(slow2);
        e.Bind8(slow3);
        e.MovsdMX(Abs(&g_v), x);
        e.PushI(uint32_t(f));
        e.Call(reinterpret_cast<const void*>(&OutSlow));
        e.AddEsp(4);
        e.AluRM(OR, EBX, Abs(&g_macBits));
        for (int n = 0; n < nDone; n++) e.Bind32(done[n]);
    }

    // Upper aritmético: resultados em dst[f] (VF/ACC direto ou o rascunho).
    void Arith(const Decoded& d, bool flags, uint32_t* const dst[4])
    {
        const UpperInfo& u = d.info;
        if (flags) e.AluRR(XOR, EBX, EBX);
        for (int f = 0; f < 4; f++) {
            if (!Has(d.dest, f)) continue;
            static const int kCrossA[4] = {1, 2, 0, 3}, kCrossB[4] = {2, 0, 1, 3};
            const int fa = u.cross ? kCrossA[f] : f, fb = u.cross ? kCrossB[f] : f;
            LoadF(&g_s.vf[d.fs][fa], 0, clean[d.fs][fa]);
            const uint32_t* b = u.src == Src::Reg ? &g_s.vf[d.ft][fb] : u.src == Src::Bc ? &g_s.vf[d.ft][d.bc]
                              : u.src == Src::Q   ? &g_s.q
                                                  : &g_s.i;
            const bool bClean = u.src == Src::Reg ? clean[d.ft][fb] : u.src == Src::Bc ? clean[d.ft][d.bc] : false;
            LoadF(b, 1, bClean);
            int res = 0;
            switch (u.op) {
            case ArithOp::Add: e.Addsd(0, 1); break;
            case ArithOp::Sub: e.Subsd(0, 1); break;
            case ArithOp::Mul: e.Mulsd(0, 1); break;
            case ArithOp::Madd: e.Mulsd(0, 1); LoadF(&g_s.acc[f], 2, accClean[f]); e.Addsd(2, 0); res = 2; break;
            case ArithOp::Msub: e.Mulsd(0, 1); LoadF(&g_s.acc[f], 2, accClean[f]); e.Subsd(2, 0); res = 2; break;
            case ArithOp::Max: e.Maxsd(1, 0); res = 1; break;  // (b > a) ? b : a, como std::max(a, b)
            case ArithOp::Min: e.Minsd(1, 0); res = 1; break;  // (b < a) ? b : a, como std::min(a, b)
            }
            Out(res, f, flags);
            if (dst[f]) e.MovMR(Abs(dst[f]), EAX);
        }
    }

    // Corrige as 4 pistas de xmm[x] para o formato do PS2 (expoente 0 vira zero com sinal, 255 o maior
    // finito). Usa xmm[t1], xmm[t2].
    void FixVec(int x, int t1, int t2)
    {
        g_es.fixes++;
        e.Movaps(t1, x);
        e.PandM(t1, Abs(&kExp));            // t1 = expoente
        e.Pxor(t2, t2);
        e.Pcmpeqd(t2, t1);                  // t2 = expoente 0
        e.PandM(t2, Abs(&kMant));
        e.Pandn(t2, x);                     // t2 = x sem a mantissa nas pistas de expoente 0
        e.PcmpeqdM(t1, Abs(&kExp));         // t1 = expoente 255
        e.Movaps(x, t1);
        e.PandM(x, Abs(&kMaxFinite));
        e.Por(x, t2);                       // | 0x7F7FFFFF
        e.PandM(t1, Abs(&kBit23));
        e.Pandn(t1, x);                     // & ~bit 23
        e.Movaps(x, t1);
    }

    // As 4 pistas de um operando em xmm[x] (corrigidas se não forem limpas).
    void LoadVec(const Decoded& d, bool second, int x)
    {
        const UpperInfo& u = d.info;
        bool isClean = true;
        if (u.cross) {  // os três campos x, y, z são lidos, em outra ordem
            const int reg = second ? d.ft : d.fs;
            e.MovupsXM(x, Abs(&g_s.vf[reg][0]));
            e.Pshufd(x, x, second ? 0xD2 : 0xC9);  // ft.zxyw / fs.yzxw
            isClean = clean[reg][0] && clean[reg][1] && clean[reg][2];
        } else if (!second) {
            e.MovupsXM(x, Abs(&g_s.vf[d.fs][0]));
            for (int f = 0; f < 4; f++) isClean = isClean && (!Has(d.dest, f) || clean[d.fs][f]);
        } else if (u.src == Src::Reg) {
            e.MovupsXM(x, Abs(&g_s.vf[d.ft][0]));
            for (int f = 0; f < 4; f++) isClean = isClean && (!Has(d.dest, f) || clean[d.ft][f]);
        } else {
            const uint32_t* p = u.src == Src::Bc ? &g_s.vf[d.ft][d.bc] : u.src == Src::Q ? &g_s.q : &g_s.i;
            e.MovRM(EAX, Abs(p));
            e.MovdXR(x, EAX);
            e.Pshufd(x, x, 0);
            isClean = u.src == Src::Bc && clean[d.ft][d.bc];
        }
        if (!isClean) FixVec(x, 6, 7);
    }

    // Upper aritmético nas 4 pistas. Com flags, pistas especiais (subnormal, zero vindo de não-zero,
    // expoente 254) saltam para a versão escalar. dstBase: VF/ACC/rascunho (nulo: não grava).
    void ArithVec(const Decoded& d, bool flags, uint32_t* dstBase, uint32_t* const dst[4])
    {
        const ArithOp op = d.info.op;
        const bool fused = op == ArithOp::Madd || op == ArithOp::Msub;
        if (!g_noSingle && (!fused || g_fma)) ArithSingle(d, flags, dstBase, dst);
        else ArithDouble(d, flags, dstBase, dst);
    }

    // As 4 pistas em precisão simples: o mesmo resultado que em double e depois float (soma, subtração e
    // produto têm um arredondamento só dos dois jeitos; MADD/MSUB com FMA, ver FusedMadd em vu1.cpp). As
    // pistas especiais saltam para o caminho frio, que refaz a conta em double e decide.
    void ArithSingle(const Decoded& d, bool flags, uint32_t* dstBase, uint32_t* const dst[4])
    {
        const UpperInfo& u = d.info;
        const bool fused = u.op == ArithOp::Madd || u.op == ArithOp::Msub;
        LoadVec(d, false, 0);
        LoadVec(d, true, 1);
        if (fused) {
            e.MovupsXM(4, Abs(&g_s.acc[0]));
            bool accOk = true;
            for (int f = 0; f < 4; f++) accOk = accOk && (!Has(d.dest, f) || accClean[f]);
            if (!accOk) FixVec(4, 6, 7);
            e.Movaps(6, 4);
            if (u.op == ArithOp::Madd) e.Vfmadd231ps(6, 0, 1);
            else e.Vfnmadd231ps(6, 0, 1);
        } else {
            e.Movaps(6, u.op == ArithOp::Max || u.op == ArithOp::Min ? 1 : 0);
            switch (u.op) {
            case ArithOp::Add: e.Addps(6, 1); break;
            case ArithOp::Sub: e.Subps(6, 1); break;
            case ArithOp::Mul: e.Mulps(6, 1); break;
            case ArithOp::Max: e.Maxps(6, 0); break;  // (b > a) ? b : a
            default: e.Minps(6, 0); break;            // (b < a) ? b : a
            }
        }
        if (!flags) {
            // O maior e o menor de dois valores já no formato não precisam de correção.
            if (u.op != ArithOp::Max && u.op != ArithOp::Min) FixVec(6, 5, 7);
            DestWrite(d.dest, dstBase);
            return;
        }
        const uint32_t destLanes = kReverse4[d.dest];
        // Especiais: expoente 254 ou 255, ou expoente 0 que pode não ser um zero exato.
        e.Movaps(7, 6);
        e.PandM(7, Abs(&kExp));
        e.Pxor(5, 5);
        e.Pxor(3, 3);
        e.Pcmpeqd(5, 7);                   // expoente 0
        if (u.op == ArithOp::Add || u.op == ArithOp::Sub) {  // soma: só subnormal (o zero é sempre exato)
            e.Movaps(2, 6);
            e.PandM(2, Abs(&kAbs));
            e.Pcmpeqd(2, 3);
            e.Pandn(2, 5);
            e.Movaps(5, 2);
        } else {                           // produto: zero ou subnormal com os dois fatores não nulos
            e.Cmpps(0, 3, 4);
            e.Cmpps(1, 3, 4);
            e.Pand(5, 0);
            e.Pand(5, 1);
        }
        e.PcmpgtdM(7, Abs(&kExp253));
        e.Por(5, 7);
        e.Movmskps(EAX, 5);
        e.TestRI(EAX, destLanes);
        const size_t fallback = e.Jcc32(kNE);
        MacZs(3, destLanes);
        DestWrite(d.dest, dstBase);
        ColdArith c{fallback, e.Size(), d, flags, {dst[0], dst[1], dst[2], dst[3]}, {}, {}, 0, 2, 1, 3, dstBase, true};
        std::memcpy(c.clean, clean, sizeof clean);
        std::memcpy(c.accClean, accClean, sizeof accClean);
        cold.push_back(c);
    }

    // A conta em double: xmm[lo] e xmm[hi] com os resultados exatos, xmm6 com os quatro em float.
    void ComputeDouble(const Decoded& d, int& lo, int& hi)
    {
        const UpperInfo& u = d.info;
        // A em xmm0 (pistas 0,1 em double) e xmm2 (pistas 2,3); B em xmm1 e xmm3.
        LoadVec(d, false, 0);
        LoadVec(d, true, 1);
        e.Movhlps(2, 0);
        e.Cvtps2pd(0, 0);
        e.Cvtps2pd(2, 2);
        e.Movhlps(3, 1);
        e.Cvtps2pd(1, 1);
        e.Cvtps2pd(3, 3);
        lo = 0;
        hi = 2;
        switch (u.op) {
        case ArithOp::Add: e.Addpd(0, 1); e.Addpd(2, 3); break;
        case ArithOp::Sub: e.Subpd(0, 1); e.Subpd(2, 3); break;
        case ArithOp::Mul: e.Mulpd(0, 1); e.Mulpd(2, 3); break;
        case ArithOp::Madd: case ArithOp::Msub: {
            e.Mulpd(0, 1);
            e.Mulpd(2, 3);
            e.MovupsXM(4, Abs(&g_s.acc[0]));
            bool accOk = true;
            for (int f = 0; f < 4; f++) accOk = accOk && (!Has(d.dest, f) || accClean[f]);
            if (!accOk) FixVec(4, 6, 7);
            e.Movhlps(5, 4);
            e.Cvtps2pd(4, 4);
            e.Cvtps2pd(5, 5);
            if (u.op == ArithOp::Madd) { e.Addpd(0, 4); e.Addpd(2, 5); }  // prod + acc = acc + prod (exato)
            else { e.Subpd(4, 0); e.Subpd(5, 2); e.Movaps(0, 4); e.Movaps(2, 5); }
            break;
        }
        case ArithOp::Max: e.Maxpd(1, 0); e.Maxpd(3, 2); lo = 1; hi = 3; break;  // (b > a) ? b : a
        case ArithOp::Min: e.Minpd(1, 0); e.Minpd(3, 2); lo = 1; hi = 3; break;  // (b < a) ? b : a
        }
        // Resultado em float nas 4 pistas: xmm6.
        e.Cvtpd2ps(6, lo);
        e.Cvtpd2ps(7, hi);
        e.Movlhps(6, 7);
    }

    void ArithDouble(const Decoded& d, bool flags, uint32_t* dstBase, uint32_t* const dst[4])
    {
        int lo, hi;
        ComputeDouble(d, lo, hi);
        size_t fallback = 0;
        const uint32_t destLanes = kReverse4[d.dest];  // dest (x = bit 3) em bits de pista (x = bit 0)
        // Rascunhos livres: o par de operandos que não guarda o resultado (lo/hi ficam com os doubles
        // para o caminho frio).
        const int ta = lo == 0 ? 1 : 0, tb = lo == 0 ? 3 : 2;
        if (flags) {
            // Especiais: expoente 254 ou 255, ou expoente 0 com valor exato diferente de zero.
            e.Pxor(7, 7);
            e.Movaps(ta, lo);
            e.Cmppd(ta, 7, 4);  // ta = (v != 0)
            e.Movaps(tb, hi);
            e.Cmppd(tb, 7, 4);
            e.Shufps(ta, tb, 0x88);  // uma palavra de cada pista
            e.Movaps(7, 6);
            e.PandM(7, Abs(&kExp));  // xmm7 = expoente
            e.Pxor(5, 5);
            e.Pcmpeqd(5, 7);     // expoente 0
            e.Pand(5, ta);       // ... e v != 0
            e.Movaps(ta, 7);
            e.PcmpeqdM(ta, Abs(&kExp254));
            e.Por(5, ta);
            e.Movaps(ta, 7);
            e.PcmpeqdM(ta, Abs(&kExp));
            e.Por(5, ta);
            e.Movmskps(EAX, 5);
            e.TestRI(EAX, destLanes);
            fallback = e.Jcc32(kNE);
            MacZs(ta, destLanes);
        } else {
            FixVec(6, 5, 7);  // saturação (expoente 255) e expoente 0 sem mantissa
        }
        // Com flags, as pistas do dest chegam aqui sem expoente 255 e com expoente 0 só no zero exato
        // (±0, já no formato): nada a corrigir. As outras pistas não são gravadas.
        DestWrite(d.dest, dstBase);
        if (!flags) return;
        // Caminho frio, no fim do bloco: estouro em vetor (abaixo) ou campo a campo (subnormal); volta
        // para cá. Arith só lê clean/accClean: guardados como estão agora.
        ColdArith c{fallback, e.Size(), d, flags, {dst[0], dst[1], dst[2], dst[3]}, {}, {}, lo, hi, ta, tb, dstBase, false};
        std::memcpy(c.clean, clean, sizeof clean);
        std::memcpy(c.accClean, accClean, sizeof accClean);
        cold.push_back(c);
    }

    // MAC das pistas do dest em ebx, só Z (|r| == 0) e S (sinal), e o status dele em esi. xmm6 = resultado; usa
    // xmm5, xmm[t], eax.
    void MacZs(int t, uint32_t destLanes)
    {
        e.Movaps(5, 6);
        e.PandM(5, Abs(&kAbs));
        e.Pxor(t, t);
        e.Pcmpeqd(5, t);
        e.Packssdw(5, 6);                         // zeros e sinais, uma palavra cada
        e.Packsswb(5, 5);
        e.Pmovmskb(EAX, 5);
        e.AluRI(AND, EAX, destLanes | destLanes << 4);
        e.Movzx8(EBX, At(EAX, kZsBits.mac));
        e.Movzx8(ESI, At(EAX, kZsBits.status));
    }

    // Como MacZs, mais o O das pistas de xmm4; sem o status. Usa também ecx.
    void MacZso(int zero, uint32_t destLanes)
    {
        e.Movaps(5, 6);
        e.PandM(5, Abs(&kAbs));
        e.Pxor(zero, zero);
        e.Pcmpeqd(5, zero);
        e.Movmskps(EAX, 5);
        e.AluRI(AND, EAX, destLanes);
        e.Movzx8(EBX, At(EAX, kReverse4));        // Z
        e.Movmskps(EAX, 6);
        e.AluRI(AND, EAX, destLanes);
        e.Movzx8(ECX, At(EAX, kReverse4));
        e.Shift(SHL, ECX, 4);
        e.AluRR(OR, EBX, ECX);                    // S
        e.Movmskps(EAX, 4);
        e.AluRI(AND, EAX, destLanes);
        e.Movzx8(ECX, At(EAX, kReverse4));
        e.Shift(SHL, ECX, 12);
        e.AluRR(OR, EBX, ECX);                    // O
    }

    // Grava as pistas do dest de xmm6 em dstBase (nulo: nada). Usa xmm5, xmm7.
    void DestWrite(uint32_t dest, uint32_t* dstBase)
    {
        if (!dstBase) return;
        if (dest == 0xF) {
            e.MovupsMX(Abs(dstBase), 6);
            return;
        }
        e.MovupsXM(7, Abs(dstBase));
        e.MovapsXM(5, Abs(&kDestMask[dest]));
        e.Pand(6, 5);
        e.Pandn(5, 7);
        e.Por(6, 5);
        e.MovupsMX(Abs(dstBase), 6);
    }

    struct ColdArith {
        size_t fallback, back;
        Decoded d;
        bool flags;
        uint32_t* dst[4];
        bool clean[32][4];
        bool accClean[4];
        int lo, hi, ta, tb;      // doubles do resultado (lo/hi) e rascunhos livres
        uint32_t* dstBase;
        bool single;             // a conta foi feita em float: refaz em double antes de decidir
    };
    std::vector<ColdArith> cold;

    // Depois do fim do bloco: os caminhos campo a campo adiados por ArithVec.
    void EmitCold()
    {
        bool savedClean[32][4], savedAcc[4];
        std::memcpy(savedClean, clean, sizeof clean);
        std::memcpy(savedAcc, accClean, sizeof accClean);
        for (const ColdArith& c : cold) {
            e.Bind32(c.fallback);
            e.AluMI(ADD, Abs(&g_coldEntries), 1);
            if (g_countCalls) {  // só com SLY_VU1_PROF: classifica as pistas do dest (resultado em xmm6)
                e.MovupsMX(Abs(g_coldVals), 6);
                e.PushI(kReverse4[c.d.dest]);
                e.Call(reinterpret_cast<const void*>(&ClassifyCold));
                e.AddEsp(4);
            }
            std::memcpy(clean, c.clean, sizeof clean);
            std::memcpy(accClean, c.accClean, sizeof accClean);
            if (c.single && !g_noOverflowVec) {
                int lo, hi;
                ComputeDouble(c.d, lo, hi);  // sem MAX/MIN (não têm flags): sempre lo = 0, hi = 2
            }
            if (!g_noOverflowVec) {
                // Sem subnormal/zero inexato no dest, o especial é estouro (expoente 255, ou 254 com
                // |v| > maior finito) ou só expoente 254: ±maior finito e O nas que estouram, em vetor.
                const uint32_t destLanes = kReverse4[c.d.dest];
                e.Pxor(7, 7);
                e.Movaps(c.ta, c.lo);
                e.Cmppd(c.ta, 7, 4);
                e.Movaps(c.tb, c.hi);
                e.Cmppd(c.tb, 7, 4);
                e.Shufps(c.ta, c.tb, 0x88);   // v != 0
                e.Movaps(7, 6);
                e.PandM(7, Abs(&kExp));
                e.Pxor(5, 5);
                e.Pcmpeqd(5, 7);
                e.Pand(5, c.ta);              // expoente 0 e v != 0
                e.Movmskps(EAX, 5);
                e.TestRI(EAX, destLanes);
                const size_t scalar = e.Jcc32(kNE);
                e.MovapsXM(5, Abs(&kMaxD));
                e.Movaps(4, c.lo);
                e.PandM(4, Abs(&kAbsD));
                e.Cmppd(4, 5, 6);             // !(|v| <= max)
                e.Movaps(7, c.hi);
                e.PandM(7, Abs(&kAbsD));
                e.Cmppd(7, 5, 6);
                e.Shufps(4, 7, 0x88);         // xmm4 = pistas que estouram
                e.Movaps(5, 6);
                e.PandM(5, Abs(&kSign));
                e.MovapsXM(7, Abs(&kMaxFinite));
                e.Por(5, 7);
                e.Pand(5, 4);
                e.Movaps(7, 4);
                e.Pandn(7, 6);
                e.Por(7, 5);
                e.Movaps(6, 7);               // ±maior finito nas que estouram
                MacZso(c.ta, destLanes);
                StatusOfMac();
                DestWrite(c.d.dest, c.dstBase);
                e.Jmp32To(c.back);
                e.Bind32(scalar);
            }
            Arith(c.d, c.flags, c.dst);
            if (c.flags) StatusOfMac();
            e.Jmp32To(c.back);
        }
        std::memcpy(clean, savedClean, sizeof clean);
        std::memcpy(accClean, savedAcc, sizeof accClean);
        cold.clear();
    }

    void UpperReady(const Decoded& d)  // VF escrito pelo upper fica pronto em 4 ciclos
    {
        VfReady(d.fd, d.dest);
        WrittenVf(d.fd, d.dest);
    }

    // ---- lower em linha

    void QwordAddress(Reg r)  // r = deslocamento em bytes do quadword (r & 0x3FF) * 16
    {
        e.AluRI(AND, r, 0x3FF);
        e.Shift(SHL, r, 4);
    }

    void WriteVi(uint32_t reg, int latency)  // valor em eax
    {
        reg &= 15;
        if (!reg) return;
        e.Mov16MR(Abs(&g_s.vi[reg]), EAX);
        if (ReadyNeeded(latency, 0, 0, reg)) {
            NowPlus(latency);
            StoreReady(&g_viReady[reg]);
        }
        Written(vi[reg], latency);
    }

    void LoadQ(uint32_t ft, uint32_t dest)  // endereço (bytes) em eax
    {
        if (!ft || !dest) return;
        // Os 16 bytes de uma vez: gravar campo a campo e ler o registrador inteiro logo depois trava a CPU.
        e.MovupsXM(6, At(EAX, g_data));
        DestWrite(dest, g_s.vf[ft]);
        SetClean(ft, dest, false);
        VfLowerReady(ft, dest);
    }

    void StoreQ(uint32_t fs, uint32_t dest)  // endereço (bytes) em eax
    {
        if (dest == 0xF) {
            e.MovupsXM(6, Abs(&g_s.vf[fs][0]));
            e.MovupsMX(At(EAX, g_data), 6);
            return;
        }
        for (int f = 0; f < 4; f++) {
            if (!Has(dest, f)) continue;
            e.MovRM(ECX, Abs(&g_s.vf[fs][f]));
            e.MovMR(At(EAX, g_data + f * 4), ECX);
        }
    }

    void VfLowerReady(uint32_t reg, uint32_t dest)
    {
        if (!reg || !dest) return;
        VfReady(reg, dest);
        WrittenVf(reg, dest);
    }

    enum class BranchKind { None, Always, Cond, Dynamic };

    // Gera o lower; para desvios devolve o tipo e o destino fixo (bytes).
    BranchKind Lower(uint32_t w, uint32_t pc, uint32_t* target)
    {
        const uint32_t op7 = w >> 25;
        const uint32_t is = (w >> 11) & 15, it = (w >> 16) & 15;
        const uint32_t dest = Dest(w);
        *target = (pc + 8 + uint32_t(Imm11(w)) * 8) & (kMicroBytes - 1);
        auto loadVi = [&](Reg r, uint32_t reg) { e.Movzx16(r, Abs(&g_s.vi[reg])); };
        if (op7 != 0x40) {
            switch (op7) {
            case 0x00:  // lq
                if (!Ft(w) || !dest) return BranchKind::None;
                loadVi(EAX, is); e.AluRI(ADD, EAX, uint32_t(Imm11(w))); QwordAddress(EAX);
                LoadQ(Ft(w), dest);
                return BranchKind::None;
            case 0x01:  // sq
                if (!dest) return BranchKind::None;
                loadVi(EAX, it); e.AluRI(ADD, EAX, uint32_t(Imm11(w))); QwordAddress(EAX);
                StoreQ(Fs(w), dest);
                return BranchKind::None;
            case 0x04:  // ilw
                for (int f = 0; f < 4; f++) {
                    if (!Has(dest, f)) continue;
                    loadVi(EAX, is); e.AluRI(ADD, EAX, uint32_t(Imm11(w))); QwordAddress(EAX);
                    e.MovRM(EAX, At(EAX, g_data + f * 4));
                    WriteVi(it, 4);
                    break;
                }
                return BranchKind::None;
            case 0x05:  // isw
                if (!dest) return BranchKind::None;
                loadVi(EAX, is); e.AluRI(ADD, EAX, uint32_t(Imm11(w))); QwordAddress(EAX);
                loadVi(ECX, it);
                for (int f = 0; f < 4; f++)
                    if (Has(dest, f)) e.MovMR(At(EAX, g_data + f * 4), ECX);
                return BranchKind::None;
            case 0x08: loadVi(EAX, is); e.AluRI(ADD, EAX, Imm15(w)); WriteVi(it, 1); return BranchKind::None;
            case 0x09: loadVi(EAX, is); e.AluRI(SUB, EAX, Imm15(w)); WriteVi(it, 1); return BranchKind::None;
            case 0x10: case 0x12: case 0x13: case 0x14: case 0x16: case 0x17: case 0x18: case 0x1A: case 0x1B: case 0x1C: {
                // Como no interpretador: lê as flags visíveis (g_s), escreve VI1 (clip) ou VI[it].
                const uint32_t imm24 = w & 0xFFFFFF, imm12 = ((w >> 10) & 0x800) | (w & 0x7FF);
                auto boolean = [&](Cond c) {  // eax = condição ? 1 : 0
                    e.SetccM(c, Abs(&g_flagBit));
                    e.MovRM(EAX, Abs(&g_flagBit));
                };
                switch (op7) {
                case 0x10: e.MovRM(EAX, Abs(&g_s.clip)); e.AluRI(AND, EAX, 0xFFFFFF); e.AluRI(CMP, EAX, imm24); boolean(kE); WriteVi(1, 1); break;
                case 0x12: e.MovRM(EAX, Abs(&g_s.clip)); e.AluRI(AND, EAX, imm24); boolean(kNE); WriteVi(1, 1); break;
                case 0x13: e.MovRM(EAX, Abs(&g_s.clip)); e.AluRI(OR, EAX, imm24); e.AluRI(AND, EAX, 0xFFFFFF);
                    e.AluRI(CMP, EAX, 0xFFFFFF); boolean(kE); WriteVi(1, 1); break;
                case 0x14: e.MovRM(EAX, Abs(&g_s.status)); e.AluRI(AND, EAX, 0xFFF); e.AluRI(CMP, EAX, imm12); boolean(kE); WriteVi(it, 1); break;
                case 0x16: e.MovRM(EAX, Abs(&g_s.status)); e.AluRI(AND, EAX, imm12); WriteVi(it, 1); break;
                case 0x17: e.MovRM(EAX, Abs(&g_s.status)); e.AluRI(OR, EAX, imm12); e.AluRI(AND, EAX, 0xFFF);
                    e.AluRI(CMP, EAX, 0xFFF); boolean(kE); WriteVi(it, 1); break;
                case 0x18: e.MovRM(EAX, Abs(&g_s.mac)); e.AluRI(AND, EAX, 0xFFFF); loadVi(ECX, is); e.AluRR(CMP, EAX, ECX);
                    boolean(kE); WriteVi(it, 1); break;
                case 0x1A: e.MovRM(EAX, Abs(&g_s.mac)); loadVi(ECX, is); e.AluRR(AND, EAX, ECX); WriteVi(it, 1); break;
                case 0x1B: e.MovRM(EAX, Abs(&g_s.mac)); loadVi(ECX, is); e.AluRR(OR, EAX, ECX); e.AluRI(AND, EAX, 0xFFFF);
                    e.AluRI(CMP, EAX, 0xFFFF); boolean(kE); WriteVi(it, 1); break;
                case 0x1C: e.MovRM(EAX, Abs(&g_s.clip)); e.AluRI(AND, EAX, 0xFFF); WriteVi(it, 1); break;
                }
                return BranchKind::None;
            }
            case 0x20: return BranchKind::Always;
            case 0x21: e.MovRI(EAX, (pc + 16) / 8); WriteVi(it, 1); return BranchKind::Always;
            case 0x24: case 0x25:
                loadVi(EAX, is); e.Shift(SHL, EAX, 3); e.AluRI(AND, EAX, kMicroBytes - 1);
                e.MovMR(Abs(&g_target), EAX);
                if (op7 == 0x25) { e.MovRI(EAX, (pc + 16) / 8); WriteVi(it, 1); }
                return BranchKind::Dynamic;
            case 0x28: case 0x29:
                loadVi(EAX, it); loadVi(ECX, is); e.AluRR(CMP, EAX, ECX);
                e.SetccM(op7 == 0x28 ? kE : kNE, Abs(&g_taken));
                return BranchKind::Cond;
            case 0x2C: case 0x2D: case 0x2E: case 0x2F: {
                static const Cond kConds[4] = {kL, kG, kLE, kGE};
                e.Movsx16(EAX, Abs(&g_s.vi[is]));
                e.TestRR(EAX, EAX);
                e.SetccM(kConds[op7 - 0x2C], Abs(&g_taken));
                return BranchKind::Cond;
            }
            }
            Fatal("lower em linha inesperado", w);
        }
        const uint32_t op = w & 0x3F;
        if (op < 0x3C) {
            const uint32_t id = (w >> 6) & 15;
            loadVi(EAX, is);
            switch (op) {
            case 0x30: e.AluRM(ADD, EAX, Abs(&g_s.vi[it])); break;  // soma de 32 bits: só os 16 de baixo contam
            case 0x31: loadVi(ECX, it); e.AluRR(SUB, EAX, ECX); break;
            case 0x32: e.AluRI(ADD, EAX, uint32_t(Imm5(w))); WriteVi(it, 1); return BranchKind::None;
            case 0x34: loadVi(ECX, it); e.AluRR(AND, EAX, ECX); break;
            case 0x35: loadVi(ECX, it); e.AluRR(OR, EAX, ECX); break;
            }
            WriteVi(id, 1);
            return BranchKind::None;
        }
        const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (op & 3);
        const uint32_t ft = Ft(w), fs = Fs(w);
        switch (idx) {
        case 0x30:  // move
            if (!ft || !dest) return BranchKind::None;
            e.MovupsXM(6, Abs(&g_s.vf[fs][0]));
            DestWrite(dest, g_s.vf[ft]);
            for (int f = 0; f < 4; f++)
                if (Has(dest, f)) clean[ft][f] = clean[fs][f];
            VfLowerReady(ft, dest);
            return BranchKind::None;
        case 0x31: {  // mr32: lê os quatro antes de escrever (ft pode ser fs)
            if (!ft || !dest) return BranchKind::None;
            e.MovupsXM(6, Abs(&g_s.vf[fs][0]));
            e.Pshufd(6, 6, 0x39);
            DestWrite(dest, g_s.vf[ft]);
            {
                bool rotated[4];
                for (int f = 0; f < 4; f++) rotated[f] = clean[fs][(f + 1) & 3];
                for (int f = 0; f < 4; f++)
                    if (Has(dest, f)) clean[ft][f] = rotated[f];
            }
            VfLowerReady(ft, dest);
            return BranchKind::None;
        }
        case 0x34:  // lqi
            if (ft && dest) { loadVi(EAX, is); QwordAddress(EAX); LoadQ(ft, dest); }
            loadVi(EAX, is); e.AluRI(ADD, EAX, 1); WriteVi(is, 1);
            return BranchKind::None;
        case 0x35:  // sqi
            if (dest) { loadVi(EAX, it); QwordAddress(EAX); StoreQ(fs, dest); }
            loadVi(EAX, it); e.AluRI(ADD, EAX, 1); WriteVi(it, 1);
            return BranchKind::None;
        case 0x36:  // lqd
            if (ft && dest) { loadVi(EAX, is); e.AluRI(SUB, EAX, 1); QwordAddress(EAX); LoadQ(ft, dest); }
            loadVi(EAX, is); e.AluRI(SUB, EAX, 1); WriteVi(is, 1);
            return BranchKind::None;
        case 0x37:  // sqd
            if (dest) { loadVi(EAX, it); e.AluRI(SUB, EAX, 1); QwordAddress(EAX); StoreQ(fs, dest); }
            loadVi(EAX, it); e.AluRI(SUB, EAX, 1); WriteVi(it, 1);
            return BranchKind::None;
        case 0x3C:  // mtir
            e.MovRM(EAX, Abs(&g_s.vf[fs][Fsf(w)]));
            WriteVi(it, 1);
            return BranchKind::None;
        case 0x3D:  // mfir
            if (!ft || !dest) return BranchKind::None;
            e.Movsx16(ECX, Abs(&g_s.vi[is]));
            for (int f = 0; f < 4; f++)
                if (Has(dest, f)) e.MovMR(Abs(&g_s.vf[ft][f]), ECX);
            SetClean(ft, dest, false);
            VfLowerReady(ft, dest);
            return BranchKind::None;
        case 0x3B: case 0x7B: return BranchKind::None;
        case 0x38: {  // div: Q = fs.fsf / ft.ftf, pronto em 7 ciclos (como ExecLower)
            const uint32_t fs = Fs(w), ftr = Ft(w), fsf = Fsf(w), ftf = Ftf(w);
            e.MovRM(EAX, Abs(&g_s.vf[fs][fsf]));
            if (!clean[fs][fsf]) FixIn();
            e.MovRR(EDX, EAX);                      // edx = s (formato do PS2 corrigido)
            e.MovRM(EAX, Abs(&g_s.vf[ftr][ftf]));
            if (!clean[ftr][ftf]) FixIn();          // eax = t
            e.TestRI(EAX, 0x7FFFFFFFu);
            const size_t byZero = e.Jcc32(kE);
            e.MovdXR(1, EAX);
            e.MovdXR(0, EDX);
            e.Cvtss2sd(0, 0);
            e.Cvtss2sd(1, 1);
            e.Divsd(0, 1);
            Out(0, 0, false);                       // eax = OutF(s / t)
            e.MovMR(Abs(&g_qPending), EAX);
            e.MovMI(Abs(&g_qStatus), 0);
            const size_t done = e.Jmp32();
            e.Bind32(byZero);                       // t == 0: ±maior finito; I (0/0) ou D
            e.AluRR(XOR, EAX, EDX);
            e.AluRI(AND, EAX, 0x80000000u);
            e.AluRI(OR, EAX, 0x7F7FFFFFu);
            e.MovMR(Abs(&g_qPending), EAX);
            e.MovMI(Abs(&g_qStatus), 0x20);
            e.TestRI(EDX, 0x7FFFFFFFu);
            const size_t notZero = e.Jcc8(kNE);
            e.MovMI(Abs(&g_qStatus), 0x10);
            e.Bind8(notZero);
            e.Bind32(done);
            NowPlus(7);
            StoreReady(&g_qReady);
            return BranchKind::None;
        }
        case 0x68: e.MovRM(EAX, Abs(&g_top)); WriteVi(it, 1); return BranchKind::None;
        case 0x69: e.MovRM(EAX, Abs(&g_itop)); WriteVi(it, 1); return BranchKind::None;
        }
        Fatal("lower especial em linha inesperado", w);
    }

    // Lower pelo interpretador: o que ele pode escrever fica marcado como recém-escrito (as próximas
    // leituras conferem o pipeline).
    void LowerByCall(uint32_t w, uint32_t pc)
    {
        g_es.lowerCalls++;
        Materialize();
        e.PushI(pc);
        e.PushI(w);
        e.Call(reinterpret_cast<const void*>(&LowerCall));
        e.AddEsp(8);
        // DIV/SQRT/RSQRT (Q pendente), XGKICK e EFU (P pendente) não escrevem VF nem VI.
        if (w >> 25 == 0x40 && (w & 0x3C) == 0x3C) {
            const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (w & 3);
            if ((idx >= 0x38 && idx <= 0x3A) || idx == 0x6C || (idx >= 0x70 && idx <= 0x7E && idx != 0x7B)) return;
        }
        WrittenVf(Ft(w), 0xF);
        SetClean(Ft(w), 0xF, false);
        Written(vi[(w >> 11) & 15], 4);
        Written(vi[(w >> 16) & 15], 4);
        Written(vi[(w >> 6) & 15], 4);
        Written(vi[1], 4);
    }
};

void ResetAll()
{
    g_blocks.clear();
    std::memset(g_at, 0, sizeof g_at);
    for (auto& c : g_cover) c.clear();
    for (auto& d : g_dormant) d.clear();
    std::memset(g_noCompile, 0, sizeof g_noCompile);
    for (UpperInfo* u : g_infos) delete u;
    g_infos.clear();
    g_codeUsed = 0;
}

bool Init()
{
    if (g_code) return true;
    g_code = static_cast<uint8_t*>(VirtualAlloc(nullptr, kCodeBytes, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_code) { std::fprintf(stderr, "[vu1 jit] sem memória executável\n"); return false; }
    std::memcpy(g_shadow, g_micro, kMicroBytes);
    return true;
}

// O MPG mudou a memória: invalida os blocos que incluem pares diferentes do que foi compilado.
void CheckShadow()
{
    g_checkShadow = false;
    bool changed = false;
    for (uint32_t p = 0; p < kPairs; p++) {
        if (std::memcmp(g_shadow + p * 8, g_micro + p * 8, 8) == 0) continue;
        changed = true;
        for (int32_t b : g_cover[p]) {
            const uint32_t s = g_blocks[size_t(b)].start / 8;
            if (g_at[s] == b + 1) {
                g_at[s] = 0;
                g_dormant[s].push_back(b);
            }
        }
        g_cover[p].clear();
        std::memcpy(g_shadow + p * 8, g_micro + p * 8, 8);
    }
    if (changed) std::memset(g_noCompile, 0, sizeof g_noCompile);
}

bool SameWords(const Block& b)
{
    for (uint32_t n = 0; n < b.pairs; n++)
        if (std::memcmp(g_micro + ((b.start + n * 8) & (kMicroBytes - 1)), b.words.data() + n * 8, 8) != 0) return false;
    return true;
}

void Register(int32_t index)
{
    const Block& b = g_blocks[size_t(index)];
    g_at[b.start / 8] = index + 1;
    for (uint32_t n = 0; n < b.pairs; n++) {
        auto& cover = g_cover[((b.start + n * 8) & (kMicroBytes - 1)) / 8];
        if (std::find(cover.begin(), cover.end(), index) == cover.end()) cover.push_back(index);
    }
}

// Um bloco dormente com o mesmo conteúdo volta a valer.
const Block* Revive(uint32_t start)
{
    auto& list = g_dormant[start / 8];
    for (size_t n = 0; n < list.size(); n++) {
        const int32_t index = list[n];
        const Block& b = g_blocks[size_t(index)];
        if (b.macMode != g_macUsed || !SameWords(b)) continue;
        list.erase(list.begin() + ptrdiff_t(n));
        Register(index);
        g_revived++;
        return &g_blocks[size_t(index)];
    }
    return nullptr;
}

const Block* Compile(uint32_t start)
{
    struct PairInfo { uint32_t pc, lower, upper; bool iBit, eBit; };
    PairInfo pairs[kMaxBlockPairs + 2];
    unsigned count = 0;
    int branchAt = -1, endAt = -1;
    enum class End { Sequential, Branch, Finished } end = End::Sequential;
    // Desvios condicionais no meio do bloco viram saídas laterais: depois do slot de atraso, se o
    // desvio foi tomado o bloco sai para o destino; senão segue em linha reta com o que já sabe
    // (campos prontos, formato limpo). sideExit[n]: o par n é o slot de atraso de um desvio desses.
    bool sideExit[kMaxBlockPairs + 2] = {};
    static const bool noSideExits = std::getenv("SLY_VU1_JIT_NO_SIDE_EXITS") != nullptr;
    uint32_t pc = start;
    for (;;) {
        PairInfo& p = pairs[count++];
        p.pc = pc;
        std::memcpy(&p.lower, g_micro + pc, 4);
        std::memcpy(&p.upper, g_micro + pc + 4, 4);
        p.iBit = (p.upper >> 31) & 1;
        p.eBit = (p.upper >> 30) & 1;
        const bool branch = !p.iBit && IsBranch(p.lower);
        if (branchAt >= 0) {  // slot de atraso
            if (branch || p.eBit) return nullptr;
            const uint32_t op7 = pairs[branchAt].lower >> 25;
            const bool conditional = op7 == 0x28 || op7 == 0x29 || (op7 >= 0x2C && op7 <= 0x2F);
            if (conditional && !noSideExits && count + 1 < kMaxBlockPairs) {
                sideExit[count - 1] = true;
                branchAt = -1;
                pc = (pc + 8) & (kMicroBytes - 1);
                continue;
            }
            end = End::Branch;
            break;
        }
        if (endAt >= 0) {  // o par depois do E
            if (branch) return nullptr;
            end = End::Finished;
            break;
        }
        if (branch && p.eBit) return nullptr;
        if (branch) branchAt = int(count - 1);
        if (p.eBit) endAt = int(count - 1);
        pc = (pc + 8) & (kMicroBytes - 1);
        if (count >= kMaxBlockPairs && branchAt < 0 && endAt < 0) break;
    }

    if (g_codeUsed + (2u << 20) > kCodeBytes) ResetAll();  // um bloco cabe com folga em 2 MB
    Emitter e(g_code + g_codeUsed, kCodeBytes - g_codeUsed);
    Compiler c(e);
    g_es = EmitStats{};
    e.Push(EBX); e.Push(ESI); e.Push(EDI);

    // Quem empurra flags e quem as lê (Sync) em cada par. Uma entrada da fila de flags é morta se a
    // próxima entrada (par q) fica visível antes de qualquer leitura: nenhum leitor em (p, q+4) e o bloco
    // continua até q+4 (cada par leva >= 1 ciclo; a entrada fica pronta 4 ciclos depois). No fim do
    // programa a última sincronização é no relógio do último par.
    bool pushes[kMaxBlockPairs + 2] = {}, readers[kMaxBlockPairs + 2] = {}, deadPush[kMaxBlockPairs + 2] = {};
    for (unsigned n = 0; n < count; n++) {
        const PairInfo& p = pairs[n];
        const Decoded d = CrossAsArith(Decode(p.pc, p.lower, p.upper));
        const UpperInfo& u = d.info;
        bool touches = false;
        const bool inl = p.iBit || LowerInline(p.lower, &touches);
        // Mesmo critério do Sync emitido (needSync): as leituras de flags em linha também leem.
        // Com o Sync em linha (g_noQWaitInline desligado), Q e espera do Q não leem flags.
        readers[n] = sideExit[n] || !inl || (!p.iBit && ReadsFlags(p.lower) && !ReadsClipOnly(p.lower)) || d.waitP ||
                     (g_noQWaitInline && ((u.kind == UpperInfo::Arith && u.src == Src::Q) || d.waitQ));
        if (u.kind == UpperInfo::Arith) pushes[n] = g_macUsed && u.op != ArithOp::Max && u.op != ArithOp::Min;
        else pushes[n] = u.kind == UpperInfo::Clip || ((u.kind == UpperInfo::Opmula || u.kind == UpperInfo::Opmsub) && g_macUsed);
    }
    {
        const unsigned limit = end == End::Finished ? count - 1 : count;
        for (unsigned n = 0; n < count; n++) {
            if (!pushes[n]) continue;
            const UpperInfo u = CrossAsArith(Decode(pairs[n].pc, pairs[n].lower, pairs[n].upper)).info;
            if (u.kind != UpperInfo::Arith) continue;  // só as geradas em linha
            unsigned q = n + 1;
            while (q < count && !pushes[q]) q++;
            if (q >= count || q + 4 > limit) continue;
            bool read = sideExit[n];  // sai logo depois deste par
            for (unsigned r = n + 1; r < q + 4 && r < count; r++) read = read || readers[r];
            deadPush[n] = !read;
        }
    }

    c.uses.resize(count + 1);
    for (unsigned n = 0; n < count; n++) {
        const Decoded d = CrossAsArith(Decode(pairs[n].pc, pairs[n].lower, pairs[n].upper));
        Compiler::PairUse& u = c.uses[n];
        bool touches = false;
        u.nvf = d.nvf;
        u.nvi = d.nvi;
        std::memcpy(u.vfReg, d.vfReg, sizeof u.vfReg);
        std::memcpy(u.vfMask, d.vfMask, sizeof u.vfMask);
        std::memcpy(u.vi, d.vi, sizeof u.vi);
        // Saída lateral, ou chamada ao interpretador (por segurança: ele poderia ler os tempos).
        u.leaves = sideExit[n] || !(pairs[n].iBit || LowerInline(pairs[n].lower, &touches));
    }

    Compiler::BranchKind branchKind = Compiler::BranchKind::None;
    uint32_t branchTarget = 0;
    uint32_t exitTarget[kMaxBlockPairs + 2] = {};  // destino da saída lateral, no par do slot de atraso
    std::vector<size_t> pairOffset(count + 1);
    for (unsigned n = 0; n < count; n++) {
        const PairInfo& p = pairs[n];
        c.j = int(n);
        pairOffset[n] = e.Size();
        if (FILE* map = JitMap())
            std::fprintf(map, "%08X %04X %08X %08X\n", unsigned(reinterpret_cast<uintptr_t>(g_code + g_codeUsed + e.Size())),
                         p.pc, p.lower, p.upper);
        const Decoded d = CrossAsArith(Decode(p.pc, p.lower, p.upper));
        const UpperInfo& u = d.info;
        bool lowerTouchesVf = false;
        const bool lowerInline = p.iBit || LowerInline(p.lower, &lowerTouchesVf);
        if (p.iBit) lowerTouchesVf = false;

        // Esperas e sincronização (antes das duas metades, como no interpretador).
        size_t mark = e.Size();
        c.Waits(d);
        const bool needSync = !lowerInline || (!p.iBit && ReadsFlags(p.lower)) || (u.kind == UpperInfo::Arith && u.src == Src::Q);
        const bool flagRead = !p.iBit && ReadsFlags(p.lower);
        const bool qSrc = u.kind == UpperInfo::Arith && u.src == Src::Q;
        if (lowerInline && !d.waitP && !g_noQWaitInline) {
            // Só o necessário do Sync: Q (esperado ou já pronto) e, para quem lê flags, as visíveis.
            if (d.waitQ) c.QCommit(true);
            else if (qSrc || flagRead) c.QCommit(false);
            if (flagRead) c.FlagsVisible();
        } else if (needSync || d.waitQ || d.waitP) {
            c.Materialize();
            e.PushI((d.waitQ ? 1u : 0u) | (d.waitP ? 2u : 0u));
            g_es.syncs++;
            e.Call(reinterpret_cast<const void*>(&Sync));
            e.AddEsp(4);
        }

        g_es.bWait += e.Size() - mark;
        Section(g_code + g_codeUsed, mark, e.Size(), 'W');
        mark = e.Size();
        // Upper.
        bool arithTemp = false, arithFlags = false;
        if (u.kind == UpperInfo::Arith) {
            arithFlags = g_macUsed && u.op != ArithOp::Max && u.op != ArithOp::Min;
            // Produto vetorial com fd = fs ou ft: o caminho campo a campo leria campos já escritos.
            const bool direct = u.toAcc || (!lowerTouchesVf && !(u.src == Src::Bc && d.fd == d.ft) &&
                                            !(u.cross && (d.fd == d.fs || d.fd == d.ft)));
            uint32_t* dst[4] = {};
            for (int f = 0; f < 4; f++) {
                if (!Has(d.dest, f)) continue;
                if (!direct) dst[f] = &g_tmp[f];
                else if (u.toAcc) dst[f] = &g_s.acc[f];
                else if (d.fd) dst[f] = &g_s.vf[d.fd][f];
            }
            uint32_t* dstBase = !direct ? g_tmp : u.toAcc ? g_s.acc : d.fd ? g_s.vf[d.fd] : nullptr;
            if (g_vecArith) c.ArithVec(d, arithFlags, dstBase, dst);
            else {
                c.Arith(d, arithFlags, dst);
                if (arithFlags) c.StatusOfMac();
            }
            arithTemp = !direct;
            if (direct && !u.toAcc && d.fd) c.UpperReady(d);
        } else if (u.kind == UpperInfo::Clip && !g_noClipInline) {
            c.ClipCompute(d);
        } else if ((u.kind == UpperInfo::Itof || u.kind == UpperInfo::Ftoi) && !g_noConvInline) {
            c.ConvVec(p.upper, u);
        } else if (u.kind != UpperInfo::None) {
            UpperInfo* info = new UpperInfo(u);
            g_infos.push_back(info);
            e.PushI(uint32_t(reinterpret_cast<uintptr_t>(info)));
            e.PushI(p.upper);
            g_es.upperCalls++;
            e.Call(reinterpret_cast<const void*>(&UpperOther));
            e.AddEsp(8);
        }

        g_es.bUpper += e.Size() - mark;
        Section(g_code + g_codeUsed, mark, e.Size(), 'U');
        mark = e.Size();
        // Lower.
        if (!p.iBit) {
            if (lowerInline) {
                uint32_t target = 0;
                const auto kind = c.Lower(p.lower, p.pc, &target);
                if (kind != Compiler::BranchKind::None && int(n) == branchAt) { branchKind = kind; branchTarget = target; }
                if (n + 1 < count && sideExit[n + 1]) {
                    if (kind != Compiler::BranchKind::Cond) Fatal("saída lateral sem desvio condicional", p.lower);
                    exitTarget[n + 1] = target;
                }
            } else {
                c.LowerByCall(p.lower, p.pc);
            }
        }

        g_es.bLower += e.Size() - mark;
        Section(g_code + g_codeUsed, mark, e.Size(), 'L');
        mark = e.Size();
        // Commit do upper.
        if (u.kind == UpperInfo::Arith) {
            if (arithTemp && d.fd) {
                e.MovupsXM(6, Abs(g_tmp));
                c.DestWrite(d.dest, g_s.vf[d.fd]);
                c.UpperReady(d);
            }
            if (u.toAcc) {
                for (int f = 0; f < 4; f++)
                    if (Has(d.dest, f)) c.accClean[f] = true;
            } else {
                c.SetClean(d.fd, d.dest, true);
            }
            if (arithFlags) c.FlagsPush(!deadPush[n]);  // ebx (mac) é preservado pelas chamadas ao interpretador
        } else if (u.kind == UpperInfo::Clip && !g_noClipInline) {
            c.ClipCommit();
        } else if ((u.kind == UpperInfo::Itof || u.kind == UpperInfo::Ftoi) && !g_noConvInline) {
            c.ConvCommit(p.upper, u);
        } else if (u.kind != UpperInfo::None) {
            c.Materialize();
            e.Call(reinterpret_cast<const void*>(&CommitOther));
            // O que o upper pode ter escrito (Fd ou Ft) fica marcado.
            c.WrittenVf(d.fd, 0xF);
            c.WrittenVf(d.ft, 0xF);
            c.SetClean(d.fd, 0xF, false);
            c.SetClean(d.ft, 0xF, false);
            for (bool& a : c.accClean) a = false;
        }
        g_es.bCommit += e.Size() - mark;
        Section(g_code + g_codeUsed, mark, e.Size(), 'C');
        if (p.iBit) e.MovMI(Abs(&g_s.i), p.lower);
        c.k++;
        if (sideExit[n]) {
            // Desvio tomado: relógio em dia (sem mudar c.k do caminho que segue), pc = destino, sai.
            e.MovRM(EAX, Abs(&g_taken));
            e.AluRI(AND, EAX, 0xFF);
            const size_t stay = e.Jcc32(kE);
            if (c.k) {
                e.AluMI(ADD, Abs(&g_now), uint32_t(c.k));
                e.AluMI(ADC, Abs(reinterpret_cast<uint8_t*>(&g_now) + 4), 0);
            }
            e.MovMI(Abs(&g_s.pc), exitTarget[n]);
            e.MovRI(EAX, 0);
            e.Pop(EDI); e.Pop(ESI); e.Pop(EBX);
            e.Ret();
            e.Bind32(stay);
        }
    }

    // Fim do bloco: próximo pc em g_s.pc; eax = 1 se o programa terminou.
    c.Materialize();
    const uint32_t lastPc = pairs[count - 1].pc;
    switch (end) {
    case End::Sequential:
    case End::Finished:
        e.MovMI(Abs(&g_s.pc), lastPc + 8);
        break;
    case End::Branch:
        if (branchKind == Compiler::BranchKind::Always) {
            e.MovMI(Abs(&g_s.pc), branchTarget);
        } else if (branchKind == Compiler::BranchKind::Dynamic) {
            e.MovRM(EAX, Abs(&g_target));
            e.MovMR(Abs(&g_s.pc), EAX);
        } else {
            e.MovMI(Abs(&g_s.pc), lastPc + 8);
            e.MovRM(EAX, Abs(&g_taken));
            e.AluRI(AND, EAX, 0xFF);
            const size_t skip = e.Jcc8(kE);
            e.MovMI(Abs(&g_s.pc), branchTarget);
            e.Bind8(skip);
        }
        break;
    }
    e.MovRI(EAX, end == End::Finished ? 1 : 0);
    e.Pop(EDI); e.Pop(ESI); e.Pop(EBX);
    e.Ret();
    const size_t hotBytes = e.Size(), coldCount = c.cold.size();
    c.EmitCold();
    Section(g_code + g_codeUsed, hotBytes, e.Size(), 'F');
    if (e.Overflow()) Fatal("bloco recompilado grande demais", start);
    // Diagnóstico: SLY_JIT_DUMP_PC=<pc hex> grava em SLY_JIT_DUMP os bytes gerados para esse par (uma vez).
    if (const char* want = std::getenv("SLY_JIT_DUMP_PC")) {
        static bool done = false;
        const uint32_t pc = uint32_t(std::strtoul(want, nullptr, 16));
        for (unsigned n = 0; n < count && !done; n++) {
            if (pairs[n].pc != pc) continue;
            const size_t end = n + 1 < count ? pairOffset[n + 1] : e.Size();
            if (FILE* f = std::fopen(std::getenv("SLY_JIT_DUMP"), "w")) {
                for (size_t i = pairOffset[n]; i < end; i++) std::fprintf(f, "0x%02X%c", g_code[g_codeUsed + i], (i - pairOffset[n]) % 16 == 15 ? '\n' : ' ');
                std::fclose(f);
            }
            done = true;
        }
    }

    if (JitStatsRange(start))
        std::fprintf(stderr, "[jit stats] bloco 0x%04X: %u pares, %zu bytes (quentes %zu) | esperas %d, flags %d vivas %d mortas, "
                     "correções %d, interpretador %d lower %d upper, Sync %d, frios %zu | bytes: esperas %zu, upper %zu, lower %zu, commit %zu\n",
                     start, count, e.Size(), hotBytes, g_es.waits, g_es.pushLive, g_es.pushDead, g_es.fixes, g_es.lowerCalls,
                     g_es.upperCalls, g_es.syncs, coldCount, g_es.bWait, g_es.bUpper, g_es.bLower, g_es.bCommit);
    Block b{g_code + g_codeUsed, start, count, g_macUsed, {}};
    b.words.resize(size_t(count) * 8);
    for (unsigned n = 0; n < count; n++) std::memcpy(b.words.data() + n * 8, g_micro + pairs[n].pc, 8);
    g_codeUsed += (e.Size() + 15) & ~size_t(15);
    g_blocks.push_back(std::move(b));
    const int32_t index = int32_t(g_blocks.size() - 1);
    Register(index);
    g_compiled++;
    return &g_blocks.back();
}

}  // namespace jit
