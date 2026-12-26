// SlyCooperDefinitive — teclas e mouse no lugar dos botões do PS2 nas dicas do jogo (src/port/key_hints.cpp; trocas no
// jogo em KEY_HINT_EDITS, tools/port/patches.py).
//
// O jogo escreve os botões com letras da fonte de ícones ("&2X&." é o X). Quem joga no teclado vê a tecla ou o botão do
// mouse que faz o mesmo, pelo mapa de Options > Controls. Além das letras do jogo, as falas trocadas usam:
//   m mover o mouse, w roda, M mira dos veículos (segurar o botão esquerdo e mover), h R3, s START, e SELECT.
#ifndef PORT_KEY_HINTS_H
#define PORT_KEY_HINTS_H

#ifdef __cplusplus
extern "C" {
#endif
// Medidas em alturas da letra (0 a 1 na vertical), a partir do canto de cima à esquerda. Cores de 0 a 255.
typedef struct PortKeyRect { float x0, y0, x1, y1; unsigned char r, g, b; } PortKeyRect;
typedef struct PortKeyLetter { float x, y, scale; int c; } PortKeyLetter;  // scale: altura do símbolo por ponto da fonte de texto
typedef struct PortKeyDrawing {
    float width;
    int rectCount, letterCount;
    const PortKeyRect* rects;
    const PortKeyLetter* letters;
} PortKeyDrawing;

// O desenho para uma letra da fonte de ícones, ou NULL para desenhar a do jogo. `advance` mede uma letra da fonte de texto.
// Vale até a próxima chamada.
const PortKeyDrawing* PortKeyGlyph(int key, float (*advance)(int));
int PortKeyPlainGlyph(int key);     // a letra que a fonte do jogo tem: o bit 7 pede sempre o botão do PS2 (menu Controls)
int PortKeyBinocucomGlyph(int key); // no Binocucom o mouse olha em volta e a roda dá zoom
#ifdef __cplusplus
}
#endif

#endif
