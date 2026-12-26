// SlyCooperDefinitive — interpretador da VU1 (src/port/include/port_vu1.h).
//
// Executa o microcódigo que o jogo carrega pelo VIF1 (MPG). As codificações são as da tabela do
// assembler do decomp (third_party/sly1-decomp/tools/vu.py: UPPER, UPPER_SPECIAL, LOWER,
// LOWER_ALU, LOWER_SPECIAL), validadas lá contra cada par do microcódigo original.
//
// Tempo: cada par leva um ciclo; antes de executar, o par espera os campos de VF que lê e que
// ainda estão no pipeline (escritos pelo FMAC ou por LQ/MOVE/MFIR há menos de 4 ciclos), as
// cargas de VI (4 ciclos), o Q ocupado (DIV/SQRT/RSQRT/WAITQ) e o P ocupado (EFU/WAITP). O Q e o P
// lidos sem esperar são os valores já prontos. As flags MAC/status/clip ficam visíveis 4 ciclos
// depois de quem as define. Dentro de um par as duas metades leem o estado de antes do par.
//
// Aritmética do PS2: sem infinito nem NaN. Entradas com expoente 255 viram o maior finito, e
// subnormais viram zero; resultados que estouram saturam no maior finito (flag O) e os que
// ficam subnormais viram zero (flag U). O arredondamento do PS2 (truncamento) não é reproduzido.
#include "port_vu1.h"
#include "port_io.h"
#include "port_gs_thread.h"
#include "port_host.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <x86intrin.h>

#include "port_gs.h"
#include "x86_emit.h"

namespace {

constexpr uint32_t kDataBytes = 0x4000;
constexpr uint32_t kMicroBytes = 0x4000;
constexpr uint32_t kMaxPairsPerRun = 1u << 24;  // proteção contra laço infinito

// A memória de dados é a mesma que o EE vê em 0x1100C000 (io.cpp): o jogo lê dela a luz calculada
// pela VU1 (CaptureStaticLighting).
uint8_t (&g_data)[kDataBytes] = g_portVu1Data;
uint8_t g_micro[kMicroBytes];
alignas(64) PortVu1State g_s;  // os VF inteiros em 16 bytes alinhados
PortVu1Stats g_stats;

uint64_t g_now = 0;               // ciclo atual

// Tempo medido no contador do processador: são ~30 mil leituras por quadro, e o relógio do sistema pesava.
uint64_t g_runTicks = 0, g_kickTicks = 0;
const uint64_t g_tickStart = __rdtsc();
const std::chrono::steady_clock::time_point g_clockStart = std::chrono::steady_clock::now();
double SecondsPerTick()
{
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_clockStart).count();
    return s / double(std::max<uint64_t>(__rdtsc() - g_tickStart, 1));
}
uint64_t g_vfReady[32][4];        // ciclo em que cada campo pode ser lido
uint64_t g_vfReadyMax[32];        // limite superior dos quatro (atalho: nada pendente no registrador)
uint64_t g_viReady[16];
uint32_t g_qPending = 0;
uint64_t g_qReady = 0;            // 0: nada pendente
uint32_t g_qStatus = 0;           // bits I/D do DIV pendente
uint32_t g_pPending = 0;
uint64_t g_pReady = 0;
uint32_t g_top = 0, g_itop = 0;

// Flags no pipeline: o valor mais novo (para CLIP encadear e para o status pegajoso) e as últimas
// escritas, cada uma visível a partir de um ciclo. Vale a mais nova que já ficou pronta: cada par leva pelo
// menos 1 ciclo e a flag 4, então no máximo 4 ainda não estão, e não é preciso contar nem retirar nada.
uint32_t g_pipeMac = 0, g_pipeStatus = 0, g_pipeClip = 0;
struct FlagEntry { uint32_t ready, mac, status, clip; };  // ready: 32 bits baixos do relógio
constexpr unsigned kFlagQueue = 16;
FlagEntry g_flagQueue[kFlagQueue];
uint32_t g_flagAt = 0;  // a mais nova, em bytes (o código gerado usa direto)
bool FlagReady(const FlagEntry& e);

// Caminho rápido (padrão). SLY_VU1=ref usa só o caminho original; SLY_VU1_VERIFY=1 roda cada
// programa nos dois a partir do mesmo estado e compara o estado final e os pacotes do XGKICK.
bool g_fast = true;
// As flags MAC/status só são calculadas se alguma instrução da memória de microprograma as lê
// (FSEQ/FSAND/FSOR/FMEQ/FMAND/FMOR). A memória é varrida de novo depois de cada MPG.
bool g_microDirty = true;
bool g_macUsed = true;

[[noreturn]] void Fatal(const char* what, uint32_t value)
{
    std::fprintf(stderr, "[vu1] %s (0x%X) em pc=0x%X\n", what, value, g_s.pc);
    std::fflush(stderr);
    PortExit(70);
}

// ---------------------------------------------------------------------------------------------
// Flutuante do PS2

float InF(uint32_t b)
{
    const uint32_t e = b & 0x7F800000u;
    if (e == 0) b &= 0x80000000u;
    else if (e == 0x7F800000u) b = (b & 0x80000000u) | 0x7F7FFFFFu;
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

// MADD/MSUB: acc ± a*b. Com FMA o resultado sai com um arredondamento só, como no código gerado
// (vfmadd231ps); em double e depois float os dois só diferem em empates raríssimos. Fora da faixa normal
// (zero, subnormal, estouro) vale o double, que decide as flags.
const bool g_fma = __builtin_cpu_supports("fma") && std::getenv("SLY_VU1_NO_FMA") == nullptr;
__attribute__((target("fma"), noinline)) float Fma(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
double FusedMadd(double acc, double a, double b)
{
    const double v = acc + a * b;
    if (!g_fma) return v;
    const float f = Fma(float(a), float(b), float(acc));
    const float m = std::fabs(f);
    return m >= 1.17549435e-38f && m < 1.70141183e38f ? double(f) : v;
}

struct FieldFlags { bool z, s, u, o; };

uint32_t OutF(double v, FieldFlags& fl)
{
    float f = static_cast<float>(v);
    uint32_t b;
    std::memcpy(&b, &f, 4);
    fl = {};
    const uint32_t e = b & 0x7F800000u;
    if (e == 0x7F800000u || std::fabs(v) > 3.4028234663852886e38) {
        b = (b & 0x80000000u) | 0x7F7FFFFFu;
        if (v < 0) b |= 0x80000000u;
        fl.o = true;
    } else if (e == 0) {
        if ((b & 0x7FFFFFu) != 0 || v != 0.0) fl.u = true;
        b &= 0x80000000u;
    }
    fl.s = (b & 0x80000000u) != 0;
    fl.z = (b & 0x7FFFFFFFu) == 0;
    return b;
}

uint32_t OutF(double v)
{
    FieldFlags fl;
    return OutF(v, fl);
}

// ---------------------------------------------------------------------------------------------
// Flags

bool FlagReady(const FlagEntry& e) { return int32_t(e.ready - uint32_t(g_now)) <= 0; }

void PushFlags(uint64_t ready)
{
    g_flagAt = (g_flagAt + sizeof(FlagEntry)) % sizeof g_flagQueue;
    g_flagQueue[g_flagAt / sizeof(FlagEntry)] = {uint32_t(ready), g_pipeMac, g_pipeStatus, g_pipeClip};
}

void UpdateVisibleFlags()
{
    for (unsigned k = 0; k < kFlagQueue; k++) {
        const FlagEntry& e = g_flagQueue[(g_flagAt / sizeof(FlagEntry) - k) % kFlagQueue];
        if (!FlagReady(e)) continue;
        g_s.mac = e.mac; g_s.status = e.status; g_s.clip = e.clip;
        return;
    }
}

void CommitQ()
{
    if (g_qReady && g_now >= g_qReady) {
        g_s.q = g_qPending;
        g_qReady = 0;
        // I (bit 4) e D (bit 5) e os pegajosos (10, 11) entram no status quando o Q fica pronto.
        const uint32_t sticky = g_qStatus << 6;
        g_pipeStatus = (g_pipeStatus & ~0x30u) | g_qStatus | sticky;
        g_s.status = (g_s.status & ~0x30u) | g_qStatus | sticky;
        for (FlagEntry& e : g_flagQueue) e.status = (e.status & ~0x30u) | g_qStatus | sticky;
    }
}

void CommitP()
{
    if (g_pReady && g_now >= g_pReady) {
        g_s.p = g_pPending;
        g_pReady = 0;
    }
}

// ---------------------------------------------------------------------------------------------
// Decodificação

constexpr int kX = 8, kY = 4, kZ = 2, kW = 1;  // bits de dest
inline bool Has(uint32_t dest, int field) { return (dest >> (3 - field)) & 1; }
inline uint32_t Dest(uint32_t w) { return (w >> 21) & 0xF; }
inline uint32_t Ft(uint32_t w) { return (w >> 16) & 0x1F; }
inline uint32_t Fs(uint32_t w) { return (w >> 11) & 0x1F; }
inline uint32_t Fd(uint32_t w) { return (w >> 6) & 0x1F; }
inline uint32_t Fsf(uint32_t w) { return (w >> 21) & 3; }
inline uint32_t Ftf(uint32_t w) { return (w >> 23) & 3; }
inline int32_t Imm11(uint32_t w) { return int32_t(w << 21) >> 21; }
inline int32_t Imm5(uint32_t w) { return int32_t(w << 21) >> 27; }
inline uint32_t Imm15(uint32_t w) { return ((w >> 10) & 0x7800) | (w & 0x7FF); }
inline uint32_t Imm12(uint32_t w) { return ((w >> 10) & 0x800) | (w & 0x7FF); }
inline uint32_t Imm24(uint32_t w) { return w & 0xFFFFFF; }
inline uint32_t FieldMask(uint32_t f) { return 8u >> f; }

// Upper: forma geral das operações do FMAC.
enum class ArithOp { Add, Sub, Mul, Madd, Msub, Max, Min };
enum class Src { Reg, Bc, Q, I };

struct UpperInfo {
    enum Kind { None, Arith, Opmula, Opmsub, Itof, Ftoi, Abs, Clip } kind = None;
    ArithOp op = ArithOp::Add;
    Src src = Src::Reg;
    int bc = 0;
    bool toAcc = false;
    int shift = 0;  // itof/ftoi
    bool cross = false;  // só no JIT: OPMULA/OPMSUB como Mul/Msub com fs.yzx e ft.zxy
};

UpperInfo DecodeUpper(uint32_t w)
{
    UpperInfo u;
    const uint32_t op = w & 0x3F;
    static const ArithOp kBcOps[7] = {ArithOp::Add, ArithOp::Sub, ArithOp::Madd, ArithOp::Msub, ArithOp::Max, ArithOp::Min, ArithOp::Mul};
    static const int kShift[4] = {0, 4, 12, 15};
    if (op < 0x1C) {
        u.kind = UpperInfo::Arith; u.op = kBcOps[op >> 2]; u.src = Src::Bc; u.bc = op & 3;
        return u;
    }
    if (op < 0x30) {
        u.kind = UpperInfo::Arith;
        switch (op) {
        case 0x1C: u.op = ArithOp::Mul; u.src = Src::Q; break;
        case 0x1D: u.op = ArithOp::Max; u.src = Src::I; break;
        case 0x1E: u.op = ArithOp::Mul; u.src = Src::I; break;
        case 0x1F: u.op = ArithOp::Min; u.src = Src::I; break;
        case 0x20: u.op = ArithOp::Add; u.src = Src::Q; break;
        case 0x21: u.op = ArithOp::Madd; u.src = Src::Q; break;
        case 0x22: u.op = ArithOp::Add; u.src = Src::I; break;
        case 0x23: u.op = ArithOp::Madd; u.src = Src::I; break;
        case 0x24: u.op = ArithOp::Sub; u.src = Src::Q; break;
        case 0x25: u.op = ArithOp::Msub; u.src = Src::Q; break;
        case 0x26: u.op = ArithOp::Sub; u.src = Src::I; break;
        case 0x27: u.op = ArithOp::Msub; u.src = Src::I; break;
        case 0x28: u.op = ArithOp::Add; break;
        case 0x29: u.op = ArithOp::Madd; break;
        case 0x2A: u.op = ArithOp::Mul; break;
        case 0x2B: u.op = ArithOp::Max; break;
        case 0x2C: u.op = ArithOp::Sub; break;
        case 0x2D: u.op = ArithOp::Msub; break;
        case 0x2E: u.kind = UpperInfo::Opmsub; break;
        case 0x2F: u.op = ArithOp::Min; break;
        }
        return u;
    }
    if (op < 0x3C) Fatal("instrução upper desconhecida", w);
    const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (op & 3);
    u.toAcc = true;
    u.kind = UpperInfo::Arith;
    if (idx < 0x10) { u.op = kBcOps[idx >> 2]; u.src = Src::Bc; u.bc = idx & 3; return u; }
    if (idx < 0x14) { u.kind = UpperInfo::Itof; u.toAcc = false; u.shift = kShift[idx & 3]; return u; }
    if (idx < 0x18) { u.kind = UpperInfo::Ftoi; u.toAcc = false; u.shift = kShift[idx & 3]; return u; }
    if (idx < 0x1C) { u.op = ArithOp::Mul; u.src = Src::Bc; u.bc = idx & 3; return u; }
    switch (idx) {
    case 0x1C: u.op = ArithOp::Mul; u.src = Src::Q; return u;
    case 0x1D: u.kind = UpperInfo::Abs; u.toAcc = false; return u;
    case 0x1E: u.op = ArithOp::Mul; u.src = Src::I; return u;
    case 0x1F: u.kind = UpperInfo::Clip; u.toAcc = false; return u;
    case 0x20: u.op = ArithOp::Add; u.src = Src::Q; return u;
    case 0x21: u.op = ArithOp::Madd; u.src = Src::Q; return u;
    case 0x22: u.op = ArithOp::Add; u.src = Src::I; return u;
    case 0x23: u.op = ArithOp::Madd; u.src = Src::I; return u;
    case 0x24: u.op = ArithOp::Sub; u.src = Src::Q; return u;
    case 0x25: u.op = ArithOp::Msub; u.src = Src::Q; return u;
    case 0x26: u.op = ArithOp::Sub; u.src = Src::I; return u;
    case 0x27: u.op = ArithOp::Msub; u.src = Src::I; return u;
    case 0x28: u.op = ArithOp::Add; return u;
    case 0x29: u.op = ArithOp::Madd; return u;
    case 0x2A: u.op = ArithOp::Mul; return u;
    case 0x2C: u.op = ArithOp::Sub; return u;
    case 0x2D: u.op = ArithOp::Msub; return u;
    case 0x2E: u.kind = UpperInfo::Opmula; return u;
    case 0x2F: u.kind = UpperInfo::None; u.toAcc = false; return u;
    }
    Fatal("instrução upper especial desconhecida", w);
}

// ---------------------------------------------------------------------------------------------
// Esperas (pipeline)

void WaitVf(uint32_t reg, uint32_t mask)
{
    if (reg == 0) return;
    for (int f = 0; f < 4; f++)
        if (mask & FieldMask(f)) g_now = std::max(g_now, g_vfReady[reg][f]);
}

void WaitVi(uint32_t reg) { g_now = std::max(g_now, g_viReady[reg & 15]); }

void UpperWaits(uint32_t w, const UpperInfo& u)
{
    const uint32_t dest = Dest(w);
    switch (u.kind) {
    case UpperInfo::None: return;
    case UpperInfo::Arith:
        WaitVf(Fs(w), dest);
        if (u.src == Src::Reg) WaitVf(Ft(w), dest);
        else if (u.src == Src::Bc) WaitVf(Ft(w), FieldMask(u.bc));
        return;
    case UpperInfo::Opmula: case UpperInfo::Opmsub:
        WaitVf(Fs(w), kX | kY | kZ); WaitVf(Ft(w), kX | kY | kZ); return;
    case UpperInfo::Itof: case UpperInfo::Ftoi: case UpperInfo::Abs:
        WaitVf(Fs(w), dest); return;
    case UpperInfo::Clip:
        WaitVf(Fs(w), kX | kY | kZ); WaitVf(Ft(w), kW); return;
    }
}

uint32_t Rotate(uint32_t dest) { return ((dest << 1) | (dest >> 3)) & 0xF; }  // MR32: campo f lê f+1

void LowerWaits(uint32_t w)
{
    const uint32_t op7 = w >> 25;
    const uint32_t is = (w >> 11) & 15, it = (w >> 16) & 15;
    if (op7 != 0x40) {
        switch (op7) {
        case 0x00: case 0x04: WaitVi(is); return;                         // lq, ilw
        case 0x01: WaitVf(Fs(w), Dest(w)); WaitVi(it); return;            // sq
        case 0x05: WaitVi(is); WaitVi(it); return;                        // isw
        case 0x08: case 0x09: WaitVi(is); return;
        case 0x18: case 0x1A: case 0x1B: WaitVi(is); return;              // fmeq/fmand/fmor
        case 0x24: case 0x25: WaitVi(is); return;                         // jr, jalr
        case 0x28: case 0x29: WaitVi(is); WaitVi(it); return;
        case 0x2C: case 0x2D: case 0x2E: case 0x2F: WaitVi(is); return;
        default: return;
        }
    }
    const uint32_t op = w & 0x3F;
    if (op < 0x3C) { WaitVi(is); WaitVi(it); return; }
    const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (op & 3);
    switch (idx) {
    case 0x30: WaitVf(Fs(w), Dest(w)); return;                            // move
    case 0x31: WaitVf(Fs(w), Rotate(Dest(w))); return;                    // mr32
    case 0x34: case 0x36: case 0x3E: WaitVi(is); return;                  // lqi, lqd, ilwr
    case 0x35: case 0x37: WaitVf(Fs(w), Dest(w)); WaitVi(it); return;     // sqi, sqd
    case 0x3F: WaitVi(is); WaitVi(it); return;                            // iswr
    case 0x38: case 0x3A:                                                 // div, rsqrt
        WaitVf(Fs(w), FieldMask(Fsf(w))); WaitVf(Ft(w), FieldMask(Ftf(w)));
        if (g_qReady) g_now = std::max(g_now, g_qReady);
        return;
    case 0x39:                                                            // sqrt
        WaitVf(Ft(w), FieldMask(Ftf(w)));
        if (g_qReady) g_now = std::max(g_now, g_qReady);
        return;
    case 0x3B: if (g_qReady) g_now = std::max(g_now, g_qReady); return;   // waitq
    case 0x3C: case 0x42: case 0x43: WaitVf(Fs(w), FieldMask(Fsf(w))); return;  // mtir, rinit, rxor
    case 0x3D: WaitVi(is); return;                                        // mfir
    case 0x6C: WaitVi(is); return;                                        // xgkick
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76:
        WaitVf(Fs(w), 0xF);
        if (g_pReady) g_now = std::max(g_now, g_pReady);
        return;
    case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E:
        WaitVf(Fs(w), FieldMask(Fsf(w)));
        if (g_pReady) g_now = std::max(g_now, g_pReady);
        return;
    case 0x7B: if (g_pReady) g_now = std::max(g_now, g_pReady); return;   // waitp
    default: return;
    }
}

// ---------------------------------------------------------------------------------------------
// Upper

struct UpperResult {
    bool write = false;      // VF
    bool writeAcc = false;
    bool flags = false;      // atualiza MAC/status
    bool clip = false;
    uint32_t reg = 0, dest = 0;
    uint32_t value[4] = {};
    uint32_t mac = 0;
    uint32_t clipBits = 0;
};

double Operand(const UpperInfo& u, uint32_t w, int f, uint32_t i, uint32_t q)
{
    switch (u.src) {
    case Src::Reg: return InF(g_s.vf[Ft(w)][f]);
    case Src::Bc: return InF(g_s.vf[Ft(w)][u.bc]);
    case Src::Q: return InF(q);
    case Src::I: return InF(i);
    }
    return 0;
}

void SetMacBits(uint32_t& mac, int f, const FieldFlags& fl)
{
    const uint32_t bit = 1u << (3 - f);
    if (fl.z) mac |= bit;
    if (fl.s) mac |= bit << 4;
    if (fl.u) mac |= bit << 8;
    if (fl.o) mac |= bit << 12;
}

UpperResult ExecUpper(uint32_t w, const UpperInfo& u)
{
    UpperResult r;
    const uint32_t dest = Dest(w);
    r.dest = dest;
    const uint32_t i = g_s.i, q = g_s.q;
    switch (u.kind) {
    case UpperInfo::None:
        return r;
    case UpperInfo::Arith: {
        const bool flagged = u.op != ArithOp::Max && u.op != ArithOp::Min && (!g_fast || g_macUsed);
        r.flags = flagged;
        if (g_fast) {  // mesmo cálculo, sem ler o ACC quando não precisa e sem flags quando ninguém lê
            const uint32_t* fs = g_s.vf[Fs(w)];
            const bool useAcc = u.op == ArithOp::Madd || u.op == ArithOp::Msub;
            for (int f = 0; f < 4; f++) {
                if (!Has(dest, f)) continue;
                const double a = InF(fs[f]);
                const double b = Operand(u, w, f, i, q);
                double v;
                switch (u.op) {
                case ArithOp::Add: v = a + b; break;
                case ArithOp::Sub: v = a - b; break;
                case ArithOp::Mul: v = a * b; break;
                case ArithOp::Madd: v = FusedMadd(InF(g_s.acc[f]), a, b); break;
                case ArithOp::Msub: v = FusedMadd(InF(g_s.acc[f]), -a, b); break;
                case ArithOp::Max: v = std::max(a, b); break;
                default: v = std::min(a, b); break;
                }
                (void)useAcc;
                if (flagged) {
                    FieldFlags fl;
                    r.value[f] = OutF(v, fl);
                    SetMacBits(r.mac, f, fl);
                } else {
                    r.value[f] = OutF(v);
                }
            }
            r.write = !u.toAcc;
            r.writeAcc = u.toAcc;
            r.reg = Fd(w);
            return r;
        }
        r.write = !u.toAcc;
        r.writeAcc = u.toAcc;
        r.reg = Fd(w);
        for (int f = 0; f < 4; f++) {
            if (!Has(dest, f)) continue;
            const double a = InF(g_s.vf[Fs(w)][f]);
            const double b = Operand(u, w, f, i, q);
            const double acc = InF(g_s.acc[f]);
            double v = 0;
            switch (u.op) {
            case ArithOp::Add: v = a + b; break;
            case ArithOp::Sub: v = a - b; break;
            case ArithOp::Mul: v = a * b; break;
            case ArithOp::Madd: v = FusedMadd(acc, a, b); break;
            case ArithOp::Msub: v = FusedMadd(acc, -a, b); break;
            case ArithOp::Max: v = std::max(a, b); break;
            case ArithOp::Min: v = std::min(a, b); break;
            }
            FieldFlags fl;
            r.value[f] = OutF(v, fl);
            if (flagged) SetMacBits(r.mac, f, fl);
        }
        return r;
    }
    case UpperInfo::Opmula:
    case UpperInfo::Opmsub: {
        static const int a1[3] = {1, 2, 0}, b1[3] = {2, 0, 1};
        r.flags = !g_fast || g_macUsed;
        r.write = u.kind == UpperInfo::Opmsub;
        r.writeAcc = !r.write;
        r.reg = Fd(w);
        for (int f = 0; f < 3; f++) {
            if (!Has(dest, f)) continue;
            const double prod = double(InF(g_s.vf[Fs(w)][a1[f]])) * InF(g_s.vf[Ft(w)][b1[f]]);
            const double v = r.write ? InF(g_s.acc[f]) - prod : prod;
            FieldFlags fl;
            r.value[f] = OutF(v, fl);
            if (r.flags) SetMacBits(r.mac, f, fl);
        }
        return r;
    }
    case UpperInfo::Itof:
        r.write = true;
        r.reg = Ft(w);
        for (int f = 0; f < 4; f++)
            if (Has(dest, f)) r.value[f] = OutF(double(int32_t(g_s.vf[Fs(w)][f])) / double(1 << u.shift));
        return r;
    case UpperInfo::Ftoi:
        r.write = true;
        r.reg = Ft(w);
        for (int f = 0; f < 4; f++) {
            if (!Has(dest, f)) continue;
            double v = std::trunc(double(InF(g_s.vf[Fs(w)][f])) * double(1 << u.shift));
            v = std::clamp(v, -2147483648.0, 2147483647.0);
            r.value[f] = uint32_t(int32_t(v));
        }
        return r;
    case UpperInfo::Abs:
        r.write = true;
        r.reg = Ft(w);
        for (int f = 0; f < 4; f++)
            if (Has(dest, f)) r.value[f] = OutF(std::fabs(double(InF(g_s.vf[Fs(w)][f]))));
        return r;
    case UpperInfo::Clip: {
        r.clip = true;
        const double lim = std::fabs(double(InF(g_s.vf[Ft(w)][3])));
        uint32_t bits = 0;
        for (int f = 0; f < 3; f++) {
            const double v = InF(g_s.vf[Fs(w)][f]);
            if (v > lim) bits |= 1u << (f * 2);
            if (v < -lim) bits |= 2u << (f * 2);
        }
        r.clipBits = bits;
        return r;
    }
    }
    return r;
}

void CommitUpper(const UpperResult& r)
{
    if (r.write && r.reg != 0) {
        for (int f = 0; f < 4; f++) {
            if (!Has(r.dest, f)) continue;
            g_s.vf[r.reg][f] = r.value[f];
            g_vfReady[r.reg][f] = g_now + 4;
            g_vfReadyMax[r.reg] = std::max(g_vfReadyMax[r.reg], g_now + 4);
        }
    }
    if (r.writeAcc)
        for (int f = 0; f < 4; f++)
            if (Has(r.dest, f)) g_s.acc[f] = r.value[f];
    if (r.flags || r.clip) {
        if (r.flags) {
            g_pipeMac = r.mac;
            uint32_t st = 0;
            if (r.mac & 0x000F) st |= 1;
            if (r.mac & 0x00F0) st |= 2;
            if (r.mac & 0x0F00) st |= 4;
            if (r.mac & 0xF000) st |= 8;
            g_pipeStatus = (g_pipeStatus & ~0xFu) | st | (g_pipeStatus & 0xFC0) | (st << 6);
        }
        if (r.clip) g_pipeClip = ((g_pipeClip << 6) | r.clipBits) & 0xFFFFFF;
        PushFlags(g_now + 4);
    }
}

// ---------------------------------------------------------------------------------------------
// Lower

inline uint8_t* Qword(uint32_t address) { return g_data + ((address & 0x3FF) * 16); }

void WriteVfLower(uint32_t reg, uint32_t dest, const uint32_t v[4], unsigned latency = 4)
{
    if (reg == 0) return;
    for (int f = 0; f < 4; f++) {
        if (!Has(dest, f)) continue;
        g_s.vf[reg][f] = v[f];
        g_vfReady[reg][f] = g_now + latency;
        g_vfReadyMax[reg] = std::max(g_vfReadyMax[reg], g_now + latency);
    }
}

void WriteVi(uint32_t reg, uint32_t value, unsigned latency = 1)
{
    reg &= 15;
    if (reg == 0) return;
    g_s.vi[reg] = uint16_t(value);
    g_viReady[reg] = g_now + latency;
}

void LoadQ(uint32_t reg, uint32_t dest, uint32_t address)
{
    uint32_t v[4];
    std::memcpy(v, Qword(address), 16);
    WriteVfLower(reg, dest, v);
}

void StoreQ(uint32_t reg, uint32_t dest, uint32_t address)
{
    uint8_t* q = Qword(address);
    for (int f = 0; f < 4; f++)
        if (Has(dest, f)) std::memcpy(q + f * 4, &g_s.vf[reg][f], 4);
}

uint32_t PacketBytes(uint32_t address)
{
    // Tamanho de um pacote GIF na memória de dados (até a tag com EOP), em bytes.
    uint32_t bytes = 0;
    for (int guard = 0; guard < 1024; guard++) {
        uint64_t lo;
        std::memcpy(&lo, Qword(address + bytes / 16), 8);
        const uint32_t nloop = lo & 0x7FFF;
        const bool eop = (lo >> 15) & 1;
        const uint32_t flg = (lo >> 58) & 3;
        uint32_t nreg = (lo >> 60) & 0xF;
        if (nreg == 0) nreg = 16;
        bytes += 16;
        if (flg == 0) bytes += nloop * nreg * 16;
        else if (flg == 1) bytes += ((nloop * nreg + 1) / 2) * 16;
        else bytes += nloop * 16;
        if (eop) return bytes;
        if (bytes >= kDataBytes) break;
    }
    Fatal("pacote do XGKICK sem fim (EOP)", address);
}

// Verificação: os pacotes do XGKICK de cada caminho vão para um registro em vez do GS (referência)
// ou além dele (rápido), para comparar.
std::vector<uint8_t>* g_kickLog = nullptr;
bool g_kickToGs = true;

void Kick(uint32_t address)
{
    address &= 0x3FF;
    const uint32_t bytes = PacketBytes(address);
    if (g_kickLog) {
        for (uint32_t k = 0; k < bytes; k++) g_kickLog->push_back(g_data[(address * 16 + k) % kDataBytes]);
    }
    if (!g_kickToGs) return;
    g_stats.kicks++;
    g_stats.kickBytes += bytes;
    // A memória dá a volta no fim: entrega em até dois pedaços.
    const uint32_t start = address * 16;
    const uint32_t first = std::min(bytes, kDataBytes - start);
    const uint64_t t0 = __rdtsc();
    // Com a thread do GS separada, o pacote é copiado para ela (a VU1 pode sobrescrevê-lo depois).
    if (!PortGsThreadPath(1, g_data + start, first)) PortGsConsumePath(1, g_data + start, first);
    if (first < bytes && !PortGsThreadPath(1, g_data, bytes - first)) PortGsConsumePath(1, g_data, bytes - first);
    g_kickTicks += __rdtsc() - t0;
}

uint32_t EfuLatency(uint32_t idx)
{
    switch (idx) {
    case 0x70: return 11; case 0x71: return 18; case 0x72: return 18; case 0x73: return 24;
    case 0x74: case 0x75: case 0x7D: return 54; case 0x76: return 12;
    case 0x78: return 12; case 0x79: return 18; case 0x7A: return 12; case 0x7C: return 29;
    case 0x7E: return 44;
    }
    return 1;
}

// Retorna o destino de um desvio (em bytes) ou -1.
int64_t ExecLower(uint32_t w, uint32_t pc)
{
    const uint32_t op7 = w >> 25;
    const uint32_t is = (w >> 11) & 15, it = (w >> 16) & 15;
    const uint32_t dest = Dest(w);
    const uint16_t vis = g_s.vi[is], vit = g_s.vi[it];
    const int64_t target = int64_t(pc) + 8 + int64_t(Imm11(w)) * 8;
    if (op7 != 0x40) {
        switch (op7) {
        case 0x00: LoadQ(Ft(w), dest, uint32_t(vis + Imm11(w))); return -1;      // lq
        case 0x01: StoreQ(Fs(w), dest, uint32_t(vit + Imm11(w))); return -1;     // sq
        case 0x04: {                                                            // ilw
            const uint8_t* q = Qword(uint32_t(vis + Imm11(w)));
            for (int f = 0; f < 4; f++)
                if (Has(dest, f)) { uint32_t v; std::memcpy(&v, q + f * 4, 4); WriteVi(it, v & 0xFFFF, 4); break; }
            return -1;
        }
        case 0x05: {                                                            // isw
            uint8_t* q = Qword(uint32_t(vis + Imm11(w)));
            const uint32_t v = vit;
            for (int f = 0; f < 4; f++) if (Has(dest, f)) std::memcpy(q + f * 4, &v, 4);
            return -1;
        }
        case 0x08: WriteVi(it, vis + Imm15(w)); return -1;                       // iaddiu
        case 0x09: WriteVi(it, vis - Imm15(w)); return -1;                       // isubiu
        case 0x10: WriteVi(1, (g_s.clip & 0xFFFFFF) == Imm24(w)); return -1;     // fceq
        case 0x11:                                                              // fcset
            g_pipeClip = g_s.clip = Imm24(w);
            for (FlagEntry& e : g_flagQueue) e.clip = g_pipeClip;
            return -1;
        case 0x12: WriteVi(1, (g_s.clip & Imm24(w)) != 0); return -1;            // fcand
        case 0x13: WriteVi(1, ((g_s.clip | Imm24(w)) & 0xFFFFFF) == 0xFFFFFF); return -1;  // fcor
        case 0x14: WriteVi(it, (g_s.status & 0xFFF) == Imm12(w)); return -1;     // fseq
        case 0x15:                                                              // fsset
            g_pipeStatus = (g_pipeStatus & 0x3F) | (Imm12(w) & 0xFC0);
            g_s.status = (g_s.status & 0x3F) | (Imm12(w) & 0xFC0);
            for (FlagEntry& e : g_flagQueue)  // só o que já está visível
                if (FlagReady(e)) e.status = (e.status & 0x3F) | (Imm12(w) & 0xFC0);
            return -1;
        case 0x16: WriteVi(it, g_s.status & Imm12(w)); return -1;                // fsand
        case 0x17: WriteVi(it, ((g_s.status | Imm12(w)) & 0xFFF) == 0xFFF); return -1;  // fsor
        case 0x18: WriteVi(it, (g_s.mac & 0xFFFF) == vis); return -1;            // fmeq
        case 0x1A: WriteVi(it, g_s.mac & vis); return -1;                        // fmand
        case 0x1B: WriteVi(it, ((g_s.mac | vis) & 0xFFFF) == 0xFFFF); return -1; // fmor
        case 0x1C: WriteVi(it, g_s.clip & 0xFFF); return -1;                     // fcget
        case 0x20: return target;                                               // b
        case 0x21: WriteVi(it, (pc + 16) / 8); return target;                   // bal
        case 0x24: return int64_t(vis) * 8;                                     // jr
        case 0x25: WriteVi(it, (pc + 16) / 8); return int64_t(vis) * 8;         // jalr
        case 0x28: return vit == vis ? target : -1;                             // ibeq
        case 0x29: return vit != vis ? target : -1;                             // ibne
        case 0x2C: return int16_t(vis) < 0 ? target : -1;                       // ibltz
        case 0x2D: return int16_t(vis) > 0 ? target : -1;                       // ibgtz
        case 0x2E: return int16_t(vis) <= 0 ? target : -1;                      // iblez
        case 0x2F: return int16_t(vis) >= 0 ? target : -1;                      // ibgez
        }
        Fatal("instrução lower desconhecida", w);
    }
    const uint32_t op = w & 0x3F;
    if (op < 0x3C) {
        const uint32_t id = (w >> 6) & 15;
        switch (op) {
        case 0x30: WriteVi(id, vis + vit); return -1;
        case 0x31: WriteVi(id, vis - vit); return -1;
        case 0x32: WriteVi(it, vis + Imm5(w)); return -1;
        case 0x34: WriteVi(id, vis & vit); return -1;
        case 0x35: WriteVi(id, vis | vit); return -1;
        }
        Fatal("instrução lower (ALU) desconhecida", w);
    }
    const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (op & 3);
    switch (idx) {
    case 0x30: WriteVfLower(Ft(w), dest, g_s.vf[Fs(w)]); return -1;              // move
    case 0x31: {                                                                // mr32
        const uint32_t* s = g_s.vf[Fs(w)];
        const uint32_t v[4] = {s[1], s[2], s[3], s[0]};
        WriteVfLower(Ft(w), dest, v);
        return -1;
    }
    case 0x34: LoadQ(Ft(w), dest, vis); WriteVi(is, vis + 1); return -1;          // lqi
    case 0x35: StoreQ(Fs(w), dest, vit); WriteVi(it, vit + 1); return -1;        // sqi
    case 0x36: WriteVi(is, vis - 1); LoadQ(Ft(w), dest, uint16_t(vis - 1)); return -1;   // lqd
    case 0x37: WriteVi(it, vit - 1); StoreQ(Fs(w), dest, uint16_t(vit - 1)); return -1;  // sqd
    case 0x38: case 0x39: case 0x3A: {                                          // div, sqrt, rsqrt
        const double t = InF(g_s.vf[Ft(w)][Ftf(w)]);
        const double s = InF(g_s.vf[Fs(w)][Fsf(w)]);
        double v;
        uint32_t st = 0;
        if (idx == 0x38) {
            if (t == 0.0) { st = s == 0.0 ? 0x10 : 0x20; v = ((std::signbit(s) != std::signbit(t)) ? -1 : 1) * 3.4028234663852886e38; }
            else v = s / t;
        } else if (idx == 0x39) {
            if (t < 0) st = 0x10;
            v = std::sqrt(std::fabs(t));
        } else {
            if (t == 0.0) { st = s == 0.0 ? 0x10 : 0x20; v = (std::signbit(s) ? -1 : 1) * 3.4028234663852886e38; }
            else { if (t < 0) st = 0x10; v = s / std::sqrt(std::fabs(t)); }
        }
        g_qPending = OutF(v);
        g_qStatus = st;
        g_qReady = g_now + (idx == 0x3A ? 13 : 7);
        return -1;
    }
    case 0x3B: return -1;                                                       // waitq
    case 0x3C: WriteVi(it, g_s.vf[Fs(w)][Fsf(w)] & 0xFFFF); return -1;          // mtir
    case 0x3D: {                                                                // mfir
        const uint32_t x = uint32_t(int32_t(int16_t(vis)));
        const uint32_t v[4] = {x, x, x, x};
        WriteVfLower(Ft(w), dest, v);
        return -1;
    }
    case 0x3E: {                                                                // ilwr
        const uint8_t* q = Qword(vis);
        for (int f = 0; f < 4; f++)
            if (Has(dest, f)) { uint32_t v; std::memcpy(&v, q + f * 4, 4); WriteVi(it, v & 0xFFFF, 4); break; }
        return -1;
    }
    case 0x3F: {                                                                // iswr
        uint8_t* q = Qword(vis);
        const uint32_t v = vit;
        for (int f = 0; f < 4; f++) if (Has(dest, f)) std::memcpy(q + f * 4, &v, 4);
        return -1;
    }
    case 0x40: case 0x41: {                                                     // rnext, rget
        if (idx == 0x40) {
            const uint32_t x = g_s.r;
            const uint32_t bit = ((x >> 4) ^ (x >> 22)) & 1;
            g_s.r = 0x3F800000u | (((x << 1) | bit) & 0x7FFFFF);
        }
        const uint32_t v[4] = {g_s.r, g_s.r, g_s.r, g_s.r};
        WriteVfLower(Ft(w), dest, v);
        return -1;
    }
    case 0x42: g_s.r = 0x3F800000u | (g_s.vf[Fs(w)][Fsf(w)] & 0x7FFFFF); return -1;  // rinit
    case 0x43: g_s.r = 0x3F800000u | ((g_s.r ^ g_s.vf[Fs(w)][Fsf(w)]) & 0x7FFFFF); return -1;  // rxor
    case 0x64: {                                                                // mfp
        const uint32_t v[4] = {g_s.p, g_s.p, g_s.p, g_s.p};
        WriteVfLower(Ft(w), dest, v);
        return -1;
    }
    case 0x68: WriteVi(it, g_top); return -1;                                   // xtop
    case 0x69: WriteVi(it, g_itop); return -1;                                  // xitop
    case 0x6C: Kick(vis); return -1;                                            // xgkick
    case 0x7B: return -1;                                                       // waitp
    default: break;
    }
    if (idx >= 0x70 && idx <= 0x7E) {                                           // EFU
        const uint32_t* s = g_s.vf[Fs(w)];
        const double x = InF(s[0]), y = InF(s[1]), z = InF(s[2]), ww = InF(s[3]);
        const double one = InF(s[Fsf(w)]);
        const double sq = x * x + y * y + z * z;
        double v;
        switch (idx) {
        case 0x70: v = sq; break;
        case 0x71: v = 1.0 / sq; break;
        case 0x72: v = std::sqrt(sq); break;
        case 0x73: v = 1.0 / std::sqrt(sq); break;
        case 0x74: v = std::atan2(y, x); break;
        case 0x75: v = std::atan2(z, x); break;
        case 0x76: v = x + y + z + ww; break;
        case 0x78: v = std::sqrt(std::fabs(one)); break;
        case 0x79: v = 1.0 / std::sqrt(std::fabs(one)); break;
        case 0x7A: v = 1.0 / one; break;
        case 0x7C: v = std::sin(one); break;
        case 0x7D: v = std::atan(one); break;
        case 0x7E: v = std::exp(-one); break;
        default: Fatal("instrução do EFU desconhecida", w);
        }
        g_pPending = OutF(v);
        g_pReady = g_now + EfuLatency(idx);
        return -1;
    }
    Fatal("instrução lower especial desconhecida", w);
}

// ---------------------------------------------------------------------------------------------

// Par decodificado uma vez por endereço (conferido contra as duas palavras: um MPG novo refaz):
// a decodificação do upper e as listas do que cada metade espera.
struct Decoded;
using UpperFn = void (*)(const Decoded&, UpperResult&);

struct Decoded {
    uint32_t upper = 0, lower = 0;
    bool valid = false;
    bool macMode = false;  // g_macUsed na decodificação (escolhe a versão com ou sem flags)
    UpperInfo info;
    UpperFn upperFn = nullptr;  // caminho rápido do upper aritmético (nulo: ExecUpper)
    uint8_t fs = 0, ft = 0, fd = 0, dest = 0, bc = 0;
    uint8_t nvf = 0, nvi = 0;
    uint8_t vfReg[6], vfMask[6];
    uint8_t vi[3];
    bool waitQ = false, waitP = false;
};
Decoded g_decoded[kMicroBytes / 8];

// Upper aritmético especializado: operação, origem do segundo operando, destino (VF ou ACC) e
// flags resolvidos na decodificação. Mesmo cálculo de ExecUpper (o verify confere).
template <ArithOp OP, Src SRC, bool TO_ACC, bool FLAGS>
void UpperArithFn(const Decoded& d, UpperResult& r)
{
    constexpr bool kFlagged = FLAGS && OP != ArithOp::Max && OP != ArithOp::Min;
    r.dest = d.dest;
    r.flags = kFlagged;
    r.write = !TO_ACC;
    r.writeAcc = TO_ACC;
    r.reg = d.fd;
    const uint32_t* fs = g_s.vf[d.fs];
    const uint32_t* ft = g_s.vf[d.ft];
    double scalar = 0;
    if constexpr (SRC == Src::Bc) scalar = InF(ft[d.bc]);
    else if constexpr (SRC == Src::Q) scalar = InF(g_s.q);
    else if constexpr (SRC == Src::I) scalar = InF(g_s.i);
    for (int f = 0; f < 4; f++) {
        if (!(d.dest & (8u >> f))) continue;
        const double a = InF(fs[f]);
        double b;
        if constexpr (SRC == Src::Reg) b = InF(ft[f]);
        else b = scalar;
        double v;
        if constexpr (OP == ArithOp::Add) v = a + b;
        else if constexpr (OP == ArithOp::Sub) v = a - b;
        else if constexpr (OP == ArithOp::Mul) v = a * b;
        else if constexpr (OP == ArithOp::Madd) v = FusedMadd(InF(g_s.acc[f]), a, b);
        else if constexpr (OP == ArithOp::Msub) v = FusedMadd(InF(g_s.acc[f]), -a, b);
        else if constexpr (OP == ArithOp::Max) v = std::max(a, b);
        else v = std::min(a, b);
        if constexpr (kFlagged) {
            FieldFlags fl;
            r.value[f] = OutF(v, fl);
            SetMacBits(r.mac, f, fl);
        } else {
            r.value[f] = OutF(v);
        }
    }
}

template <ArithOp OP, Src SRC>
UpperFn PickAcc(bool toAcc, bool flags)
{
    if (toAcc) return flags ? &UpperArithFn<OP, SRC, true, true> : &UpperArithFn<OP, SRC, true, false>;
    return flags ? &UpperArithFn<OP, SRC, false, true> : &UpperArithFn<OP, SRC, false, false>;
}

template <ArithOp OP>
UpperFn PickSrc(Src src, bool toAcc, bool flags)
{
    switch (src) {
    case Src::Reg: return PickAcc<OP, Src::Reg>(toAcc, flags);
    case Src::Bc: return PickAcc<OP, Src::Bc>(toAcc, flags);
    case Src::Q: return PickAcc<OP, Src::Q>(toAcc, flags);
    default: return PickAcc<OP, Src::I>(toAcc, flags);
    }
}

UpperFn PickArith(const UpperInfo& u, bool flags)
{
    switch (u.op) {
    case ArithOp::Add: return PickSrc<ArithOp::Add>(u.src, u.toAcc, flags);
    case ArithOp::Sub: return PickSrc<ArithOp::Sub>(u.src, u.toAcc, flags);
    case ArithOp::Mul: return PickSrc<ArithOp::Mul>(u.src, u.toAcc, flags);
    case ArithOp::Madd: return PickSrc<ArithOp::Madd>(u.src, u.toAcc, flags);
    case ArithOp::Msub: return PickSrc<ArithOp::Msub>(u.src, u.toAcc, flags);
    case ArithOp::Max: return PickSrc<ArithOp::Max>(u.src, u.toAcc, flags);
    default: return PickSrc<ArithOp::Min>(u.src, u.toAcc, flags);
    }
}

void AddVf(Decoded& d, uint32_t reg, uint32_t mask)
{
    if (reg == 0 || !mask) return;
    for (unsigned k = 0; k < d.nvf; k++)
        if (d.vfReg[k] == reg) { d.vfMask[k] |= uint8_t(mask); return; }
    d.vfReg[d.nvf] = uint8_t(reg);
    d.vfMask[d.nvf] = uint8_t(mask);
    d.nvf++;
}

void AddVi(Decoded& d, uint32_t reg) { d.vi[d.nvi++] = uint8_t(reg & 15); }

// Mesmas regras de UpperWaits/LowerWaits, em lista (o modo verify confere uma contra a outra).
void CollectUpper(Decoded& d, uint32_t w, const UpperInfo& u)
{
    const uint32_t dest = Dest(w);
    switch (u.kind) {
    case UpperInfo::None: return;
    case UpperInfo::Arith:
        AddVf(d, Fs(w), dest);
        if (u.src == Src::Reg) AddVf(d, Ft(w), dest);
        else if (u.src == Src::Bc) AddVf(d, Ft(w), FieldMask(u.bc));
        return;
    case UpperInfo::Opmula: case UpperInfo::Opmsub:
        AddVf(d, Fs(w), kX | kY | kZ); AddVf(d, Ft(w), kX | kY | kZ); return;
    case UpperInfo::Itof: case UpperInfo::Ftoi: case UpperInfo::Abs:
        AddVf(d, Fs(w), dest); return;
    case UpperInfo::Clip:
        AddVf(d, Fs(w), kX | kY | kZ); AddVf(d, Ft(w), kW); return;
    }
}

void CollectLower(Decoded& d, uint32_t w)
{
    const uint32_t op7 = w >> 25;
    const uint32_t is = (w >> 11) & 15, it = (w >> 16) & 15;
    if (op7 != 0x40) {
        switch (op7) {
        case 0x00: case 0x04: AddVi(d, is); return;
        case 0x01: AddVf(d, Fs(w), Dest(w)); AddVi(d, it); return;
        case 0x05: AddVi(d, is); AddVi(d, it); return;
        case 0x08: case 0x09: AddVi(d, is); return;
        case 0x18: case 0x1A: case 0x1B: AddVi(d, is); return;
        case 0x24: case 0x25: AddVi(d, is); return;
        case 0x28: case 0x29: AddVi(d, is); AddVi(d, it); return;
        case 0x2C: case 0x2D: case 0x2E: case 0x2F: AddVi(d, is); return;
        default: return;
        }
    }
    const uint32_t op = w & 0x3F;
    if (op < 0x3C) { AddVi(d, is); AddVi(d, it); return; }
    const uint32_t idx = (((w >> 6) & 0x1F) << 2) | (op & 3);
    switch (idx) {
    case 0x30: AddVf(d, Fs(w), Dest(w)); return;
    case 0x31: AddVf(d, Fs(w), Rotate(Dest(w))); return;
    case 0x34: case 0x36: case 0x3E: AddVi(d, is); return;
    case 0x35: case 0x37: AddVf(d, Fs(w), Dest(w)); AddVi(d, it); return;
    case 0x3F: AddVi(d, is); AddVi(d, it); return;
    case 0x38: case 0x3A: AddVf(d, Fs(w), FieldMask(Fsf(w))); AddVf(d, Ft(w), FieldMask(Ftf(w))); d.waitQ = true; return;
    case 0x39: AddVf(d, Ft(w), FieldMask(Ftf(w))); d.waitQ = true; return;
    case 0x3B: d.waitQ = true; return;
    case 0x3C: case 0x42: case 0x43: AddVf(d, Fs(w), FieldMask(Fsf(w))); return;
    case 0x3D: AddVi(d, is); return;
    case 0x6C: AddVi(d, is); return;
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76:
        AddVf(d, Fs(w), 0xF); d.waitP = true; return;
    case 0x78: case 0x79: case 0x7A: case 0x7C: case 0x7D: case 0x7E:
        AddVf(d, Fs(w), FieldMask(Fsf(w))); d.waitP = true; return;
    case 0x7B: d.waitP = true; return;
    default: return;
    }
}

const Decoded& Decode(uint32_t pc, uint32_t lower, uint32_t upper)
{
    Decoded& d = g_decoded[pc / 8];
    if (d.valid && d.upper == upper && d.lower == lower && d.macMode == g_macUsed) return d;
    d = Decoded{};
    d.upper = upper;
    d.lower = lower;
    d.valid = true;
    d.macMode = g_macUsed;
    d.info = DecodeUpper(upper & 0x07FFFFFF);
    d.fs = uint8_t(Fs(upper)); d.ft = uint8_t(Ft(upper)); d.fd = uint8_t(Fd(upper));
    d.dest = uint8_t(Dest(upper)); d.bc = uint8_t(d.info.bc);
    if (d.info.kind == UpperInfo::Arith) d.upperFn = PickArith(d.info, g_macUsed);
    CollectUpper(d, upper, d.info);
    if (!((upper >> 31) & 1)) CollectLower(d, lower);
    return d;
}

// Alguma instrução lê as flags MAC ou status? (varre a memória toda: dados no meio só deixam conservador)
void ScanMicro()
{
    g_microDirty = false;
    g_macUsed = false;
    for (uint32_t pc = 0; pc < kMicroBytes; pc += 8) {
        uint32_t lower, upper;
        std::memcpy(&lower, g_micro + pc, 4);
        std::memcpy(&upper, g_micro + pc + 4, 4);
        if ((upper >> 31) & 1) continue;  // lower é o imediato do I
        const uint32_t op7 = lower >> 25;
        if (op7 == 0x14 || op7 == 0x16 || op7 == 0x17 || op7 == 0x18 || op7 == 0x1A || op7 == 0x1B) {
            g_macUsed = true;
            static int shown = 0;
            if (std::getenv("SLY_VU1_SCAN") && shown++ < 20)
                std::fprintf(stderr, "[vu1] flags lidas em pc 0x%X (op 0x%X)\n", pc, op7);
            return;
        }
    }
}

inline void FastWaits(const Decoded& d)
{
    for (unsigned k = 0; k < d.nvf; k++) {
        const uint32_t reg = d.vfReg[k];
        if (g_vfReadyMax[reg] <= g_now) continue;  // nada pendente neste registrador
        const uint32_t mask = d.vfMask[k];
        for (int f = 0; f < 4; f++)
            if (mask & FieldMask(f)) g_now = std::max(g_now, g_vfReady[reg][f]);
    }
    for (unsigned k = 0; k < d.nvi; k++) g_now = std::max(g_now, g_viReady[d.vi[k]]);
    if (d.waitQ && g_qReady) g_now = std::max(g_now, g_qReady);
    if (d.waitP && g_pReady) g_now = std::max(g_now, g_pReady);
}

#include "vu1_jit.inc"

// O recompilador não mantém g_vfReadyMax (só o atalho do interpretador usa): refeito antes dele.
bool g_readyMaxStale = false;
bool g_useJit = true;

void RecomputeReadyMax()
{
    for (int r = 0; r < 32; r++)
        g_vfReadyMax[r] = std::max(std::max(g_vfReady[r][0], g_vfReady[r][1]), std::max(g_vfReady[r][2], g_vfReady[r][3]));
    g_readyMaxStale = false;
}

void InterpLoop();

void ExecuteJit()
{
    if (jit::g_checkShadow) jit::CheckShadow();
    uint64_t pairs = 0;
    for (;;) {
        const uint32_t pc = g_s.pc & (kMicroBytes - 1);
        const jit::Block* b = nullptr;
        if (const int32_t at = jit::g_at[pc / 8]) {
            b = &jit::g_blocks[size_t(at - 1)];
            if (b->macMode != g_macUsed) b = nullptr;
        }
        if (!b && !jit::g_noCompile[pc / 8]) {
            b = jit::Revive(pc);
            if (!b) b = jit::Compile(pc);
            if (!b) jit::g_noCompile[pc / 8] = true;
        }
        if (!b) {  // padrão que o recompilador não trata: o interpretador termina o programa
            jit::g_fallbacks++;
            g_stats.pairs += pairs;
            RecomputeReadyMax();
            InterpLoop();
            return;
        }
        const uint32_t ended = reinterpret_cast<uint32_t (*)()>(b->code)();
        pairs += b->pairs;
        if (ended) break;
        if (pairs > kMaxPairsPerRun) Fatal("microprograma não terminou (sem bit E)", g_s.pc);
    }
    g_stats.pairs += pairs;
    // Q, P e flags como o interpretador os deixa: aplicados no relógio do último par.
    g_now--;
    CommitQ();
    CommitP();
    UpdateVisibleFlags();
    g_now++;
    g_readyMaxStale = true;
}

void Execute(uint32_t top, uint32_t itop)
{
    g_top = top & 0x3FF;
    g_itop = itop & 0x3FF;
    g_stats.runs++;
    if (g_microDirty) {
        ScanMicro();
        jit::g_checkShadow = true;
    }
    if (g_fast && g_useJit && jit::Init()) {
        ExecuteJit();
        return;
    }
    if (g_readyMaxStale) RecomputeReadyMax();
    InterpLoop();
}

void InterpLoop()
{
    int64_t branch = -1;      // destino pendente (executa o slot de atraso antes)
    bool ending = false;      // o par com E já executou; falta o seguinte
    for (uint32_t n = 0; n < kMaxPairsPerRun; n++) {
        const uint32_t pc = g_s.pc & (kMicroBytes - 1);
        uint32_t lower, upper;
        std::memcpy(&lower, g_micro + pc, 4);
        std::memcpy(&upper, g_micro + pc + 4, 4);
        const bool iBit = (upper >> 31) & 1;
        const bool eBit = (upper >> 30) & 1;
        const Decoded& d = Decode(pc, lower, upper);
        const UpperInfo& u = d.info;

        if (g_fast) {
            FastWaits(d);
            if (g_qReady) CommitQ();
            if (g_pReady) CommitP();
            UpdateVisibleFlags();
        } else {
            UpperWaits(upper, u);
            if (!iBit) LowerWaits(lower);
            CommitQ();
            CommitP();
            UpdateVisibleFlags();
        }

        UpperResult r;
        if (g_fast && d.upperFn) d.upperFn(d, r);
        else r = ExecUpper(upper, u);
        int64_t target = -1;
        if (!iBit) target = ExecLower(lower, pc);
        CommitUpper(r);
        if (iBit) g_s.i = lower;  // visto a partir do próximo par

        g_stats.pairs++;
        g_now++;
        g_s.pc = pc + 8;
        if (ending) return;
        if (branch >= 0) {
            g_s.pc = uint32_t(branch) & (kMicroBytes - 1);
            branch = -1;
        }
        if (target >= 0) branch = target;
        if (eBit) ending = true;
    }
    Fatal("microprograma não terminou (sem bit E)", g_s.pc);
}

void FinishRun()
{
    // O programa terminou: na próxima chamada o tempo segue, mas tudo que estava no pipeline
    // já ficou pronto (o EE espera a VU1 parar antes de outro MSCAL).
    const uint64_t before = g_now;
    g_now += 64;
    CommitQ();
    CommitP();
    UpdateVisibleFlags();
    g_stats.cycles += g_now - before;
}

// ---- verificação do caminho rápido (SLY_VU1_VERIFY=1)

struct Snapshot {
    uint8_t data[kDataBytes];
    PortVu1State s;
    uint64_t now, vfReady[32][4], vfReadyMax[32], viReady[16], qReady, pReady;
    uint32_t qPending, qStatus, pPending, top, itop, pipeMac, pipeStatus, pipeClip;
    FlagEntry flagQueue[kFlagQueue];
    uint32_t flagAt;
};

void Save(Snapshot& x)
{
    std::memcpy(x.data, g_data, kDataBytes);
    x.s = g_s; x.now = g_now;
    std::memcpy(x.vfReady, g_vfReady, sizeof g_vfReady);
    std::memcpy(x.vfReadyMax, g_vfReadyMax, sizeof g_vfReadyMax);
    std::memcpy(x.viReady, g_viReady, sizeof g_viReady);
    x.qReady = g_qReady; x.pReady = g_pReady; x.qPending = g_qPending; x.qStatus = g_qStatus; x.pPending = g_pPending;
    x.top = g_top; x.itop = g_itop; x.pipeMac = g_pipeMac; x.pipeStatus = g_pipeStatus; x.pipeClip = g_pipeClip;
    std::memcpy(x.flagQueue, g_flagQueue, sizeof g_flagQueue);
    x.flagAt = g_flagAt;
}

void Load(const Snapshot& x)
{
    std::memcpy(g_data, x.data, kDataBytes);
    g_s = x.s; g_now = x.now;
    std::memcpy(g_vfReady, x.vfReady, sizeof g_vfReady);
    std::memcpy(g_vfReadyMax, x.vfReadyMax, sizeof g_vfReadyMax);
    std::memcpy(g_viReady, x.viReady, sizeof g_viReady);
    g_qReady = x.qReady; g_pReady = x.pReady; g_qPending = x.qPending; g_qStatus = x.qStatus; g_pPending = x.pPending;
    g_top = x.top; g_itop = x.itop; g_pipeMac = x.pipeMac; g_pipeStatus = x.pipeStatus; g_pipeClip = x.pipeClip;
    std::memcpy(g_flagQueue, x.flagQueue, sizeof g_flagQueue);
    g_flagAt = x.flagAt;
}

// O que tem de sair igual: dados, registradores, Q/P, tempo, clip; MAC/status só quando alguém os lê.
const char* Differs(const Snapshot& a, const Snapshot& b, bool macUsed)
{
    if (std::memcmp(a.data, b.data, kDataBytes)) return "memória de dados";
    if (std::memcmp(a.s.vf, b.s.vf, sizeof a.s.vf)) return "VF";
    if (std::memcmp(a.s.acc, b.s.acc, sizeof a.s.acc)) return "ACC";
    if (std::memcmp(a.s.vi, b.s.vi, sizeof a.s.vi)) return "VI";
    if (a.s.i != b.s.i || a.s.q != b.s.q || a.s.p != b.s.p || a.s.r != b.s.r) return "I/Q/P/R";
    if (a.s.pc != b.s.pc) return "PC";
    if (a.now != b.now) return "ciclos (esperas)";
    // Tempos já vencidos valem todos o mesmo (o recompilador não grava os que ninguém mais espera).
    auto pending = [&](uint64_t x, uint64_t y) { return std::max(x, a.now) != std::max(y, a.now); };
    for (int r = 0; r < 32; r++)
        for (int f = 0; f < 4; f++)
            if (pending(a.vfReady[r][f], b.vfReady[r][f])) return "pipeline";
    for (int r = 0; r < 16; r++)
        if (pending(a.viReady[r], b.viReady[r])) return "pipeline";
    if (a.s.clip != b.s.clip || a.pipeClip != b.pipeClip) return "clip";
    if (macUsed && (a.s.mac != b.s.mac || a.s.status != b.s.status || a.pipeMac != b.pipeMac || a.pipeStatus != b.pipeStatus))
        return "MAC/status";
    return nullptr;
}

template <typename F>
void RunChecked(F run)
{
    static const bool verify = [] { const char* v = std::getenv("SLY_VU1_VERIFY"); return v && *v == '1'; }();
    static const bool ref = [] { const char* v = std::getenv("SLY_VU1"); return v && std::strcmp(v, "ref") == 0; }();
    static const bool interp = [] { const char* v = std::getenv("SLY_VU1"); return v && std::strcmp(v, "interp") == 0; }();
    g_useJit = !interp;
    static const bool scalar = std::getenv("SLY_VU1_JIT_SCALAR") != nullptr;
    jit::g_vecArith = !scalar;
    if (!verify) {
        g_fast = !ref;
        run();
        return;
    }
    static Snapshot before, fastEnd, refEnd;
    static std::vector<uint8_t> fastKicks, refKicks;
    static uint64_t checked = 0, bad = 0;
    if (g_microDirty) {  // como em Execute: o JIT confere os blocos contra o microcódigo novo
        ScanMicro();
        jit::g_checkShadow = true;
    }
    Save(before);
    fastKicks.clear();
    refKicks.clear();
    g_fast = true;
    g_kickLog = &fastKicks;
    run();
    Save(fastEnd);
    Load(before);
    g_fast = false;
    g_kickLog = &refKicks;
    g_kickToGs = false;
    run();
    g_kickToGs = true;
    g_kickLog = nullptr;
    Save(refEnd);
    g_fast = true;
    checked++;
    const char* what = Differs(fastEnd, refEnd, g_macUsed);
    if (!what && fastKicks != refKicks) what = "pacotes do XGKICK";
    if (what) {
        bad++;
        if (bad <= 10)
            std::fprintf(stderr, "[vu1 verify] programa %llu diverge em %s (pc 0x%X -> rápido 0x%X, ref 0x%X; MAC lida %d)\n",
                         (unsigned long long)checked, what, before.s.pc, fastEnd.s.pc, refEnd.s.pc, int(g_macUsed));
        if (bad <= 10) {
            if (std::memcmp(fastEnd.data, refEnd.data, kDataBytes)) {
                int shown = 0, total = 0;
                for (uint32_t at = 0; at < kDataBytes; at += 4) {
                    uint32_t f, r;
                    std::memcpy(&f, fastEnd.data + at, 4);
                    std::memcpy(&r, refEnd.data + at, 4);
                    if (f == r) continue;
                    total++;
                    if (shown++ < 4) {
                        float ff, rf;
                        std::memcpy(&ff, &f, 4);
                        std::memcpy(&rf, &r, 4);
                        std::fprintf(stderr, "[vu1 verify]   dados +0x%04X: rápido %08X (%g), ref %08X (%g)\n", at, f, ff, r, rf);
                    }
                }
                std::fprintf(stderr, "[vu1 verify]   %d palavras diferentes\n", total);
            }
            if (fastEnd.now != refEnd.now)
                std::fprintf(stderr, "[vu1 verify]   ciclos: rápido %llu, ref %llu (início %llu)\n",
                             (unsigned long long)(fastEnd.now - before.now), (unsigned long long)(refEnd.now - before.now),
                             (unsigned long long)before.now);
        }
    } else if ((checked & (checked - 1)) == 0 && checked >= 1024) {
        std::fprintf(stderr, "[vu1 verify] %llu programas conferidos, %llu divergências\n", (unsigned long long)checked,
                     (unsigned long long)bad);
    }
    Load(refEnd);  // segue com o estado da referência
}

}  // namespace

void PortVu1MicroChanged() { g_microDirty = true; }

// SLY_VU1_PROF=n (diagnóstico): a cada n segundos, as chamadas de microprograma agrupadas pelo endereço
// inicial (chamadas, ciclos da VU, tempo real), as 12 que mais tomam tempo; zera depois de cada relatório.
struct ProgStats { uint64_t calls = 0, cycles = 0; double seconds = 0; };
void ProfileProgram(uint32_t address, uint64_t cycles, double seconds)
{
    static const int every = [] { const char* v = std::getenv("SLY_VU1_PROF"); return v ? std::atoi(v) : 0; }();
    if (every <= 0) return;
    jit::g_countCalls = true;
    static std::vector<ProgStats> table(kMicroBytes / 8);
    static auto last = std::chrono::steady_clock::now();
    ProgStats& e = table[(address & (kMicroBytes - 1)) / 8];
    e.calls++;
    e.cycles += cycles;
    e.seconds += seconds;
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(every)) return;
    const double span = std::chrono::duration<double>(now - last).count();
    last = now;
    std::vector<uint32_t> order;
    double total = 0;
    for (uint32_t i = 0; i < table.size(); i++)
        if (table[i].calls) { order.push_back(i); total += table[i].seconds; }
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return table[a].seconds > table[b].seconds; });
    std::fprintf(stderr, "[vu1 prof] %.1f s: %.2f s na VU1 (%.0f%%)\n", span, total, 100.0 * total / span);
    for (size_t k = 0; k < order.size() && k < 12; k++) {
        const ProgStats& t = table[order[k]];
        std::fprintf(stderr, "[vu1 prof]   0x%04X: %5.1f%%  %8llu chamadas  %6.0f ciclos/chamada  %5.2f us/chamada  %.1f ns/ciclo\n",
                     order[k] * 8, 100.0 * t.seconds / total, (unsigned long long)t.calls, double(t.cycles) / double(t.calls),
                     1e6 * t.seconds / double(t.calls), t.cycles ? 1e9 * t.seconds / double(t.cycles) : 0.0);
    }
    // Saídas do código gerado: as 8 instruções lower que mais chamam o interpretador (endereço e
    // código de 7 bits da operação), as 6 operações upper interpretadas e as chamadas de Sync.
    std::vector<uint32_t> lows;
    for (uint32_t i = 0; i < kMicroBytes / 8; i++)
        if (jit::g_lowerCallsAt[i]) lows.push_back(i);
    std::sort(lows.begin(), lows.end(), [](uint32_t a, uint32_t b) { return jit::g_lowerCallsAt[a] > jit::g_lowerCallsAt[b]; });
    std::fprintf(stderr, "[vu1 prof]   caminho frio %u entradas, %u campos subnormais/zero inexato\n", jit::g_coldEntries,
                 jit::g_outSlowCalls);
    std::fprintf(stderr, "[vu1 prof]   motivos (pistas): expoente 255 %u, 254 %u, 0 %u; nenhuma pista especial %u\n",
                 jit::g_coldWhy[0], jit::g_coldWhy[1], jit::g_coldWhy[2], jit::g_coldWhy[3]);
    std::memset(jit::g_coldWhy, 0, sizeof jit::g_coldWhy);
    jit::g_coldEntries = jit::g_outSlowCalls = 0;
    std::fprintf(stderr, "[vu1 prof]   Sync %u;", jit::g_syncCalls);
    for (size_t k = 0; k < lows.size() && k < 8; k++) {
        const uint32_t lower = jit::g_lowerWordAt[lows[k]];
        std::fprintf(stderr, " L@%04X(op %02X/%03X)=%u", lows[k] * 8, lower >> 25, jit::UpperKey(lower),
                     jit::g_lowerCallsAt[lows[k]]);
    }
    std::vector<uint32_t> ups;
    for (uint32_t i = 0; i < 2048; i++)
        if (jit::g_upperOtherOp[i]) ups.push_back(i);
    std::sort(ups.begin(), ups.end(), [](uint32_t a, uint32_t b) { return jit::g_upperOtherOp[a] > jit::g_upperOtherOp[b]; });
    for (size_t k = 0; k < ups.size() && k < 6; k++) std::fprintf(stderr, " U%03X=%u", ups[k], jit::g_upperOtherOp[ups[k]]);
    std::fprintf(stderr, "\n");
    std::memset(jit::g_lowerCallsAt, 0, sizeof jit::g_lowerCallsAt);
    std::memset(jit::g_upperOtherOp, 0, sizeof jit::g_upperOtherOp);
    jit::g_syncCalls = 0;
    for (auto& t : table) t = ProgStats{};
}

void PortVu1Run(uint32_t address, uint32_t top, uint32_t itop)
{
    const uint64_t t0 = __rdtsc();
    g_s.pc = address & (kMicroBytes - 1);
    // O JIT compara "pronto" e "agora" pela diferença de 32 bits com sinal: nenhum "pronto" pode ficar
    // mais de 2^31 ciclos atrás do relógio. A cada 2^30 ciclos, os já vencidos passam a valer o relógio
    // (para agora = max(agora, pronto) é a mesma coisa).
    static uint64_t lastClamp = 0;
    // SLY_VU1_CLOCK_START=n (diagnóstico): o relógio da VU começa em n (testa a passagem por 2^31/2^32).
    static bool clockSet = false;
    if (!clockSet) {
        clockSet = true;
        if (const char* v = std::getenv("SLY_VU1_CLOCK_START")) {
            g_now = std::strtoull(v, nullptr, 0);
            lastClamp = g_now;
            for (auto& reg : g_vfReady)
                for (uint64_t& r : reg) r = g_now;
            for (uint64_t& r : g_viReady) r = g_now;
            for (uint64_t& r : g_vfReadyMax) r = g_now;
            for (FlagEntry& e : g_flagQueue) e.ready = uint32_t(g_now);
        }
    }
    if (g_now - lastClamp >= (1ull << 30)) {
        for (auto& reg : g_vfReady)
            for (uint64_t& r : reg) r = std::max(r, g_now);
        for (uint64_t& r : g_viReady) r = std::max(r, g_now);
        // Q/P pendentes e a fila de flags também (o JIT as compara pela diferença de 32 bits).
        if (g_qReady) g_qReady = std::max(g_qReady, g_now);
        if (g_pReady) g_pReady = std::max(g_pReady, g_now);
        for (FlagEntry& e : g_flagQueue)
            if (FlagReady(e)) e.ready = uint32_t(g_now);
        lastClamp = g_now;
    }
    const uint64_t start = g_now;
    RunChecked([&] { Execute(top, itop); });
    g_stats.cycles += g_now - start;
    FinishRun();
    const uint64_t ticks = __rdtsc() - t0;
    g_runTicks += ticks;
    ProfileProgram(address, g_now - start, double(ticks) * 1e-9);  // só a proporção importa: ~ns
}

void PortVu1Continue(uint32_t top, uint32_t itop)
{
    const uint64_t t0 = __rdtsc();
    const uint64_t start = g_now;
    RunChecked([&] { Execute(top, itop); });
    g_stats.cycles += g_now - start;
    FinishRun();
    g_runTicks += __rdtsc() - t0;
}

void PortVu1Reset()
{
    std::memset(g_data, 0, sizeof(g_data));
    g_s = PortVu1State{};
    g_s.vf[0][3] = 0x3F800000u;  // vf0 = (0, 0, 0, 1)
    g_s.r = 0x3F800000u;
    g_stats = {};
    g_now = 0;
    std::memset(g_vfReady, 0, sizeof(g_vfReady));
    std::memset(g_vfReadyMax, 0, sizeof(g_vfReadyMax));
    g_microDirty = true;
    std::memset(g_viReady, 0, sizeof(g_viReady));
    g_qReady = g_pReady = 0;
    g_pipeMac = g_pipeStatus = g_pipeClip = 0;
    std::memset(g_flagQueue, 0, sizeof g_flagQueue);
    g_flagAt = 0;
}

uint8_t* PortVu1DataMemory() { return g_data; }
uint8_t* PortVu1MicroWritable() { return g_micro; }
const PortVu1Stats& PortVu1GetStats()
{
    g_stats.jitBlocks = jit::g_compiled;
    const double perTick = SecondsPerTick();
    g_stats.seconds = double(g_runTicks) * perTick;
    g_stats.kickSeconds = double(g_kickTicks) * perTick;
    g_stats.jitRevived = jit::g_revived;
    g_stats.jitFallbacks = jit::g_fallbacks;
    return g_stats;
}
PortVu1State& PortVu1GetState() { return g_s; }

namespace {
struct Init { Init() { PortVu1Reset(); } } g_init;
}
