// SlyCooperDefinitive — caminhos até o GS (as rotinas de src/asm/graph.c que usam assembly).
//
// ResetGsPaths: no PS2 reseta o VIF1, a VU1 e o GIF. No PC não há fila de hardware: as
// transferências terminam dentro de StartDmaChain (src/port/dma.cpp). O que existe de estado são os
// registradores emulados do VIF1 e do GIF (src/port/io.cpp), que aqui voltam a zero, como depois
// de um reset.
// WaitGsPaths: espera DMA 1 e 2, VIF1, VU1 e o GIF ficarem livres; no PC já estão. Retorna 0.
#include <cstdint>
#include <cstring>

#include "port_io.h"
#include "port_gs_thread.h"

namespace {
constexpr uint32_t kVif1Registers = 0x10003C00u;  // VIF1_STAT .. fim do bloco do VIF1
constexpr uint32_t kGifRegisters = 0x10003000u;   // GIF_CTRL .. fim do bloco do GIF
constexpr uint32_t kBlockBytes = 0x100u;
}  // namespace

extern "C" void ResetGsPaths(void)
{
    PortGsThreadSync();
    std::memset(reinterpret_cast<void*>(uintptr_t(PortIoAddress(kVif1Registers))), 0, kBlockBytes);
    std::memset(reinterpret_cast<void*>(uintptr_t(PortIoAddress(kGifRegisters))), 0, kBlockBytes);
}

extern "C" int WaitGsPaths(void)
{
    PortGsThreadSync();  // com o caminho do GS na sua thread: espera a fila esvaziar
    return 0;
}
