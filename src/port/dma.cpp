// SlyCooperDefinitive — DMA do EE (substitui src/sdk/dma.c) e o scratchpad.
//
// Os registradores de cada canal ficam no mapa de E/S (src/port/io.cpp), nos mesmos endereços do
// PS2, então GetDmaChannel e os acessos diretos do jogo (EE_REGISTER) veem os mesmos dados.
// Transferências terminam na hora (WaitDmaChannel volta 0, o bit STR fica limpo):
//   VIF1, GIF: cadeia de origem (refe, cnt, next, ref, refs, call, ret, end) percorrida tag a tag;
//     cada trecho de dados vai para o consumidor de vídeo (PortDmaSetSink). Com TTE, o VIF recebe
//     a metade alta de cada tag (os dois códigos VIF), como no hardware.
//   para o scratchpad (9): cadeia de origem com destino sequencial no scratchpad (SADR); com TTE
//     cada tag inteira (16 bytes) é copiada antes dos dados, que é o leiaute que StartToSprChain usa.
//   do scratchpad (8): cadeia de destino lida no próprio scratchpad (cnt/cnts/end), os dados indo
//     para o endereço de cada tag.
// Endereço com o bit 31 (DMA_MADR_SPR) aponta para o scratchpad; os outros são ponteiros do
// processo de 32 bits.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "port_dma.h"
#include "port_io.h"

extern "C" {
alignas(64) unsigned char g_portScratchpad[0x4000];
}

namespace {

constexpr uint32_t kChannelBase[10] = {
    0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
    0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400,
};
constexpr uint32_t kDmaCtrl = 0x1000E000;
constexpr uint32_t kChcrStr = 0x100;
constexpr uint32_t kChcrTte = 0x40;
constexpr uint32_t kMadrSpr = 0x80000000u;
constexpr uint32_t kMaxTags = 1u << 22;  // proteção contra cadeia circular

struct Channel {  // o bloco de registradores (src/sdk/dma.c)
    uint32_t chcr; uint32_t pad04[3];
    uint32_t madr; uint32_t pad14[3];
    uint32_t qwc; uint32_t pad24[3];
    uint32_t tadr; uint32_t pad34[3];
    uint32_t asr0; uint32_t pad44[3];
    uint32_t asr1; uint32_t pad54[11];
    uint32_t sadr;
};
static_assert(offsetof(Channel, sadr) == 0x80, "SADR em +0x80");

PortDmaSink g_sink = nullptr;
PortDmaChainEnd g_chainEnd = nullptr;
PortDmaStats g_stats = {};

[[noreturn]] void Fatal(const char* what, uint32_t value)
{
    std::fprintf(stderr, "[dma] %s (0x%08X)\n", what, value);
    std::abort();
}

// Deslocamento no scratchpad de um endereço com o bit 31: o jogo monta (base do buffer | bit 31),
// e o hardware aceita também o deslocamento cru (0 a 0x3FFF).
uint32_t SprOffset(uint32_t address)
{
    const uint32_t a = address & ~kMadrSpr;
    if (a < sizeof g_portScratchpad) return a;
    const uint32_t base = uint32_t(uintptr_t(g_portScratchpad));
    if (a >= base && a - base < sizeof g_portScratchpad) return a - base;
    Fatal("endereço fora do scratchpad", address);
}

uint32_t g_unalignedAddresses = 0;
uint32_t g_firstUnaligned = 0;

uint8_t* Memory(uint32_t address)
{
    if (address & 0xF) {
        if (!g_unalignedAddresses++) g_firstUnaligned = address;
    }
    if (address & kMadrSpr) return g_portScratchpad + SprOffset(address);
    return reinterpret_cast<uint8_t*>(uintptr_t(address));
}

int IndexOf(const Channel* ch)
{
    for (int i = 0; i < 10; i++)
        if (reinterpret_cast<uintptr_t>(ch) == PortIoAddress(kChannelBase[i])) return i;
    Fatal("canal DMA desconhecido", uint32_t(reinterpret_cast<uintptr_t>(ch)));
}

void Deliver(int channel, const uint8_t* data, uint32_t bytes, Channel* ch)
{
    if (bytes == 0) return;
    if (channel == PORT_DMA_TO_SPR) {
        const uint32_t off = SprOffset(ch->sadr | kMadrSpr);
        if (off + bytes > sizeof g_portScratchpad) Fatal("escrita além do scratchpad", ch->sadr);
        std::memcpy(g_portScratchpad + off, data, bytes);
        ch->sadr += bytes;
        return;
    }
    g_stats.bytes[channel] += bytes;
    if (g_sink) g_sink(channel, data, bytes);
}

// Cadeia de origem: VIF0/VIF1/GIF/para o scratchpad.
void RunSourceChain(int channel, Channel* ch)
{
    uint32_t tadr = ch->tadr;
    uint32_t stack[2];
    int depth = 0;
    const bool tte = (ch->chcr & kChcrTte) != 0;
    for (uint32_t n = 0;; n++) {
        if (n >= kMaxTags) Fatal("cadeia DMA não termina", tadr);
        const uint8_t* tag = Memory(tadr);
        uint64_t lo;
        std::memcpy(&lo, tag, 8);
        const uint32_t qwc = uint32_t(lo & 0xFFFF);
        const uint32_t id = uint32_t(lo >> 28) & 7;
        const uint32_t addr = uint32_t(lo >> 32);
        const uint32_t bytes = qwc * 16;
        g_stats.tags[channel]++;
        if (tte) {
            if (channel == PORT_DMA_TO_SPR) Deliver(channel, tag, 16, ch);
            else Deliver(channel, tag + 8, 8, ch);
        }
        const uint32_t after = tadr + 16;  // dados que seguem a tag
        switch (id) {
        case 0:  // refe
            Deliver(channel, Memory(addr), bytes, ch);
            ch->tadr = after;
            return;
        case 1:  // cnt
            Deliver(channel, Memory(after), bytes, ch);
            tadr = after + bytes;
            break;
        case 2:  // next
            Deliver(channel, Memory(after), bytes, ch);
            tadr = addr;
            break;
        case 3:  // ref
        case 4:  // refs
            Deliver(channel, Memory(addr), bytes, ch);
            tadr = after;
            break;
        case 5:  // call
            Deliver(channel, Memory(after), bytes, ch);
            if (depth == 2) Fatal("call com a pilha de endereços cheia", tadr);
            stack[depth++] = after + bytes;
            tadr = addr;
            break;
        case 6:  // ret
            Deliver(channel, Memory(after), bytes, ch);
            if (depth == 0) {
                ch->tadr = after + bytes;
                return;
            }
            tadr = stack[--depth];
            break;
        case 7:  // end
            Deliver(channel, Memory(after), bytes, ch);
            ch->tadr = after + bytes;
            return;
        }
    }
}

// Cadeia de destino a partir do scratchpad (canal 8). Só END (7) termina a cadeia; qualquer outro
// ID transfere QWC qwords para ADDR e lê a tag seguinte logo depois dos dados, como CNT. O jogo
// depende disso: StartToSprChain manda os blocos com TTE, então cada bloco fica no scratchpad
// precedido pela sua própria tag REF (ADDR = de onde veio), e StartFromSprChain reescreve só as tags
// dos últimos blocos antes de começar a volta pelo primeiro; os blocos de entrada voltam ao lugar de
// origem. (O PCSX2, usado como referência, faz o mesmo: IDs sem caso próprio seguem como CNT.)
void RunFromSprChain(Channel* ch)
{
    for (uint32_t n = 0;; n++) {
        if (n >= kMaxTags) Fatal("cadeia do scratchpad não termina", ch->sadr);
        const uint32_t off = SprOffset(ch->sadr | kMadrSpr);
        if (off + 16 > sizeof g_portScratchpad) Fatal("tag além do scratchpad", ch->sadr);
        uint64_t lo;
        std::memcpy(&lo, g_portScratchpad + off, 8);
        const uint32_t qwc = uint32_t(lo & 0xFFFF);
        const uint32_t id = uint32_t(lo >> 28) & 7;
        const uint32_t addr = uint32_t(lo >> 32);
        const uint32_t bytes = qwc * 16;
        if (off + 16 + bytes > sizeof g_portScratchpad) Fatal("dados além do scratchpad", ch->sadr);
        if (std::getenv("SLY_TRACE") && std::atoi(std::getenv("SLY_TRACE")) >= 3)
            std::fprintf(stderr, "[dma] canal 8 tag %u em spr+0x%X: id %u qwc %u addr 0x%08X\n", n, off, id, qwc, addr);
        {
            // O DMAC copia qword a qword em ordem crescente: o mesmo resultado mesmo quando o destino
            // se sobrepõe à origem (o destino de um bloco pode estar no próprio scratchpad).
            uint8_t* dst = static_cast<uint8_t*>(Memory(addr));
            const uint8_t* src = g_portScratchpad + off + 16;
            if (dst < src + bytes && src < dst + bytes) {
                g_stats.overlappingDestinations++;
                static bool logged = false;
                if (!logged && std::getenv("SLY_TRACE")) {
                    logged = true;
                    std::fprintf(stderr, "[dma] canal 8: destino 0x%08X sobrepõe a origem (tag 0x%08X, %u bytes)\n",
                                 addr, uint32_t(lo), bytes);
                }
            }
            for (uint32_t q = 0; q < bytes; q += 16) std::memmove(dst + q, src + q, 16);
        }
        g_stats.tags[PORT_DMA_FROM_SPR]++;
        g_stats.bytes[PORT_DMA_FROM_SPR] += bytes;
        ch->sadr += 16 + bytes;
        if (id == 7) return;  // end
        if (id != 0 && id != 1) g_stats.otherDestinationTags++;
    }
}

}  // namespace

void PortDmaSetSink(PortDmaSink sink) { g_sink = sink; }
void PortDmaSetChainEnd(PortDmaChainEnd fn) { g_chainEnd = fn; }
unsigned PortDmaUnalignedAddresses(unsigned* first)
{
    if (first) *first = g_firstUnaligned;
    return g_unalignedAddresses;
}
const PortDmaStats& PortDmaGetStats() { return g_stats; }

extern "C" {

void* GetDmaChannel(unsigned index)
{
    if (index >= 10) return nullptr;
    return reinterpret_cast<void*>(uintptr_t(PortIoAddress(kChannelBase[index])));
}

int ResetDmaController(int mode)
{
    static const int kReset[] = {0, 1, 2, 3, 4, 8, 9};
    uint32_t& ctrl = PortIoWord(kDmaCtrl);
    const int wasEnabled = int(ctrl & 1);
    for (int i : kReset) std::memset(GetDmaChannel(unsigned(i)), 0, sizeof(Channel));
    ctrl = mode == 1 ? 1u : 0u;
    return wasEnabled;
}

void StartDmaChain(void* channel, void* tagAddress)
{
    auto* ch = static_cast<Channel*>(channel);
    const int index = IndexOf(ch);
    if (uint32_t(uintptr_t(tagAddress)) != 0xFFFFFFFFu) ch->tadr = uint32_t(uintptr_t(tagAddress));
    ch->qwc = 0;
    // Como o StartDmaChain da biblioteca (src/sdk/dma.c): modo cadeia, da memória, STR; TTE fica.
    ch->chcr = (ch->chcr & ~0xCu) | kChcrStr | 0x4u | 0x1u;
    static const bool trace = [] { const char* v = std::getenv("SLY_TRACE"); return v && v[0] == '3'; }();
    const uint32_t start = ch->tadr;
    const uint64_t before = g_stats.bytes[index];
    RunSourceChain(index, ch);
    if (trace)
        std::fprintf(stderr, "[dma] canal %d chcr 0x%X cadeia em 0x%08X: %llu bytes\n", index, unsigned(ch->chcr), start,
                     (unsigned long long)(g_stats.bytes[index] - before));
    if (g_chainEnd) g_chainEnd(index, start);
    ch->chcr &= ~kChcrStr;
}

// Modo normal iniciado pelo próprio jogo com uma escrita em CHCR (graph.c, SendDrawRegisterWrites):
// no PC os registradores são memória, então o patch chama esta função logo depois da escrita. Envia
// QWC qwords a partir de MADR e desliga STR, como o canal ao terminar.
void PortDmaStartNormal(unsigned index)
{
    auto* ch = static_cast<Channel*>(GetDmaChannel(index));
    if (!ch || !(ch->chcr & kChcrStr)) return;
    if (((ch->chcr >> 2) & 3) != 0) Fatal("PortDmaStartNormal fora do modo normal", ch->chcr);
    const uint32_t bytes = (ch->qwc & 0xFFFF) * 16;
    Deliver(int(index), Memory(ch->madr), bytes, ch);
    ch->madr += bytes;
    ch->qwc = 0;
    if (g_chainEnd) g_chainEnd(int(index), ch->madr - bytes);
    ch->chcr &= ~kChcrStr;
}

// Memória de um endereço de DMA (bit 31: scratchpad), para o IPU (src/port/ipu.cpp).
uint8_t* PortDmaMemory(uint32_t address) { return Memory(address); }

// Canais do scratchpad iniciados por uma escrita em CHCR (as cópias do decodificador de vídeo):
// 9 (para o scratchpad) em modo normal ou cadeia, 8 (do scratchpad) em modo normal.
void PortDmaKickScratchpad(unsigned index)
{
    auto* ch = static_cast<Channel*>(GetDmaChannel(index));
    if (!ch || !(ch->chcr & kChcrStr)) return;
    const uint32_t mode = (ch->chcr >> 2) & 3;
    if (index == PORT_DMA_TO_SPR && mode == 1) {
        RunSourceChain(int(index), ch);
    } else if (index == PORT_DMA_TO_SPR && mode == 0) {
        const uint32_t bytes = (ch->qwc & 0xFFFF) * 16;
        Deliver(int(index), Memory(ch->madr), bytes, ch);
        ch->madr += bytes;
        ch->qwc = 0;
    } else if (index == PORT_DMA_FROM_SPR && mode == 0) {
        const uint32_t bytes = (ch->qwc & 0xFFFF) * 16;
        const uint32_t off = SprOffset(ch->sadr | kMadrSpr);
        if (off + bytes > sizeof g_portScratchpad) Fatal("leitura além do scratchpad", ch->sadr);
        std::memmove(Memory(ch->madr), g_portScratchpad + off, bytes);
        ch->madr += bytes;
        ch->sadr += bytes;
        ch->qwc = 0;
    } else if (index == PORT_DMA_FROM_SPR && mode == 1) {
        RunFromSprChain(ch);
    } else {
        Fatal("canal do scratchpad em modo sem suporte", ch->chcr);
    }
    ch->chcr &= ~kChcrStr;
}

void StartDmaChainToMemory(void* channel)
{
    auto* ch = static_cast<Channel*>(channel);
    if (IndexOf(ch) != PORT_DMA_FROM_SPR) Fatal("cadeia para a memória fora do canal 8", 0);
    ch->chcr |= kChcrStr;
    RunFromSprChain(ch);
    ch->chcr &= ~kChcrStr;
}

int WaitDmaChannel(void* channel, int mode, int timeout)
{
    (void)channel;
    (void)mode;
    (void)timeout;
    return 0;  // as transferências já terminaram
}

}  // extern "C"
