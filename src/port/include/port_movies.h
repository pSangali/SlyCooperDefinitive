// SlyCooperDefinitive — vídeos da história em alta definição (src/port/movies.cpp).
#ifndef PORT_MOVIES_H
#define PORT_MOVIES_H

#ifdef __cplusplus
extern "C" {
#endif
// Chamadas do tocador do jogo (tools/port/patches.py). O vídeo do disco segue decodificado e dá o tempo e o som.
void PortMovieBegin(int movie);                                    // abre <SLY_VIDEOS>/NN.mp4, se existir
void PortMoviePicture(const unsigned char* picture, int width, int height, int index);  // o próximo quadro, pronto para exibir
void PortMovieShown(void);                                         // ele foi para a tela
void PortMovieEnd(void);
#ifdef __cplusplus
}
#endif

#endif
