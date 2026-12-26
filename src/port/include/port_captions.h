// SlyCooperDefinitive — legendas das falas que só existem em voz (src/port/captions.cpp).
#ifndef PORT_CAPTIONS_H
#define PORT_CAPTIONS_H

#ifdef __cplusplus
extern "C" {
#endif
// A legenda da fala em curso, em Latin-1, ou NULL. Vale até a próxima chamada e pode ser modificada.
char* PortCaptionVoice(void);
// Escreve a legenda do vídeo dentro do quadro decodificado (blocos de 16x16 RGBA, coluna por coluna).
void PortCaptionMovie(unsigned char* picture, int width, int height, int pictureIndex, int movie);
// O mesmo num quadro NV12 em alta (src/port/movies.cpp), com a última linha acima de `bottom`.
void PortCaptionMovieHd(unsigned char* nv12, int width, int height, int bottom, int pictureIndex, int movie);
// Guarda a fonte de texto da fase para os vídeos (imagem PSMT4 de `side` x `side`, paleta de 16 cores RGBA).
void PortCaptionFont(const unsigned char* pixels, int side, const unsigned char* palette, const void* glyphs, int count, int height);
#ifdef __cplusplus
}
#endif

#endif
