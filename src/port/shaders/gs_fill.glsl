// SlyCooperDefinitive — constantes de gs_fill.vert/.frag, gs_import.frag e gs_export.comp. Válido em GLSL e em C++.
const uint kFillRows = 512u;           // linhas de pixels do PS2 em cada imagem
const uint kFillZMax = 0xFFFFFFu;      // profundidade em 24 bits (o jogo fica bem abaixo)
#ifdef GL_core_profile
layout(constant_id = 4) const uint kQuads = 0u;     // sprites, linhas e pontos (6 vértices); senão triângulos (3)
layout(constant_id = 5) const uint kAlphaPass = 0u;  // teste de alfa: 0 já resolvido na CPU, 1 só quem passa, 2 só quem falha
layout(constant_id = 6) const uint kDestAlpha = 0u;  // alfa de destino: bit 0 testa, bit 1 é o peso da mistura
#endif
