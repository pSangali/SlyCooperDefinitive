// SlyCooperDefinitive — o GS visto pelo DMA: leitura dos pacotes GIF e os registradores que o jogo
// espera de volta (src/port/include/port_gs.h).
//
// Lê os GIFtags (PACKED, REGLIST, IMAGE) que chegam pelo canal GIF, entrega os registradores
// e os dados IMAGE ao rasterizador (gs_raster.cpp) e trata as escritas de registrador privilegiado que o jogo aguarda:
//   FINISH (0x61): quando o desenho anterior termina, o GS liga CSR.FINISH (bit 1) e, se IMR.FINISHMSK
//   (bit 9) não mascara, levanta a interrupção do GS (causa 0 do INTC). Aqui tudo é síncrono, então
//   "terminou" é o momento em que a escrita é lida. display.cpp (SendGsPacketAndWait) espera nisso.
// Diferença documentada: CSR é memória comum (io.cpp), então a escrita de 1 que zera FINISH no GS
// real não zera aqui; o jogo só consulta FINISH dentro do tratador da interrupção, que só roda
// quando uma escrita FINISH foi lida.
// SIGNAL (0x60) e LABEL (0x62) não são tratados ainda: param o programa com uma mensagem.
#include "port_gs.h"
#include "port_gs_dump.h"
#include "port_gs_thread.h"
#include "port_gs_raster.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "port_dma.h"
#include "port_io.h"
#include "port_kernel.h"
#include "port_vif.h"
#include "port_host.h"

extern "C" int ReadGsInterruptMask(void);

namespace {

constexpr int kInterruptCauseGs = 0;
constexpr uint64_t kCsrFinish = 0x2;
constexpr uint64_t kImrFinishMask = 0x200;
constexpr uint8_t kRegSignal = 0x60;
constexpr uint8_t kRegFinish = 0x61;
constexpr uint8_t kRegLabel = 0x62;
constexpr uint8_t kDescriptorAd = 0xE;

enum class Mode { Tag, Packed, Reglist, Image };

struct Parser {
    Mode mode = Mode::Tag;
    uint32_t loops = 0;      // NLOOP restante
    uint32_t nreg = 0;
    uint64_t regs = 0;
    uint32_t reg = 0;        // registrador atual dentro do laço
    uint8_t pending[16];     // um qword partido entre dois blocos de DMA
    uint32_t pendingBytes = 0;
    bool eop = false;
};

// Um leitor por caminho do GIF: 0 PATH1 (XGKICK da VU1), 1 PATH2 (DIRECT do VIF1), 2 PATH3 (canal GIF).
Parser g_parsers[3];
constexpr unsigned kTagLogSize = 64;
struct TagLogEntry { uint64_t lo, regs; uint32_t offset; };
struct TagLog { TagLogEntry entries[kTagLogSize]; unsigned next = 0; };
TagLog g_tagLog[3];
uint32_t g_chainOffset = 0;
constexpr unsigned kRawLogSize = 24;
uint8_t g_rawLog[kRawLogSize][16];  // últimos qwords do PATH3, até o primeiro desalinhamento
unsigned g_rawNext = 0;
bool g_rawFrozen = false;  // bytes do canal GIF desde o início da cadeia atual
Parser* g_cur = &g_parsers[2];
PortGsStats g_stats;

[[noreturn]] void Fatal(const char* what, unsigned value)
{
    std::fprintf(stderr, "[gs] ainda não implementado: %s (0x%X)\n", what, value);
    std::fflush(stderr);
    PortExit(70);
}

uint64_t ReadU64(const uint8_t* p)
{
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

void WritePrivileged(uint8_t address, uint64_t data)
{
    (void)data;
    g_stats.privilegedWrites++;
    if (address == kRegFinish) {
        g_stats.finishWrites++;
        static const bool trace = [] { const char* v = std::getenv("SLY_TRACE"); return v && v[0] == '3'; }();
        if (trace) std::fprintf(stderr, "[gs] FINISH no PATH%d\n", int(g_cur - g_parsers) + 1);
        PortGsThreadEvent(-1, false);  // na thread do GS: entregue ao EE pela fila de eventos
    } else if (address == kRegSignal) {
        Fatal("escrita no registrador SIGNAL do GS", address);
    } else if (address == kRegLabel) {
        Fatal("escrita no registrador LABEL do GS", address);
    }
}

void BeginTag(const uint8_t* q)
{
    const uint64_t lo = ReadU64(q);
    g_cur->loops = uint32_t(lo & 0x7FFF);
    const uint32_t flg = uint32_t((lo >> 58) & 3);
    g_cur->nreg = uint32_t(lo >> 60);
    if (g_cur->nreg == 0) g_cur->nreg = 16;
    g_cur->regs = ReadU64(q + 8);
    g_cur->reg = 0;
    g_cur->eop = (lo >> 15) & 1;
    g_stats.tags++;
    {   // últimas tags de cada caminho, para o diagnóstico de desalinhamento
        TagLog& log = g_tagLog[g_cur - g_parsers];
        log.entries[log.next % kTagLogSize] = {lo, ReadU64(q + 8), g_chainOffset};
        log.next++;
    }
    if ((lo >> 46) & 1) GsRasterWriteReg(0x00, (lo >> 47) & 0x7FF);  // PRE: PRIM do próprio tag
    if (g_cur->loops == 0) {
        g_cur->mode = Mode::Tag;
        return;
    }
    g_cur->mode = flg == 0 ? Mode::Packed : flg == 1 ? Mode::Reglist : Mode::Image;  // 3 é IMAGE também
}

void FeedQword(const uint8_t* q);

inline void PackedQword(Parser& p, const uint8_t* q)
{
    const uint8_t descriptor = uint8_t((p.regs >> (4 * p.reg)) & 0xF);
    if (descriptor == kDescriptorAd) {
        const uint8_t address = q[8];
        g_stats.adWrites++;
        if (address >= kRegSignal && address <= kRegLabel) WritePrivileged(address, ReadU64(q));
        else GsRasterWriteReg(address, ReadU64(q));
    } else {
        GsRasterWritePacked(descriptor, q);
    }
    if (++p.reg == p.nreg) {
        p.reg = 0;
        if (--p.loops == 0) p.mode = Mode::Tag;
    }
}

// Um qword do fluxo.
void Feed(const uint8_t* q)
{
    if (g_portGsDumping) PortGsDumpQword(int(g_cur - g_parsers), q);
    FeedQword(q);
    if (g_portGsDumping && g_cur->mode == Mode::Tag && g_cur->eop) PortGsDumpPacketEnd(int(g_cur - g_parsers));
}

void FeedQword(const uint8_t* q)
{
    if (g_cur == &g_parsers[2] && !g_rawFrozen) std::memcpy(g_rawLog[g_rawNext++ % kRawLogSize], q, 16);
    // Um "tag" com NREG não zero e FLG IMAGE não ocorre no jogo: o fluxo já está desalinhado aqui.
    if (g_cur == &g_parsers[2] && g_cur->mode == Mode::Tag && !g_rawFrozen && (q[7] >> 4) != 0 && ((q[7] >> 2) & 3) >= 2)
        g_rawFrozen = true;
    switch (g_cur->mode) {
    case Mode::Tag:
        BeginTag(q);
        return;
    case Mode::Packed:
        PackedQword(*g_cur, q);
        return;
    case Mode::Reglist:
        // Dois registradores de 64 bits por qword; o total (NLOOP*NREG) é arredondado a qword.
        for (int half = 0; half < 2 && g_cur->mode == Mode::Reglist; half++) {
            const uint8_t descriptor = uint8_t((g_cur->regs >> (4 * g_cur->reg)) & 0xF);
            if (descriptor < kDescriptorAd) GsRasterWriteReg(descriptor, ReadU64(q + 8 * half));
            if (++g_cur->reg == g_cur->nreg) {
                g_cur->reg = 0;
                if (--g_cur->loops == 0) g_cur->mode = Mode::Tag;
            }
        }
        return;
    case Mode::Image:
        g_stats.imageBytes += 16;
        GsRasterWriteImage(q);
        if (--g_cur->loops == 0) g_cur->mode = Mode::Tag;
        return;
    }
}

}  // namespace

void PortGsConsumePath(int path, const uint8_t* data, uint32_t bytes)
{
    if (path == 3) g_chainOffset += bytes;
    if (path < 1 || path > 3) return;
    Parser& p = g_parsers[path - 1];
    g_cur = &p;
    if (p.pendingBytes) {
        const uint32_t take = std::min<uint32_t>(16 - p.pendingBytes, bytes);
        std::memcpy(p.pending + p.pendingBytes, data, take);
        p.pendingBytes += take;
        data += take;
        bytes -= take;
        if (p.pendingBytes < 16) return;
        p.pendingBytes = 0;
        Feed(p.pending);
    }
    // Os vértices da VU1 (PATH1) são quase todo o fluxo: direto ao leitor, sem as conferências de Feed.
    const bool direct = path == 1 && !g_portGsDumping;
    for (; bytes >= 16; data += 16, bytes -= 16) {
        if (direct && p.mode == Mode::Packed) PackedQword(p, data);
        else Feed(data);
    }
    if (bytes) {
        std::memcpy(p.pending, data, bytes);
        p.pendingBytes = bytes;
    }
}

void PortGsConsume(const uint8_t* data, uint32_t bytes) { PortGsConsumePath(3, data, bytes); }

void PortGsReset()
{
    PortGsThreadSync();
    for (Parser& p : g_parsers) p = Parser{};
    g_stats = PortGsStats{};
    GsRasterReset();
}

bool PortGsBetweenPackets()
{
    for (const Parser& p : g_parsers)
        if (p.mode != Mode::Tag || p.pendingBytes) return false;
    return true;
}

const PortGsStats& PortGsGetStats() { return g_stats; }

// Envios do quadro adiantado (render_frame.cpp, via patches.py) cujo FINISH ainda não chegou.
static int g_framesAhead = 0;
extern "C" int PortAheadPending(void) { return g_framesAhead; }
extern "C" void PortAheadSent(void) { g_framesAhead++; }
// Quantos quadros o jogo pode ficar à frente do desenho (SLY_FRAME_AHEAD=n; 0 espera cada quadro, como no
// PS2). Sem as threads não há o que adiantar.
extern "C" int PortAheadAllowed(void)
{
    static const int frames = [] { const char* v = std::getenv("SLY_FRAME_AHEAD"); return v ? std::atoi(v) : 1; }();
    return PortGsThreadActive() ? frames : 0;
}

void PortGsApplyFinish()
{
    if (g_framesAhead > 0) g_framesAhead--;
    reinterpret_cast<uint64_t&>(PortIoWord(kPs2GsCsr)) |= kCsrFinish;
    if (!(uint64_t(unsigned(ReadGsInterruptMask())) & kImrFinishMask)) {
        g_stats.finishInterrupts++;
        PortRaiseInterrupt(kInterruptCauseGs);
    }
}

void PortGsDmaSink(int channel, const uint8_t* data, uint32_t bytes)
{
    if (PortGsThreadSubmit(channel, data, bytes)) return;
    if (channel == PORT_DMA_GIF) PortGsConsumePath(3, data, bytes);
    else if (channel == PORT_DMA_VIF1) PortVif1Consume(data, bytes);
    else if (channel == PORT_DMA_VIF0) PortVif0Consume(data, bytes);
}

void PortGsDescribe(int path, char* out, unsigned size)
{
    if (path < 1 || path > 3) { if (size) out[0] = 0; return; }
    const Parser& p = g_parsers[path - 1];
    static const char* names[] = {"tag", "packed", "reglist", "image"};
    std::snprintf(out, size, "PATH%d %s nloop=%u nreg=%u reg=%u pend=%u", path, names[int(p.mode)], p.loops, p.nreg,
                  p.reg, p.pendingBytes);
}

// Fim de uma cadeia de DMA: no canal GIF o leitor do PATH3 deve estar entre pacotes. Fora disso o
// fluxo se desalinhou (com SLY_TRACE=3 avisa uma vez, com o endereço da cadeia).
void PortGsDmaChainEnd(int channel, uint32_t firstTag)
{
    if (channel != PORT_DMA_GIF) return;
    struct Reset { ~Reset() { g_chainOffset = 0; } } reset;
    const Parser& p = g_parsers[2];
    if (p.mode == Mode::Tag && p.pendingBytes == 0) return;
    g_stats.unalignedChains++;
    static const bool trace = [] { const char* v = std::getenv("SLY_TRACE"); return v && v[0] == '3'; }();
    static bool warned = false;
    if (trace && !warned) {
        warned = true;
        char d[96];
        PortGsDescribe(3, d, sizeof d);
        std::fprintf(stderr, "[gs] cadeia GIF em 0x%08X terminou no meio de um pacote: %s\n", firstTag, d);
        std::fprintf(stderr, "[gif] últimos qwords do PATH3 antes do primeiro tag inválido:\n");
        for (unsigned i = g_rawNext > kRawLogSize ? g_rawNext - kRawLogSize : 0; i < g_rawNext; i++) {
            uint64_t a, b;
            std::memcpy(&a, g_rawLog[i % kRawLogSize], 8);
            std::memcpy(&b, g_rawLog[i % kRawLogSize] + 8, 8);
            std::fprintf(stderr, "[gif]   %016llX %016llX\n", (unsigned long long)b, (unsigned long long)a);
        }
        const TagLog& log = g_tagLog[2];
        for (unsigned i = log.next > kTagLogSize ? log.next - kTagLogSize : 0; i < log.next; i++) {
            const TagLogEntry& e = log.entries[i % kTagLogSize];
            std::fprintf(stderr, "[gif]   +%7u nloop=%5u eop=%u flg=%u nreg=%2u regs=%016llX\n", e.offset,
                         unsigned(e.lo & 0x7FFF), unsigned((e.lo >> 15) & 1), unsigned((e.lo >> 58) & 3),
                         unsigned(e.lo >> 60), (unsigned long long)e.regs);
        }
    }
}
