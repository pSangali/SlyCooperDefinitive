// SlyCooperDefinitive — as molduras por forma (src/port/include/port_ui_frame.h).
#include "port_ui_frame.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

// De fora para dentro, em pontos da letra a partir do retângulo: quanto a camada passa dele e o raio dos cantos.
struct Layer { float outX, outY, radiusX, radiusY; unsigned char gray, alpha; };
constexpr Layer kSingle[] = {{8, 6, 4, 3.2f, 0xCD, 0x6D}, {2, 2, 0, 0, 0x05, 0x4E}};
constexpr Layer kDouble[] = {{14, 14, 14, 14, 0x00, 0x06}, {12.5f, 12.5f, 12.5f, 12.5f, 0x00, 0x21}, {6, 6, 6, 6, 0x05, 0x4E}};
constexpr int kSteps = 14;  // faixas por canto
constexpr float kPixel = 1.0f / 3;  // um pixel de 1920, na medida de tela do jogo (640)

std::vector<PortFrameRect> g_rects;

}  // namespace

int PortFrameRects(int glyph, int glyphWidth, int glyphHeight, float x0, float y0, float x1, float y1, float sx, float sy, const PortFrameRect** rects)
{
    const Layer* layers;
    int count;
    if (glyph == '-' && glyphWidth == 16) { layers = kSingle; count = 2; }
    else if (glyph == '=' && glyphWidth == 28) { layers = kDouble; count = 3; }
    else return 0;
    if (glyphHeight < 60 || glyphHeight > 64 || x1 < x0 || y1 < y0) return 0;

    std::vector<float> cuts;
    for (int i = 0; i < count; i++) {
        const Layer& l = layers[i];
        const float top = y0 - l.outY * sy, bottom = y1 + l.outY * sy;
        for (int k = 0; k <= (l.radiusY > 0 ? kSteps : 0); k++) {
            const float in = l.radiusY * sy * k / kSteps;
            cuts.push_back(top + in);
            cuts.push_back(bottom - in);
        }
    }
    std::sort(cuts.begin(), cuts.end());

    g_rects.clear();
    for (size_t c = 0; c + 1 < cuts.size(); c++) {
        const float a = cuts[c], b = cuts[c + 1], y = (a + b) / 2;
        if (b - a < 1e-4f) continue;
        float left[4], right[4], soft = 0;
        int n = 0;
        for (; n < count; n++) {
            const Layer& l = layers[n];
            const float top = y0 - l.outY * sy, bottom = y1 + l.outY * sy, r = l.radiusY * sy;
            if (y < top || y > bottom) break;
            const auto sideAt = [&](float at) {
                const float in = r > 0 ? std::clamp(std::max(top + r - at, at - (bottom - r)) / r, 0.0f, 1.0f) : 0;
                return l.radiusX * sx * (1 - std::sqrt(1 - in * in));
            };
            const float side = sideAt(y);
            // O contorno de fora na curva: a largura que a faixa percorre, em dois tons.
            if (n == 0 && side > 0) soft = std::max(std::fabs(sideAt(a) - sideAt(b)), kPixel) / 2;
            left[n] = x0 - l.outX * sx + side;
            right[n] = x1 + l.outX * sx - side;
        }
        for (int i = 0; i < n; i++) {
            const Layer& l = layers[i];
            if (i == 0 && soft > 0) {
                const float in = std::min(soft, (right[0] - left[0]) / 2);
                for (int k = 0; k < 2; k++) {
                    const float from = k ? 0 : -soft, to = k ? in : 0;
                    const unsigned char tone = static_cast<unsigned char>(l.alpha * (k ? 3 : 1) / 4);
                    g_rects.push_back({left[0] + from, a, left[0] + to, b, l.gray, tone});
                    g_rects.push_back({right[0] - to, a, right[0] - from, b, l.gray, tone});
                }
                left[0] += in;
                right[0] -= in;
            }
            const auto add = [&](float from, float to) { if (to > from) g_rects.push_back({from, a, to, b, l.gray, l.alpha}); };
            if (i + 1 < n) {
                add(left[i], left[i + 1]);
                add(right[i + 1], right[i]);
            } else {
                add(left[i], right[i]);
            }
        }
    }
    *rects = g_rects.data();
    return int(g_rects.size());
}
