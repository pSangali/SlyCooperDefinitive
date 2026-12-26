// SlyCooperDefinitive — amplia 3x o brilho dos vídeos do disco na hora, sem preparo (movie_enhance.cpp).
#ifndef PORT_MOVIE_ENHANCE_H
#define PORT_MOVIE_ENHANCE_H

#include <cstddef>
#include <cstdint>
#include <vector>

constexpr int kEnhanceZoom = 3, kEnhanceSide = 7;                 // cada pixel vira 3x3, a partir dos 7x7 em volta
constexpr int kEnhanceAngles = 16, kEnhanceClasses = 1 + kEnhanceAngles * 9;  // liso, ou direção x força x nitidez da borda
constexpr int kEnhanceShift = 13;                                 // 1,0 = 1 << 13
// A tabela: [classe][posição no 3x3][7 linhas de 8 pesos; o oitavo é 0].
constexpr size_t kEnhanceTable = size_t(kEnhanceClasses) * 9 * kEnhanceSide * 8;

// Um plano com 3 pixels repetidos em cada borda (e folga à direita para ler 8 de uma vez).
struct EnhancePlane {
    int w = 0, h = 0, stride = 0;
    std::vector<int16_t> px;
    void Set(const uint8_t* from, int width, int height);
    const int16_t* At(int x, int y) const { return px.data() + size_t(y + 3) * stride + x + 3; }
};
// A classe de cada pixel das linhas [from, to), pela direção das bordas nos 5x5 em volta.
void EnhanceClassify(const EnhancePlane& p, int from, int to, uint8_t* classes);
// Amplia as linhas [from, to) para out (3w x 3h, contíguo).
void EnhanceRows(const EnhancePlane& p, int from, int to, const int16_t* table, uint8_t* out);

#endif
