// SlyCooperDefinitive — heap, imagem do executável e $gp (src/port/memory_image.cpp).
#ifndef PORT_MEMORY_IMAGE_H
#define PORT_MEMORY_IMAGE_H

#include <cstdint>

constexpr uint32_t kPortCodeImageBase = 0x100000;    // onde o PS2 carrega o executável
constexpr uint32_t kPortCodeImageBytes = 0x200000;   // cobre texto e dados até 0x300000

extern "C" unsigned char g_portCodeImage[kPortCodeImageBytes];

// Carrega o executável da ISO (somente leitura) na imagem, como o PS2 o carrega.
bool PortLoadCodeImage(const char* isoPath);

#endif
