// SlyCooperDefinitive — IPU do PS2 (decodificador de imagem do MPEG) e os ganchos de escrita em
// registradores do código de vídeo.
//
// A biblioteca MPEG do jogo (src/sdk/mpeg_*.cpp, ipu_*.cpp do decomp) roda inteira; ela conversa
// com o IPU por registradores e DMA. No PC os registradores são memória, então
// tools/port/prepare_decomp.py põe PortIoWritten(registrador) depois de cada escrita em IPU_CMD,
// IPU_CTRL e nos CHCR desses arquivos. Aqui:
// - IPU_CMD inicia o comando, executado na hora numa fiber própria. Quando falta entrada (a DMA do
//   canal 4 esgotou) ou a saída está cheia (o canal 3 parado), a fiber pausa com BUSY ligado; o
//   jogo gira lendo os registradores, roda o callback de stall, que inicia outra DMA, e a escrita
//   em CHCR retoma o comando.
// - Entrada: FIFO de 8 quadwords mais 2 no decodificador de bits, puxadas do canal 4 conforme há
//   espaço (o jogo recalcula MADR a partir de IPU_BP: IFC e FP). Saída: FIFO de 8 quadwords
//   esvaziada no canal 3.
// - Depois de cada passo os registradores de leitura são atualizados: IPU_CMD (resultado, bit 63
//   ocupado), IPU_TOP (próximos 32 bits, bit 63 sem dados), IPU_BP, IPU_CTRL (IFC, OFC, ECD, BUSY).
// Comandos: BCLR, BDEC (macrobloco: padrão de blocos, coeficientes pelas tabelas B-14/B-15,
// quantização inversa com controle de descasamento, IDCT; saída RAW16), VDEC (tabelas B-1, B-2/3/4,
// B-10, B-11), FDEC, SETIQ, SETVQ, CSC (RAW8 -> RGBA32), SETTH. IDEC e PACK não são usados pelo
// jogo e param com mensagem.
// Referências: ISO/IEC 13818-2 (tabelas e reconstrução) e o manual do EE (registradores do IPU).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

#include "port_dma.h"
#include "port_io.h"
#include "port_gs_thread.h"
#include "port_kernel.h"
#include "port_mpeg_tables.h"

void* PortFiberCreate(size_t stackBytes, void (*fn)(void*), void* arg);
void PortFiberSwitch(void* fiber);
void* PortFiberCurrent();

namespace {

constexpr uint32_t kIpuCmd = 0x10002000, kIpuCtrl = 0x10002010, kIpuBp = 0x10002020, kIpuTop = 0x10002030;
constexpr uint32_t kDmaStat = 0x1000E010;
constexpr uint32_t kChcrStr = 0x100;
constexpr uint32_t kChBase[10] = {0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
                                  0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400};
constexpr uint32_t kCtrlEcd = 0x4000, kCtrlBusy = 0x80000000u, kCtrlRst = 0x40000000u;

[[noreturn]] void Fatal(const char* what, unsigned v)
{
    std::fprintf(stderr, "[ipu] %s (0x%X)\n", what, v);
    std::abort();
}

uint32_t& Reg(uint32_t a) { return PortIoWord(a); }
uint32_t& Chcr(int c) { return Reg(kChBase[c]); }
uint32_t& Madr(int c) { return Reg(kChBase[c] + 0x10); }
uint32_t& Qwc(int c) { return Reg(kChBase[c] + 0x20); }

// ---- estado do IPU ----------------------------------------------------------------------------

using Qword = std::array<uint8_t, 16>;
std::deque<Qword> g_in;   // decodificador de bits (frente) + FIFO de entrada
int g_bp = 0;             // bit atual na primeira quadword
std::deque<Qword> g_out;  // FIFO de saída
bool g_ecd = false;
uint32_t g_result = 0;
uint8_t g_iq[2][64];      // matrizes (raster) intra e não intra
int g_dcPred[3] = {};
uint32_t g_th0 = 0, g_th1 = 0;

enum class State { Idle, Running, WaitIn, WaitOut };
State g_state = State::Idle;
uint32_t g_cmd = 0;
void* g_fiber = nullptr;
void* g_caller = nullptr;
bool g_abort = false;
struct Abort {};

struct Handler { int (*fn)(int, void*); void* arg; bool on; };
std::vector<Handler> g_handlers[10];
bool g_irqEnabled[10] = {};
std::vector<int> g_pendingIrq;
bool g_trace = [] { const char* v = std::getenv("SLY_IPU_TRACE"); return v && *v == '1'; }();
uint64_t g_counts[10] = {};

void RaiseDma(int channel)
{
    Reg(kDmaStat) |= 1u << channel;
    if (g_irqEnabled[channel] && !g_handlers[channel].empty()) g_pendingIrq.push_back(channel);
}

bool PullInput()
{
    if (!(Chcr(4) & kChcrStr) || (Qwc(4) & 0xFFFF) == 0) return false;
    Qword q;
    std::memcpy(q.data(), PortDmaMemory(Madr(4)), 16);
    g_in.push_back(q);
    Madr(4) += 16;
    Qwc(4) = (Qwc(4) & 0xFFFF) - 1;
    if (Qwc(4) == 0) {
        Chcr(4) &= ~kChcrStr;
        RaiseDma(4);
    }
    return true;
}

void FillInput()
{
    while (g_in.size() < 10 && PullInput()) {
    }
}

void DrainOutput()
{
    while (!g_out.empty() && (Chcr(3) & kChcrStr) && (Qwc(3) & 0xFFFF) != 0) {
        std::memcpy(PortDmaMemory(Madr(3)), g_out.front().data(), 16);
        g_out.pop_front();
        Madr(3) += 16;
        Qwc(3) = (Qwc(3) & 0xFFFF) - 1;
        if (Qwc(3) == 0) {
            Chcr(3) &= ~kChcrStr;
            RaiseDma(3);
        }
    }
}

uint32_t AvailBits() { return uint32_t(g_in.size()) * 128 - uint32_t(g_bp); }

// Até 32 bits a partir da posição atual (o que houver, alinhado à esquerda).
uint32_t PeekRaw(int n)
{
    uint64_t v = 0;
    const uint32_t byte0 = uint32_t(g_bp) >> 3;
    const uint32_t total = uint32_t(g_in.size()) * 16;
    for (uint32_t i = 0; i < 5; i++) {
        const uint32_t b = byte0 + i;
        const uint8_t x = b < total ? g_in[b >> 4][b & 15] : 0;
        v = (v << 8) | x;
    }
    v <<= (g_bp & 7);
    return uint32_t((v >> (40 - n)) & ((n == 32) ? 0xFFFFFFFFull : ((1ull << n) - 1)));
}

void UpdateRegisters();

void Yield(State s)
{
    static int nyield = 0;
    if (g_trace && nyield++ < 40)
        std::fprintf(stderr, "[ipu] pausa %s cmd 0x%08X in=%zu out=%zu ch3 chcr=%X qwc=%u ch4 chcr=%X qwc=%u bdec=%llu\n",
                     s == State::WaitIn ? "entrada" : "saída", g_cmd, g_in.size(), g_out.size(), Chcr(3), Qwc(3),
                     Chcr(4), Qwc(4), (unsigned long long)g_counts[2]);
    g_state = s;
    UpdateRegisters();
    PortFiberSwitch(g_caller);
    if (g_abort) throw Abort{};
    g_state = State::Running;
}

void Need(int n)
{
    while (AvailBits() < uint32_t(n)) {
        FillInput();
        if (AvailBits() >= uint32_t(n)) break;
        Yield(State::WaitIn);
    }
}

uint32_t Peek(int n)
{
    Need(n);
    return PeekRaw(n);
}

void Skip(int n)
{
    Need(n);
    g_bp += n;
    while (g_bp >= 128) {
        g_in.pop_front();
        g_bp -= 128;
    }
    FillInput();
}

uint32_t Read(int n)
{
    const uint32_t v = Peek(n);
    Skip(n);
    return v;
}

const Vlc::Entry& Decode(const Vlc& t)
{
    Need(16);
    const Vlc::Entry& e = t.lut[PeekRaw(16)];
    if (e.len) Skip(e.len);
    return e;
}

void Emit(const void* data, size_t bytes)
{
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t o = 0; o < bytes; o += 16) {
        Qword q;
        std::memcpy(q.data(), p + o, 16);
        g_out.push_back(q);
        DrainOutput();
        while (g_out.size() > 8) {
            Yield(State::WaitOut);
            DrainOutput();
        }
    }
}

void UpdateRegisters()
{
    const uint32_t total = uint32_t(g_in.size());
    const uint32_t fp = std::min<uint32_t>(total, 2), ifc = total - fp;
    Reg(kIpuBp) = uint32_t(g_bp) | (ifc << 8) | (fp << 16);
    uint32_t ctrl = Reg(kIpuCtrl) & 0x3FFF0000u;  // os campos de modo que o jogo escreve
    ctrl |= std::min<uint32_t>(ifc, 15) | (std::min<uint32_t>(uint32_t(g_out.size()), 15) << 4);
    if (g_ecd) ctrl |= kCtrlEcd;
    if (g_state != State::Idle) ctrl |= kCtrlBusy;
    Reg(kIpuCtrl) = ctrl;
    const bool busy = g_state != State::Idle;
    Reg(kIpuCmd) = g_result;
    Reg(kIpuCmd + 4) = busy ? 0x80000000u : 0;
    if (!busy) FillInput();
    Reg(kIpuTop) = PeekRaw(32);
    Reg(kIpuTop + 4) = AvailBits() >= 32 ? 0 : 0x80000000u;
}

// ---- comandos ---------------------------------------------------------------------------------

double g_idctCos[8][8];
struct InitIdct {
    InitIdct()
    {
        for (int x = 0; x < 8; x++)
            for (int u = 0; u < 8; u++)
                g_idctCos[x][u] = (u == 0 ? std::sqrt(0.125) : 0.5) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
    }
} g_initIdct;

void Idct(const int* in, int* out)
{
    double tmp[64];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) {
            double s = 0;
            for (int u = 0; u < 8; u++) s += g_idctCos[x][u] * in[y * 8 + u];
            tmp[y * 8 + x] = s;
        }
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++) {
            double s = 0;
            for (int v = 0; v < 8; v++) s += g_idctCos[y][v] * tmp[v * 8 + x];
            out[y * 8 + x] = std::clamp(int(std::floor(s + 0.5)), -256, 255);
        }
}

bool DecodeBlock(int block, bool intra, int qs, uint32_t ctrl, int* coef)
{
    const bool mpeg1 = (ctrl >> 23) & 1;
    const int idp = (ctrl >> 16) & 3;
    // Bit 20: alternate scan; 21: intra VLC format (o jogo grava nessa ordem os bits do picture
    // coding extension; os nomes IVF/AS em ee_registers.h do decomp estão trocados).
    const bool ivf = (ctrl >> 21) & 1;
    const uint8_t* scan = ((ctrl >> 20) & 1) ? kAlternate : kZigzag;
    std::fill(coef, coef + 64, 0);
    const Tables& t = T();
    int i = 0;
    int sum = 0;
    const uint8_t* w = g_iq[intra ? 0 : 1];
    if (intra) {
        const int comp = block < 4 ? 0 : block - 3;
        const Vlc::Entry& e = Decode(comp == 0 ? t.dcLuma : t.dcChroma);
        if (!e.len) return false;
        int diff = 0;
        const int size = e.a;
        if (size) {
            const int bits = int(Read(size));
            diff = (bits & (1 << (size - 1))) ? bits : bits - (1 << size) + 1;
        }
        g_dcPred[comp] += diff;
        coef[0] = mpeg1 ? g_dcPred[comp] * 8 : g_dcPred[comp] << (3 - idp);
        sum = coef[0];
        i = 1;
    }
    const Vlc& table = (intra && ivf && !mpeg1) ? t.dct1 : t.dct0;
    for (bool first = true;; first = false) {
        int run, level;
        if (!intra && first && Peek(1) == 1) {
            Skip(1);
            run = 0;
            level = Read(1) ? -1 : 1;
        } else {
            const Vlc::Entry& e = Decode(table);
            if (!e.len) return false;
            if (e.a == kEob) break;
            if (e.a == kEscape) {
                run = int(Read(6));
                if (mpeg1) {
                    level = int(int8_t(Read(8)));
                    if (level == -128) level = int(Read(8)) - 256;
                    else if (level == 0) level = int(Read(8));
                } else {
                    level = int(Read(12));
                    if (level & 0x800) level -= 0x1000;
                }
            } else {
                run = e.a;
                level = Read(1) ? -e.b : e.b;
            }
        }
        i += run;
        if (i > 63) return false;
        const int pos = scan[i];
        int v;
        if (mpeg1) {
            v = intra ? (2 * level * qs * w[pos]) / 16 : ((2 * level + (level > 0 ? 1 : -1)) * qs * w[pos]) / 16;
            if (v != 0 && (v & 1) == 0) v -= v > 0 ? 1 : -1;
        } else {
            v = intra ? (2 * level * qs * w[pos]) / 32 : ((2 * level + (level > 0 ? 1 : -1)) * qs * w[pos]) / 32;
        }
        v = std::clamp(v, -2048, 2047);
        coef[pos] = v;
        sum += v;
        i++;
    }
    if (!mpeg1 && (sum & 1) == 0) coef[63] ^= 1;
    return true;
}

void CmdBdec(uint32_t cmd)
{
    const uint32_t ctrl = Reg(kIpuCtrl);
    const bool intra = (cmd >> 27) & 1, dcr = (cmd >> 26) & 1, dt = (cmd >> 25) & 1;
    const int qsc = (cmd >> 16) & 31;
    const bool mpeg1 = (ctrl >> 23) & 1;
    const int qs = mpeg1 ? qsc : (((ctrl >> 22) & 1) ? kNonLinearScale[qsc] : qsc * 2);
    Skip(cmd & 0x3F);
    if (dcr) {
        const int idp = (ctrl >> 16) & 3;
        for (int& p : g_dcPred) p = mpeg1 ? 128 : 1 << (7 + idp);
    }
    int cbp = 0x3F;
    if (!intra) {
        const Vlc::Entry& e = Decode(T().cbp);
        if (!e.len) { g_ecd = true; return; }
        cbp = e.a;
    }
    alignas(16) int16_t out[384] = {};
    int coef[64], pix[64];
    for (int b = 0; b < 6; b++) {
        if (!(cbp & (32 >> b))) continue;
        if (!DecodeBlock(b, intra, qs, ctrl, coef)) {
            g_ecd = true;
            return;
        }
        Idct(coef, pix);
        if (b < 4) {
            const int x0 = (b & 1) * 8;
            const int y0 = dt ? (b >> 1) : (b >> 1) * 8;
            const int stride = dt ? 2 : 1;
            for (int r = 0; r < 8; r++)
                for (int c = 0; c < 8; c++) out[(y0 + r * stride) * 16 + x0 + c] = int16_t(pix[r * 8 + c]);
        } else {
            int16_t* dst = out + (b == 4 ? 256 : 320);
            for (int k = 0; k < 64; k++) dst[k] = int16_t(pix[k]);
        }
    }
    Emit(out, sizeof out);
}

void CmdVdec(uint32_t cmd)
{
    Skip(cmd & 0x3F);
    const Tables& t = T();
    const Vlc* table = nullptr;
    switch ((cmd >> 26) & 3) {
    case 0: table = &t.mbai; break;
    case 1: table = &t.mbtype[std::clamp<int>((Reg(kIpuCtrl) >> 24) & 7, 0, 4)]; break;
    case 2: table = &t.motion; break;
    case 3: table = &t.dmv; break;
    }
    const Vlc::Entry& e = Decode(*table);
    g_result = e.len ? (uint32_t(uint16_t(e.a)) | (uint32_t(e.len) << 16)) : 0;
}

void CmdCsc(uint32_t cmd)
{
    const int count = cmd & 0x7FF;
    if ((cmd >> 27) & 1) Fatal("CSC para RGB16 sem suporte", cmd);
    uint8_t in[384];
    alignas(16) uint8_t out[1024];
    for (int m = 0; m < count; m++) {
        for (int k = 0; k < 384; k++) in[k] = uint8_t(Read(8));
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                const double yy = 1.164 * (in[y * 16 + x] - 16);
                const double cb = in[256 + (y >> 1) * 8 + (x >> 1)] - 128.0;
                const double cr = in[320 + (y >> 1) * 8 + (x >> 1)] - 128.0;
                const int r = std::clamp(int(std::lround(yy + 1.596 * cr)), 0, 255);
                const int g = std::clamp(int(std::lround(yy - 0.391 * cb - 0.813 * cr)), 0, 255);
                const int b = std::clamp(int(std::lround(yy + 2.018 * cb)), 0, 255);
                uint8_t a = 0x80;
                if (uint32_t(r) < g_th0 && uint32_t(g) < g_th0 && uint32_t(b) < g_th0) a = 0;
                else if (uint32_t(r) < g_th1 && uint32_t(g) < g_th1 && uint32_t(b) < g_th1) a = 0x40;
                uint8_t* o = out + (y * 16 + x) * 4;
                o[0] = uint8_t(r); o[1] = uint8_t(g); o[2] = uint8_t(b); o[3] = a;
            }
        Emit(out, sizeof out);
    }
}

void Execute(uint32_t cmd)
{
    const int code = int(cmd >> 28);
    g_counts[code]++;
    switch (code) {
    case 2: CmdBdec(cmd); break;
    case 3: CmdVdec(cmd); break;
    case 4:
        Skip(cmd & 0x3F);
        g_result = Peek(32);
        break;
    case 5: {
        uint8_t m[64];
        for (int k = 0; k < 64; k++) m[k] = uint8_t(Read(8));
        uint8_t* dst = g_iq[(cmd >> 27) & 1];
        for (int k = 0; k < 64; k++) dst[kZigzag[k]] = m[k];
        break;
    }
    case 6: for (int k = 0; k < 32; k++) Read(8); break;  // SETVQ: a tabela de cores do VQ (não usada)
    case 7: CmdCsc(cmd); break;
    case 9: g_th0 = cmd & 0x1FF; g_th1 = (cmd >> 16) & 0x1FF; break;
    default: Fatal("comando do IPU sem suporte", cmd);
    }
}

void FiberMain(void*)
{
    for (;;) {
        try {
            Execute(g_cmd);
        } catch (const Abort&) {
        }
        g_state = State::Idle;
        UpdateRegisters();
        PortFiberSwitch(g_caller);
    }
}

int g_inDmaHandler = 0;

void RunPendingIrqs()
{
    struct Scope { Scope() { g_inDmaHandler++; } ~Scope() { g_inDmaHandler--; } } scope;
    while (!g_pendingIrq.empty()) {
        const int ch = g_pendingIrq.front();
        g_pendingIrq.erase(g_pendingIrq.begin());
        for (const Handler& h : g_handlers[ch])
            if (h.on && h.fn(ch, h.arg) != 0) break;
    }
}

void Resume()
{
    if (!g_fiber) g_fiber = PortFiberCreate(256 * 1024, FiberMain, nullptr);
    g_caller = PortFiberCurrent();
    PortFiberSwitch(g_fiber);
}

void AbortCommand()
{
    if (g_state == State::Idle) return;
    g_abort = true;
    Resume();
    g_abort = false;
}

void Pump()
{
    FillInput();
    DrainOutput();
    if (g_state == State::WaitIn || g_state == State::WaitOut) Resume();
    UpdateRegisters();
    RunPendingIrqs();
}

// Decodificar um quadro leva ~15 ms sem nenhuma chamada de kernel. No PS2 as interrupções entram no meio e a thread
// que exibe o vídeo (prioridade maior) troca o quadro na hora; aqui o kernel é cooperativo e o FINISH do GS esperava o fim da
// decodificação: o quadro perdia o VBLANK, o vídeo ia a ~24 imagens/s e o anel do som (0,13 s) ficava sem dados.
void LetThreadsRun()
{
    static uint32_t n = 0;
    if (g_inDmaHandler || ++n % 16) return;
    if (PortKernelDeliverNow()) PortKernelPoll();
}

void OnCommand(uint32_t cmd)
{
    if (g_state != State::Idle) {
        if (g_trace) std::fprintf(stderr, "[ipu] comando 0x%08X com o IPU ocupado: anterior abandonado\n", cmd);
        AbortCommand();
    }
    // Rastro: os comandos que não são de leitura de bits nem de bloco (cabeçalhos, matrizes, cor).
    static int ncmd = 0;
    const uint32_t code = cmd >> 28;
    if (g_trace && code != 2 && code != 3 && code != 4 && ncmd++ < 200)
        std::fprintf(stderr, "[ipu] cmd 0x%08X in=%zu bp=%d ch4 chcr=%X madr=%08X qwc=%u\n", cmd, g_in.size(), g_bp,
                     Chcr(4), Madr(4), Qwc(4));
    if (cmd >> 28 == 0) {  // BCLR: limpa a entrada; o próximo bit é BP na quadword seguinte
        g_counts[0]++;
        g_in.clear();
        g_bp = int(cmd & 0x7F);
        g_ecd = false;
        g_result = 0;
        UpdateRegisters();
        RunPendingIrqs();
        return;
    }
    g_cmd = cmd;
    g_state = State::Running;
    g_result = 0;
    Resume();
    UpdateRegisters();
    RunPendingIrqs();
}

void OnReset()
{
    AbortCommand();
    g_in.clear();
    g_out.clear();
    g_bp = 0;
    g_ecd = false;
    g_result = 0;
    Reg(kIpuCtrl) &= ~kCtrlRst;
    UpdateRegisters();
}

}  // namespace

extern "C" void PortIoWritten(unsigned int hostAddress)
{
    // As macros do decomp já traduzem o registrador para o endereço do PC: volta ao do PS2.
    static const uint32_t kKnown[] = {kIpuCmd, kIpuCtrl, 0x1000B000, 0x1000B400, 0x1000D000, 0x1000D400};
    uint32_t address = hostAddress;
    for (uint32_t r : kKnown)
        if (uint32_t(PortIoAddress(r)) == hostAddress) address = r;
    switch (address) {
    case kIpuCmd: {
        const uint32_t cmd = Reg(kIpuCmd);  // antes: outra thread pode rodar aqui
        LetThreadsRun();
        OnCommand(cmd);
        return;
    }
    case kIpuCtrl:
        if (Reg(kIpuCtrl) & kCtrlRst) OnReset();
        return;
    case 0x1000B000:  // canal 3, do IPU
        Pump();
        return;
    case 0x1000B400:  // canal 4, para o IPU
        Pump();
        return;
    case 0x1000D000: PortDmaKickScratchpad(8); return;
    case 0x1000D400: PortDmaKickScratchpad(9); return;
    default:
        if (g_trace) std::fprintf(stderr, "[ipu] escrita em 0x%08X sem efeito\n", address);
        return;
    }
}

extern "C" void PortIpuFifoWrite(const void* quadword)
{
    Qword q;
    std::memcpy(q.data(), quadword, 16);
    g_in.push_back(q);
    if (g_state == State::WaitIn) Resume();
    UpdateRegisters();
}

// Tratadores de interrupção de DMA (os do IPU, canais 3 e 4: conversão de cor em pedaços).
extern "C" int AddDmaHandlerAlt(int channel, int (*fn)(int, void*), int next, void* arg)
{
    (void)next;
    if (channel < 0 || channel >= 10) return -1;
    g_handlers[channel].push_back({fn, arg, true});
    return int(g_handlers[channel].size());
}

extern "C" int RemoveDmaHandler(int channel, int id)
{
    if (channel < 0 || channel >= 10 || id <= 0 || id > int(g_handlers[channel].size())) return -1;
    g_handlers[channel][size_t(id - 1)].on = false;
    while (!g_handlers[channel].empty() && !g_handlers[channel].back().on) g_handlers[channel].pop_back();
    return 0;
}

int EnableDmaInterrupt(int channel)
{
    if (channel >= 0 && channel < 10) g_irqEnabled[channel] = true;
    return 0;
}

int DisableDmaInterrupt(int channel)
{
    if (channel >= 0 && channel < 10) g_irqEnabled[channel] = false;
    return 0;
}

void PortIpuStats(uint64_t counts[10]) { std::memcpy(counts, g_counts, sizeof g_counts); }
