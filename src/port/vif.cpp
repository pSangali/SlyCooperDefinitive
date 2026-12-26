// SlyCooperDefinitive — leitores dos códigos VIF dos canais VIF0 e VIF1 (src/port/include/port_vif.h).
//
// O fluxo chega em pedaços de qualquer tamanho múltiplo de 4 (a metade alta de cada tag de DMA
// com TTE, depois os dados), então a leitura é palavra a palavra com estado entre chamadas.
// O que já é feito de verdade:
//   STCYCL/OFFSET/BASE/ITOP/STMOD/STMASK/STROW/STCOL/MARK: guardados como no VIF;
//   MPG: as instruções vão para a memória de microprograma da unidade (VU0 4 KiB, VU1 16 KiB);
//   bit i: levanta a interrupção do VIF (causa 4 do INTC no VIF0, 5 no VIF1) depois do código;
//   VIF1 DIRECT/DIRECTHL: os qwords vão para o leitor GIF do PATH2 (gs.cpp), onde FINISH é tratado;
//   VIF0 UNPACK V4-32 sem máscara nem modo de soma: escrito na memória de dados da VU0 (4 KiB),
//     que os microprogramas da VU0 leem (src/port/vu0_micro.cpp: as luzes de UploadLightVolumes).
//   VIF1 UNPACK: todos os formatos, com máscara (STMASK/STROW/STCOL), STMOD, escrita com salto ou
//     preenchimento (STCYCL) e endereço relativo a TOPS (bit FLG), na memória de dados da VU1;
//   VIF1 MSCAL/MSCALF/MSCNT: TOP/TOPS/ITOP em buffer duplo (BASE/OFFSET) e o microprograma roda na
//     VU1 (vu1.cpp) até o fim, de forma síncrona; os XGKICK vão ao GS pelo PATH1.
// No VIF0 só UNPACK V4-32 contínuo (outros formatos param com mensagem; o jogo ainda não os usou).
#include "port_vif.h"
#include "port_gs_thread.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <smmintrin.h>

#include "port_gs.h"
#include "port_kernel.h"
#include "port_vu1.h"
#include "port_host.h"

namespace {

enum class State { Code, Skip, Direct, Mpg, Words, Unpack };

struct Vif {
    int unit = 1;
    State state = State::Code;
    uint32_t remaining = 0;     // palavras restantes do comando atual
    uint32_t cl = 1, wl = 1;    // STCYCL
    uint32_t offset = 0, base = 0, itop = 0, mode = 0, mask = 0, mark = 0;
    uint32_t row[4] = {}, col[4] = {};
    uint32_t* words = nullptr;  // destino de STMASK/STROW/STCOL
    uint32_t mpgAddress = 0;    // em bytes na memória de microprograma
    uint32_t unpackAddress = 0; // em bytes na memória de dados
    // VIF1: buffer duplo da VU1 e o UNPACK em montagem (aplicado quando a última palavra chega)
    uint32_t tops = 0, top = 0, itops = 0, dbf = 0;
    uint32_t unpackCode = 0, unpackNum = 0, unpackStart = 0;
    uint32_t unpackBuf[256 * 4 + 4] = {};
    uint32_t unpackFill = 0;
    bool raiseAfter = false;    // bit i do comando atual
    uint8_t direct[16] = {};       // qword do DIRECT em montagem
    uint32_t directBytes = 0;
    PortVifStats stats{};
};

Vif g_vif0{0};
Vif g_vif1{1};
uint8_t g_vu0Micro[0x1000];
uint8_t g_vu0Data[0x1000];

[[noreturn]] void Fatal(const Vif& v, const char* what, unsigned value)
{
    std::fprintf(stderr, "[vif%d] %s (0x%X)\n", v.unit, what, value);
    std::fflush(stderr);
    PortExit(70);
}

uint8_t* MicroMemory(const Vif& v) { return v.unit == 0 ? g_vu0Micro : PortVu1MicroWritable(); }
uint32_t MicroBytes(const Vif& v) { return v.unit == 0 ? sizeof(g_vu0Micro) : 0x4000u; }

void Finish(Vif& v)
{
    v.state = State::Code;
    if (v.raiseAfter) {
        v.raiseAfter = false;
        v.stats.interrupts++;
        // VIF1 na thread do GS: para até o EE entregar a interrupção (o tratador lê a VU1).
        PortGsThreadEvent(v.unit == 0 ? 4 : 5, v.unit == 1);
    }
}

// Palavras de dados de um UNPACK: NUM qwords escritos; com WL > CL (escrita com preenchimento) só
// CL de cada WL vêm do fluxo. Cada elemento tem vn+1 componentes de 32, 16 ou 8 bits (V4-5: 16 bits).
uint32_t UnpackWords(const Vif& v, uint32_t cmd, uint32_t num)
{
    const uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
    uint32_t elements = num;
    if (v.wl > v.cl) elements = (num / v.wl) * v.cl + std::min(num % v.wl, v.cl);
    uint32_t bits;
    if (vl == 3) {
        if (vn != 3) Fatal(v, "formato de UNPACK inválido", cmd);
        bits = elements * 16;
    } else {
        bits = elements * (vn + 1) * (32u >> vl);
    }
    return (bits + 31) / 32;
}


// Um campo (32 bits) do elemento `e` de um UNPACK a partir das palavras do fluxo.
uint32_t ElementField(const Vif& v, uint32_t cmd, uint32_t e, uint32_t f, uint32_t wordsAvail)
{
    const uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3;
    const bool usn = (v.unpackCode >> 14) & 1;
    if (vl == 3) {  // V4-5: RGBA 5551 em 16 bits
        const uint32_t bit = e * 16;
        const uint32_t h = (v.unpackBuf[bit / 32] >> (bit % 32)) & 0xFFFF;
        switch (f) {
        case 0: return (h & 0x1F) << 3;
        case 1: return ((h >> 5) & 0x1F) << 3;
        case 2: return ((h >> 10) & 0x1F) << 3;
        default: return ((h >> 15) & 1) << 7;
        }
    }
    const uint32_t comps = vn + 1;
    // S: o mesmo valor nos quatro; V2: x y x y; V3: x y z e o w lê a palavra seguinte do fluxo.
    uint32_t c = f;
    if (comps == 1) c = 0;
    else if (comps == 2) c = f & 1;
    const uint32_t size = 32u >> vl;  // bits de um componente
    const uint32_t bit = (e * comps + c) * size;
    if (bit / 32 >= wordsAvail) return 0;
    uint32_t x = v.unpackBuf[bit / 32];
    if (size == 32) return x;
    x = (x >> (bit % 32)) & ((1u << size) - 1);
    if (!usn) {
        const uint32_t sign = 1u << (size - 1);
        if (x & sign) x |= ~((sign << 1) - 1);
    }
    return x;
}

// Os qwords de `first` em diante, campo a campo: vale para todos os formatos (first > 0 só com CL >= WL).
void UnpackGeneral(Vif& v, uint32_t first)
{
    uint8_t* mem = PortVu1DataMemory();
    const uint32_t cmd = (v.unpackCode >> 24) & 0x7F;
    const bool masked = (cmd >> 4) & 1;
    const uint32_t num = v.unpackNum;
    const uint32_t cl = v.cl ? v.cl : 1, wl = v.wl ? v.wl : 1;
    uint32_t element = first;
    for (uint32_t i = first; i < num; i++) {
        const uint32_t cycle = i % wl;
        uint32_t qw;
        bool fromData;
        if (cl >= wl) { qw = v.unpackStart + (i / wl) * cl + cycle; fromData = true; }
        else { qw = v.unpackStart + i; fromData = cycle < cl; }
        uint8_t* dst = mem + (qw & 0x3FF) * 16;
        const uint32_t row = std::min(cycle, 3u);
        for (uint32_t f = 0; f < 4; f++) {
            const uint32_t m = masked ? (v.mask >> (row * 8 + f * 2)) & 3 : 0;
            uint32_t value;
            if (m == 3) continue;
            if (m == 1) value = v.row[f];
            else if (m == 2) value = v.col[row];
            else {
                value = fromData ? ElementField(v, cmd, element, f, v.unpackFill) : 0;
                if (v.mode == 1) value += v.row[f];
                else if (v.mode == 2) { value += v.row[f]; v.row[f] = value; }
            }
            std::memcpy(dst + f * 4, &value, 4);
        }
        if (fromData) element++;
    }
}

// O mesmo que UnpackGeneral com um qword de cada vez, para os casos que o jogo usa: componentes de 32, 16 ou
// 8 bits, com ou sem máscara, modo 0 ou 1, sem preenchimento (CL >= WL). Devolve quantos qwords escreveu: o
// resto (formato fora destes, ou elemento a menos de 16 bytes do fim dos dados) é do laço geral.
template <uint32_t VL, uint32_t VN, bool USN, bool PLAIN>
__attribute__((target("sse4.1"))) uint32_t UnpackVector(const Vif& v, uint8_t* mem, bool masked, uint32_t cl, uint32_t wl)
{
    __m128i data[4], keep[4], fixed[4];  // por linha da máscara: vem do fluxo, fica como está, ROW/COL
    const __m128i row = _mm_loadu_si128(reinterpret_cast<const __m128i*>(v.row));
    const __m128i add = v.mode == 1 ? row : _mm_setzero_si128();
    if (!PLAIN)
        for (uint32_t r = 0; r < 4; r++) {
            uint32_t d[4], k[4], c[4];
            for (uint32_t f = 0; f < 4; f++) {
                const uint32_t m = masked ? (v.mask >> (r * 8 + f * 2)) & 3 : 0;
                d[f] = m == 0 ? ~0u : 0;
                k[f] = m == 3 ? ~0u : 0;
                c[f] = m == 1 ? v.row[f] : m == 2 ? v.col[r] : 0;
            }
            data[r] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d));
            keep[r] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(k));
            fixed[r] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(c));
        }
    const uint8_t* src = reinterpret_cast<const uint8_t*>(v.unpackBuf);
    const uint32_t step = (VN + 1) * (4u >> VL), bytes = v.unpackFill * 4;
    uint32_t i = 0, cycle = 0, qw = v.unpackStart;
    for (; i < v.unpackNum && i * step + 16 <= bytes; i++) {
        __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i * step));
        if constexpr (VL == 1) x = USN ? _mm_cvtepu16_epi32(x) : _mm_cvtepi16_epi32(x);
        if constexpr (VL == 2) x = USN ? _mm_cvtepu8_epi32(x) : _mm_cvtepi8_epi32(x);
        if constexpr (VN == 0) x = _mm_shuffle_epi32(x, 0x00);
        if constexpr (VN == 1) x = _mm_shuffle_epi32(x, 0x44);
        __m128i* dst = reinterpret_cast<__m128i*>(mem + (qw & 0x3FF) * 16);
        if constexpr (!PLAIN) {
            const uint32_t r = std::min(cycle, 3u);
            x = _mm_or_si128(_mm_and_si128(_mm_add_epi32(x, add), data[r]), fixed[r]);
            x = _mm_or_si128(x, _mm_and_si128(_mm_loadu_si128(dst), keep[r]));
        }
        _mm_storeu_si128(dst, x);
        qw++;
        if (++cycle == wl) { cycle = 0; qw += cl - wl; }
    }
    return i;
}

template <uint32_t VL, uint32_t VN>
uint32_t PickUnpack(const Vif& v, uint8_t* mem, bool masked, uint32_t cl, uint32_t wl)
{
    const bool plain = !masked && v.mode == 0;
    if ((v.unpackCode >> 14) & 1) return plain ? UnpackVector<VL, VN, true, true>(v, mem, masked, cl, wl) : UnpackVector<VL, VN, true, false>(v, mem, masked, cl, wl);
    return plain ? UnpackVector<VL, VN, false, true>(v, mem, masked, cl, wl) : UnpackVector<VL, VN, false, false>(v, mem, masked, cl, wl);
}

uint32_t UnpackFast(const Vif& v, uint8_t* mem)
{
    static const bool sse41 = __builtin_cpu_supports("sse4.1");
    const uint32_t cmd = (v.unpackCode >> 24) & 0x7F;
    const bool masked = (cmd >> 4) & 1;
    const uint32_t cl = v.cl ? v.cl : 1, wl = v.wl ? v.wl : 1;
    if (!sse41 || v.mode > 1 || cl < wl) return 0;
    switch (cmd & 0xF) {
    case 0x0: return PickUnpack<0, 0>(v, mem, masked, cl, wl);
    case 0x4: return PickUnpack<0, 1>(v, mem, masked, cl, wl);
    case 0x8: return PickUnpack<0, 2>(v, mem, masked, cl, wl);
    case 0xC: return PickUnpack<0, 3>(v, mem, masked, cl, wl);
    case 0x1: return PickUnpack<1, 0>(v, mem, masked, cl, wl);
    case 0x5: return PickUnpack<1, 1>(v, mem, masked, cl, wl);
    case 0x9: return PickUnpack<1, 2>(v, mem, masked, cl, wl);
    case 0xD: return PickUnpack<1, 3>(v, mem, masked, cl, wl);
    case 0x2: return PickUnpack<2, 0>(v, mem, masked, cl, wl);
    case 0x6: return PickUnpack<2, 1>(v, mem, masked, cl, wl);
    case 0xA: return PickUnpack<2, 2>(v, mem, masked, cl, wl);
    case 0xE: return PickUnpack<2, 3>(v, mem, masked, cl, wl);
    default: return 0;
    }
}

void ApplyUnpack(Vif& v)
{
    uint8_t* mem = PortVu1DataMemory();
    // SLY_VIF_CHECK=1: refaz cada UNPACK pelo laço geral e compara a memória da VU1 inteira.
    static const bool check = std::getenv("SLY_VIF_CHECK") != nullptr;
    static uint8_t before[0x4000], fast[0x4000];
    if (check) std::memcpy(before, mem, sizeof before);
    const uint32_t done = UnpackFast(v, mem);
    if (done < v.unpackNum) UnpackGeneral(v, done);
    if (!check || !done) return;
    std::memcpy(fast, mem, sizeof fast);
    std::memcpy(mem, before, sizeof before);
    UnpackGeneral(v, 0);
    static uint64_t checked = 0, bad = 0;
    if (std::memcmp(fast, mem, sizeof fast) && ++bad <= 10)
        std::fprintf(stderr, "[vif check] UNPACK %08X num %u cl %u wl %u modo %u diverge\n", v.unpackCode, v.unpackNum, v.cl, v.wl, v.mode);
    if ((++checked & 0x3FFFF) == 0) std::fprintf(stderr, "[vif check] %llu UNPACK conferidos, %llu divergências\n", (unsigned long long)checked, (unsigned long long)bad);
}

void MicroCall(Vif& v, uint32_t cmd, uint32_t imm)
{
    v.stats.microCalls++;
    // MSCAL/MSCALF/MSCNT: TOP recebe TOPS, o buffer duplo vira e ITOP é o último ITOP do VIF.
    v.top = v.tops;
    v.dbf ^= 1;
    v.tops = v.base + (v.dbf ? v.offset : 0);
    if (cmd == 0x17) PortVu1Continue(v.top, v.itop);
    else PortVu1Run(imm * 8, v.top, v.itop);
}

void StartUnpack(Vif& v, uint32_t code, uint32_t cmd, uint32_t num, uint32_t imm)
{
    v.stats.unpacks++;
    v.remaining = UnpackWords(v, cmd, num);
    v.stats.unpackWords += v.remaining;
    if (v.unit == 0) {
        // VIF0: só V4-32 (cmd & 0xF == 0xC), sem máscara (bit 4 do cmd), sem modo de soma e com
        // escrita contínua (CL == WL).
        if ((cmd & 0x1F) != 0x0C || v.mode != 0 || v.cl != v.wl)
            Fatal(v, "UNPACK do VIF0 num formato ainda não implementado", code);
        v.unpackAddress = (imm & 0x3FF) * 16;
        v.state = v.remaining ? State::Unpack : State::Code;
    } else {
        v.unpackCode = code;
        v.unpackNum = num;
        v.unpackStart = (imm & 0x3FF) + (((imm >> 15) & 1) ? v.tops : 0);
        v.unpackFill = 0;
        if (v.remaining) v.state = State::Unpack;
        else ApplyUnpack(v);
    }
    if (!v.remaining) Finish(v);
}

void Code(Vif& v, uint32_t code)
{
    const uint32_t imm = code & 0xFFFF;
    const uint32_t num = (code >> 16) & 0xFF;
    const uint32_t cmd = (code >> 24) & 0x7F;
    v.raiseAfter = (code & 0x80000000u) != 0;
    v.stats.codes++;
    if (cmd >= 0x60) {
        StartUnpack(v, code, cmd, num ? num : 256, imm);
        return;
    }
    switch (cmd) {
    case 0x00: break;                                                 // NOP
    case 0x01: v.cl = imm & 0xFF; v.wl = (imm >> 8) & 0xFF; break;    // STCYCL
    case 0x02: v.offset = imm & 0x3FF; v.dbf = 0; v.tops = v.base; break;  // OFFSET
    case 0x03: v.base = imm & 0x3FF; break;                           // BASE
    case 0x04: v.itop = imm & 0x3FF; break;                           // ITOP
    case 0x05: v.mode = imm & 3; break;                               // STMOD
    case 0x06: break;                                                 // MSKPATH3
    case 0x07: v.mark = imm; break;                                   // MARK
    case 0x10: case 0x11: case 0x13: break;                           // FLUSHE/FLUSH/FLUSHA
    case 0x14: case 0x15: case 0x17:                                  // MSCAL/MSCALF/MSCNT
        if (v.unit == 1) MicroCall(v, cmd, imm);
        else v.stats.microCalls++;
        break;
    case 0x20: v.words = &v.mask; v.remaining = 1; v.state = State::Words; return;
    case 0x30: v.words = v.row; v.remaining = 4; v.state = State::Words; return;
    case 0x31: v.words = v.col; v.remaining = 4; v.state = State::Words; return;
    case 0x4A:                                                        // MPG
        v.stats.mpgs++;
        v.mpgAddress = imm * 8;
        v.remaining = (num ? num : 256) * 2;
        v.state = State::Mpg;
        return;
    case 0x50: case 0x51:                                             // DIRECT/DIRECTHL
        if (v.unit == 0) Fatal(v, "DIRECT no VIF0", code);
        v.stats.directs++;
        v.remaining = (imm ? imm : 0x10000) * 4;
        v.directBytes = 0;
        v.state = State::Direct;
        return;
    default:
        Fatal(v, "código VIF desconhecido", code);
    }
    Finish(v);
}

void Word(Vif& v, uint32_t w)
{
    switch (v.state) {
    case State::Code:
        Code(v, w);
        return;
    case State::Skip:
        break;
    case State::Words:
        *v.words++ = w;
        break;
    case State::Unpack:
        if (v.unit == 0) {
            std::memcpy(g_vu0Data + (v.unpackAddress & (sizeof(g_vu0Data) - 1)), &w, 4);
            v.unpackAddress += 4;
        } else {
            v.unpackBuf[v.unpackFill++] = w;
            if (v.remaining == 1) {
                v.remaining = 0;
                ApplyUnpack(v);
                Finish(v);
                return;
            }
        }
        break;
    case State::Mpg:
        if (v.mpgAddress + 4 > MicroBytes(v)) Fatal(v, "MPG fora da memória de microprograma", v.mpgAddress);
        std::memcpy(MicroMemory(v) + v.mpgAddress, &w, 4);
        if (v.unit == 1) PortVu1MicroChanged();
        v.mpgAddress += 4;
        break;
    case State::Direct:
        std::memcpy(v.direct + v.directBytes, &w, 4);
        v.directBytes += 4;
        if (v.directBytes == 16) {
            v.stats.directBytes += 16;
            v.directBytes = 0;
            if (!PortGsThreadPath(2, v.direct, 16)) PortGsConsumePath(2, v.direct, 16);
        }
        break;
    }
    if (--v.remaining == 0) Finish(v);
}

void Consume(Vif& v, const uint8_t* data, uint32_t bytes)
{
    if (bytes & 3) Fatal(v, "bloco de DMA com tamanho que não é múltiplo de 4", bytes);
    for (uint32_t i = 0; i < bytes; i += 4) {
        // Dados de UNPACK e DIRECT do VIF1: tudo o que já chegou de uma vez.
        if (v.unit == 1 && v.state == State::Unpack) {
            const uint32_t n = std::min(v.remaining, (bytes - i) / 4);
            std::memcpy(v.unpackBuf + v.unpackFill, data + i, size_t(n) * 4);
            v.unpackFill += n;
            v.remaining -= n;
            i += n * 4 - 4;
            if (!v.remaining) { ApplyUnpack(v); Finish(v); }
            continue;
        }
        if (v.unit == 1 && v.state == State::Direct && v.directBytes == 0) {
            const uint32_t n = std::min(v.remaining, (bytes - i) / 4) & ~3u;
            if (n) {
                v.stats.directBytes += n * 4;
                if (!PortGsThreadPath(2, data + i, n * 4)) PortGsConsumePath(2, data + i, n * 4);
                v.remaining -= n;
                i += n * 4 - 4;
                if (!v.remaining) Finish(v);
                continue;
            }
        }
        uint32_t w;
        std::memcpy(&w, data + i, 4);
        Word(v, w);
    }
}

}  // namespace

void PortVif0Consume(const uint8_t* data, uint32_t bytes) { Consume(g_vif0, data, bytes); }
void PortVif1Consume(const uint8_t* data, uint32_t bytes) { Consume(g_vif1, data, bytes); }

void PortVif0Reset()
{
    g_vif0 = Vif{0};
    std::memset(g_vu0Data, 0, sizeof(g_vu0Data));
}

void PortVif1Reset()
{
    PortGsThreadSync();
    g_vif1 = Vif{1};
    PortVu1Reset();
}

const PortVifStats& PortVif0GetStats() { return g_vif0.stats; }
const PortVifStats& PortVif1GetStats() { return g_vif1.stats; }
const uint8_t* PortVu0MicroMemory() { return g_vu0Micro; }
const uint8_t* PortVu0DataMemory() { return g_vu0Data; }
const uint8_t* PortVu1MicroMemory() { return PortVu1MicroWritable(); }
