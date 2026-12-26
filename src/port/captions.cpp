// SlyCooperDefinitive — legendas em português das falas que o jogo só tem em voz: os vídeos, a Carmelita, o Murray, os avisos
// do esconderijo e algumas cenas. Só aparecem com o idioma em português (translation.cpp); em inglês o jogo fica como era.
//
// Nas fases o jogo as escreve com a própria fonte (DrawScreenElements, tools/port/patches.py). Num vídeo não há fase desenhada:
// aqui as letras são copiadas da fonte do jogo para dentro do quadro decodificado, antes de ele ir para o GS.
#include "port_captions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "port_audio.h"
#include "port_text.h"

namespace {

struct Line { int key, begin, end; const char* text; };
const Line kLines[] = {
#include "captions_pt.inc"
};

const char* Find(int key, double seconds)
{
    const int at = int(seconds * 100);
    for (const Line& l : kLines)
        if (l.key == key && at >= l.begin && at < l.end) return l.text;
    return nullptr;
}

std::string Latin1(const char* utf8)
{
    std::string out;
    for (; *utf8; utf8++) {
        const uint8_t b = uint8_t(*utf8);
        if (b >= 0xC2 && b <= 0xC3 && utf8[1]) out += char((b << 6) | (uint8_t(*++utf8) & 0x3F));
        else out += char(b);
    }
    return out;
}

// A fonte de texto da fase, guardada quando chega do disco: uma imagem por letra (RGBA, alfa 0..255).
struct Letter { int w = 0; std::vector<uint8_t> rgba; };
std::map<uint8_t, Letter> g_letters;
int g_height = 0;
constexpr int kSpace = 10;

int Advance(uint8_t c)
{
    auto it = g_letters.find(c);
    return it == g_letters.end() ? kSpace : it->second.w + 1;
}

constexpr float kScale = 0.72f;

std::vector<std::string> Break(const std::string& text, float limit)
{
    std::vector<std::string> lines;
    std::string line, word;
    float x = 0, w = 0;
    auto flush = [&] {
        if (!line.empty() && x + kSpace * kScale + w > limit) { lines.push_back(line); line.clear(); x = 0; }
        if (!line.empty()) { line += ' '; x += kSpace * kScale; }
        line += word; x += w; word.clear(); w = 0;
    };
    for (char c : text) {
        if (c == ' ') flush();
        else { word += c; w += Advance(uint8_t(c)) * kScale; }
    }
    flush();
    lines.push_back(line);
    return lines;
}

// O menor número de linhas que cabe na largura, com as linhas parecidas entre si.
std::vector<std::string> Wrap(const std::string& text, float limit)
{
    std::vector<std::string> best = Break(text, limit);
    const size_t count = best.size();
    for (float l = limit - 16; l > limit / 4; l -= 16) {
        std::vector<std::string> tighter = Break(text, l);
        if (tighter.size() > count) break;
        best = std::move(tighter);
    }
    return best;
}

// O quadro decodificado: blocos de 16x16 RGBA, coluna por coluna (UploadMovieFrame).
struct Picture {
    uint8_t* data; int w, h;
    uint8_t* At(int x, int y) const { return data + (size_t(x / 16) * (h / 16) + y / 16) * 1024 + ((y % 16) * 16 + x % 16) * 4; }
    void Blend(int x, int y, const float* rgb, float a) const
    {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
        uint8_t* p = At(x, y);
        for (int i = 0; i < 3; i++) p[i] = uint8_t(std::clamp(p[i] + (rgb[i] - p[i]) * std::min(a, 1.0f), 0.0f, 255.0f));
    }
};

void DrawLetter(const Picture& pic, const Letter& l, float left, int top, int dx, int dy, bool shadow)
{
    const int x0 = int(left), x1 = int(left + l.w * kScale) + 1, rows = int(g_height * kScale) + 1;
    for (int y = 0; y < rows; y++)
        for (int x = x0; x <= x1; x++) {
            const float u = (x + 0.5f - left) / kScale - 0.5f, v = (y + 0.5f) / kScale - 0.5f;
            const int iu = int(u + 8) - 8, iv = int(v + 8) - 8;
            float sum[4] = {};
            for (int k = 0; k < 4; k++) {
                const int tu = iu + (k & 1), tv = iv + (k >> 1);
                if (tu < 0 || tv < 0 || tu >= l.w || tv >= g_height) continue;
                const float f = ((k & 1) ? u - iu : 1 - (u - iu)) * ((k >> 1) ? v - iv : 1 - (v - iv));
                const uint8_t* t = &l.rgba[size_t(tv * l.w + tu) * 4];
                const float a = t[3] / 255.0f * f;
                for (int i = 0; i < 3; i++) sum[i] += t[i] * a;
                sum[3] += a;
            }
            if (sum[3] <= 0.01f) continue;
            float rgb[3] = {0, 0, 0};
            if (!shadow) for (int i = 0; i < 3; i++) rgb[i] = std::min(255.0f, sum[i] / sum[3] * 1.4f);  // a cor da fonte é cinza-clara
            pic.Blend(x + dx, top + y + dy, rgb, shadow ? sum[3] * 0.6f : sum[3]);
        }
}

}  // namespace

void PortCaptionFont(const unsigned char* pixels, int side, const unsigned char* palette, const void* glyphs, int count, int height)
{
    struct Glyph { uint16_t key, u, v, w; };
    if (!pixels || !palette || side != 512 || height <= 0 || height > 64) return;
    g_letters.clear();
    g_height = height;
    const Glyph* g = static_cast<const Glyph*>(glyphs);
    for (int i = 0; i < count; i++) {
        if (g[i].key > 255 || g[i].w == 0 || g[i].u + g[i].w > side || g[i].v + height > side) continue;
        Letter& l = g_letters[uint8_t(g[i].key)];
        l.w = g[i].w;
        l.rgba.resize(size_t(l.w * height) * 4);
        for (int row = 0; row < height; row++)
            for (int x = 0; x < l.w; x++) {
                const size_t o = size_t(side - 1 - g[i].v - row) * side + g[i].u + x;  // a imagem é de baixo para cima
                const unsigned char* c = palette + ((pixels[o >> 1] >> ((o & 1) * 4)) & 15) * 4;
                uint8_t* t = &l.rgba[size_t(row * l.w + x) * 4];
                std::memcpy(t, c, 3);
                t[3] = uint8_t(std::min(255, c[3] * 2));  // 0x80 = opaco no GS
            }
    }
}

char* PortCaptionVoice(void)
{
    if (PortTextLanguage() == 0) return nullptr;
    int32_t sector = 0;
    double seconds = 0;
    if (!SndStreamPosition(&sector, &seconds)) return nullptr;
    const char* text = Find(sector, seconds);
    if (!text) return nullptr;
    static char shown[256];  // o jogo quebra as linhas no lugar: uma cópia nova por quadro
    std::string broken;
    for (const std::string& line : Wrap(Latin1(text), 550.0f)) broken += (broken.empty() ? "" : "\n") + line;
    std::snprintf(shown, sizeof shown, "%s", broken.c_str());
    return shown;
}

void PortCaptionMovie(unsigned char* picture, int width, int height, int pictureIndex, int movie)
{
    static const bool log = std::getenv("SLY_MOVIE_LOG") != nullptr;  // sincronia: tempo da imagem, do som e do relógio
    if (log && pictureIndex % 60 == 0) {
        static std::chrono::steady_clock::time_point start;
        const auto now = std::chrono::steady_clock::now();
        if (pictureIndex == 0) start = now;
        std::fprintf(stderr, "[vídeo %d] imagem %.2f s, som %.2f s, relógio %.2f s\n", movie, pictureIndex * 1001 / 30000.0, SndMovieSeconds(),
                     std::chrono::duration<double>(now - start).count());
    }
    if (PortTextLanguage() == 0 || g_letters.empty() || !picture) return;
    const char* text = Find(-1 - movie, pictureIndex * 1001 / 30000.0);
    if (!text) return;
    const Picture pic{picture, width, height};
    const std::vector<std::string> lines = Wrap(Latin1(text), width * 0.92f);
    const int step = int(g_height * kScale);
    int y = height - 3 - step * int(lines.size());
    for (const std::string& line : lines) {
        for (int pass = 0; pass < 2; pass++) {
            float w = 0;
            for (char c : line) w += Advance(uint8_t(c)) * kScale;
            float x = (width - w) / 2;
            for (char c : line) {
                auto it = g_letters.find(uint8_t(c));
                if (it != g_letters.end()) {
                    if (pass == 0) for (int d = 0; d < 4; d++) DrawLetter(pic, it->second, x, y, d & 1 ? 2 : -1, d & 2 ? 2 : -1, true);
                    else DrawLetter(pic, it->second, x, y, 0, 0, false);
                }
                x += Advance(uint8_t(c)) * kScale;
            }
        }
        y += step;
    }
}

namespace {

// A legenda em alta, desenhada uma vez por texto: brilho e opacidade.
struct Overlay {
    std::string text;
    int scale = 0, w = 0, h = 0;
    std::vector<float> luma, alpha;
};

void OverlayLetter(Overlay& o, const Letter& l, float left, float top, float size, bool shadow)
{
    for (int y = int(top); y <= int(top + g_height * size) + 1; y++)
        for (int x = int(left); x <= int(left + l.w * size) + 1; x++) {
            if (x < 0 || y < 0 || x >= o.w || y >= o.h) continue;
            const float u = (x + 0.5f - left) / size - 0.5f, v = (y + 0.5f - top) / size - 0.5f;
            const int iu = int(std::floor(u)), iv = int(std::floor(v));
            float sum = 0, a = 0;
            for (int k = 0; k < 4; k++) {
                const int tu = iu + (k & 1), tv = iv + (k >> 1);
                if (tu < 0 || tv < 0 || tu >= l.w || tv >= g_height) continue;
                const uint8_t* t = &l.rgba[size_t(tv * l.w + tu) * 4];
                const float f = ((k & 1) ? u - iu : 1 - (u - iu)) * ((k >> 1) ? v - iv : 1 - (v - iv)) * t[3] / 255.0f;
                sum += (t[0] * 0.2126f + t[1] * 0.7152f + t[2] * 0.0722f) * f;
                a += f;
            }
            if (a <= 0.01f) continue;
            const float value = shadow ? 0 : std::min(255.0f, sum / a * 1.4f);
            float cover = std::clamp((a - 0.5f) * 1.8f + 0.5f, 0.0f, 1.0f);  // contorno mais firme que o da letra esticada
            if (shadow) cover *= 0.6f;
            const size_t at = size_t(y) * o.w + x;
            const float total = cover + o.alpha[at] * (1 - cover);
            if (total > 0) o.luma[at] = (value * cover + o.luma[at] * o.alpha[at] * (1 - cover)) / total;
            o.alpha[at] = total;
        }
}

}  // namespace

void PortCaptionMovieHd(unsigned char* nv12, int width, int height, int bottom, int pictureIndex, int movie)
{
    if (PortTextLanguage() == 0 || g_letters.empty() || width < 640) return;
    const char* text = Find(-1 - movie, pictureIndex * 1001 / 30000.0);
    if (!text) return;
    static Overlay o;
    const int scale = width / 640;
    const float size = kScale * scale;
    if (o.text != text || o.scale != scale || o.w != width) {
        const std::vector<std::string> lines = Wrap(Latin1(text), 640 * 0.92f);
        const float step = g_height * size;
        o.text = text;
        o.scale = scale;
        o.w = width;
        o.h = (int(step * lines.size()) + 6 * scale) & ~1;
        o.luma.assign(size_t(o.w) * o.h, 0.0f);
        o.alpha.assign(size_t(o.w) * o.h, 0.0f);
        for (int pass = 0; pass < 5; pass++) {
            float y = 2.0f * scale;
            for (const std::string& line : lines) {
                float w = 0;
                for (char c : line) w += Advance(uint8_t(c)) * size;
                float x = (width - w) / 2;
                for (char c : line) {
                    auto it = g_letters.find(uint8_t(c));
                    if (it != g_letters.end())
                        OverlayLetter(o, it->second, x + (pass == 4 ? 0 : (pass & 1 ? 1.5f : -1.0f) * scale),
                                      y + (pass == 4 ? 0 : (pass & 2 ? 1.5f : -1.0f) * scale), size, pass < 4);
                    x += Advance(uint8_t(c)) * size;
                }
                y += step;
            }
        }
    }
    const int top = (std::min(bottom, height) - 8 * scale - o.h) & ~1;
    if (top < 0) return;
    for (int y = 0; y < o.h; y++) {
        uint8_t* row = nv12 + size_t(top + y) * width;
        uint8_t* color = nv12 + size_t(width) * (height + (top + y) / 2);
        for (int x = 0; x < o.w; x++) {
            const float a = o.alpha[size_t(y) * o.w + x];
            if (a <= 0) continue;
            row[x] = uint8_t(row[x] + (16 + o.luma[size_t(y) * o.w + x] * (219 / 255.0f) - row[x]) * a + 0.5f);
            if (!(y & 1) && !(x & 1))  // as letras são cinza
                for (int k = 0; k < 2; k++) color[x + k] = uint8_t(color[x + k] + (128 - color[x + k]) * a + 0.5f);
        }
    }
}
