// SlyCooperDefinitive — o jogo pinta a mesma imagem com paletas diferentes, e o pacote HD não traz todas. As que faltam são
// refeitas daqui: um ajuste linear leva as cores da irmã em HD às da original, e o que ele não explica entra suavizado.
#include "port_recolor.h"

#include <algorithm>
#include <cmath>

namespace {
using Plane = std::vector<float>;  // 4 valores por pixel

// Média da área de cada pixel pequeno (as medidas HD são múltiplos das originais, ou quase).
Plane Shrink(const RecolorImage& a, uint32_t w, uint32_t h)
{
    Plane out(size_t(w) * h * 4);
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t y0 = uint32_t(uint64_t(y) * a.h / h), y1 = std::max(uint32_t(uint64_t(y + 1) * a.h / h), y0 + 1);
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t x0 = uint32_t(uint64_t(x) * a.w / w), x1 = std::max(uint32_t(uint64_t(x + 1) * a.w / w), x0 + 1);
            uint32_t sum[4] = {};
            for (uint32_t j = y0; j < y1; j++)
                for (uint32_t i = x0; i < x1; i++)
                    for (int k = 0; k < 4; k++) sum[k] += a.px[(size_t(j) * a.w + i) * 4 + k];
            for (int k = 0; k < 4; k++) out[(size_t(y) * w + x) * 4 + k] = float(sum[k]) / float((y1 - y0) * (x1 - x0));
        }
    }
    return out;
}

// Cor nova = m * cor + c, por mínimos quadrados. O pequeno reforço na diagonal resolve imagens de um tom só.
struct Fit { double m[3][3], c[3]; double error; };
Fit Solve(const Plane& from, const std::vector<uint8_t>& to)
{
    const size_t n = from.size() / 4;
    double mf[3] = {}, mt[3] = {}, a[3][3] = {}, b[3][3] = {};
    for (size_t i = 0; i < n; i++) for (int k = 0; k < 3; k++) { mf[k] += from[i * 4 + k]; mt[k] += to[i * 4 + k]; }
    for (int k = 0; k < 3; k++) { mf[k] /= double(n); mt[k] /= double(n); }
    for (size_t i = 0; i < n; i++)
        for (int j = 0; j < 3; j++) {
            const double f = from[i * 4 + j] - mf[j];
            for (int k = 0; k < 3; k++) { a[j][k] += f * (from[i * 4 + k] - mf[k]); b[j][k] += f * (to[i * 4 + k] - mt[k]); }
        }
    const double ridge = (a[0][0] + a[1][1] + a[2][2]) * 1e-7 + 1e-6;
    for (int j = 0; j < 3; j++) a[j][j] += ridge;
    for (int p = 0; p < 3; p++) {  // Gauss-Jordan: a é simétrica e positiva
        const double d = a[p][p];
        for (int k = 0; k < 3; k++) { a[p][k] /= d; b[p][k] /= d; }
        for (int r = 0; r < 3; r++) {
            if (r == p) continue;
            const double q = a[r][p];
            for (int k = 0; k < 3; k++) { a[r][k] -= q * a[p][k]; b[r][k] -= q * b[p][k]; }
        }
    }
    Fit f{};
    for (int k = 0; k < 3; k++) {
        f.c[k] = mt[k];
        for (int j = 0; j < 3; j++) { f.m[j][k] = b[j][k]; f.c[k] -= mf[j] * b[j][k]; }
    }
    for (size_t i = 0; i < n; i++)
        for (int k = 0; k < 3; k++)
            f.error += std::abs(from[i * 4] * f.m[0][k] + from[i * 4 + 1] * f.m[1][k] + from[i * 4 + 2] * f.m[2][k] + f.c[k] - to[i * 4 + k]);
    f.error /= double(n * 3);
    return f;
}

// Pesos da ampliação bicúbica (a = -0,5) de `small` para `big` pontos.
struct Weights { uint32_t at[4]; float w[4]; };
std::vector<Weights> Cubic(uint32_t small, uint32_t big)
{
    std::vector<Weights> out(big);
    for (uint32_t i = 0; i < big; i++) {
        const float center = (float(i) + 0.5f) * float(small) / float(big) - 0.5f, base = std::floor(center), t = center - base;
        float sum = 0;
        for (int k = 0; k < 4; k++) {
            const float d = std::abs(float(k - 1) - t);
            const int at = int(base) + k - 1;
            float w = d < 1 ? (1.5f * d - 2.5f) * d * d + 1 : d < 2 ? ((-0.5f * d + 2.5f) * d - 4) * d + 2 : 0;
            if (at < 0 || at >= int(small)) w = 0;
            out[i].at[k] = uint32_t(std::clamp(at, 0, int(small) - 1));
            out[i].w[k] = w;
            sum += w;
        }
        for (float& w : out[i].w) w /= sum;
    }
    return out;
}

// Filtro 5x5; a textura se repete nas bordas.
Plane Smooth(const Plane& in, uint32_t w, uint32_t h)
{
    static constexpr float kernel[5] = {1 / 16.0f, 4 / 16.0f, 6 / 16.0f, 4 / 16.0f, 1 / 16.0f};
    Plane out(in.size());
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            float* o = &out[(size_t(y) * w + x) * 4];
            for (uint32_t j = 0; j < 5; j++)
                for (uint32_t i = 0; i < 5; i++) {
                    const float* r = &in[(size_t((y + h * 2 + j - 2) % h) * w + (x + w * 2 + i - 2) % w) * 4];
                    for (int k = 0; k < 4; k++) o[k] += r[k] * kernel[i] * kernel[j];
                }
        }
    return out;
}
}  // namespace

double RecolorLoss(const RecolorImage& original, const RecolorImage& sister)
{
    const Plane from(sister.px.begin(), sister.px.end());
    const Fit f = Solve(from, original.px);
    Plane rest(from.size());
    double alpha = 0, sum = 0;
    size_t seen = 0;  // só os pontos visíveis numa das duas contam: num desenho pequeno em fundo vazio, a média da imagem inteira escondia furos
    for (size_t i = 0; i < from.size(); i += 4) {
        seen += original.px[i + 3] || sister.px[i + 3];
        for (int k = 0; k < 3; k++)
            rest[i + k] = float(original.px[i + k] - (from[i] * f.m[0][k] + from[i + 1] * f.m[1][k] + from[i + 2] * f.m[2][k] + f.c[k]));
        alpha += std::abs(original.px[i + 3] - from[i + 3]);
    }
    const Plane low = Smooth(rest, original.w, original.h);
    for (size_t i = 0; i < rest.size(); i++) sum += std::abs(rest[i] - low[i]);
    const double n = double(std::max<size_t>(seen, 1));
    return sum / (n * 3) + alpha / (n * 2);
}

std::vector<float> CubicGrow(const std::vector<float>& plane, uint32_t w, uint32_t h, uint32_t bigW, uint32_t bigH)
{
    const std::vector<Weights> wx = Cubic(w, bigW), wy = Cubic(h, bigH);
    Plane out(size_t(bigW) * bigH * 4), row(size_t(w) * 4);
    for (uint32_t y = 0; y < bigH; y++) {
        for (size_t i = 0; i < row.size(); i++) {
            row[i] = 0;
            for (int j = 0; j < 4; j++) row[i] += plane[size_t(wy[y].at[j]) * w * 4 + i] * wy[y].w[j];
        }
        for (uint32_t x = 0; x < bigW; x++)
            for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) out[(size_t(y) * bigW + x) * 4 + k] += row[size_t(wx[x].at[i]) * 4 + k] * wx[x].w[i];
    }
    return out;
}

RecolorImage RecolorTexture(const RecolorImage& original, const std::vector<RecolorImage>& sisters)
{
    const uint32_t w = original.w, h = original.h;
    const RecolorImage* best = nullptr;
    Plane low;
    Fit fit{};
    for (const RecolorImage& s : sisters) {
        if (s.w < w || s.h < h) continue;
        Plane l = Shrink(s, w, h);
        const Fit f = Solve(l, original.px);
        if (best && f.error >= fit.error) continue;
        best = &s;
        low.swap(l);
        fit = f;
    }
    if (!best) return {};

    // O que falta para a cor original em cada ponto, passado por um filtro 5x5 (a textura se repete nas bordas).
    Plane rest(low.size()), smooth;
    double alphaRest = 0;
    int top = 0;
    for (size_t i = 0; i < low.size(); i += 4) {
        for (int k = 0; k < 3; k++)
            rest[i + k] = float(original.px[i + k] - (low[i] * fit.m[0][k] + low[i + 1] * fit.m[1][k] + low[i + 2] * fit.m[2][k] + fit.c[k]));
        rest[i + 3] = float(original.px[i + 3]) - low[i + 3];
        alphaRest += std::abs(rest[i + 3]);
        top = std::max<int>(top, original.px[i + 3]);
    }
    const bool fixAlpha = alphaRest / double(size_t(w) * h) > 6;
    smooth = Smooth(rest, w, h);
    for (size_t i = 3; i < rest.size(); i += 4) smooth[i] = rest[i];

    RecolorImage out{best->w, best->h, std::vector<uint8_t>(best->px.size())};
    const std::vector<Weights> wx = Cubic(w, out.w), wy = Cubic(h, out.h);
    Plane row(size_t(w) * 4);
    for (uint32_t y = 0; y < out.h; y++) {
        for (size_t i = 0; i < row.size(); i++) {
            row[i] = 0;
            for (int j = 0; j < 4; j++) row[i] += smooth[size_t(wy[y].at[j]) * w * 4 + i] * wy[y].w[j];
        }
        for (uint32_t x = 0; x < out.w; x++) {
            const uint8_t* s = &best->px[(size_t(y) * out.w + x) * 4];
            uint8_t* d = &out.px[(size_t(y) * out.w + x) * 4];
            float add[4] = {};
            for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) add[k] += row[size_t(wx[x].at[i]) * 4 + k] * wx[x].w[i];
            for (int k = 0; k < 3; k++)
                d[k] = uint8_t(std::clamp(float(s[0] * fit.m[0][k] + s[1] * fit.m[1][k] + s[2] * fit.m[2][k] + fit.c[k]) + add[k], 0.0f, 255.0f));
            d[3] = uint8_t(std::clamp(float(s[3]) + (fixAlpha ? add[3] : 0), 0.0f, top <= 128 ? 128.0f : 255.0f));
        }
    }
    return out;
}
