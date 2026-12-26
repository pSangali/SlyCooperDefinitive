// Teste do DMA (src/port/dma.cpp): tipos de tag da cadeia de origem, ida e volta do scratchpad.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "port_dma.h"
#include "port_io.h"

extern "C" {
void* GetDmaChannel(unsigned index);
int ResetDmaController(int mode);
void StartDmaChain(void* channel, void* tagAddress);
void StartDmaChainToMemory(void* channel);
}

static std::vector<uint8_t> g_got;
static void Sink(int channel, const uint8_t* data, uint32_t bytes)
{
    if (channel == PORT_DMA_GIF || channel == PORT_DMA_VIF1) g_got.insert(g_got.end(), data, data + bytes);
}

static uint64_t Tag(uint32_t id, uint32_t qwc, const void* addr)
{
    return uint64_t(qwc) | (uint64_t(id) << 28) | (uint64_t(uint32_t(uintptr_t(addr))) << 32);
}

struct alignas(16) Q { uint32_t w[4]; };

int main()
{
    int fails = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FALHA: %s\n", what); ++fails; } };
    PortDmaSetSink(Sink);
    ResetDmaController(1);
    check(GetDmaChannel(2) == reinterpret_cast<void*>(uintptr_t(PortIoAddress(0x1000A000))), "canal GIF no mapa de E/S");
    check(GetDmaChannel(10) == nullptr, "canal inexistente");

    // Dados A..F (um quadword cada, marcados pela primeira palavra).
    alignas(16) static Q data[6];
    for (int i = 0; i < 6; i++) data[i] = Q{{0xA0u + i, 0, 0, 0}};
    // Cadeia: cnt(1: A) -> next(1: B) -> [sub] ref(C) -> call(0 -> sub2) ... ret ... end(1: F)
    alignas(16) static Q chain[16], sub[8], sub2[4];
    auto put = [](Q* q, uint64_t lo) { std::memcpy(q, &lo, 8); q->w[2] = q->w[3] = 0; };
    put(&chain[0], Tag(1, 1, nullptr)); chain[1] = data[0];               // cnt A
    put(&chain[2], Tag(2, 1, sub)); chain[3] = data[1];                   // next B -> sub
    put(&sub[0], Tag(3, 1, &data[2]));                                    // ref C
    put(&sub[1], Tag(5, 0, sub2));                                        // call sub2
    put(&sub2[0], Tag(6, 1, nullptr)); sub2[1] = data[3];                 // ret D
    put(&sub[2], Tag(0, 1, &data[4]));                                    // refe E (fim)
    void* gif = GetDmaChannel(2);
    StartDmaChain(gif, chain);
    const uint32_t expect[] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4};
    check(g_got.size() == 5 * 16, "5 quadwords entregues ao GIF");
    for (int i = 0; i < 5 && g_got.size() == 80; i++) {
        uint32_t w; std::memcpy(&w, &g_got[i * 16], 4);
        if (w != expect[i]) { std::printf("FALHA: ordem no quadword %d (0x%X)\n", i, w); ++fails; }
    }
    check((*reinterpret_cast<uint32_t*>(gif) & 0x100) == 0, "STR limpo ao terminar");

    // VIF1 com TTE: os 8 bytes altos de cada tag vêm antes dos dados.
    g_got.clear();
    alignas(16) static Q vchain[2];
    put(&vchain[0], Tag(7, 1, nullptr)); vchain[0].w[2] = 0x11111111; vchain[0].w[3] = 0x22222222; vchain[1] = data[5];
    uint32_t* vif1 = static_cast<uint32_t*>(GetDmaChannel(1));
    vif1[0] |= 0x40;  // TTE
    StartDmaChain(vif1, vchain);
    uint32_t w[3] = {};
    if (g_got.size() == 24) std::memcpy(w, g_got.data(), 4), std::memcpy(w + 1, g_got.data() + 4, 4), std::memcpy(w + 2, g_got.data() + 8, 4);
    check(g_got.size() == 24 && w[0] == 0x11111111 && w[1] == 0x22222222 && w[2] == 0xA5, "VIF1 com TTE");

    // Ida ao scratchpad com TTE (leiaute de StartToSprChain) e volta pela cadeia de destino.
    alignas(16) static Q blockA[2], blockB[1], outA[2], outB[1];
    blockA[0] = Q{{1, 2, 3, 4}}; blockA[1] = Q{{5, 6, 7, 8}}; blockB[0] = Q{{9, 10, 11, 12}};
    alignas(64) static Q tags[2];
    put(&tags[0], Tag(3, 2, blockA)); put(&tags[1], Tag(0, 1, blockB));
    uint32_t* toSpr = static_cast<uint32_t*>(GetDmaChannel(9));
    toSpr[0] |= 0x40;
    toSpr[0x80 / 4] = uint32_t(uintptr_t(g_portScratchpad)) | 0x80000000u;
    StartDmaChain(toSpr, tags);
    check(std::memcmp(g_portScratchpad + 16, blockA, 32) == 0 && std::memcmp(g_portScratchpad + 64, blockB, 16) == 0, "blocos no scratchpad após as tags");
    // Volta: tags cnt/end escritas no lugar das tags de ida, como StartFromSprChain.
    uint64_t back0 = Tag(1, 2, outA), back1 = Tag(7, 1, outB);
    std::memcpy(g_portScratchpad + 0, &back0, 8); std::memcpy(g_portScratchpad + 48, &back1, 8);
    uint32_t* fromSpr = static_cast<uint32_t*>(GetDmaChannel(8));
    fromSpr[0x80 / 4] = uint32_t(uintptr_t(g_portScratchpad)) | 0x80000000u;
    StartDmaChainToMemory(fromSpr);
    check(std::memcmp(outA, blockA, 32) == 0 && std::memcmp(outB, blockB, 16) == 0, "volta do scratchpad");

    std::printf("dma: %s\n", fails ? "FALHOU" : "ok");
    return fails ? 1 : 0;
}
