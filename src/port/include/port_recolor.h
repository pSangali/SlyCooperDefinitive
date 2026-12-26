// SlyCooperDefinitive — refaz uma textura HD do pacote nas cores de outra versão da mesma imagem (texture_recolor.cpp).
#ifndef PORT_RECOLOR_H
#define PORT_RECOLOR_H

#include <cstdint>
#include <vector>

struct RecolorImage { uint32_t w = 0, h = 0; std::vector<uint8_t> px; };  // RGBA, alfa do PS2 (128 = opaco)

// `sisters`: a mesma imagem em HD, com outras paletas; usa a que mais se parece com `original`. Vazia se nenhuma serve.
RecolorImage RecolorTexture(const RecolorImage& original, const std::vector<RecolorImage>& sisters);
// Quanto do desenho de `original` se perde ao refazê-lo de `sister` (as duas no tamanho do jogo): 0 = nada, em níveis de 255.
double RecolorLoss(const RecolorImage& original, const RecolorImage& sister);
// Ampliação bicúbica de um plano de 4 valores por ponto.
std::vector<float> CubicGrow(const std::vector<float>& plane, uint32_t w, uint32_t h, uint32_t bigW, uint32_t bigH);

#endif
