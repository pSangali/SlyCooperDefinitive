// SlyCooperDefinitive — registradores do PS2 em memória do processo (src/port/io.cpp).
#ifndef PORT_IO_H
#define PORT_IO_H

#include <cstdint>

extern "C" unsigned int PortIoAddress(unsigned int ps2Address);
// A palavra de 32 bits do registrador num endereço do PS2.
uint32_t& PortIoWord(uint32_t ps2Address);

extern uint8_t g_portVu1Data[0x4000];

// Endereços usados pelo port.
constexpr uint32_t kPs2GsCsr = 0x12001000u;
constexpr uint32_t kPs2Vif1Fbrst = 0x10003C10u;
constexpr uint32_t kPs2GifMode = 0x10003010u;

#endif
