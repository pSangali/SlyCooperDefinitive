// SlyCooperDefinitive — a VU1: interpretador do microcódigo (src/port/vu1.cpp).
//
// O microcódigo é o que o jogo envia pelo VIF1 (MPG) a partir do código lido da ISO; este módulo só
// executa as instruções. Modelo de tempo: um par por ciclo, com as esperas que o hardware faz
// (leitura de campo de VF escrito pelo FMAC há menos de 4 ciclos, Q de DIV/SQRT/RSQRT, P do EFU),
// as flags MAC/status/clip visíveis 4 ciclos depois, o I visto a partir do par seguinte, e um
// slot de atraso nos desvios e no bit E (docs/VU_MICROCODE.md do decomp, "The timing...").
#ifndef PORT_VU1_H
#define PORT_VU1_H

#include <cstdint>

struct PortVu1Stats {
    uint64_t runs;       // MSCAL/MSCALF/MSCNT executados
    uint64_t pairs;      // pares de instruções executados
    uint64_t cycles;     // ciclos, com as esperas
    uint64_t kicks;      // XGKICK
    uint64_t kickBytes;  // bytes entregues ao GS pelo PATH1
    double seconds;      // tempo de relógio dentro da VU1 (inclui os kicks)
    double kickSeconds;  // parte do tempo entregando pacotes ao GS
    uint64_t jitBlocks;     // blocos recompilados para x86
    uint64_t jitRevived;    // blocos reaproveitados depois que o MPG trouxe o mesmo código de volta
    uint64_t jitFallbacks;  // programas terminados pelo interpretador (padrão que o recompilador não trata)
};

struct PortVu1State {
    uint32_t vf[32][4];  // bits IEEE de cada campo (x, y, z, w)
    uint32_t acc[4];
    uint16_t vi[16];
    uint32_t i, q, p, r;
    uint32_t mac, status, clip;  // valores visíveis agora
    uint32_t pc;                 // em bytes na memória de microprograma
};

// Executa a partir de `address` (bytes) até o par com bit E e o seguinte.
// top/itop: os valores que XTOP e XITOP leem (o VIF1 os define em MSCAL).
void PortVu1Run(uint32_t address, uint32_t top, uint32_t itop);
// MSCNT: continua de onde o último programa parou.
void PortVu1Continue(uint32_t top, uint32_t itop);
void PortVu1Reset();

uint8_t* PortVu1DataMemory();   // 16 KiB
uint8_t* PortVu1MicroWritable();  // 16 KiB (escritos pelo MPG do VIF1)
void PortVu1MicroChanged();       // o MPG escreveu na memória de microprograma
const PortVu1Stats& PortVu1GetStats();
PortVu1State& PortVu1GetState();  // para testes e diagnóstico

#endif
