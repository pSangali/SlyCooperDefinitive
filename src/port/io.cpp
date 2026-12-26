// SlyCooperDefinitive — mapa dos registradores de hardware do PS2 em memória do processo.
//
// tools/port/prepare_decomp.py troca cada endereço de registrador do decomp por
// PortIoAddress(endereço). As regiões conhecidas viram blocos de memória do processo:
//   0x10000000-0x1000FFFF  registradores do EE (DMA, GIF, VIF, IPU)  -> g_portEeIo
//   0x1100C000-0x1100FFFF  memória de dados da VU1 (16 KiB)          -> g_portVu1Data
//   0x12000000-0x12001FFF  registradores privilegiados do GS         -> g_portGsPriv
// Um endereço fora delas é um erro do port: o processo para com a mensagem, em vez de seguir com
// um ponteiro inválido. Os efeitos de hardware (DMA, GS) são feitos por src/port/dma.cpp e pelo
// backend de vídeo; aqui só existe o armazenamento.
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "port_io.h"

alignas(64) uint8_t g_portEeIo[0x10000];
alignas(64) uint8_t g_portVu1Data[0x4000];
alignas(64) uint8_t g_portGsPriv[0x2000];

extern "C" unsigned int PortIoAddress(unsigned int ps2Address)
{
    if (ps2Address >= 0x10000000u && ps2Address < 0x10010000u)
        return unsigned(uintptr_t(g_portEeIo + (ps2Address - 0x10000000u)));
    if (ps2Address >= 0x1100C000u && ps2Address < 0x11010000u)
        return unsigned(uintptr_t(g_portVu1Data + (ps2Address - 0x1100C000u)));
    if (ps2Address >= 0x12000000u && ps2Address < 0x12002000u)
        return unsigned(uintptr_t(g_portGsPriv + (ps2Address - 0x12000000u)));
    std::fprintf(stderr, "[io] endereço de hardware sem mapa: 0x%08X\n", ps2Address);
    std::abort();
}

uint32_t& PortIoWord(uint32_t ps2Address)
{
    return *reinterpret_cast<uint32_t*>(uintptr_t(PortIoAddress(ps2Address)));
}
