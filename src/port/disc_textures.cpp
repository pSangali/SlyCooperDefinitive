// SlyCooperDefinitive — texturas de uma fase a partir do arquivo do disco. As tabelas são as que LoadScreenResources lê (sly1-decomp,
// docs/DISC.md, "Textures"): paletas, imagens, desenhos (que juntam imagem e paleta) e letras; os pixels ficam no fim do arquivo.
// O começo das tabelas não está escrito em lugar nenhum (vem depois dos scripts), mas elas se conferem sozinhas: cada paleta e cada
// imagem começa onde a anterior termina, e a última termina no tamanho que está no cabeçalho.
#include "port_disc_textures.h"
#include "port_gs_raster.h"

#include <cstring>
#include <set>
#include <tuple>

#define XXH_INLINE_ALL
#include "libs/xxhash.h"

namespace {

struct Reader {
    const std::vector<uint8_t>& d;
    size_t at;
    bool ok = true;
    uint32_t Get(int bytes)
    {
        if (at + bytes > d.size()) { ok = false; return 0; }
        uint32_t v = 0;
        std::memcpy(&v, &d[at], size_t(bytes));
        at += size_t(bytes);
        return v;
    }
};
struct Palette { uint32_t colors, offset; };
struct Image { uint32_t w, h, psm, bytes, offset; };

uint32_t Up16(uint32_t v) { return (v + 15) & ~15u; }
uint32_t Log2(uint32_t v) { uint32_t n = 0; while ((1u << n) < v) n++; return n; }

bool Tables(const std::vector<uint8_t>& d, size_t start, uint32_t size, std::vector<Palette>* palettes, std::vector<Image>* images, size_t* end)
{
    Reader r{d, start};
    const uint32_t np = r.Get(2);
    if (!np || start + 2 + size_t(np) * 12 + 2 > d.size()) return false;
    palettes->clear();
    images->clear();
    uint32_t next = 0;
    for (uint32_t i = 0; i < np; i++) {
        r.Get(4);
        const uint32_t colors = r.Get(2);
        r.Get(2);
        const uint32_t offset = r.Get(4);
        if (offset != next || !colors || colors > 256) return false;
        next = Up16(offset + colors * 4);
        palettes->push_back({colors, offset});
    }
    const uint32_t ni = r.Get(2);
    for (uint32_t i = 0; i < ni; i++) {
        Image m{};
        m.w = r.Get(2);
        m.h = r.Get(2);
        r.Get(4);
        m.psm = r.Get(1);
        r.Get(3);
        m.bytes = r.Get(4);
        m.offset = r.Get(4);
        const uint32_t bits = m.psm == kPsmT4 ? 4 : m.psm == kPsmT8 ? 8 : 32;
        if (!r.ok || m.offset != next || m.w > 1024 || m.h > 1024 || (m.w & (m.w - 1)) || (m.h & (m.h - 1)) || m.bytes < m.w * m.h * bits / 8) return false;
        next = Up16(m.offset + m.bytes);
        images->push_back(m);
    }
    *end = r.at;
    return ni && next == Up16(size);
}

// O XXH3 dos dados como na VRAM: os blocos de 256 bytes em ordem de leitura; menor que um bloco, um byte por texel.
uint64_t DataHash(const Image& m, const uint8_t* px)
{
    const uint32_t bw = m.psm == kPsmT4 ? 32 : m.psm == kPsmT8 ? 16 : 8, bh = m.psm == kPsmCt32 ? 8 : 16;
    std::vector<uint8_t> data;
    if (m.w >= bw && m.h >= bh) {
        static uint16_t in32[64], in8[256], in4[512];
        static const bool ready = [] {
            for (uint32_t i = 0; i < 64; i++) in32[i] = uint16_t(GsAddr32(0, 1, i % 8, i / 8));
            for (uint32_t i = 0; i < 256; i++) in8[i] = uint16_t(GsAddr8(0, 2, i % 16, i / 16));
            for (uint32_t i = 0; i < 512; i++) in4[i] = uint16_t(GsAddr4(0, 2, i % 32, i / 32));
            return true;
        }();
        (void)ready;
        data.resize(size_t(m.w / bw) * (m.h / bh) * 256);
        uint8_t* o = data.data();
        for (uint32_t y = 0; y < m.h; y += bh)
            for (uint32_t x = 0; x < m.w; x += bw, o += 256)
                for (uint32_t j = 0; j < bh; j++)
                    for (uint32_t i = 0; i < bw; i++) {
                        const size_t from = size_t(y + j) * m.w + x + i;
                        if (m.psm == kPsmCt32) std::memcpy(o + in32[j * 8 + i] * 4, px + from * 4, 4);
                        else if (m.psm == kPsmT8) o[in8[j * 16 + i]] = px[from];
                        else { const uint32_t a = in4[j * 32 + i]; o[a >> 1] |= uint8_t(((px[from >> 1] >> ((from & 1) * 4)) & 15) << ((a & 1) * 4)); }
                    }
    } else {
        for (size_t i = 0; i < size_t(m.w) * m.h; i++) {
            if (m.psm == kPsmCt32) data.insert(data.end(), px + i * 4, px + i * 4 + 4);
            else data.push_back(m.psm == kPsmT8 ? px[i] : (px[i >> 1] >> ((i & 1) * 4)) & 15);
        }
    }
    return XXH3_64bits(data.data(), data.size());
}

}  // namespace

bool PortReadLevelTextures(const std::vector<uint8_t>& d, std::vector<DiscTexture>* out, std::string* error)
{
    out->clear();
    auto fail = [&](const char* why) { *error = why; return false; };
    if (d.size() < 0x4000) return fail("arquivo curto");
    uint32_t size;
    std::memcpy(&size, d.data(), 4);
    std::vector<Palette> palettes;
    std::vector<Image> images;
    size_t start = 8, at = 0;
    while (start + 14 < d.size() && !Tables(d, start, size, &palettes, &images, &at)) start++;
    if (images.empty() || !at) return fail("tabelas não encontradas");

    // O fim do arquivo repete os bytes de 0x1FFF antes; os dados terminam onde a repetição começa, num múltiplo de 16.
    size_t tail = 0;
    while (tail < 0x1FFF && d[d.size() - 1 - tail] == d[d.size() - 1 - tail - 0x1FFF]) tail++;
    size_t base = 0;
    if (size > d.size()) return fail("tamanho dos dados");
    for (size_t b = (d.size() - size) & ~size_t(15); b > at && d.size() - size - b <= tail; b -= 16) base = b;  // a repetição inteira
    if (!base) return fail("começo dos dados não encontrado");

    std::set<std::tuple<uint32_t, uint32_t, bool>> pairs;
    Reader r{d, at};
    const uint32_t shaders = r.Get(2);
    r.Get(2);
    for (uint32_t i = 0; i < shaders && r.ok; i++) {
        r.at += 19;
        const uint32_t sets = r.Get(1);
        if (r.Get(2)) r.at += 28;  // a animação
        for (uint32_t s = 0; s < sets && r.ok; s++) {
            r.at += 4;
            const uint32_t ni = r.Get(1), np = r.Get(1);
            std::vector<uint32_t> im(ni), pa(np);
            for (uint32_t& v : im) v = r.Get(2);
            for (uint32_t& v : pa) v = r.Get(2);
            for (uint32_t a : im) {
                if (a >= images.size()) continue;  // desenhos que a fase não usa apontam para registros que não existem
                if (pa.empty()) pairs.insert({a, 0xFFFF, false});
                for (uint32_t b : pa) {
                    if (b < palettes.size()) pairs.insert({a, b, false});
                }
            }
        }
    }
    const uint32_t fonts = r.Get(2);
    for (uint32_t i = 0; i < fonts && r.ok; i++) {
        const uint32_t a = r.Get(2), b = r.Get(2);
        r.at += 8;
        const uint32_t glyphs = r.Get(2);
        r.at += 2 + size_t(glyphs) * 8;
        if (a >= images.size() || (b >= palettes.size() && b != 0xFFFF)) return fail("letra fora da tabela");
        pairs.insert({a, b, true});
    }
    if (!r.ok || r.at > base) return fail("tabela de desenhos");

    for (const auto& [a, b, font] : pairs) {
        const Image& m = images[a];
        const bool indexed = m.psm != kPsmCt32;
        if (indexed && b == 0xFFFF) continue;
        const uint8_t* px = &d[base + m.offset];
        DiscTexture t;
        t.w = m.w;
        t.h = m.h;
        t.font = font;
        t.name.bits = m.psm | Log2(m.w) << 6 | Log2(m.h) << 10;
        t.name.data = DataHash(m, px);
        t.rgba.resize(size_t(m.w) * m.h);
        if (!indexed) std::memcpy(t.rgba.data(), px, t.rgba.size() * 4);
        else {
            uint32_t clut[256] = {};
            const uint32_t entries = m.psm == kPsmT8 ? 256 : 16;
            t.colors = palettes[b].colors;
            for (uint32_t i = 0; i < entries; i++) {
                const uint32_t from = entries == 16 ? i : (i & 0xE7) | ((i & 8) << 1) | ((i & 16) >> 1);
                if (from < t.colors) std::memcpy(&clut[i], &d[base + palettes[b].offset + from * 4], 4);
            }
            t.name.clut = XXH3_64bits(clut, entries * 4);
            t.clut.assign(clut, clut + entries);
            t.index.resize(t.rgba.size());
            for (size_t i = 0; i < t.rgba.size(); i++) t.rgba[i] = clut[t.index[i] = entries == 256 ? px[i] : (px[i >> 1] >> ((i & 1) * 4)) & 15];
        }
        out->push_back(std::move(t));
    }
    return true;
}
