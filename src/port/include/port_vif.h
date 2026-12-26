// SlyCooperDefinitive — leitores dos códigos VIF dos canais VIF0 e VIF1 (src/port/vif.cpp).
#ifndef PORT_VIF_H
#define PORT_VIF_H

#include <cstdint>

struct PortVifStats {
    uint64_t codes;         // códigos VIF lidos
    uint64_t directs;       // DIRECT/DIRECTHL
    uint64_t directBytes;   // bytes entregues ao GS pelo PATH2
    uint64_t mpgs;
    uint64_t unpacks;
    uint64_t unpackWords;   // palavras de UNPACK (VIF0: escritas na VU0; VIF1: puladas, a VU1 ainda não executa)
    uint64_t microCalls;    // MSCAL/MSCALF/MSCNT (a VU1 ainda não executa)
    uint64_t interrupts;    // bits i (interrupção do VIF)
};

// Bytes do canal VIF0 (múltiplo de 4, em qualquer partição).
void PortVif0Consume(const uint8_t* data, uint32_t bytes);
void PortVif0Reset();
const PortVifStats& PortVif0GetStats();
const uint8_t* PortVu0MicroMemory();  // 4 KiB, escritos por MPG
const uint8_t* PortVu0DataMemory();   // 4 KiB, escritos por UNPACK

// Bytes do canal VIF1 (múltiplo de 4, em qualquer partição).
void PortVif1Consume(const uint8_t* data, uint32_t bytes);
void PortVif1Reset();
const PortVifStats& PortVif1GetStats();
const uint8_t* PortVu1MicroMemory();  // 16 KiB, escritos por MPG

#endif
