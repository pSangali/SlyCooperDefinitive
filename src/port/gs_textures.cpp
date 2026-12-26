// SlyCooperDefinitive — texturas HD: reconhece cada textura do jogo e a troca por um arquivo.
//
// O nome do arquivo é o dos pacotes do PCSX2 (o formato é deles; o código é deste projeto):
//   <dados>-<paleta>-<bits>.<ext>, sem <paleta> nos formatos de cor direta; em hexadecimal.
// <dados> é o XXH3 de 64 bits dos blocos da textura na ordem de leitura, 256 bytes cada; texturas menores que um
// bloco, ou em formatos que não ocupam a palavra toda, entram expandidas (um byte de índice, ou RGBA, por texel).
// <paleta> é o XXH3 das 16 ou 256 cores em RGBA. <bits> tem formato e tamanho (GsTexName).
#include "port_gs_textures.h"
#include "port_gs_raster.h"
#include "port_gs_vulkan.h"
#include "port_recolor.h"
#include "port_texture_make.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define XXH_INLINE_ALL
#include "libs/xxhash.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#include "libs/stb_image_write.h"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#include "libs/stb_image.h"
#define STB_DXT_IMPLEMENTATION
#define STB_DXT_STATIC
#include "libs/stb_dxt.h"
#define BCDEC_IMPLEMENTATION
#define BCDEC_STATIC
#include "libs/bcdec.h"

namespace {

struct NameHash { size_t operator()(const GsTexName& n) const { return size_t(n.data ^ (n.clut * 0x9E3779B97F4A7C15ull) ^ n.bits); } };

const char* DumpDir()
{
    static const char* dir = [] { const char* v = std::getenv("SLY_DUMP_TEX"); return v && *v ? v : nullptr; }();
    return dir;
}

bool Indexed(uint32_t psm) { return psm == kPsmT8 || psm == kPsmT4 || psm == kPsmT8H || psm == kPsmT4HL || psm == kPsmT4HH; }

uint32_t DirectColor(uint32_t psm, uint32_t raw, uint64_t texa)
{
    const uint32_t ta0 = texa & 0xFF, ta1 = (texa >> 32) & 0xFF;
    const bool aem = (texa >> 15) & 1;
    if (psm == kPsmCt32) return raw;
    if (psm == kPsmCt24) return raw | ((aem && !raw ? 0 : ta0) << 24);
    const uint32_t a = raw & 0x8000 ? ta1 : (aem && !(raw & 0x7FFF) ? 0 : ta0);
    return ((raw & 0x1F) << 3) | (((raw >> 5) & 0x1F) << 11) | (((raw >> 10) & 0x1F) << 19) | (a << 24);
}

}  // namespace

bool GsTexturesDumping() { return DumpDir() != nullptr; }
bool GsTexturesActive()
{
    static const bool on = GsTexturesDumping() || GsTexturesHavePack();
    return on;
}

// ---------------------------------------------------------------- pacote
namespace {

struct Loaded { uint32_t w = 0, h = 0, levels = 0; bool bc1 = false, rgba = false; std::vector<uint8_t> data; };
enum class State : uint8_t { File, Waiting, OnGpu, Failed };
struct Entry {
    std::filesystem::path path;
    std::vector<std::filesystem::path> sisters;  // sem arquivo próprio: refeita destas (texture_recolor.cpp)
    State state = State::File;
    uint32_t index = 0;      // na placa
    uint64_t lastFrame = 0;
    uint64_t bytes = 0;
};
std::unordered_map<GsTexName, Entry, NameHash>& g_pack = *new std::unordered_map<GsTexName, Entry, NameHash>;
// As nossas (texture_make.cpp) têm no nome só as cores que a imagem usa: aqui, de cada nome do jogo para o de lá.
bool g_own = false;
unsigned g_ownFound = 0, g_ownMissing = 0;  // texturas diferentes que o jogo pediu
std::unordered_map<GsTexName, GsTexName, NameHash>& g_ownNames = *new std::unordered_map<GsTexName, GsTexName, NameHash>;
std::vector<uint32_t> g_freeIndex;
uint32_t g_nextIndex = 0;
uint64_t g_frame = 1, g_gpuBytes = 0;
uint32_t g_onGpu = 0, g_failed = 0;

// Entre a thread do GS e as de leitura. Nunca destruídos: as threads vivem até o fim do processo.
std::mutex& g_lock = *new std::mutex;
std::condition_variable& g_work = *new std::condition_variable;
struct Job { GsTexName name; std::filesystem::path path; std::vector<std::filesystem::path> sisters; RecolorImage original; };
std::deque<Job>& g_wanted = *new std::deque<Job>;
std::deque<std::pair<GsTexName, Loaded>>& g_done = *new std::deque<std::pair<GsTexName, Loaded>>;
size_t g_doneBytes = 0;
constexpr size_t kMaxDoneBytes = 64u << 20;  // prontas esperando a placa (o processo é de 32 bits)
constexpr uint32_t kMaxSide = 4096;       // na placa (o mínimo que o Vulkan garante); maiores são reduzidas
constexpr uint32_t kMaxFileSide = 16384;

bool ParseName(const std::string& stem, GsTexName* out)
{
    unsigned long long a = 0, b = 0;
    unsigned bits = 0;
    int end = 0;
    GsTexName n;
    if (std::sscanf(stem.c_str(), "%llx-%llx-%8x%n", &a, &b, &bits, &end) == 3 && size_t(end) == stem.size()) { n.data = a; n.clut = b; }
    else if (std::sscanf(stem.c_str(), "%llx-%8x%n", &a, &bits, &end) == 2 && size_t(end) == stem.size()) n.data = a;
    else return false;  // recortes (-r) e mipmaps soltos (-mip) não são usados
    n.bits = bits & ~(1u << 14);  // bit que versões antigas do PCSX2 gravavam
    *out = n;
    return true;
}

// Nível seguinte: média de 2x2 em RGBA.
void Halve(std::vector<uint8_t>& px, uint32_t& w, uint32_t& h)
{
    const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
    std::vector<uint8_t> out(size_t(nw) * nh * 4);
    for (uint32_t y = 0; y < nh; y++)
        for (uint32_t x = 0; x < nw; x++) {
            const uint32_t x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1), y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
            for (int k = 0; k < 4; k++)
                out[(size_t(y) * nw + x) * 4 + k] = uint8_t((px[(size_t(y0) * w + x0) * 4 + k] + px[(size_t(y0) * w + x1) * 4 + k] +
                                                            px[(size_t(y1) * w + x0) * 4 + k] + px[(size_t(y1) * w + x1) * 4 + k] + 2) / 4);
        }
    px.swap(out);
    w = nw;
    h = nh;
}

// Grande demais para a placa ou para um envio (16 MB com os mipmaps).
bool TooBig(const Loaded& l) { return l.w > kMaxSide || l.h > kMaxSide || uint64_t(l.w) * l.h > (12u << 20); }

void AppendBc3(std::vector<uint8_t>& out, const std::vector<uint8_t>& px, uint32_t w, uint32_t h)
{
    for (uint32_t y = 0; y < h; y += 4)
        for (uint32_t x = 0; x < w; x += 4) {
            uint8_t block[64];
            for (uint32_t j = 0; j < 4; j++)
                for (uint32_t i = 0; i < 4; i++)
                    std::memcpy(block + (j * 4 + i) * 4, &px[(size_t(std::min(y + j, h - 1)) * w + std::min(x + i, w - 1)) * 4], 4);
            const size_t at = out.size();
            out.resize(at + 16);
            stb_compress_dxt_block(out.data() + at, block, 1, STB_DXT_NORMAL);
        }
}

// Ícones redesenhados em alta, postos por cima do atlas do pacote (no jogo e nos pacotes eles são borrões ampliados).
struct Icon { uint64_t data; uint32_t atlasW, atlasH, x, y, w, h; const unsigned char* png; size_t size; };
#include "icons_data.inc"

bool HasIcons(uint64_t data)
{
    return std::any_of(std::begin(kIcons), std::end(kIcons), [&](const Icon& i) { return i.data == data; });
}

// w e h são os do pacote; um ícone do tamanho do atlas (o logo) toma o lugar dele, na resolução do ícone.
void PutIcons(uint64_t data, std::vector<uint8_t>& px, uint32_t& w, uint32_t& h)
{
    for (const Icon& icon : kIcons) {
        if (icon.data != data) continue;
        int iw = 0, ih = 0, comp = 0;
        stbi_uc* p = stbi_load_from_memory(icon.png, int(icon.size), &iw, &ih, &comp, 4);
        if (!p) continue;
        if (icon.w == icon.atlasW && icon.h == icon.atlasH) {
            w = uint32_t(iw);
            h = uint32_t(ih);
            px.assign(p, p + size_t(iw) * ih * 4);
            for (size_t i = 3; i < px.size(); i += 4) px[i] = uint8_t((px[i] * 128 + 127) / 255);
            stbi_image_free(p);
            continue;
        }
        const uint32_t x0 = icon.x * w / icon.atlasW, x1 = (icon.x + icon.w) * w / icon.atlasW;
        const uint32_t y0 = icon.y * h / icon.atlasH, y1 = (icon.y + icon.h) * h / icon.atlasH;
        for (uint32_t y = y0; y < y1; y++)
            for (uint32_t x = x0; x < x1; x++) {
                // Média da área do ícone que cai neste pixel, com a cor pesada pelo alfa.
                const uint32_t sx0 = (x - x0) * iw / (x1 - x0), sx1 = std::max((x - x0 + 1) * iw / (x1 - x0), sx0 + 1);
                const uint32_t sy0 = (y - y0) * ih / (y1 - y0), sy1 = std::max((y - y0 + 1) * ih / (y1 - y0), sy0 + 1);
                uint32_t sum[4] = {}, plain[3] = {};
                for (uint32_t sy = sy0; sy < sy1; sy++)
                    for (uint32_t sx = sx0; sx < sx1; sx++) {
                        const uint8_t* s = p + (size_t(sy) * iw + sx) * 4;
                        for (int k = 0; k < 3; k++) { sum[k] += s[k] * s[3]; plain[k] += s[k]; }
                        sum[3] += s[3];
                    }
                uint8_t* d = &px[(size_t(y) * w + x) * 4];
                for (int k = 0; k < 3; k++) d[k] = uint8_t(sum[3] ? sum[k] / sum[3] : plain[k] / ((sx1 - sx0) * (sy1 - sy0)));  // sem alfa, a cor de baixo: preto escureceria a borda nos mipmaps
                d[3] = uint8_t(sum[3] * 128 / ((sx1 - sx0) * (sy1 - sy0) * 255));  // no GS, 128 é opaco
            }
        stbi_image_free(p);
    }
}

uint32_t FullLevels(uint32_t w, uint32_t h)
{
    uint32_t n = 1;
    while ((std::max(w, h) >> n) != 0) n++;
    return n;
}

// Ícones e logo: sem compressão (o BC3 guarda 4 cores por bloco de 4x4 e serrilha contorno com várias cores juntas), e com
// a cor pesada pelo alfa nos mipmaps, para a cor de fora não entrar na borda.
void CompleteRgba(Loaded& l, std::vector<uint8_t>& px, uint32_t w, uint32_t h)
{
    l.rgba = true;
    l.data = px;
    l.levels = 1;
    while (w > 1 || h > 1) {
        const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
        std::vector<uint8_t> out(size_t(nw) * nh * 4);
        for (uint32_t y = 0; y < nh; y++)
            for (uint32_t x = 0; x < nw; x++) {
                uint32_t sum[3] = {}, plain[3] = {}, alpha = 0;
                for (uint32_t i = 0; i < 4; i++) {
                    const uint8_t* s = &px[(size_t(std::min(y * 2 + i / 2, h - 1)) * w + std::min(x * 2 + i % 2, w - 1)) * 4];
                    for (int k = 0; k < 3; k++) { sum[k] += s[k] * s[3]; plain[k] += s[k]; }
                    alpha += s[3];
                }
                uint8_t* d = &out[(size_t(y) * nw + x) * 4];
                for (int k = 0; k < 3; k++) d[k] = uint8_t(alpha ? (sum[k] + alpha / 2) / alpha : plain[k] / 4);
                d[3] = uint8_t((alpha + 2) / 4);
            }
        px.swap(out);
        w = nw;
        h = nh;
        l.data.insert(l.data.end(), px.begin(), px.end());
        l.levels++;
    }
}

// Completa os mipmaps que faltam em BC3. `px` é o último nível já em l.data (ou a base, com l.levels = 0).
void Complete(Loaded& l, std::vector<uint8_t>& px, uint32_t w, uint32_t h)
{
    if (!l.levels) { AppendBc3(l.data, px, w, h); l.levels = 1; }
    while (w > 1 || h > 1) {
        Halve(px, w, h);
        AppendBc3(l.data, px, w, h);
        l.levels++;
    }
}

bool LoadPng(const std::vector<uint8_t>& file, Loaded& l, uint64_t name)
{
    int w = 0, h = 0, comp = 0;
    stbi_uc* p = stbi_load_from_memory(file.data(), int(file.size()), &w, &h, &comp, 4);
    if (!p) return false;
    const bool ok = w > 0 && h > 0 && uint32_t(w) <= kMaxFileSide && uint32_t(h) <= kMaxFileSide;
    if (ok) {
        std::vector<uint8_t> px(p, p + size_t(w) * h * 4);
        l.w = uint32_t(w);
        l.h = uint32_t(h);
        PutIcons(name, px, l.w, l.h);
        while (TooBig(l)) Halve(px, l.w, l.h);
        if (HasIcons(name)) CompleteRgba(l, px, l.w, l.h);
        else Complete(l, px, l.w, l.h);
    }
    stbi_image_free(p);
    return ok;
}

bool LoadDds(const std::vector<uint8_t>& f, Loaded& l, uint64_t name)
{
    if (f.size() < 128 || std::memcmp(f.data(), "DDS ", 4)) return false;
    auto u32 = [&](size_t at) { uint32_t v; std::memcpy(&v, f.data() + at, 4); return v; };
    l.h = u32(12);
    l.w = u32(16);
    if (!l.w || !l.h || l.w > kMaxFileSide || l.h > kMaxFileSide) return false;
    const uint32_t mips = std::clamp(u32(28), 1u, FullLevels(l.w, l.h));
    enum { Rgba, Bc1, Bc2, Bc3, Bc7 } format;
    size_t at = 128;
    bool swap = false;
    if (u32(80) & 4) {  // DDPF_FOURCC
        switch (u32(84)) {
        case 0x31545844: format = Bc1; break;
        case 0x33545844: format = Bc2; break;
        case 0x35545844: format = Bc3; break;
        case 0x30315844:  // DX10
            if (f.size() < 148) return false;
            at = 148;
            switch (u32(128)) {
            case 71: case 72: format = Bc1; break;
            case 74: case 75: format = Bc2; break;
            case 77: case 78: format = Bc3; break;
            case 98: case 99: format = Bc7; break;
            case 28: case 29: format = Rgba; break;
            case 87: case 91: format = Rgba; swap = true; break;
            default: return false;
            }
            break;
        default: return false;
        }
    } else if (u32(88) == 32) {
        format = Rgba;
        swap = u32(92) == 0x00FF0000;
    } else {
        return false;
    }
    const uint32_t bw = (l.w + 3) / 4, bh = (l.h + 3) / 4;
    const size_t base = format == Rgba ? size_t(l.w) * l.h * 4 : size_t(bw) * bh * (format == Bc1 ? 8 : 16);
    if (f.size() < at + base) return false;
    const bool icons = HasIcons(name);
    if (!icons && !TooBig(l) && (format == Bc1 || format == Bc3) && mips == FullLevels(l.w, l.h)) {  // completo: vai como está
        size_t total = 0;
        for (uint32_t i = 0; i < mips; i++) total += size_t((std::max(l.w >> i, 1u) + 3) / 4) * ((std::max(l.h >> i, 1u) + 3) / 4) * (format == Bc1 ? 8 : 16);
        if (f.size() >= at + total) {
            l.bc1 = format == Bc1;
            l.levels = mips;
            l.data.assign(f.begin() + at, f.begin() + at + total);
            return true;
        }
    }
    std::vector<uint8_t> px(size_t(l.w) * l.h * 4);
    if (format == Rgba) {
        std::memcpy(px.data(), f.data() + at, base);
        if (swap) for (size_t i = 0; i < px.size(); i += 4) std::swap(px[i], px[i + 2]);
    } else {
        for (uint32_t y = 0; y < bh; y++)
            for (uint32_t x = 0; x < bw; x++) {
                const uint8_t* b = f.data() + at + (size_t(y) * bw + x) * (format == Bc1 ? 8 : 16);
                uint8_t block[64];
                if (format == Bc1) bcdec_bc1(b, block, 16);
                else if (format == Bc2) bcdec_bc2(b, block, 16);
                else if (format == Bc3) bcdec_bc3(b, block, 16);
                else bcdec_bc7(b, block, 16);
                for (uint32_t j = 0; j < 4 && y * 4 + j < l.h; j++)
                    std::memcpy(&px[(size_t(y * 4 + j) * l.w + x * 4) * 4], block + j * 16, std::min(4u, l.w - x * 4) * 4);
            }
    }
    if (icons) PutIcons(name, px, l.w, l.h);
    const bool reduce = TooBig(l);
    while (TooBig(l)) Halve(px, l.w, l.h);
    if (icons) {
        CompleteRgba(l, px, l.w, l.h);
        return true;
    }
    if (format == Bc3 && !reduce) {  // a base já está no formato: só os mipmaps são refeitos
        l.data.assign(f.begin() + at, f.begin() + at + base);
        l.levels = 1;
    }
    Complete(l, px, l.w, l.h);
    return true;
}

std::vector<uint8_t> ReadAll(const std::filesystem::path& path)
{
    std::vector<uint8_t> file;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (n > 0 && n <= (100 << 20)) {
            file.resize(size_t(n));
            if (std::fread(file.data(), 1, file.size(), f) != file.size()) file.clear();
        }
        std::fclose(f);
    }
    return file;
}

// A imagem de base de um arquivo do pacote, em RGBA; vazia se o formato é outro (a textura refeita fica sendo a original).
RecolorImage ReadPixels(const std::filesystem::path& path)
{
    RecolorImage r;
    const std::vector<uint8_t> f = ReadAll(path);
    if (f.size() < 128) return r;
    if (!std::memcmp(f.data(), "DDS ", 4)) {
        auto u32 = [&](size_t at) { uint32_t v; std::memcpy(&v, f.data() + at, 4); return v; };
        const uint32_t w = u32(16), h = u32(12);
        if ((u32(80) & 4) || u32(88) != 32 || !w || !h || w > kMaxSide || h > kMaxSide || f.size() < 128 + size_t(w) * h * 4) return r;
        r = {w, h, std::vector<uint8_t>(f.begin() + 128, f.begin() + 128 + size_t(w) * h * 4)};
        if (u32(92) == 0x00FF0000) for (size_t i = 0; i < r.px.size(); i += 4) std::swap(r.px[i], r.px[i + 2]);
        return r;
    }
    int w = 0, h = 0, comp = 0;
    if (stbi_uc* p = stbi_load_from_memory(f.data(), int(f.size()), &w, &h, &comp, 4)) {
        if (uint32_t(w) <= kMaxSide && uint32_t(h) <= kMaxSide) r = {uint32_t(w), uint32_t(h), std::vector<uint8_t>(p, p + size_t(w) * h * 4)};
        stbi_image_free(p);
    }
    return r;
}

Loaded Recolor(const Job& job)
{
    std::vector<RecolorImage> sisters;
    for (const auto& path : job.sisters) sisters.push_back(ReadPixels(path));
    RecolorImage image = RecolorTexture(job.original, sisters);
    Loaded l;
    if (image.px.empty()) return l;
    l.w = image.w;
    l.h = image.h;
    while (TooBig(l)) Halve(image.px, l.w, l.h);
    Complete(l, image.px, l.w, l.h);
    return l;
}

Loaded LoadFile(const std::filesystem::path& path, uint64_t name)
{
    Loaded l;
    const std::vector<uint8_t> file = ReadAll(path);
    const bool dds = file.size() >= 4 && !std::memcmp(file.data(), "DDS ", 4);
    if (file.empty() || !(dds ? LoadDds(file, l, name) : LoadPng(file, l, name))) {
        std::fprintf(stderr, "[texturas] arquivo não serve: %s\n", path.filename().string().c_str());
        return Loaded{};
    }
    return l;
}

void ReaderThread()
{
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> l(g_lock);
            g_work.wait(l, [] { return !g_wanted.empty() && g_doneBytes < kMaxDoneBytes; });
            job = std::move(g_wanted.front());
            g_wanted.pop_front();
        }
        Loaded loaded;
        try { loaded = job.sisters.empty() ? LoadFile(job.path, job.name.data) : Recolor(job); } catch (const std::bad_alloc&) { loaded = Loaded{}; }
        std::lock_guard<std::mutex> l(g_lock);
        g_doneBytes += loaded.data.size();
        g_done.emplace_back(job.name, std::move(loaded));
    }
}

// Libera da placa as que não são usadas há 5 segundos, da mais antiga em diante, até caber.
void MakeRoom(uint64_t need, uint64_t budget)
{
    if (g_gpuBytes + need <= budget && (!g_freeIndex.empty() || g_nextIndex < kGsVkTextures)) return;
    std::vector<Entry*> old;
    for (auto& [name, e] : g_pack)
        if (e.state == State::OnGpu && e.lastFrame + 300 < g_frame) old.push_back(&e);
    std::sort(old.begin(), old.end(), [](const Entry* a, const Entry* b) { return a->lastFrame < b->lastFrame; });
    for (Entry* e : old) {
        if (g_gpuBytes + need <= budget * 3 / 4) break;
        GsVkTextureDestroy(e->index);
        g_freeIndex.push_back(e->index);
        g_gpuBytes -= e->bytes;
        g_onGpu--;
        e->state = State::File;
    }
}

}  // namespace

// As da lista que o pacote não tem, mas das quais tem a mesma imagem com outra paleta (até 3, na ordem dos nomes).
static void AddRecolored()
{
    static constexpr struct { uint64_t data, clut; uint32_t bits; } list[] = {
#include "recolor_list.inc"
    };
    struct Sisters { uint32_t bits; std::vector<std::filesystem::path> paths; };
    std::unordered_map<uint64_t, Sisters> byData;
    for (const auto& i : list) byData[i.data].bits = i.bits;
    for (const auto& [name, e] : g_pack)
        if (const auto it = byData.find(name.data); it != byData.end() && it->second.bits == name.bits) it->second.paths.push_back(e.path);
    unsigned added = 0;
    for (auto& [data, s] : byData) {
        std::sort(s.paths.begin(), s.paths.end());
        if (s.paths.size() > 3) s.paths.resize(3);
    }
    for (const auto& i : list) {
        const Sisters& s = byData[i.data];
        GsTexName name;
        name.data = i.data;
        name.clut = i.clut;
        name.bits = i.bits;
        if (s.paths.empty() || s.bits != i.bits || g_pack.count(name)) continue;
        g_pack[name].sisters = s.paths;
        added++;
    }
    if (added) std::fprintf(stderr, "[texturas] mais %u refeitas nas cores que faltam no pacote\n", added);
}

// O índice das nossas: cada textura do disco e a imagem de que ela sai, que pode ser ela mesma.
static bool ReadOwnIndex(const std::filesystem::path& dir)
{
    FILE* f = _wfopen((dir / kPortOwnIndex).c_str(), L"r");
    if (!f) return false;
    unsigned long long data = 0, clut = 0, base = 0;
    unsigned bits = 0, recolored = 0;
    while (std::fscanf(f, "%llx %llx %x %llx", &data, &clut, &bits, &base) == 4) {
        GsTexName name, from;
        name.data = from.data = data;
        name.bits = from.bits = bits;
        name.clut = clut;
        from.clut = base;
        if (clut == base) continue;
        const auto it = g_pack.find(from);
        if (it == g_pack.end() || it->second.path.empty()) continue;
        const std::filesystem::path path = it->second.path;
        g_pack[name].sisters = {path};
        recolored++;
    }
    std::fclose(f);
    std::fprintf(stderr, "[texturas] são as nossas; mais %u saem delas por cor\n", recolored);
    return true;
}

bool GsTexturesHavePack()
{
    static const bool have = [] {
        const char* dir = std::getenv("SLY_TEXTURES");
        if (!dir || !*dir) return false;
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(std::filesystem::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            std::string ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            GsTexName name;
            if ((ext != ".png" && ext != ".dds") || !ParseName(it->path().stem().string(), &name)) continue;
            g_pack[name].path = it->path();
        }
        std::fprintf(stderr, "[texturas] %zu texturas novas em %s\n", g_pack.size(), dir);
        g_own = ReadOwnIndex(std::filesystem::u8path(dir));
        if (!g_own) AddRecolored();
        return !g_pack.empty();
    }();
    return have;
}

static std::atomic<bool> g_show{true};
void GsTexturesShow(bool on) { g_show = on; }
bool GsTexturesShown() { return g_show; }

static std::vector<uint32_t> Pixels(const GsTexSource& s)
{
    const uint32_t w = 1u << s.tw, h = 1u << s.th;
    std::vector<uint32_t> px(size_t(w) * h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t raw = GsReadPixel(s.psm, s.tbp, s.tbw, x, y);
            px[size_t(y) * w + x] = Indexed(s.psm) ? s.clut[raw] : DirectColor(s.psm, raw, s.texa);
        }
    return px;
}

static GsTexName OwnName(const GsTexSource& s, const GsTexName& name)
{
    if (!s.clut) return name;
    if (const auto it = g_ownNames.find(name); it != g_ownNames.end()) return it->second;
    bool used[256];
    GsTextureColorsUsed(s, used);
    const uint32_t count = s.psm == kPsmT8 || s.psm == kPsmT8H ? 256 : 16;
    uint32_t clut[256];
    for (uint32_t i = 0; i < count; i++) clut[i] = used[i] ? s.clut[i] : 0;
    GsTexName own = name;
    own.clut = XXH3_64bits(clut, count * 4);
    if (g_ownNames.size() > 50000) g_ownNames.clear();  // paletas que mudam a cada quadro
    (g_pack.count(own) ? g_ownFound : g_ownMissing)++;
    return g_ownNames[name] = own;
}

uint32_t GsTextureReplacement(const GsTexSource& s, const GsTexName& asked)
{
    if (!g_show || !GsVkTexturesReady()) return 0;
    const GsTexName name = g_own ? OwnName(s, asked) : asked;
    const auto it = g_pack.find(name);
    if (it == g_pack.end()) return 0;
    Entry& e = it->second;
    e.lastFrame = g_frame;
    if (e.state == State::OnGpu) return (e.index + 1) | (HasIcons(name.data) ? 1u << 19 : 0);
    if (e.state == State::File) {
        static const bool started = [] { for (int i = 0; i < 2; i++) std::thread(ReaderThread).detach(); return true; }();
        (void)started;
        e.state = State::Waiting;
        Job job{name, e.path, e.sisters, {}};
        if (!e.sisters.empty()) {
            const std::vector<uint32_t> px = Pixels(s);
            const uint8_t* p = reinterpret_cast<const uint8_t*>(px.data());
            job.original = {1u << s.tw, 1u << s.th, std::vector<uint8_t>(p, p + px.size() * 4)};
        }
        { std::lock_guard<std::mutex> l(g_lock); g_wanted.push_back(std::move(job)); }
        g_work.notify_one();
    }
    return 0;
}

void GsTexturesPump()
{
    if (!GsVkTexturesReady()) return;
    for (;;) {
        std::pair<GsTexName, Loaded> item;
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (g_done.empty()) return;
            item = std::move(g_done.front());
            g_done.pop_front();
            g_doneBytes -= item.second.data.size();
        }
        g_work.notify_all();
        Entry& e = g_pack[item.first];
        const Loaded& l = item.second;
        const uint64_t budget = GsVkTextureBudget();
        if (l.data.empty() || l.data.size() > (16u << 20)) { e.state = State::Failed; g_failed++; continue; }
        MakeRoom(l.data.size(), budget);
        uint64_t bytes = 0;
        if (g_gpuBytes + l.data.size() <= budget && (!g_freeIndex.empty() || g_nextIndex < kGsVkTextures)) {
            const uint32_t index = g_freeIndex.empty() ? g_nextIndex : g_freeIndex.back();
            bytes = GsVkTextureCreate(index, {l.w, l.h, l.levels, l.bc1, l.rgba, l.data.data(), l.data.size()});
            if (bytes) {
                if (g_freeIndex.empty()) g_nextIndex++;
                else g_freeIndex.pop_back();
                e.index = index;
            }
        }
        if (!bytes) {  // sem vaga de envio ou de memória agora: fica para a próxima
            std::lock_guard<std::mutex> lock(g_lock);
            g_doneBytes += item.second.data.size();
            g_done.push_front(std::move(item));
            return;
        }
        e.bytes = bytes;
        e.state = State::OnGpu;
        g_gpuBytes += bytes;
        g_onGpu++;
    }
}

void GsTexturesFrame() { g_frame++; }

void GsTexturesDescribe(char* out, size_t size)
{
    std::snprintf(out, size, "no pacote %zu, na placa %u (%llu MB), com erro %u", g_pack.size(), g_onGpu, (unsigned long long)(g_gpuBytes >> 20), g_failed);
    const size_t n = std::strlen(out);
    if (g_own) std::snprintf(out + n, size - n, "; pedidas: %u nossas, %u sem", g_ownFound, g_ownMissing);
}

uint64_t GsTextureDataHash(const GsTexSource& s)
{
    const uint32_t w = 1u << s.tw, h = 1u << s.th;
    uint32_t bw = 8, bh = 8;
    if (s.psm == kPsmT8) bw = bh = 16;
    else if (s.psm == kPsmT4) { bw = 32; bh = 16; }
    static std::vector<uint8_t> data;
    data.clear();
    if ((s.psm == kPsmCt32 || s.psm == kPsmT8 || s.psm == kPsmT4) && w >= bw && h >= bh) {
        data.resize(size_t(w / bw) * (h / bh) * 256);
        uint8_t* o = data.data();
        for (uint32_t y = 0; y < h; y += bh)
            for (uint32_t x = 0; x < w; x += bw, o += 256) std::memcpy(o, g_gsVram + (GsBlockOf(s.psm, s.tbp, s.tbw, x, y) & 0x3FFF) * 64, 256);
    } else if (Indexed(s.psm)) {
        data.reserve(size_t(w) * h);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) data.push_back(uint8_t(GsReadPixel(s.psm, s.tbp, s.tbw, x, y)));
    } else {
        data.resize(size_t(w) * h * 4);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint32_t c = DirectColor(s.psm, GsReadPixel(s.psm, s.tbp, s.tbw, x, y), s.texa);
                std::memcpy(&data[(size_t(y) * w + x) * 4], &c, 4);
            }
    }
    return XXH3_64bits(data.data(), data.size());
}

void GsTextureColorsUsed(const GsTexSource& s, bool* used)
{
    std::fill(used, used + 256, false);
    const uint32_t w = 1u << s.tw, h = 1u << s.th;
    const uint32_t bw = s.psm == kPsmT8 ? 16 : 32, bh = 16;
    if ((s.psm == kPsmT8 || s.psm == kPsmT4) && w >= bw && h >= bh) {
        for (uint32_t y = 0; y < h; y += bh)
            for (uint32_t x = 0; x < w; x += bw) {
                const uint8_t* p = reinterpret_cast<const uint8_t*>(g_gsVram + (GsBlockOf(s.psm, s.tbp, s.tbw, x, y) & 0x3FFF) * 64);
                for (int i = 0; i < 256; i++) {
                    if (s.psm == kPsmT8) used[p[i]] = true;
                    else used[p[i] & 15] = used[p[i] >> 4] = true;
                }
            }
    } else {
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) used[GsReadPixel(s.psm, s.tbp, s.tbw, x, y) & 0xFF] = true;
    }
}

GsTexName GsTextureName(const GsTexSource& s, uint64_t dataHash)
{
    GsTexName n;
    n.data = dataHash;
    n.bits = s.psm | (s.tw << 6) | (s.th << 10);
    if (Indexed(s.psm)) n.clut = XXH3_64bits(s.clut, (s.psm == kPsmT8 || s.psm == kPsmT8H ? 256 : 16) * 4);
    else if (s.psm != kPsmCt32) n.bits |= uint32_t(s.texa & 0xFF) << 15 | uint32_t((s.texa >> 15) & 1) << 23 | uint32_t((s.texa >> 32) & 0xFF) << 24;
    return n;
}

void GsTextureDump(const GsTexSource& s, const GsTexName& name)
{
    static std::unordered_set<GsTexName, NameHash> seen;
    if (!seen.insert(name).second) return;
    char file[96];
    if (Indexed(s.psm)) std::snprintf(file, sizeof file, "%llx-%llx-%08x.png", (unsigned long long)name.data, (unsigned long long)name.clut, name.bits);
    else std::snprintf(file, sizeof file, "%llx-%08x.png", (unsigned long long)name.data, name.bits);
    const std::filesystem::path path = std::filesystem::path(DumpDir()) / file;
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) return;
    const uint32_t w = 1u << s.tw, h = 1u << s.th;
    const std::vector<uint32_t> px = Pixels(s);
    if (!stbi_write_png(path.string().c_str(), int(w), int(h), 4, px.data(), int(w * 4)))
        std::fprintf(stderr, "[texturas] não gravou %s\n", path.string().c_str());
}
