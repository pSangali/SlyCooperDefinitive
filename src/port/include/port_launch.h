// SlyCooperDefinitive — abertura do jogo sem console (launch.cpp).
#ifndef PORT_LAUNCH_H
#define PORT_LAUNCH_H

#include <string>

std::string PortLaunchFolder();                   // a pasta do executável; sem console, manda as mensagens para jogo.log
std::string PortLaunchDisc(const char* asked);    // o disco pedido ou o achado; "" se não há
void PortLaunchFailed();                          // avisa numa caixa que o jogo fechou por erro (só para quem joga)

#endif
