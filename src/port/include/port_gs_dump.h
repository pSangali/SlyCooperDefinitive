// SlyCooperDefinitive — grava os comandos do GS no formato de gravação do PCSX2 (src/port/gs_dump.cpp).
#ifndef PORT_GS_DUMP_H
#define PORT_GS_DUMP_H

#include <cstdint>

// SLY_GS_DUMP=<arquivo.gs>: liga. SLY_GS_DUMP_FROM=n: VBLANK em que começa. SLY_GS_DUMP_FRAMES=n: quantos grava.
bool PortGsDumpWanted();
extern bool g_portGsDumping;                                // gravando agora
void PortGsDumpQword(int path, const uint8_t* qword);       // path 0..2, antes de o qword ser lido
void PortGsDumpPacketEnd(int path);                         // o pacote (EOP) terminou
void PortGsDumpReg(uint8_t address, uint64_t value);        // último valor de cada registrador geral
void PortGsDumpVblank(bool betweenPackets);                 // no VBLANK; betweenPackets: nenhum caminho no meio de um pacote

#endif
