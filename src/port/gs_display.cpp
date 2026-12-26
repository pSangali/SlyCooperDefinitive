// SlyCooperDefinitive — leitura do quadro exibido (circuitos de leitura do GS) e gravação em BMP.
//
// PMODE liga os circuitos 1 e 2; cada um lê um retângulo da VRAM (DISPFB: base FBP em páginas de
// 2048 palavras, largura FBW, formato PSM, origem DBX/DBY) do tamanho de DISPLAY (DW+1)/(MAGH+1) x
// (DH+1)/(MAGV+1). Com SMODE2 em modo de campo entrelaçado (INT=1, FFMD=1) cada campo tem metade
// das linhas. A mistura dos dois circuitos (ALP/MMOD/SLBG) é feita como no manual quando os dois
// estão ligados; com um só, ele é o quadro.
#include "port_gs_raster.h"
#include "port_gs_vulkan.h"
#include "port_gs_textures.h"
#include "port_gs_thread.h"
#include "port_host.h"
#include "port_movie_view.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern uint8_t g_portGsPriv[0x2000];

namespace {

uint64_t Priv(uint32_t offset)
{
    uint64_t v;
    const uint8_t* priv = PortGsThreadPrivOverride();  // apresentação na thread do GS: a cópia do VBLANK
    std::memcpy(&v, (priv && offset < 0x100 ? priv : g_portGsPriv) + offset, 8);
    return v;
}

inline uint32_t Bits(uint64_t v, int lo, int n) { return uint32_t((v >> lo) & ((1ull << n) - 1)); }

struct Circuit {
    bool on;
    uint32_t fbp, fbw, psm, dbx, dby, w, h;
};

Circuit ReadCircuit(int n, bool fieldMode)
{
    const uint64_t pmode = Priv(0x00);
    const uint64_t dispfb = Priv(n == 1 ? 0x70 : 0x90);
    const uint64_t display = Priv(n == 1 ? 0x80 : 0xA0);
    Circuit c{};
    c.on = Bits(pmode, n - 1, 1);
    c.fbp = Bits(dispfb, 0, 9) * 32;
    c.fbw = Bits(dispfb, 9, 6);
    c.psm = Bits(dispfb, 15, 5);
    c.dbx = Bits(dispfb, 32, 11);
    c.dby = Bits(dispfb, 43, 11);
    const uint32_t magh = Bits(display, 23, 4), magv = Bits(display, 27, 2);
    c.w = (Bits(display, 32, 12) + 1) / (magh + 1);
    c.h = (Bits(display, 44, 11) + 1) / (magv + 1);
    if (fieldMode) c.h /= 2;
    return c;
}

uint32_t ToRgba(uint32_t psm, uint32_t raw)
{
    if (psm == kPsmCt16 || psm == kPsmCt16S) {
        const uint32_t r = (raw & 0x1F) << 3, g = ((raw >> 5) & 0x1F) << 3, b = ((raw >> 10) & 0x1F) << 3;
        return r | (g << 8) | (b << 16) | ((raw & 0x8000) ? 0x80000000u : 0);
    }
    if (psm == kPsmCt24) return raw | 0x80000000u;
    return raw;
}

}  // namespace

bool GsWriteBmp(const char* path, const uint32_t* rgba, uint32_t w, uint32_t h)
{
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t stride = (w * 3 + 3) & ~3u;
    const uint32_t dataSize = stride * h;
    uint8_t header[54] = {'B', 'M'};
    auto put32 = [&](int at, uint32_t v) { std::memcpy(header + at, &v, 4); };
    auto put16 = [&](int at, uint16_t v) { std::memcpy(header + at, &v, 2); };
    put32(2, 54 + dataSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, w);
    put32(22, uint32_t(-int32_t(h)));  // de cima para baixo
    put16(26, 1);
    put16(28, 24);
    put32(34, dataSize);
    std::fwrite(header, 1, 54, f);
    std::vector<uint8_t> row(stride, 0);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t c = rgba[y * w + x];
            row[x * 3 + 0] = uint8_t(c >> 16);
            row[x * 3 + 1] = uint8_t(c >> 8);
            row[x * 3 + 2] = uint8_t(c);
        }
        std::fwrite(row.data(), 1, stride, f);
    }
    std::fclose(f);
    return true;
}

bool GsReadDisplay(uint32_t* rgba, uint32_t maxPixels, uint32_t* width, uint32_t* height)
{
    const uint64_t smode2 = Priv(0x20);
    const bool fieldMode = Bits(smode2, 0, 1) && Bits(smode2, 1, 1);
    const Circuit c1 = ReadCircuit(1, fieldMode), c2 = ReadCircuit(2, fieldMode);
    // Só as páginas dos quadros exibidos precisam voltar da GPU (do início do buffer até a última
    // linha de páginas lida; se der a volta na VRAM, ela inteira).
    uint32_t lo = 1u << 20, hi = 0;
    for (const Circuit* c : {&c1, &c2}) {
        if (!c->on) continue;
        const bool half = c->psm == kPsmCt16 || c->psm == kPsmCt16S;
        const uint32_t pageRows = (c->dby + c->h + (half ? 63 : 31)) / (half ? 64 : 32);
        const uint64_t first = uint64_t(c->fbp) * 64, end = first + uint64_t(pageRows) * std::max(c->fbw, 1u) * 2048;
        if (end > (1u << 20)) { lo = 0; hi = 1u << 20; continue; }
        lo = std::min<uint32_t>(lo, uint32_t(first));
        hi = std::max<uint32_t>(hi, uint32_t(end));
    }
    if (hi > lo) GsRasterFlushRange(lo, hi - lo);
    else GsRasterFlush();
    if (!c1.on && !c2.on) return false;
    const uint32_t w = std::max(c1.on ? c1.w : 0, c2.on ? c2.w : 0);
    const uint32_t h = std::max(c1.on ? c1.h : 0, c2.on ? c2.h : 0);
    if (w == 0 || h == 0 || uint64_t(w) * h > maxPixels) return false;
    const uint64_t pmode = Priv(0x00);
    const uint64_t bg = Priv(0xE0);
    const bool mmod = Bits(pmode, 5, 1), slbg = Bits(pmode, 7, 1);
    const uint32_t alp = Bits(pmode, 8, 8);
    const uint32_t bgc = Bits(bg, 0, 24);
    auto read = [](const Circuit& c, uint32_t x, uint32_t y) -> uint32_t {
        if (x >= c.w || y >= c.h) return 0;
        return ToRgba(c.psm, GsReadPixel(c.psm, c.fbp, c.fbw, (c.dbx + x) & 2047, (c.dby + y) & 2047));
    };
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint32_t out;
            if (c1.on && c2.on) {
                const uint32_t p1 = read(c1, x, y);
                const uint32_t p2 = slbg ? bgc : read(c2, x, y);
                const uint32_t a = mmod ? alp : std::min<uint32_t>((p1 >> 24) * 2, 255);
                out = 0;
                for (int sh = 0; sh < 24; sh += 8) {
                    const uint32_t v = (((p1 >> sh) & 0xFF) * a + ((p2 >> sh) & 0xFF) * (255 - a)) / 255;
                    out |= std::min<uint32_t>(v, 255) << sh;
                }
            } else {
                out = c1.on ? read(c1, x, y) : read(c2, x, y);
            }
            rgba[y * w + x] = out | 0xFF000000u;
        }
    }
    *width = w;
    *height = h;
    return true;
}

bool GsDisplaySubmit()
{
    if (PortGsThreadPresent()) return true;  // vai para a fila; a thread do GS faz o resto
    if (!GsRasterOnGpu()) return false;
    GsRasterSubmit();
    const uint64_t smode2 = Priv(0x20);
    const bool fieldMode = Bits(smode2, 0, 1) && Bits(smode2, 1, 1);
    const Circuit c1 = ReadCircuit(1, fieldMode), c2 = ReadCircuit(2, fieldMode);
    if (!c1.on && !c2.on) return false;
    const uint32_t w = std::max(c1.on ? c1.w : 0, c2.on ? c2.w : 0);
    const uint32_t h = std::max(c1.on ? c1.h : 0, c2.on ? c2.h : 0);
    if (w == 0 || h == 0 || w > 0xFFFF || h > 0xFFFF) return false;
    const uint64_t pmode = Priv(0x00);
    uint32_t push[16] = {};
    const Circuit* cs[2] = {&c1, &c2};
    for (int i = 0; i < 2; i++) {
        const Circuit& c = *cs[i];
        uint32_t* p = push + i * 5;
        p[0] = c.fbp;
        p[1] = c.fbw;
        p[2] = c.psm;
        p[3] = (c.dbx & 0xFFFF) | (c.dby << 16);
        p[4] = (c.w & 0xFFFF) | (std::min<uint32_t>(c.h, 0xFFFF) << 16);
    }
    push[10] = (c1.on ? 1u : 0u) | (c2.on ? 2u : 0u) | (Bits(pmode, 5, 1) ? 4u : 0u) | (Bits(pmode, 7, 1) ? 8u : 0u) |
               (Bits(pmode, 8, 8) << 8);
    push[11] = Bits(Priv(0xE0), 0, 24);
    push[12] = w | (h << 16);
    PortMovieView movie;  // vídeo em alta no lugar do quadro do GS
    const bool hd = PortMovieCurrent(c1.on ? c1.fbp : c2.fbp, &movie) &&
                    GsVkMovieSubmit(movie.nv12->data(), movie.w, movie.h, movie.outW, movie.outH, movie.x0, movie.y0, movie.step);
    if (!hd) GsVkDisplaySubmit(push, w, h);
    if (GsTexturesActive()) GsTexturesFrame();
    GsRasterApplyScale();

    static const bool verify = std::getenv("SLY_DISPLAY_VERIFY") != nullptr;
    if (verify && !hd) {
        const uint32_t sx = GsVkScaleX(), sy = GsVkScaleY();
        static std::vector<uint32_t> gpu(GsDisplayMaxPixels()), cpu(1024 * 1024);
        static uint64_t frames = 0, bad = 0;
        uint32_t gw = 0, gh = 0, cw = 0, ch = 0;
        const bool okGpu = GsVkDisplayFetch(gpu.data(), uint32_t(gpu.size()), &gw, &gh, /*wait=*/true);
        const bool okCpu = GsReadDisplay(cpu.data(), uint32_t(cpu.size()), &cw, &ch);
        frames++;
        uint64_t diff = 0;
        if (okGpu != okCpu || gw != cw * sx || gh != ch * sy) diff = ~0ull;
        else if (okGpu)
            for (uint32_t y = 0; y < ch; y++)  // o plano 0 é o quadro do PS2
                for (uint32_t x = 0; x < cw; x++) diff += gpu[size_t(y * sy) * gw + x * sx] != cpu[size_t(y) * cw + x];
        if (diff) {
            if (bad++ < 8)
                std::fprintf(stderr, "[display verify] quadro %llu: %llu pixels diferentes (gpu %ux%u %d, cpu %ux%u %d)\n",
                             (unsigned long long)frames, (unsigned long long)diff, gw, gh, okGpu, cw, ch, okCpu);
            if (std::getenv("SLY_GS_VERIFY_STRICT")) PortExit(3);
        }
        if ((frames & 1023) == 0)
            std::fprintf(stderr, "[display verify] %llu quadros conferidos, %llu diferentes\n", (unsigned long long)frames,
                         (unsigned long long)bad);
    }
    return true;
}

uint32_t GsDisplayMaxPixels() { return std::max(1024u * 1024 * GsVkScaleX() * GsVkScaleY(), 4u << 20); }  // o filtro CRT tem tamanho próprio

bool GsDisplayFetch(uint32_t* rgba, uint32_t maxPixels, uint32_t* width, uint32_t* height)
{
    return GsVkDisplayFetch(rgba, maxPixels, width, height, /*wait=*/false);
}

bool GsDumpDisplayBmp(const char* path)
{
    static std::vector<uint32_t> buffer(2048 * 2048);
    uint32_t w = 0, h = 0;
    if (!GsReadDisplay(buffer.data(), uint32_t(buffer.size()), &w, &h)) return false;
    return GsWriteBmp(path, buffer.data(), w, h);
}

bool GsDumpVramBmp(const char* path, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t width, uint32_t height)
{
    GsRasterFlush();
    std::vector<uint32_t> buffer(size_t(width) * height);
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < width; x++) {
            uint32_t v = GsReadPixel(psm, bp, bw, x, y);
            if (psm == kPsmT8 || psm == kPsmT8H) v = v * 0x010101u;
            else if (psm == kPsmT4 || psm == kPsmT4HL || psm == kPsmT4HH) v = (v * 17) * 0x010101u;
            else v = ToRgba(psm, v);
            buffer[size_t(y) * width + x] = v;
        }
    return GsWriteBmp(path, buffer.data(), width, height);
}
