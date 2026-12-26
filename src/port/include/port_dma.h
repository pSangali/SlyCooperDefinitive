// SlyCooperDefinitive — DMA do EE e scratchpad (src/port/dma.cpp).
#ifndef PORT_DMA_H
#define PORT_DMA_H

#include <cstdint>

enum PortDmaChannel {
    PORT_DMA_VIF0 = 0, PORT_DMA_VIF1 = 1, PORT_DMA_GIF = 2, PORT_DMA_FROM_IPU = 3, PORT_DMA_TO_IPU = 4,
    PORT_DMA_SIF0 = 5, PORT_DMA_SIF1 = 6, PORT_DMA_SIF2 = 7, PORT_DMA_FROM_SPR = 8, PORT_DMA_TO_SPR = 9,
};

// Recebe, em ordem, os bytes que o canal (VIF0, VIF1 ou GIF) entregaria ao hardware.
using PortDmaSink = void (*)(int channel, const uint8_t* data, uint32_t bytes);
void PortDmaSetSink(PortDmaSink sink);
// Chamado no fim de cada cadeia de origem (canal, endereço da primeira tag).
using PortDmaChainEnd = void (*)(int channel, uint32_t firstTag);
void PortDmaSetChainEnd(PortDmaChainEnd fn);
// Diagnóstico: endereços de tag/dados com os 4 bits baixos ligados (o primeiro em *first).
unsigned PortDmaUnalignedAddresses(unsigned* first);

struct PortDmaStats {
    uint64_t tags[10];
    uint64_t bytes[10];
    uint64_t otherDestinationTags;
    uint64_t overlappingDestinations;  // blocos do canal 8 cujo destino sobrepõe a origem  // tags de destino do canal 8 sem ser CNT/CNTS/END (REF deixadas por TTE)
};
const PortDmaStats& PortDmaGetStats();

extern "C" unsigned char g_portScratchpad[0x4000];

// Para o IPU (src/port/ipu.cpp): a memória de um endereço de DMA (bit 31: scratchpad) e os canais
// do scratchpad iniciados por escrita em CHCR.
extern "C" uint8_t* PortDmaMemory(uint32_t address);
extern "C" void PortDmaKickScratchpad(unsigned index);

#endif
