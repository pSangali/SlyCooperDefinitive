// SlyCooperDefinitive — idioma dos textos (src/port/translation.cpp).
#ifndef PORT_TEXT_H
#define PORT_TEXT_H

#ifdef __cplusplus
extern "C" {
#endif
// O texto no idioma escolhido, em Latin-1, ou o próprio `text` (em inglês, já traduzido ou sem tradução). O devolvido
// pode ser modificado (o jogo quebra as linhas no lugar) e vale até o fim do processo.
char* PortText(const char* text);
int PortTextLanguage(void);  // 0 inglês, 1 português
void PortTextSetLanguage(int language);
void PortTextRefresh(void);  // desfaz as quebras de linha dos textos devolvidos (os símbolos das dicas mudaram de largura)

// A fonte de texto do jogo não tem as letras acentuadas do português. PortFontGlyphs acrescenta-as à tabela (glyphs com
// lugar para count + PORT_FONT_EXTRA entradas; devolve a contagem nova); PortFontDraw desenha-as na área livre da imagem, a partir
// das letras e dos acentos da própria fonte. Uma fonte diferente da esperada fica como está.
#define PORT_FONT_EXTRA 25
int PortFontGlyphs(void* glyphs, int count, int height, int imageWidth, int imageHeight, int psm);
void PortFontDraw(unsigned char* pixels, int bytes, int imageWidth, int imageHeight, int psm, int height);
#ifdef __cplusplus
}
#endif

#endif
