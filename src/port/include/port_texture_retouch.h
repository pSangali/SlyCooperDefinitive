// SlyCooperDefinitive — retoque das texturas dos personagens (texture_retouch.cpp), parte das texturas em 4K (texture_make.cpp).
#ifndef PORT_TEXTURE_RETOUCH_H
#define PORT_TEXTURE_RETOUCH_H

#include <cstdint>
#include <vector>

#include "port_recolor.h"

inline constexpr uint32_t kRetouchZoom = 8, kRetouchPad = 8, kRetouchTool = 4;  // o ampliador faz 4x; o resto é nosso

bool PortRetouched(uint64_t data);  // <dados> da textura: é uma das retocadas?

// O que se aprende de uma imagem com todas as paletas dela: vale para todas, e assim todas ficam com o mesmo desenho.
class PortRetouch {
public:
    PortRetouch(uint64_t data, const std::vector<RecolorImage>& palettes);
    // A imagem limpa do pontilhado, em 4 valores por ponto; e ela em RGB, com margem de kRetouchPad, para o ampliador.
    std::vector<float> Clean(const RecolorImage& original) const;
    std::vector<uint8_t> Sheet(const std::vector<float>& clean) const;
    // big: a folha ampliada kRetouchTool vezes, em RGB.
    RecolorImage Finish(const std::vector<float>& clean, const uint8_t* big) const;

private:
    void FindAreas(const RecolorImage& a);
    void FindEdges(const RecolorImage& a);
    uint32_t w_, h_;
    float reach_;                         // cores chapadas: até que distância duas são a mesma; 0 = textura de degradê
    std::vector<std::vector<uint8_t>> area_;  // chapada: por área, os pontos que são mesmo dela
    std::vector<std::vector<float>> near_;    // degradê: o peso de cada um dos 25 vizinhos
    std::vector<float> line_;                 // degradê: onde há traço fino, que a limpeza não pode comer
};

#endif
