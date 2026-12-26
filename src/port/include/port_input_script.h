// SlyCooperDefinitive — roteiro de entradas do controle (src/port/input_script.cpp).
//
// Um arquivo de texto com uma linha por trecho de entrada:
//     <quadro> <duração> [BOTÃO ...] [lx=N] [ly=N] [rx=N] [ry=N]
// O trecho vale do quadro dado por <duração> quadros. Botões: SELECT L3 R3 START UP RIGHT DOWN LEFT
// L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE (os nomes do DualShock 2). Eixos 0..255 (128 = centro).
// Trechos que se sobrepõem somam os botões; para um eixo vale o último trecho do arquivo.
// Mouse: mx=N e my=N (passos por quadro, com sinal, Y para cima), mw=N (dentes da roda, no primeiro quadro) e os botões
// M1 (esquerdo) M2 (direito) M3 (meio) M4 M5 (laterais).
// WALK: a tecla de andar devagar.
// '#' começa um comentário. Serve para testes automáticos e para reproduzir uma sessão.
#ifndef PORT_INPUT_SCRIPT_H
#define PORT_INPUT_SCRIPT_H

#include <string>

#include "port_input.h"
#include "port_pad.h"

// Lê o roteiro (substitui o anterior). Em erro devolve false e escreve a linha e o motivo.
bool PortInputScriptParse(const std::string& text, std::string* error);
bool PortInputScriptLoad(const char* path, std::string* error);
// O estado do controle no quadro dado (repouso fora dos trechos).
PortPadState PortInputScriptStateAt(int frame);
PortHostPad PortInputScriptMouseAt(int frame);  // só os campos do mouse
bool PortInputScriptWalkAt(int frame);
// Quadro depois do último trecho (0 sem roteiro).
int PortInputScriptEnd();

#endif
