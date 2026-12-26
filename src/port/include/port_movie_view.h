// SlyCooperDefinitive — o quadro do vídeo em alta para a exibição (src/port/movies.cpp, gs_display.cpp).
#ifndef PORT_MOVIE_VIEW_H
#define PORT_MOVIE_VIEW_H

#include <cstdint>
#include <memory>
#include <vector>

struct PortMovieView {
    std::shared_ptr<const std::vector<uint8_t>> nv12;  // w x h de brilho, depois w x h/2 de cor (BT.709, faixa de TV)
    uint32_t w = 0, h = 0;
    uint32_t outW = 0, outH = 0;    // o quadro exibido, na proporção da tela
    float x0 = 0, y0 = 0, step = 1; // canto do quadro exibido e tamanho de um pixel dele, em pixels do vídeo; fora do vídeo é preto
};
// A cada quadro exibido: o que mostrar no lugar do quadro do GS; falso se nada. `shownBase` é o FBP exibido: depois do fim, a
// última imagem fica até o jogo mostrar outro quadro.
bool PortMovieCurrent(uint32_t shownBase, PortMovieView* view);

#endif
