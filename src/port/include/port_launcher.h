// SlyCooperDefinitive — a tela que abre antes do jogo (launcher.cpp): disco, configurações e Jogar.
#ifndef PORT_LAUNCHER_H
#define PORT_LAUNCHER_H

#include <string>

enum class PortLauncherResult { Play, Quit, Unavailable /* a tela não abriu: segue sem ela */ };

// `disc` (UTF-8) entra com o disco achado, ou "", e sai com o escolhido. rightDisc confere um arquivo.
PortLauncherResult PortLauncherRun(std::string* disc, bool (*rightDisc)(const std::string&));
bool PortLauncherPlayed();  // o jogo veio do launcher: a janela dele toma o lugar da outra, na frente

#endif
