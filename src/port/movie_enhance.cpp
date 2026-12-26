// SlyCooperDefinitive — ampliação leve dos vídeos, na CPU: cada pixel é classificado pela direção, força e nitidez da borda em volta, e
// a classe escolhe 9 filtros prontos, um por pixel novo (o método RAISR, Romano, Isidoro e Milanfar, 2016). Os filtros foram ajustados
// por mínimos quadrados para imitar a ampliação do Real-ESRGAN (tools/port/train_movie_filter.cpp) e estão em movie_filter.bin.
#include "port_movie_enhance.h"

#include <emmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstring>

void EnhancePlane::Set(const uint8_t* from, int width, int height)
{
    w = width;
    h = height;
    stride = w + 16;
    px.resize(size_t(stride) * (h + 6));
    for (int y = -3; y < h + 3; y++) {
        const uint8_t* s = from + size_t(std::clamp(y, 0, h - 1)) * w;
        int16_t* o = px.data() + size_t(y + 3) * stride;
        for (int x = -3; x < w + 13; x++) *o++ = s[std::clamp(x, 0, w - 1)];
    }
}

void EnhanceClassify(const EnhancePlane& p, int from, int to, uint8_t* classes)
{
    const int w = p.w;
    // Somas de gx², gy² e gx·gy por coluna (5 linhas), e delas a soma móvel de 5 colunas.
    struct Sum { int xx, yy, xy; };
    std::vector<Sum> column(size_t(w) + 4);
    for (int y = from; y < to; y++) {
        std::fill(column.begin(), column.end(), Sum{});
        for (int j = -2; j <= 2; j++) {
            const int16_t* r = p.At(0, y + j);
            for (int x = -2; x < w + 2; x++) {
                const int gx = r[x + 1] - r[x - 1], gy = r[x + p.stride] - r[x - p.stride];
                Sum& s = column[size_t(x + 2)];
                s.xx += gx * gx;
                s.yy += gy * gy;
                s.xy += gx * gy;
            }
        }
        Sum s{};
        for (int i = 0; i < 4; i++) { s.xx += column[i].xx; s.yy += column[i].yy; s.xy += column[i].xy; }
        uint8_t* o = classes + size_t(y) * w;
        for (int x = 0; x < w; x++) {
            const Sum &in = column[size_t(x) + 4], &old = column[size_t(x)];
            s.xx += in.xx; s.yy += in.yy; s.xy += in.xy;
            const Sum c = s;
            s.xx -= old.xx; s.yy -= old.yy; s.xy -= old.xy;
            const int energy = c.xx + c.yy;
            if (energy < 400) { o[x] = 0; continue; }  // quase liso
            const float d = float(c.xx - c.yy), b = 2.0f * float(c.xy), root = std::sqrt(d * d + b * b);
            const float big = std::sqrt((float(energy) + root) * 0.5f), small = std::sqrt(std::max(0.0f, (float(energy) - root) * 0.5f));
            const float coherence = (big - small) / (big + small);
            int angle = int((std::atan2(b, d) + 3.14159265f) * (kEnhanceAngles / 6.2831853f));
            angle = std::clamp(angle, 0, kEnhanceAngles - 1);
            const int strength = energy < 4000 ? 0 : energy < 40000 ? 1 : 2, sharp = coherence < 0.3f ? 0 : coherence < 0.6f ? 1 : 2;
            o[x] = uint8_t(1 + angle * 9 + strength * 3 + sharp);
        }
    }
}

void EnhanceRows(const EnhancePlane& p, int from, int to, const int16_t* table, uint8_t* out)
{
    const int w = p.w, big = w * kEnhanceZoom;
    std::vector<uint8_t> classes(size_t(w) * p.h);
    EnhanceClassify(p, from, to, classes.data());
    const __m128i half = _mm_set1_epi32(1 << (kEnhanceShift - 1));
    for (int y = from; y < to; y++) {
        uint8_t* rows[3];
        for (int k = 0; k < 3; k++) rows[k] = out + size_t(y * 3 + k) * big;
        for (int x = 0; x < w; x++) {
            __m128i px[kEnhanceSide];
            const int16_t* s = p.At(x - 3, y - 3);
            for (int j = 0; j < kEnhanceSide; j++) px[j] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + size_t(j) * p.stride));
            // O filtro realça as linhas e deixaria um eco claro ao lado delas: pouca folga acima dos vizinhos, mais abaixo (traço preto).
            const __m128i a = px[2], b = px[3], c = px[4];
            __m128i low = _mm_min_epi16(_mm_min_epi16(a, b), c), high = _mm_max_epi16(_mm_max_epi16(a, b), c);
            low = _mm_min_epi16(_mm_min_epi16(_mm_srli_si128(low, 4), _mm_srli_si128(low, 6)), _mm_srli_si128(low, 8));
            high = _mm_max_epi16(_mm_max_epi16(_mm_srli_si128(high, 4), _mm_srli_si128(high, 6)), _mm_srli_si128(high, 8));
            const int least = int16_t(_mm_cvtsi128_si32(low)), most = int16_t(_mm_cvtsi128_si32(high)), range = most - least;
            const int floor = std::max(least - range / 3 - 1, 0), ceiling = std::min(most + range / 16 + 1, 255);
            const int16_t* f = table + size_t(classes[size_t(y) * w + x]) * 9 * kEnhanceSide * 8;
            for (int k = 0; k < 9; k++, f += kEnhanceSide * 8) {
                __m128i sum = half;
                for (int j = 0; j < kEnhanceSide; j++) sum = _mm_add_epi32(sum, _mm_madd_epi16(px[j], _mm_loadu_si128(reinterpret_cast<const __m128i*>(f + j * 8))));
                sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0x4E));
                sum = _mm_add_epi32(sum, _mm_shuffle_epi32(sum, 0xB1));
                rows[k / 3][x * 3 + k % 3] = uint8_t(std::clamp(_mm_cvtsi128_si32(sum) >> kEnhanceShift, floor, ceiling));
            }
        }
    }
}
