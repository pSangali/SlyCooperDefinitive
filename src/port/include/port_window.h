// SlyCooperDefinitive — janela, teclado e controles pelo SDL3 (src/port/host_window.cpp).
#ifndef PORT_WINDOW_H
#define PORT_WINDOW_H

// Abre a janela (640x480 vezes scale) e o primeiro controle que o SDL reconhecer.
bool PortWindowOpen(const char* title, int scale);
// Uma vez por VBLANK, na thread do jogo: eventos, entrada para o jogo e o quadro exibido na tela.
void PortWindowFrame(bool input);
bool PortWindowIsOpen();
// O formato da tela mudou: a janela (fora da tela cheia) toma a largura dele.
void PortWindowFitAspect();
// Largura da tela pedida (SLY_ASPECT) sobre a de 4:3; 1 = como o PS2. Definida em video_settings.cpp,
// lida também pelo código do jogo (PortWide, tools/port/patches.py). Depois do início só o menu muda, na thread do jogo.
extern "C" float g_portWideScale;

#endif
