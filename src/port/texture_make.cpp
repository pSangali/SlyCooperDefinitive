// SlyCooperDefinitive — faz as texturas em 4K no computador de quem joga: lê as do disco (disc_textures.cpp), amplia 4x em cada
// lado com o Real-ESRGAN (ferramentas/, programa à parte, de licença livre) e devolve a elas o tom e as formas largas da original.
//
// O jogo pinta a mesma imagem com muitas paletas. Só passam pelo ampliador as que não saem bem de outra por ajuste de cor
// (RecolorLoss); as demais são refeitas no jogo (gs_textures.cpp), pelo que diz o indice.txt: <dados> <paleta> <bits> <paleta da base>.
// <paleta> é o XXH3 das cores com as que a imagem não usa zeradas: o que sobra na paleta varia no jogo.
//
// Vão em folhas, várias do mesmo tamanho juntas, com kPad pontos de margem: o ampliador gasta margem própria em cada arquivo.
// Um lote pronto fica em <pasta>; parar no meio perde só o lote do momento.
//
// As dos personagens (PortRetouched) têm receita própria, em 8x (texture_retouch.cpp), e cada paleta ganha imagem própria.
#include "port_texture_make.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define XXH_INLINE_ALL
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "libs/stb_image.h"
#include "libs/stb_image_write.h"
#include "libs/xxhash.h"
#pragma clang diagnostic pop

#include "port_disc_textures.h"
#include "port_process.h"
#include "port_recolor.h"
#include "port_texture_retouch.h"
#include "ps2/disc/disc_index.h"
#include "ps2/disc/lzss.h"

namespace fs = std::filesystem;

namespace {
constexpr uint32_t kZoom = 4, kPad = 16, kSheet = 1000;
constexpr uint64_t kBatch = 3000000;  // pontos por vez no ampliador
constexpr double kLoss = 2;           // acima disto, a paleta ganha imagem própria
constexpr uint32_t kTiny = 16;
constexpr float kGrain = 0.7f, kGrainTop = 14;  // quanto do grão volta, e o tamanho a partir do qual já é contorno
constexpr int kThreads = 4;
using Plane = std::vector<float>;     // 4 valores por ponto

struct Picture {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> index;                      // com paleta
    std::map<uint64_t, std::vector<uint32_t>> cluts; // pelo XXH3 das cores usadas; sem paleta, uma só: os próprios pontos
};
using Key = std::pair<uint64_t, uint32_t>;           // <dados>, <bits>
struct Task { Key key; uint64_t clut; const Picture* p; };

template <class F> void Parallel(size_t count, const std::atomic<bool>& stop, F f, int workers = kThreads)
{
    std::atomic<size_t> next{0};
    std::vector<std::thread> threads(static_cast<size_t>(workers));
    for (std::thread& t : threads)
        t = std::thread([&] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (size_t i; !stop && (i = next++) < count;) f(i);
        });
    for (std::thread& t : threads) t.join();
}

RecolorImage Paint(const Picture& p, const std::vector<uint32_t>& clut)
{
    RecolorImage r{p.w, p.h, std::vector<uint8_t>(size_t(p.w) * p.h * 4)};
    for (size_t i = 0; i < r.px.size() / 4; i++) std::memcpy(&r.px[i * 4], &clut[p.index.empty() ? i : p.index[i]], 4);
    return r;
}

std::string FileName(const Key& k, uint64_t clut)
{
    char n[80];
    if (clut) std::snprintf(n, sizeof n, "%llx-%llx-%08x.png", (unsigned long long)k.first, (unsigned long long)clut, k.second);
    else std::snprintf(n, sizeof n, "%llx-%08x.png", (unsigned long long)k.first, k.second);
    return n;
}

bool ReadDisc(const fs::path& iso, const std::atomic<bool>& stop, const std::function<void(double)>& progress, std::map<Key, Picture>* out)
{
    const sly::disc::DiscImage first(iso);
    const auto levels = sly::disc::DiscIndex::read(sly::disc::Executable(first)).levels;
    std::mutex lock;
    std::atomic<bool> ok{true};
    size_t done = 0;
    Parallel(levels.size(), stop, [&](size_t i) {
        try {
            std::vector<DiscTexture> textures;
            std::string error;
            {
                const sly::disc::DiscImage disc(iso);
                const std::vector<uint8_t> level = sly::disc::unpackLzss(disc.read(levels[i].key.sector, levels[i].key.size));
                if (!PortReadLevelTextures(level, &textures, &error)) { std::fprintf(stderr, "[texturas] fase %zu: %s\n", i, error.c_str()); ok = false; return; }
            }
            std::lock_guard<std::mutex> l(lock);
            for (DiscTexture& t : textures) {
                Picture& p = (*out)[{t.name.data, t.name.bits}];
                p.w = t.w;
                p.h = t.h;
                if (t.index.empty()) { p.cluts.try_emplace(0, std::move(t.rgba)); continue; }
                if (p.index.empty()) p.index = std::move(t.index);
                std::array<bool, 256> used{};
                for (uint8_t v : p.index) used[v] = true;
                for (size_t c = 0; c < t.clut.size(); c++) if (!used[c]) t.clut[c] = 0;
                p.cluts.try_emplace(XXH3_64bits(t.clut.data(), t.clut.size() * 4), std::move(t.clut));
            }
            progress(double(++done) / double(levels.size()));
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[texturas] fase %zu: %s\n", i, e.what());
            ok = false;
        }
    });
    return ok && !stop;
}

// Média 1-2-1 nos dois sentidos, com a borda repetida.
Plane Blur(const Plane& in, uint32_t w, uint32_t h)
{
    Plane a(in.size()), b(in.size());
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            for (int k = 0; k < 4; k++)
                a[(size_t(y) * w + x) * 4 + k] = (in[(size_t(y) * w + (x ? x - 1 : 0)) * 4 + k] + 2 * in[(size_t(y) * w + x) * 4 + k] + in[(size_t(y) * w + std::min(x + 1, w - 1)) * 4 + k]) / 4;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            for (int k = 0; k < 4; k++)
                b[(size_t(y) * w + x) * 4 + k] = (a[(size_t(y ? y - 1 : 0) * w + x) * 4 + k] + 2 * a[(size_t(y) * w + x) * 4 + k] + a[(size_t(std::min(y + 1, h - 1)) * w + x) * 4 + k]) / 4;
    return b;
}

// Pontilhado forte, o truque do PS2 para ter mais cores: o que a média tira troca de sinal de um ponto para o outro, nos dois
// sentidos. O ampliador faria dele riscos e desenhos que não existem; essas vão para ele já suavizadas.
bool Dithered(const RecolorImage& r, double least = 3)
{
    if (r.w < 4 || r.h < 4) return false;
    const Plane c(r.px.begin(), r.px.end()), low = Blur(c, r.w, r.h);
    auto rest = [&](uint32_t x, uint32_t y, int k) { const size_t i = (size_t(y) * r.w + x) * 4 + k; return double(c[i] - low[i]); };
    double size = 0, energy = 1e-6, across = 0, down = 0;
    for (uint32_t y = 0; y + 1 < r.h; y++)
        for (uint32_t x = 0; x + 1 < r.w; x++)
            for (int k = 0; k < 3; k++) {
                const double v = rest(x, y, k);
                size += std::abs(v);
                energy += v * v;
                across -= v * rest(x + 1, y, k);
                down -= v * rest(x, y + 1, k);
            }
    return size / (3.0 * (r.w - 1) * (r.h - 1)) > least && std::min(across, down) / energy > 0.25;
}

// As que não passam pelo ampliador, só pela ampliação comum: as muito pequenas, sem desenho a reconhecer, e as que são quase só
// pontilhado, em que ele inventa mesmo depois de suavizadas.
bool Plain(const RecolorImage& r) { return std::min(r.w, r.h) < kTiny || Dithered(r, 10); }

// Escolhe as bases de cada imagem: primeiro as sem pontilhado, da paleta mais contrastada em diante.
void Choose(const std::map<Key, Picture>& pictures, const std::atomic<bool>& stop, std::vector<Task>* tasks, std::string* index)
{
    std::vector<const std::pair<const Key, Picture>*> list;
    for (const auto& p : pictures) list.push_back(&p);
    std::vector<std::vector<std::pair<uint64_t, uint64_t>>> chosen(list.size());
    Parallel(list.size(), stop, [&](size_t n) {
        const Picture& p = list[n]->second;
        struct One { bool dithered; double contrast; uint64_t clut; RecolorImage image; };
        std::vector<One> all;
        for (const auto& [name, clut] : p.cluts) {
            One o{false, 0, name, Paint(p, clut)};
            const size_t count = o.image.px.size() / 4;
            uint8_t low[4] = {255, 255, 255, 255}, high[4] = {};
            for (int k = 0; k < 4; k++) {
                double sum = 0, square = 0;
                for (size_t i = 0; i < count; i++) {
                    const uint8_t v = o.image.px[i * 4 + k];
                    low[k] = std::min(low[k], v);
                    high[k] = std::max(high[k], v);
                    sum += v;
                    square += double(v) * v;
                }
                if (k < 3) o.contrast += std::sqrt(std::max(0.0, square / double(count) - sum / double(count) * sum / double(count)));
            }
            if (!std::memcmp(low, high, 4)) continue;  // de uma cor só: nada a melhorar
            o.dithered = Dithered(o.image);
            all.push_back(std::move(o));
        }
        std::sort(all.begin(), all.end(), [](const One& a, const One& b) { return a.dithered != b.dithered ? b.dithered : a.contrast != b.contrast ? a.contrast > b.contrast : a.clut < b.clut; });
        std::vector<const One*> bases;
        for (const One& o : all) {
            const One* best = nullptr;
            double least = PortRetouched(list[n]->first.first) ? -1 : kLoss;
            for (const One* b : bases)
                if (const double loss = RecolorLoss(o.image, b->image); loss <= least) { least = loss; best = b; }
            if (!best) bases.push_back(best = &o);
            chosen[n].push_back({o.clut, best->clut});
        }
    });
    char line[96];
    for (size_t n = 0; n < list.size(); n++)
        for (const auto& [clut, base] : chosen[n]) {
            std::snprintf(line, sizeof line, "%llx %llx %08x %llx\n", (unsigned long long)list[n]->first.first, (unsigned long long)clut, list[n]->first.second, (unsigned long long)base);
            *index += line;
            if (clut == base) tasks->push_back({list[n]->first, clut, &list[n]->second});
        }
    std::stable_sort(tasks->begin(), tasks->end(), [](const Task& a, const Task& b) { return a.p->w != b.p->w ? a.p->w < b.p->w : a.p->h < b.p->h; });
}

// A imagem com margem, sem o alfa: a cor debaixo do transparente vira a dos vizinhos, para não sujar a borda do recorte.
Plane Prepare(const RecolorImage& r)
{
    const int w = int(r.w), h = int(r.h);
    Plane c(r.px.begin(), r.px.end());
    std::vector<uint8_t> known(size_t(w) * h);
    size_t missing = 0;
    for (size_t i = 0; i < known.size(); i++) missing += !(known[i] = r.px[i * 4 + 3] > 8);
    if (missing == known.size()) missing = 0;
    for (int turn = 0; missing && turn < 12; turn++) {
        const std::vector<uint8_t> before = known;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (before[size_t(y) * w + x]) continue;
                float sum[3] = {};
                int n = 0;
                for (int j = -1; j <= 1; j++)
                    for (int i = -1; i <= 1; i++) {
                        const size_t at = size_t((y + j + h) % h) * w + (x + i + w) % w;
                        if (!before[at]) continue;
                        for (int k = 0; k < 3; k++) sum[k] += c[at * 4 + k];
                        n++;
                    }
                if (!n) continue;
                for (int k = 0; k < 3; k++) c[(size_t(y) * w + x) * 4 + k] = sum[k] / float(n);
                known[size_t(y) * w + x] = 1;
                missing--;
            }
    }
    // Repete na margem só se as pontas combinam; senão, estica a borda.
    auto wraps = [&](int count, int across, auto at) {
        double seam = 0, inside = 0;
        for (int a = 0; a < across; a++)
            for (int k = 0; k < 3; k++) {
                seam += std::abs(at(0, a)[k] - at(count - 1, a)[k]);
                for (int i = 1; i < count; i++) inside += std::abs(at(i, a)[k] - at(i - 1, a)[k]);
            }
        return seam / across < inside / (double(across) * std::max(count - 1, 1)) * 2.5 + 4 * 3;
    };
    const bool wrapX = wraps(w, h, [&](int i, int a) { return &c[(size_t(a) * w + i) * 4]; });
    const bool wrapY = wraps(h, w, [&](int i, int a) { return &c[(size_t(i) * w + a) * 4]; });
    const int pad = int(kPad), bw = w + 2 * pad, bh = h + 2 * pad;
    Plane out(size_t(bw) * bh * 4);
    auto from = [&](int v, int n, bool wrap) { v -= pad; return wrap ? (v % n + n) % n : std::clamp(v, 0, n - 1); };
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) std::memcpy(&out[(size_t(y) * bw + x) * 4], &c[(size_t(from(y, h, wrapY)) * w + from(x, w, wrapX)) * 4], 16);
    return Dithered(r) ? Blur(out, uint32_t(bw), uint32_t(bh)) : out;
}

uint8_t Byte(float v) { return uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f)); }

// big: a parte da folha ampliada que é desta textura, com a margem, em RGB; nulo: só a ampliação comum.
RecolorImage Finish(const RecolorImage& original, const uint8_t* big, size_t stride)
{
    const uint32_t w = original.w, h = original.h, bw = w + 2 * kPad, bh = h + 2 * kPad;
    Plane rest = Prepare(original);
    for (uint32_t y = 0; big && y < bh; y++)
        for (uint32_t x = 0; x < bw; x++)
            for (int k = 0; k < 3; k++) {
                uint32_t sum = 0;
                for (uint32_t j = 0; j < kZoom; j++) for (uint32_t i = 0; i < kZoom; i++) sum += big[(y * kZoom + j) * stride + (x * kZoom + i) * 3 + k];
                float& v = rest[(size_t(y) * bw + x) * 4 + k];
                v = std::round(v) - float(sum) / (kZoom * kZoom);
            }
    // O alfa vai no quarto valor: ampliado liso, e firme no recorte (quase só 0 ou cheio).
    int low = 255, top = 0;
    size_t sharp = 0;
    for (size_t i = 3; i < original.px.size(); i += 4) { low = std::min<int>(low, original.px[i]); top = std::max<int>(top, original.px[i]); }
    for (size_t i = 3; i < original.px.size(); i += 4) sharp += original.px[i] < 8 || original.px[i] > top - 8;
    const bool cutout = double(sharp) > 0.97 * double(original.px.size() / 4);
    if (big || Dithered(original)) {
        Plane low = Blur(rest, bw, bh);
        // O grão da original (grama, terra, pedra), que o ampliador alisa: volta em parte. As diferenças grandes são os degraus dos
        // contornos, que ele acertou, e ficam de fora; o pontilhado também.
        if (big && !Dithered(original))
            for (size_t i = 0; i < low.size(); i++) {
                const float fine = rest[i] - low[i], size = fine / kGrainTop;
                low[i] += kGrain * fine / (1 + size * size * size * size);
            }
        rest.swap(low);
    }
    for (uint32_t y = 0; y < bh; y++)
        for (uint32_t x = 0; x < bw; x++)
            rest[(size_t(y) * bw + x) * 4 + 3] = original.px[(size_t(std::clamp(int(y) - int(kPad), 0, int(h) - 1)) * w + std::clamp(int(x) - int(kPad), 0, int(w) - 1)) * 4 + 3];
    const Plane add = CubicGrow(rest, bw, bh, bw * kZoom, bh * kZoom);
    RecolorImage out{w * kZoom, h * kZoom, std::vector<uint8_t>(size_t(w) * h * kZoom * kZoom * 4)};
    for (uint32_t y = 0; y < out.h; y++)
        for (uint32_t x = 0; x < out.w; x++) {
            const uint32_t sy = y + kPad * kZoom, sx = x + kPad * kZoom;
            const float* a = &add[(size_t(sy) * bw * kZoom + sx) * 4];
            uint8_t* d = &out.px[(size_t(y) * out.w + x) * 4];
            for (int k = 0; k < 3; k++) d[k] = Byte((big ? float(big[sy * stride + sx * 3 + k]) : 0) + a[k]);
            if (low == top) { d[3] = uint8_t(top); continue; }
            float v = a[3];
            if (cutout) v = ((v / float(top) - 0.5f) * 2.5f + 0.5f) * float(top);
            d[3] = Byte(std::clamp(v, 0.0f, float(top)));
        }
    return out;
}

std::vector<uint8_t> ReadAll(const fs::path& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::vector<uint8_t> d(size_t(f.tellg()));
    f.seekg(0);
    f.read(reinterpret_cast<char*>(d.data()), std::streamsize(d.size()));
    return f ? d : std::vector<uint8_t>{};
}

// Com outro nome até acabar: um arquivo com o nome certo está sempre inteiro.
bool WritePng(const fs::path& path, const std::vector<uint8_t>& px, uint32_t w, uint32_t h, int channels)
{
    fs::path part = path;
    part += L".parte";
    std::ofstream f(part, std::ios::binary);
    stbi_write_png_to_func([](void* to, void* data, int size) { static_cast<std::ofstream*>(to)->write(static_cast<const char*>(data), size); }, &f, int(w), int(h), channels, px.data(), int(w) * channels);
    f.close();
    std::error_code ec;
    if (f) fs::rename(part, path, ec);
    return f && !ec;
}

// Quem já tem arquivo próprio na pasta fica com ele, mesmo sem ser base: são as texturas retocadas depois.
std::string KeepOwn(const std::string& index, const fs::path& folder)
{
    std::istringstream in(index);
    std::string out, data, clut, bits, base;
    std::error_code ec;
    while (in >> data >> clut >> bits >> base) {
        if (fs::exists(folder / (data + "-" + clut + "-" + bits + ".png"), ec)) base = clut;
        out += data + " " + clut + " " + bits + " " + base + "\n";
    }
    return out;
}

struct Sheet { size_t from, count; uint32_t columns, rows, cellW, cellH; };
std::vector<Sheet> Lay(const std::vector<Task>& tasks)
{
    std::vector<Sheet> out;
    for (size_t i = 0; i < tasks.size();) {
        const Picture& p = *tasks[i].p;
        Sheet s{i, 0, 0, 0, p.w + 2 * kPad, p.h + 2 * kPad};
        s.columns = std::max(kSheet / s.cellW, 1u);
        s.rows = std::max(kSheet / s.cellH, 1u);
        while (i < tasks.size() && s.count < size_t(s.columns) * s.rows && tasks[i].p->w == p.w && tasks[i].p->h == p.h) { s.count++; i++; }
        if (s.count < s.columns) s.columns = uint32_t(s.count);
        s.rows = uint32_t((s.count + s.columns - 1) / s.columns);
        out.push_back(s);
    }
    return out;
}
std::wstring SheetName(size_t i) { wchar_t n[16]; std::swprintf(n, 16, L"%05u.png", unsigned(i)); return n; }

bool Make(const std::vector<Task>& tasks, const fs::path& tools, const fs::path& work, const fs::path& to, const std::atomic<bool>& stop, const std::function<void(double)>& progress)
{
    const std::vector<Sheet> sheets = Lay(tasks);
    auto area = [&](const Sheet& s) { return uint64_t(s.columns) * s.rows * s.cellW * s.cellH; };
    uint64_t total = 0, done = 0;
    for (const Sheet& s : sheets) total += area(s);
    std::error_code ec;
    std::thread finisher;
    std::atomic<bool> ok{true};
    for (size_t at = 0, batch = 0; ok && !stop && at < sheets.size(); batch++) {
        // Duas pastas de cada, em revezamento: uma sendo ampliada, a outra sendo terminada.
        const std::wstring side = batch % 2 ? L"b" : L"a";
        const fs::path small = work / (L"p" + side), big = work / (L"g" + side);
        for (const fs::path& d : {small, big}) { fs::remove_all(d, ec); fs::create_directories(d, ec); }
        size_t end = at;
        uint64_t points = 0;
        while (end < sheets.size() && (end == at || points + area(sheets[end]) <= kBatch)) points += area(sheets[end++]);
        Parallel(end - at, stop, [&, at](size_t n) {
            const Sheet& s = sheets[at + n];
            const uint32_t w = s.columns * s.cellW, h = s.rows * s.cellH;
            std::vector<uint8_t> px(size_t(w) * h * 3);
            for (size_t i = 0; i < s.count; i++) {
                const Task& t = tasks[s.from + i];
                const Plane c = Prepare(Paint(*t.p, t.p->cluts.at(t.clut)));
                const uint32_t x0 = uint32_t(i % s.columns) * s.cellW, y0 = uint32_t(i / s.columns) * s.cellH;
                for (uint32_t y = 0; y < s.cellH; y++)
                    for (uint32_t x = 0; x < s.cellW; x++)
                        for (int k = 0; k < 3; k++) px[(size_t(y0 + y) * w + x0 + x) * 3 + k] = Byte(c[(size_t(y) * s.cellW + x) * 4 + k]);
            }
            if (!WritePng(small / SheetName(n), px, w, h, 3)) ok = false;
        });
        if (stop || !ok) break;
        const int code = PortRunHidden(tools / L"realesrgan-ncnn-vulkan.exe", L"-i p" + side + L" -o g" + side + L" -n realesrgan-x4plus -s 4 -m models -j 1:2:2", work, stop, [&] {
            size_t ready = 0;
            for (fs::directory_iterator it(big, ec), last; !ec && it != last; it.increment(ec)) ready++;
            progress(double(done + points * std::min(ready, end - at) / (end - at)) / double(total));
        });
        if (finisher.joinable()) finisher.join();
        if (code != 0) { if (!stop) std::fprintf(stderr, "[texturas] ampliador: código %d\n", code); ok = false; break; }
        finisher = std::thread([&, at, end, big] {
            Parallel(end - at, stop, [&](size_t n) {
                const Sheet& s = sheets[at + n];
                const std::vector<uint8_t> file = ReadAll(big / SheetName(n));
                int w = 0, h = 0, comp = 0;
                stbi_uc* p = file.empty() ? nullptr : stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &comp, 3);
                if (!p || uint32_t(w) != s.columns * s.cellW * kZoom || uint32_t(h) != s.rows * s.cellH * kZoom) ok = false;
                else
                    for (size_t i = 0; i < s.count && !stop; i++) {
                        const Task& t = tasks[s.from + i];
                        const size_t stride = size_t(w) * 3;
                        const uint8_t* part = p + (i / s.columns) * s.cellH * kZoom * stride + (i % s.columns) * s.cellW * kZoom * 3;
                        const RecolorImage r = Finish(Paint(*t.p, t.p->cluts.at(t.clut)), part, stride);
                        if (!WritePng(to / FileName(t.key, t.clut), r.px, r.w, r.h, 4)) ok = false;
                    }
                stbi_image_free(p);
            });
        });
        done += points;
        at = end;
    }
    if (finisher.joinable()) finisher.join();
    return ok && !stop;
}

// Já está na pasta? A retocada, só se for mesmo o retoque: um pacote mais antigo tem no lugar dela a comum, em 4x.
bool Ready(const Task& t, const fs::path& folder)
{
    const fs::path path = folder / FileName(t.key, t.clut);
    std::error_code ec;
    if (!PortRetouched(t.key.first)) return fs::exists(path, ec);
    uint8_t head[20] = {};
    std::ifstream f(path, std::ios::binary);
    f.read(reinterpret_cast<char*>(head), sizeof head);
    return f && (uint32_t(head[16]) << 24 | uint32_t(head[17]) << 16 | uint32_t(head[18]) << 8 | head[19]) == t.p->w * kRetouchZoom;
}

bool MakeRetouched(const std::vector<Task>& tasks, const fs::path& tools, const fs::path& work, const fs::path& to, const std::atomic<bool>& stop, const std::function<void(double)>& progress)
{
    if (tasks.empty()) return !stop;
    std::error_code ec;
    const fs::path small = work / L"pr", big = work / L"gr";
    for (const fs::path& d : {small, big}) { fs::remove_all(d, ec); fs::create_directories(d, ec); }
    std::map<Key, PortRetouch> recipes;
    for (const Task& t : tasks) {
        if (recipes.count(t.key)) continue;
        std::vector<RecolorImage> palettes;
        for (const auto& [name, clut] : t.p->cluts) palettes.push_back(Paint(*t.p, clut));
        recipes.try_emplace(t.key, t.key.first, palettes);
    }
    std::atomic<bool> ok{true};
    std::vector<Plane> clean(tasks.size());
    Parallel(tasks.size(), stop, [&](size_t i) {
        const Task& t = tasks[i];
        const PortRetouch& r = recipes.at(t.key);
        clean[i] = r.Clean(Paint(*t.p, t.p->cluts.at(t.clut)));
        if (!WritePng(small / SheetName(i), r.Sheet(clean[i]), t.p->w + 2 * kRetouchPad, t.p->h + 2 * kRetouchPad, 3)) ok = false;
    });
    if (stop || !ok) return false;
    const int code = PortRunHidden(tools / L"realesrgan-ncnn-vulkan.exe", L"-i pr -o gr -n realesrgan-x4plus -s 4 -m models -j 1:2:2", work, stop, [] {});
    if (code != 0) { if (!stop) std::fprintf(stderr, "[texturas] ampliador, no retoque: código %d\n", code); return false; }
    std::atomic<size_t> done{0};
    Parallel(tasks.size(), stop, [&](size_t i) {
        const Task& t = tasks[i];
        const std::vector<uint8_t> file = ReadAll(big / SheetName(i));
        int w = 0, h = 0, comp = 0;
        stbi_uc* p = file.empty() ? nullptr : stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &comp, 3);
        if (!p || uint32_t(w) != (t.p->w + 2 * kRetouchPad) * kRetouchTool || uint32_t(h) != (t.p->h + 2 * kRetouchPad) * kRetouchTool) ok = false;
        else {
            const RecolorImage r = recipes.at(t.key).Finish(clean[i], p);
            if (!WritePng(to / FileName(t.key, t.clut), r.px, r.w, r.h, 4)) ok = false;
        }
        stbi_image_free(p);
        progress(double(++done) / double(tasks.size()));
    }, 2);  // cada uma pede bastante memória, e o jogo é de 32 bits
    return ok && !stop;
}
}  // namespace

fs::path PortTextureTools(const fs::path& exeDir)
{
    std::error_code ec;
    const fs::path dir = exeDir / L"ferramentas";
    return fs::exists(dir / L"realesrgan-ncnn-vulkan.exe", ec) && fs::exists(dir / L"models" / L"realesrgan-x4plus.bin", ec) ? dir : fs::path{};
}

PortTextureResult PortTexturesMake(const fs::path& iso, const fs::path& tools, const fs::path& folder, const std::atomic<bool>& stop, const std::function<void(double)>& progress)
{
    std::error_code ec;
    const fs::path work = folder / L"_fazendo";
    fs::remove_all(work, ec);  // sobras de uma vez interrompida
    fs::create_directories(work / L"models", ec);
    const fs::space_info space = fs::space(work, ec);
    if (ec || space.available < 4ull << 30) return PortTextureResult::NoSpace;
    // Caminho relativo, sem acentos; o ampliador exige o nome "models".
    for (const wchar_t* end : {L".bin", L".param"}) if (!ec) fs::copy_file(tools / L"models" / (std::wstring(L"realesrgan-x4plus") + end), work / L"models" / (std::wstring(L"realesrgan-x4plus") + end), ec);
    bool ok = !ec;
    try {
        std::map<Key, Picture> pictures;
        std::vector<Task> tasks;
        std::string index;
        const ULONGLONG t0 = GetTickCount64();
        ok = ok && ReadDisc(iso, stop, [&](double part) { progress(part * 0.02); }, &pictures);
        if (ok) Choose(pictures, stop, &tasks, &index);
        const size_t all = tasks.size();
        std::erase_if(tasks, [&](const Task& t) { return Ready(t, folder); });
        const ULONGLONG t1 = GetTickCount64();
        if (ok && !stop) std::fprintf(stderr, "[texturas] %zu imagens no disco, %zu a ampliar, %zu já prontas; leitura em %llu s\n", pictures.size(), all, all - tasks.size(), (t1 - t0) / 1000);
        const double before = 0.02 + 0.98 * (all ? double(all - tasks.size()) / double(all) : 0);
        std::vector<Task> retouched;
        for (const Task& t : tasks) if (PortRetouched(t.key.first)) retouched.push_back(t);
        std::erase_if(tasks, [](const Task& t) { return PortRetouched(t.key.first); });
        const double end = retouched.empty() ? 1 : 0.95;
        std::atomic<bool> written{true};
        std::vector<uint8_t> plain(tasks.size());
        Parallel(tasks.size(), stop, [&](size_t i) {
            const Task& t = tasks[i];
            const RecolorImage image = Paint(*t.p, t.p->cluts.at(t.clut));
            if (!(plain[i] = Plain(image))) return;
            const RecolorImage r = Finish(image, nullptr, 0);
            if (!WritePng(folder / FileName(t.key, t.clut), r.px, r.w, r.h, 4)) written = false;
        });
        const size_t common = size_t(std::count(plain.begin(), plain.end(), 1));
        if (common) std::fprintf(stderr, "[texturas] %zu pela ampliação comum\n", common);
        std::vector<Task> rest;
        for (size_t i = 0; i < tasks.size(); i++) if (!plain[i]) rest.push_back(tasks[i]);
        tasks.swap(rest);
        ok = ok && written && !stop && Make(tasks, tools, work, folder, stop, [&](double part) { progress(before + (end - before) * part); });
        ok = ok && MakeRetouched(retouched, tools, work, folder, stop, [&](double part) { progress(std::max(before, end) + (1 - std::max(before, end)) * part); });
        if (ok) {
            std::ofstream f(folder / kPortOwnIndex, std::ios::binary);
            f << KeepOwn(index, folder);
            f.close();
            ok = bool(f);
            std::fprintf(stderr, "[texturas] prontas em %llu s\n", (GetTickCount64() - t0) / 1000);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[texturas] %s\n", e.what());
        ok = false;
    }
    fs::remove_all(work, ec);
    return stop ? PortTextureResult::Stopped : ok ? PortTextureResult::Done : PortTextureResult::Failed;
}
