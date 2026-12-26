// SlyCooperDefinitive — controle do jogo (src/port/pad.cpp), alimentado pela entrada do PC.
#ifndef PORT_PAD_H
#define PORT_PAD_H

#include <cstdint>

// O estado de um controle analógico: botões (bit ligado = apertado, na ordem do enum PadButton do jogo:
// a parte alta é o primeiro byte de botões do relatório, SELECT..LEFT; a baixa, L2..SQUARE), os eixos
// direito X/Y e esquerdo X/Y (0..255, 0x80 = centro) e as 12 pressões (0..255).
struct PortPadState {
    uint16_t buttons;
    uint8_t axes[4];
    uint8_t pressure[12];
};

void PortPadSetState(const PortPadState* state);
void PortPadSetConnected(bool connected);
// Os 6 bytes de vibração que o jogo enviou por último.
void PortPadGetActuators(uint8_t out[6]);

#endif
