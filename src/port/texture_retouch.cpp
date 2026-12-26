// SlyCooperDefinitive — retoque, em 8x por lado, das texturas do Sly, do Bentley e do Murray (port_texture_retouch.h).
//
// São desenhos de poucos pontos que o PS2 pontilha para ter mais cores, e o ampliador sozinho faz do pontilhado manchas e halos.
// Duas receitas, sempre presas ao original (nenhuma cor sai do que ele tem em volta do ponto):
// - Sly, cores chapadas: acha as áreas de cor na paleta mais colorida, tira o pontilhado dentro de cada uma, amplia, e onde a cor é
//   quase a da área fica a cor exata dela. O ampliador decide só o traçado das bordas.
// - Bentley e Murray, degradês: a limpeza é uma média dos vizinhos de cor parecida, que devolve o original onde há traço fino.
// Vieram de work/retoque_sly/retoque3.py e work/retoque_bentley_murray/retoque4.py, com os mesmos números.
#include "port_texture_retouch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace {
using Map = std::vector<float>;  // um valor por ponto
constexpr struct { uint64_t data; float reach; } kList[] = {
    {0x0f313fbde9ae5226, 22}, {0xac5fa09de7384e17, 26}, {0xaf299a23585fc0c9, 22}, {0xf7024d5d57f4dff7, 42},  // Sly
    {0xd3b0cd61924eb4dd, 0}, {0x8fc135e459d955c5, 0},                                                        // Murray
    {0x7c4d1856ab396ef5, 0}, {0x7d6a72892e752480, 0}, {0x45930c4bb3185dc3, 0},                               // Bentley
};
constexpr float kWeight[3] = {0.9f, 1.2f, 0.7f};  // quanto cada cor pesa na distância
constexpr float kAlike = 16;                      // degradê: diferença de cor em que o vizinho já pesa pouco
constexpr uint32_t Z = kRetouchZoom;

int Clamp(int v, uint32_t n) { return std::clamp(v, 0, int(n) - 1); }
int Mirror(int v, uint32_t n)  // a borda repetida ao contrário: c b a | a b c | c b a
{
    const int period = 2 * int(n);
    v = ((v % period) + period) % period;
    return v < int(n) ? v : period - 1 - v;
}
float Smooth01(float t) { t = std::clamp(t, 0.0f, 1.0f); return t * t * (3 - 2 * t); }

Map Gauss(const Map& in, uint32_t w, uint32_t h, float sigma, int (*edge)(int, uint32_t))
{
    const int r = int(4 * sigma + 0.5f);
    std::vector<float> k(size_t(2 * r + 1));
    float sum = 0;
    for (int i = -r; i <= r; i++) sum += k[size_t(i + r)] = std::exp(-0.5f * float(i * i) / (sigma * sigma));
    for (float& v : k) v /= sum;
    Map mid(in.size()), out(in.size());
    std::vector<float> line(std::max(w, h) + size_t(2 * r));
    for (uint32_t y = 0; y < h; y++) {
        for (int x = -r; x < int(w) + r; x++) line[size_t(x + r)] = in[size_t(y) * w + size_t(edge(x, w))];
        for (uint32_t x = 0; x < w; x++) {
            float s = 0;
            for (size_t i = 0; i < k.size(); i++) s += k[i] * line[x + i];
            mid[size_t(y) * w + x] = s;
        }
    }
    for (uint32_t y = 0; y < h; y++) {
        float* to = &out[size_t(y) * w];
        for (int i = -r; i <= r; i++) {
            const float* from = &mid[size_t(edge(int(y) + i, h)) * w];
            const float f = k[size_t(i + r)];
            for (uint32_t x = 0; x < w; x++) to[x] += f * from[x];
        }
    }
    return out;
}

template <class F> Map Around(const Map& in, uint32_t w, uint32_t h, float start, F f)  // os 3x3 em volta de cada ponto
{
    Map out(in.size());
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            float v = start;
            for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) v = f(v, in[size_t(Clamp(int(y) + j, h)) * w + size_t(Clamp(int(x) + i, w))]);
            out[size_t(y) * w + x] = v;
        }
    return out;
}

Map Grow(const Map& in, uint32_t w, uint32_t h)  // Z vezes, em linha reta entre os pontos
{
    Map out(in.size() * Z * Z);
    for (uint32_t y = 0; y < h * Z; y++) {
        const float fy = (float(y) + 0.5f) / Z - 0.5f, ty = fy - std::floor(fy);
        const float *a = &in[size_t(Clamp(int(std::floor(fy)), h)) * w], *b = &in[size_t(Clamp(int(std::floor(fy)) + 1, h)) * w];
        for (uint32_t x = 0; x < w * Z; x++) {
            const float fx = (float(x) + 0.5f) / Z - 0.5f, tx = fx - std::floor(fx);
            const int l = Clamp(int(std::floor(fx)), w), r = Clamp(int(std::floor(fx)) + 1, w);
            out[size_t(y) * w * Z + x] = (a[l] + (a[r] - a[l]) * tx) * (1 - ty) + (b[l] + (b[r] - b[l]) * tx) * ty;
        }
    }
    return out;
}

// Dobra o tamanho com o filtro de Lanczos, em 8 bits.
std::vector<uint8_t> Double(const uint8_t* in, uint32_t w, uint32_t h)
{
    auto sinc = [](double x) { return x == 0 ? 1.0 : std::sin(x * 3.14159265358979323846) / (x * 3.14159265358979323846); };
    struct Tap { int from; std::vector<float> k; };
    auto taps = [&](uint32_t n) {
        std::vector<Tap> t(n * 2);
        for (uint32_t i = 0; i < n * 2; i++) {
            const double c = (i + 0.5) / 2;
            const int a = std::max(int(c - 3 + 0.5), 0), b = std::min(int(c + 3 + 0.5), int(n));
            double sum = 0;
            t[i].from = a;
            for (int x = a; x < b; x++) {
                const double d = x + 0.5 - c, v = std::abs(d) < 3 ? sinc(d) * sinc(d / 3) : 0;
                t[i].k.push_back(float(v));
                sum += v;
            }
            for (float& v : t[i].k) v = float(v / sum);
        }
        return t;
    };
    auto byte = [](float v) { return uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f)); };
    std::vector<uint8_t> mid(size_t(w) * 2 * h * 3), out(size_t(w) * 2 * h * 2 * 3);
    const std::vector<Tap> tx = taps(w), ty = taps(h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w * 2; x++)
            for (uint32_t c = 0; c < 3; c++) {
                float s = 0;
                for (size_t i = 0; i < tx[x].k.size(); i++) s += tx[x].k[i] * in[(size_t(y) * w + size_t(tx[x].from) + i) * 3 + c];
                mid[(size_t(y) * w * 2 + x) * 3 + c] = byte(s);
            }
    for (uint32_t y = 0; y < h * 2; y++)
        for (size_t x = 0; x < size_t(w) * 2 * 3; x++) {
            float s = 0;
            for (size_t i = 0; i < ty[y].k.size(); i++) s += ty[y].k[i] * mid[(size_t(ty[y].from) + i) * w * 2 * 3 + x];
            out[size_t(y) * w * 2 * 3 + x] = byte(s);
        }
    return out;
}

// De cada ponto, o mais próximo que está em `in`, e a distância até ele.
void Nearest(const std::vector<uint8_t>& in, uint32_t w, uint32_t h, Map* distance, std::vector<uint32_t>* which)
{
    std::vector<int> row(size_t(w) * h, -1);  // na coluna do ponto, a linha mais próxima
    for (uint32_t x = 0; x < w; x++)
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t j = 0; j < h; j++)
                if (in[size_t(j) * w + x] && (row[size_t(y) * w + x] < 0 || std::abs(int(j) - int(y)) < std::abs(row[size_t(y) * w + x] - int(y)))) row[size_t(y) * w + x] = int(j);
    distance->assign(row.size(), 1e9f);
    which->assign(row.size(), 0);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            int best = 1 << 30;
            for (uint32_t i = 0; i < w; i++) {
                const int j = row[size_t(y) * w + i];
                if (j < 0) continue;
                const int d = (int(i) - int(x)) * (int(i) - int(x)) + (j - int(y)) * (j - int(y));
                if (d < best) { best = d; (*which)[size_t(y) * w + x] = uint32_t(j) * w + i; }
            }
            (*distance)[size_t(y) * w + x] = std::sqrt(float(best));
        }
}

float Apart(const float* a, const float* b)
{
    float s = 0;
    for (int k = 0; k < 3; k++) s += (a[k] - b[k]) * (a[k] - b[k]) * kWeight[k];
    return s;
}

// O quanto as cores de uma imagem enchem o espaço, fora a direção principal: numa versão de um tom só, quase nada.
double Colorful(const RecolorImage& r)
{
    double mean[3] = {}, c[3][3] = {};
    const double n = double(r.px.size() / 4);
    for (size_t i = 0; i < r.px.size(); i++) if (i % 4 < 3) mean[i % 4] += r.px[i] / n;
    for (size_t i = 0; i < r.px.size(); i += 4)
        for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) c[a][b] += (r.px[i + a] - mean[a]) * (r.px[i + b] - mean[b]) / (n - 1);
    double v[3] = {1, 0.9, 1.1}, top = 0;
    for (int turn = 0; turn < 200; turn++) {
        double u[3] = {};
        for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) u[a] += c[a][b] * v[b];
        top = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (top <= 0) break;
        for (int a = 0; a < 3; a++) v[a] = u[a] / top;
    }
    return c[0][0] + c[1][1] + c[2][2] - top;
}

Map Channel(const std::vector<float>& p, int k)
{
    Map m(p.size() / 4);
    for (size_t i = 0; i < m.size(); i++) m[i] = p[i * 4 + size_t(k)];
    return m;
}
}  // namespace

bool PortRetouched(uint64_t data) { return std::any_of(std::begin(kList), std::end(kList), [&](const auto& t) { return t.data == data; }); }

PortRetouch::PortRetouch(uint64_t data, const std::vector<RecolorImage>& palettes) : w_(palettes[0].w), h_(palettes[0].h), reach_(0)
{
    for (const auto& t : kList) if (t.data == data) reach_ = t.reach;
    const RecolorImage* reference = &palettes[0];
    double best = -1;
    for (const RecolorImage& r : palettes) if (const double c = Colorful(r); c > best) { best = c; reference = &r; }
    if (reach_ > 0) FindAreas(*reference);
    else FindEdges(*reference);
}

void PortRetouch::FindAreas(const RecolorImage& a)
{
    const size_t count = size_t(w_) * h_;
    auto at = [&](int x, int y) { return &a.px[(size_t(Clamp(y, h_)) * w_ + size_t(Clamp(x, w_))) * 4]; };
    // Pontos de borda: a cor está entre as de dois vizinhos opostos. São mistura, não cor do desenho.
    std::vector<uint8_t> mixed(count);
    for (int y = 0; y < int(h_); y++)
        for (int x = 0; x < int(w_); x++)
            for (const auto& d : {std::array{1, 0}, std::array{0, 1}, std::array{1, 1}, std::array{-1, 1}}) {
                const uint8_t *u = at(x + d[0], y + d[1]), *v = at(x - d[0], y - d[1]), *c = at(x, y);
                double n = 0, t = 0, off = 0;
                for (int k = 0; k < 3; k++) { n += (v[k] - u[k]) * (v[k] - u[k]); t += (c[k] - u[k]) * (v[k] - u[k]); }
                t /= std::max(n, 1.0);
                for (int k = 0; k < 3; k++) { const double e = u[k] + t * (v[k] - u[k]) - c[k]; off += e * e; }
                if (n > 45 * 45 && t > 0.12 && t < 0.88 && std::sqrt(off) < 0.3 * std::sqrt(n)) mixed[size_t(y) * w_ + size_t(x)] = 1;
            }
    // Junta as cores próximas, sempre o par mais próximo primeiro.
    struct Tone { double c[3]; double n; };
    std::vector<Tone> tones;
    std::vector<size_t> of(count);
    {
        std::map<std::array<uint8_t, 3>, size_t> seen;
        for (size_t i = 0; i < count; i++) seen[{a.px[i * 4], a.px[i * 4 + 1], a.px[i * 4 + 2]}]++;
        for (auto& [c, n] : seen) { tones.push_back({{double(c[0]), double(c[1]), double(c[2])}, double(n)}); n = tones.size() - 1; }
        for (size_t i = 0; i < count; i++) of[i] = seen[{a.px[i * 4], a.px[i * 4 + 1], a.px[i * 4 + 2]}];
    }
    while (tones.size() > 1) {
        double least = 1e30;
        size_t p = 0, q = 1;
        for (size_t i = 0; i < tones.size(); i++)
            for (size_t j = i + 1; j < tones.size(); j++) {
                double d = 0;
                for (int k = 0; k < 3; k++) d += (tones[i].c[k] - tones[j].c[k]) * (tones[i].c[k] - tones[j].c[k]) * double(kWeight[k]);
                if (d < least) { least = d; p = i; q = j; }
            }
        if (std::sqrt(least) > reach_) break;
        Tone &x = tones[p], &y = tones[q];
        for (int k = 0; k < 3; k++) x.c[k] = (x.c[k] * x.n + y.c[k] * y.n) / (x.n + y.n);
        x.n += y.n;
        tones.erase(tones.begin() + ptrdiff_t(q));
        for (size_t& o : of) o = o == q ? p : o > q ? o - 1 : o;
    }
    auto crowd = [&](const std::vector<size_t>& label, size_t i) {  // que parte dos 3x3 em volta é da mesma área
        Map m(count);
        for (size_t p = 0; p < count; p++) m[p] = label[p] == i;
        return Around(m, w_, h_, 0, [](float s, float v) { return s + v / 9; });
    };
    std::vector<std::array<float, 3>> colors;
    for (size_t i = 0; i < tones.size(); i++) {
        const Map near = crowd(of, i);
        size_t inside = 0, clear = 0;
        for (size_t p = 0; p < count; p++) if (of[p] == i) { inside += near[p] > 0.85f; clear += !mixed[p]; }
        if (double(inside) >= std::max(3.0, double(count) / 3000) || double(clear) >= std::max(10.0, double(count) / 900))
            colors.push_back({float(tones[i].c[0]), float(tones[i].c[1]), float(tones[i].c[2])});
    }
    std::vector<size_t> label(count);
    std::vector<uint8_t> close(count);
    for (size_t p = 0; p < count && !colors.empty(); p++) {
        const float c[3] = {float(a.px[p * 4]), float(a.px[p * 4 + 1]), float(a.px[p * 4 + 2])};
        float least = 1e30f;
        for (size_t i = 0; i < colors.size(); i++) if (const float d = Apart(c, colors[i].data()); d < least) { least = d; label[p] = i; }
        close[p] = std::sqrt(least) < reach_ * 0.8f;
    }
    for (size_t i = 0; i < colors.size(); i++) {
        const Map near = crowd(label, i);
        std::vector<uint8_t> m(count);
        for (size_t p = 0; p < count; p++) m[p] = label[p] == i && close[p] && (!mixed[p] || near[p] > 0.6f);
        area_.push_back(std::move(m));
    }
}

void PortRetouch::FindEdges(const RecolorImage& a)
{
    const size_t count = size_t(w_) * h_;
    Map soft[3];
    for (int k = 0; k < 3; k++) soft[k] = Gauss(Channel({a.px.begin(), a.px.end()}, k), w_, h_, 0.7f, Clamp);
    for (int j = -2; j <= 2; j++)
        for (int i = -2; i <= 2; i++) {
            Map m(count);
            for (int y = 0; y < int(h_); y++)
                for (int x = 0; x < int(w_); x++) {
                    const size_t p = size_t(y) * w_ + size_t(x), q = size_t(Clamp(y + j, h_)) * w_ + size_t(Clamp(x + i, w_));
                    float d = 0;
                    for (const Map& s : soft) d += (s[p] - s[q]) * (s[p] - s[q]);
                    m[p] = std::exp(-float(i * i + j * j) / (2 * 1.3f * 1.3f)) * std::exp(-d / (2 * kAlike * kAlike));
                }
            near_.push_back(std::move(m));
        }
    const std::vector<float> clean = Clean(a);  // line_ ainda vazia: a limpeza pura
    line_.resize(count);
    for (size_t p = 0; p < count; p++) {
        float e = 0;
        for (size_t k = 0; k < 3; k++) e += (a.px[p * 4 + k] - clean[p * 4 + k]) * (a.px[p * 4 + k] - clean[p * 4 + k]);
        line_[p] = Smooth01((std::sqrt(e) - 14) / 14);
    }
}

std::vector<float> PortRetouch::Clean(const RecolorImage& original) const
{
    std::vector<float> out(original.px.begin(), original.px.end());
    const size_t count = size_t(w_) * h_;
    for (int k = 0; k < 4; k++) {
        const Map q = Channel({original.px.begin(), original.px.end()}, k);
        if (reach_ > 0) {
            for (const std::vector<uint8_t>& m : area_) {
                Map v(count), c(count);
                for (size_t p = 0; p < count; p++) { v[p] = m[p]; c[p] = m[p] ? q[p] : 0; }
                v = Gauss(v, w_, h_, 1.6f, Clamp);
                c = Gauss(c, w_, h_, 1.6f, Clamp);
                for (size_t p = 0; p < count; p++) if (m[p]) out[p * 4 + size_t(k)] = c[p] / std::max(v[p], 1e-3f);
            }
            continue;
        }
        for (int y = 0; y < int(h_); y++)
            for (int x = 0; x < int(w_); x++) {
                const size_t p = size_t(y) * w_ + size_t(x);
                float sum = 0, weight = 0;
                for (int n = 0; n < 25; n++) {
                    const float f = near_[size_t(n)][p];
                    sum += f * q[size_t(Clamp(y + n / 5 - 2, h_)) * w_ + size_t(Clamp(x + n % 5 - 2, w_))];
                    weight += f;
                }
                float& v = out[p * 4 + size_t(k)];
                v = sum / weight;
                if (!line_.empty()) v += (q[p] - v) * line_[p];
            }
    }
    return out;
}

std::vector<uint8_t> PortRetouch::Sheet(const std::vector<float>& clean) const
{
    const uint32_t w = w_ + 2 * kRetouchPad, h = h_ + 2 * kRetouchPad;
    std::vector<uint8_t> out(size_t(w) * h * 3);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            for (size_t k = 0; k < 3; k++)
                out[(size_t(y) * w + x) * 3 + k] = uint8_t(std::clamp(clean[(size_t(Clamp(int(y) - int(kRetouchPad), h_)) * w_ + size_t(Clamp(int(x) - int(kRetouchPad), w_))) * 4 + k], 0.0f, 255.0f) + 0.5f);
    return out;
}

RecolorImage PortRetouch::Finish(const std::vector<float>& clean, const uint8_t* big) const
{
    const uint32_t bw = w_ * Z, bh = h_ * Z, sheetW = (w_ + 2 * kRetouchPad) * kRetouchTool, sheetH = (h_ + 2 * kRetouchPad) * kRetouchTool;
    const size_t count = size_t(w_) * h_, all = size_t(bw) * bh;
    Map g[3];
    {
        const std::vector<uint8_t> twice = Double(big, sheetW, sheetH);
        for (size_t k = 0; k < 3; k++) {
            g[k].resize(all);
            for (uint32_t y = 0; y < bh; y++)
                for (uint32_t x = 0; x < bw; x++) g[k][size_t(y) * bw + x] = twice[(size_t(y + kRetouchPad * Z) * sheetW * 2 + x + kRetouchPad * Z) * 3 + k];
        }
    }
    for (int k = 0; k < 3; k++) {
        const Map f = Channel(clean, k);
        if (reach_ > 0) {  // contorno mais firme
            const Map soft = Gauss(g[k], bw, bh, 3, Mirror);
            for (size_t p = 0; p < all; p++) g[k][p] += 0.8f * (g[k][p] - soft[p]);
        } else {           // a média de cada ponto do original não muda
            for (int turn = 0; turn < 2; turn++) {
                Map off = f;
                for (uint32_t y = 0; y < bh; y++) for (uint32_t x = 0; x < bw; x++) off[size_t(y / Z) * w_ + x / Z] -= g[k][size_t(y) * bw + x] / (Z * Z);
                const Map add = Grow(off, w_, h_);
                for (size_t p = 0; p < all; p++) g[k][p] += add[p];
            }
        }
        // A trava: nada mais claro nem mais escuro do que o original tem ali em volta. É o que acaba com os halos.
        const Map low = Grow(Around(f, w_, h_, 1e9f, [](float a, float b) { return std::min(a, b); }), w_, h_);
        const Map top = Grow(Around(f, w_, h_, -1e9f, [](float a, float b) { return std::max(a, b); }), w_, h_);
        for (size_t p = 0; p < all; p++) g[k][p] = std::min(std::max(g[k][p], low[p]), top[p]);
    }
    if (reach_ > 0) {  // dentro das áreas, a cor exata: a da mais parecida das que estão perto, se for quase ela
        Map best(all, 1e9f), color[3] = {Map(all), Map(all), Map(all)};
        for (const std::vector<uint8_t>& m : area_) {
            if (std::none_of(m.begin(), m.end(), [](uint8_t v) { return v; })) continue;
            Map distance, part(count);
            std::vector<uint32_t> which;
            Nearest(m, w_, h_, &distance, &which);
            for (size_t p = 0; p < count; p++) part[p] = m[p];
            part = Gauss(part, w_, h_, 1.5f, Clamp);
            Map tone[3];
            for (int k = 0; k < 3; k++) {
                const Map f = Channel(clean, k);
                Map c(count);
                for (size_t p = 0; p < count; p++) c[p] = m[p] ? f[p] : 0;
                c = Gauss(c, w_, h_, 1.5f, Clamp);
                for (size_t p = 0; p < count; p++) c[p] = distance[p] < 2.5f ? c[p] / std::max(part[p], 1e-4f) : f[which[p]];
                tone[k] = Grow(c, w_, h_);
            }
            for (float& d : distance) d = std::min(d, 9.0f);
            Map error = Grow(distance, w_, h_);
            for (size_t p = 0; p < all; p++) {
                const float far = std::max(error[p] - 1.2f, 0.0f), a[3] = {g[0][p], g[1][p], g[2][p]}, b[3] = {tone[0][p], tone[1][p], tone[2][p]};
                error[p] = std::min(Apart(a, b) + far * far * 900, 2500.0f);
            }
            error = Gauss(error, bw, bh, 2.2f, Mirror);
            for (size_t p = 0; p < all; p++)
                if (error[p] < best[p]) { best[p] = error[p]; for (int k = 0; k < 3; k++) color[k][p] = tone[k][p]; }
        }
        for (size_t p = 0; p < all; p++) {
            const float a[3] = {g[0][p], g[1][p], g[2][p]}, b[3] = {color[0][p], color[1][p], color[2][p]};
            best[p] = Apart(a, b);
        }
        best = Gauss(best, bw, bh, 0.8f, Mirror);
        for (size_t p = 0; p < all; p++) {
            const float t = Smooth01((44 - std::sqrt(best[p])) / 22);
            for (int k = 0; k < 3; k++) g[k][p] += (color[k][p] - g[k][p]) * t;
        }
    }
    const Map alpha = Grow(Channel(clean, 3), w_, h_);
    RecolorImage out{bw, bh, std::vector<uint8_t>(all * 4)};
    for (size_t p = 0; p < all; p++) {
        for (size_t k = 0; k < 3; k++) out.px[p * 4 + k] = uint8_t(std::clamp(g[k][p], 0.0f, 255.0f) + 0.5f);
        out.px[p * 4 + 3] = uint8_t(std::clamp(alpha[p], 0.0f, 255.0f) + 0.5f);
    }
    return out;
}
