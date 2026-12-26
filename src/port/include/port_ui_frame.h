// SlyCooperDefinitive — as molduras dos menus e das falas (src/port/ui_frame.cpp; troca em Font::DrawFrame, tools/port/patches.py).
//
// O jogo recorta a moldura de uma letra de 16 ou 28 pontos e estica o meio; ampliados, os cantos viram degraus. Aqui ela é
// desenhada por forma, com as medidas, as cores e as transparências dessa letra.
#ifndef PORT_UI_FRAME_H
#define PORT_UI_FRAME_H

#ifdef __cplusplus
extern "C" {
#endif
typedef struct PortFrameRect { float x0, y0, x1, y1; unsigned char gray, alpha; } PortFrameRect;  // alpha: 0x80 é opaco
// As faixas da moldura `glyph` ('-' ou '=') em volta do retângulo; sx e sy são o tamanho de um ponto da letra. Devolve a quantidade,
// ou 0 se a letra não é a esperada. As faixas não se sobrepõem e valem até a próxima chamada.
int PortFrameRects(int glyph, int glyphWidth, int glyphHeight, float x0, float y0, float x1, float y1, float sx, float sy, const PortFrameRect** rects);
#ifdef __cplusplus
}
#endif

#endif
