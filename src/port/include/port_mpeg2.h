// SlyCooperDefinitive — lê os vídeos do disco (MPEG-2 num fluxo de programa), para o launcher ampliá-los (mpeg2_movie.cpp).
#ifndef PORT_MPEG2_H
#define PORT_MPEG2_H

#include <array>
#include <cstdint>
#include <vector>

// Só o que os vídeos do jogo usam: quadros inteiros, previsão de quadro, 4:2:0, matrizes padrão.
class Mpeg2Movie {
public:
    struct Picture { std::vector<uint8_t> y, u, v; };  // w x h, e a metade nas cores
    bool Open(const std::vector<uint8_t>& program);    // false: não é um vídeo do jogo
    bool Next(Picture* out);                           // na ordem de exibição; false no fim (ou num erro: Broken)
    bool Broken() const { return broken_; }
    int Width() const { return w_; }
    int Height() const { return h_; }
    int Count() const { return count_; }  // quadros do vídeo

private:
    struct Vector { int x = 0, y = 0; };
    uint32_t Peek(int n) const;
    uint32_t Read(int n) { const uint32_t v = Peek(n); bit_ += size_t(n); return v; }
    bool Decode();
    bool Slice(int row);
    bool Block(int index, bool intra, int scale, int* coef);
    bool Motion(int direction);
    void Predict(int mbx, int mby, int flags, const Vector* v);
    void Add(int mbx, int mby, int index, const int* pixels, bool intra);

    std::vector<uint8_t> es_;
    size_t bit_ = 0;
    int w_ = 0, h_ = 0, count_ = 0;
    bool broken_ = false, ended_ = false, haveNext_ = false;
    Picture past_, next_, current_;
    int type_ = 0, fcode_[2][2] = {}, dcShift_ = 0, dc_[3] = {};
    bool nonLinear_ = false, intraVlc_ = false, alternate_ = false;
    Vector pmv_[2];
};

#endif
