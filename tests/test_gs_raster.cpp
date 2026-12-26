// Teste da VRAM e do rasterizador de referência do GS:
//  - em cada formato, os endereços de uma página inteira formam uma permutação da página;
//  - PSMT8/PSMT4 e PSMCT32 ocupam os mesmos 8 KB por página (mesmo bloco de 256 bytes);
//  - transferência do EE para a VRAM (IMAGE) em 32, 24, 8 e 4 bits volta igual na leitura;
//  - um quadrado de dois triângulos cobre cada pixel uma vez só (regra superior-esquerda);
//  - sprite com textura de 4 bits e CLUT CSM1, scissor, teste de profundidade e blend;
//  - o quadro exibido (PMODE/DISPFB/DISPLAY) é lido do lugar certo.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "port_gs.h"
#include "port_gs_raster.h"
#include "port_io.h"

extern uint8_t g_portGsPriv[0x2000];

static int g_fails = 0;
static void Check(bool ok, const char* what)
{
    if (!ok) { std::fprintf(stderr, "falhou: %s\n", what); g_fails++; }
}

static bool Permutation(uint32_t (*addr)(uint32_t, uint32_t, uint32_t, uint32_t), uint32_t pw, uint32_t ph, uint32_t bw,
                        uint32_t units)
{
    std::vector<uint8_t> seen(units, 0);
    for (uint32_t y = 0; y < ph; y++)
        for (uint32_t x = 0; x < pw; x++) {
            const uint32_t a = addr(0, bw, x, y);
            if (a >= units || seen[a]) return false;
            seen[a] = 1;
        }
    return true;
}

// Um pacote GIF montado na mão e entregue ao PATH3.
struct Packet {
    std::vector<uint8_t> bytes;
    void Q(uint64_t lo, uint64_t hi)
    {
        uint8_t q[16];
        std::memcpy(q, &lo, 8);
        std::memcpy(q + 8, &hi, 8);
        bytes.insert(bytes.end(), q, q + 16);
    }
    void Tag(uint32_t nloop, uint32_t flg, uint32_t nreg, uint64_t regs, bool eop = true)
    {
        Q(uint64_t(nloop) | (uint64_t(eop) << 15) | (uint64_t(flg) << 58) | (uint64_t(nreg & 0xF) << 60), regs);
    }
    void Ad(uint8_t reg, uint64_t v) { Q(v, reg); }
    void Send() { PortGsConsume(bytes.data(), uint32_t(bytes.size())); bytes.clear(); GsRasterFlush(); }
};

static uint64_t Frame(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t mask = 0)
{
    return uint64_t(fbp) | (uint64_t(fbw) << 16) | (uint64_t(psm) << 24) | (uint64_t(mask) << 32);
}
static uint64_t Scissor(uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    return uint64_t(x0) | (uint64_t(x1) << 16) | (uint64_t(y0) << 32) | (uint64_t(y1) << 48);
}
static uint64_t Xyz(uint32_t x, uint32_t y, uint32_t z) { return uint64_t(x * 16) | (uint64_t(y * 16) << 16) | (uint64_t(z) << 32); }
static uint64_t Rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    return r | (g << 8) | (b << 16) | (uint64_t(a) << 24) | (uint64_t(0x3F800000u) << 32);
}

// Envia uma imagem do EE para a VRAM (BITBLTBUF/TRXPOS/TRXREG/TRXDIR + IMAGE).
static void Upload(uint32_t dbp, uint32_t dbw, uint32_t psm, uint32_t w, uint32_t h, const std::vector<uint8_t>& data)
{
    Packet p;
    p.Tag(4, 0, 1, 0xE, false);
    p.Ad(0x50, (uint64_t(dbp) << 32) | (uint64_t(dbw) << 48) | (uint64_t(psm) << 56));
    p.Ad(0x51, 0);
    p.Ad(0x52, uint64_t(w) | (uint64_t(h) << 32));
    p.Ad(0x53, 0);
    const uint32_t qwords = uint32_t((data.size() + 15) / 16);
    p.Tag(qwords, 2, 0, 0);
    std::vector<uint8_t> padded(data);
    padded.resize(size_t(qwords) * 16, 0);
    p.bytes.insert(p.bytes.end(), padded.begin(), padded.end());
    p.Send();
}

static void Setup(Packet& p, uint64_t test, uint64_t alpha, uint64_t prim)
{
    p.Ad(0x4C, Frame(0, 1, kPsmCt32));               // FRAME_1: página 0, 64 de largura
    p.Ad(0x4E, uint64_t(100) | (uint64_t(0) << 24)); // ZBUF_1: página 100, Z32
    p.Ad(0x40, Scissor(0, 63, 0, 31));
    p.Ad(0x18, 0);                                   // XYOFFSET_1
    p.Ad(0x47, test);
    p.Ad(0x42, alpha);
    p.Ad(0x00, prim);
}

int main()
{
    // ---- arranjo da memória
    Check(Permutation(GsAddr32, 64, 32, 1, 2048), "PSMCT32 permutação da página");
    Check(Permutation(GsAddr32Z, 64, 32, 1, 2048), "PSMZ32 permutação da página");
    Check(Permutation(GsAddr16, 64, 64, 1, 4096), "PSMCT16 permutação da página");
    Check(Permutation(GsAddr16S, 64, 64, 1, 4096), "PSMCT16S permutação da página");
    Check(Permutation(GsAddr16Z, 64, 64, 1, 4096), "PSMZ16 permutação da página");
    Check(Permutation(GsAddr16SZ, 64, 64, 1, 4096), "PSMZ16S permutação da página");
    Check(Permutation(GsAddr8, 128, 64, 2, 8192), "PSMT8 permutação da página");
    Check(Permutation(GsAddr4, 128, 128, 2, 16384), "PSMT4 permutação da página");
    // Bloco: um bloco de PSMT8 (16x16) ocupa os mesmos 256 bytes que o bloco correspondente do PSMCT32.
    {
        bool ok = true;
        for (uint32_t y = 0; y < 16; y++)
            for (uint32_t x = 0; x < 16; x++) ok &= GsAddr8(5, 2, x, y) / 256 == 5;
        for (uint32_t y = 0; y < 16; y++)
            for (uint32_t x = 0; x < 32; x++) ok &= GsAddr4(5, 2, x, y) / 512 == 5;
        Check(ok, "PSMT8/PSMT4 no bloco base");
        // A segunda página começa 32 blocos depois, em todos os formatos.
        Check(GsAddr32(0, 1, 0, 32) == 2048 && GsAddr8(0, 2, 0, 64) == 8192 && GsAddr4(0, 2, 0, 128) == 16384 &&
                  GsAddr16(0, 1, 0, 64) == 4096,
              "páginas seguidas");
    }

    // ---- transferências
    PortGsReset();
    {
        std::vector<uint8_t> img(16 * 8 * 4);
        for (size_t i = 0; i < img.size(); i++) img[i] = uint8_t(i * 7 + 3);
        Upload(64, 1, kPsmCt32, 16, 8, img);
        bool ok = true;
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 16; x++) {
                uint32_t want;
                std::memcpy(&want, &img[(y * 16 + x) * 4], 4);
                ok &= GsReadPixel(kPsmCt32, 64, 1, x, y) == want;
            }
        Check(ok, "IMAGE PSMCT32");
    }
    {
        std::vector<uint8_t> img(16 * 4 * 3);
        for (size_t i = 0; i < img.size(); i++) img[i] = uint8_t(i * 13 + 1);
        Upload(96, 1, kPsmCt24, 16, 4, img);
        bool ok = true;
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 16; x++) {
                const uint8_t* s = &img[(y * 16 + x) * 3];
                ok &= GsReadPixel(kPsmCt24, 96, 1, x, y) == (uint32_t(s[0]) | (uint32_t(s[1]) << 8) | (uint32_t(s[2]) << 16));
            }
        Check(ok, "IMAGE PSMCT24");
    }
    {
        std::vector<uint8_t> img(32 * 32);
        for (size_t i = 0; i < img.size(); i++) img[i] = uint8_t(i * 31 + 5);
        Upload(128, 2, kPsmT8, 32, 32, img);
        bool ok = true;
        for (uint32_t y = 0; y < 32; y++)
            for (uint32_t x = 0; x < 32; x++) ok &= GsReadPixel(kPsmT8, 128, 2, x, y) == img[y * 32 + x];
        Check(ok, "IMAGE PSMT8");
    }
    {
        std::vector<uint8_t> img(32 * 32 / 2);
        for (size_t i = 0; i < img.size(); i++) img[i] = uint8_t(i * 29 + 11);
        Upload(160, 2, kPsmT4, 32, 32, img);
        bool ok = true;
        for (uint32_t y = 0; y < 32; y++)
            for (uint32_t x = 0; x < 32; x++) {
                const uint32_t i = y * 32 + x;
                ok &= GsReadPixel(kPsmT4, 160, 2, x, y) == uint32_t((img[i / 2] >> ((i & 1) * 4)) & 0xF);
            }
        Check(ok, "IMAGE PSMT4");
    }

    // ---- cobertura: quadrado 4..20 x 4..20 em dois triângulos, somando 1 por pixel (blend Cs+Cd)
    GsRasterEnable(true);
    std::memset(g_gsVram, 0, 2048 * 4); GsRasterVramChanged();
    {
        Packet p;
        // ALPHA: A=Cs B=0 C=FIX(128) D=Cd → Cs + Cd
        const uint64_t add = 0 | (2 << 2) | (2 << 4) | (1 << 6) | (uint64_t(128) << 32);
        p.Tag(7 + 4 + 3, 0, 1, 0xE);
        Setup(p, (1 << 16) | (1 << 17), add, 3 | (1 << 6));  // triângulos com blend; ZTST ALWAYS
        p.Ad(0x01, Rgba(1, 0, 0, 0x80));
        p.Ad(0x05, Xyz(4, 4, 0)); p.Ad(0x05, Xyz(20, 4, 0)); p.Ad(0x05, Xyz(4, 20, 0));
        p.Ad(0x05, Xyz(20, 4, 0)); p.Ad(0x05, Xyz(20, 20, 0)); p.Ad(0x05, Xyz(4, 20, 0));
        p.Send();
        int ones = 0, others = 0;
        for (uint32_t y = 0; y < 32; y++)
            for (uint32_t x = 0; x < 64; x++) {
                const uint32_t r = GsReadPixel(kPsmCt32, 0, 1, x, y) & 0xFF;
                if (r == 1) ones++; else if (r) others++;
            }
        Check(ones == 256 && others == 0, "quadrado de dois triângulos cobre 16x16 pixels uma vez");
        auto red = [](uint32_t x, uint32_t y) { return GsReadPixel(kPsmCt32, 0, 1, x, y) & 0xFF; };
        Check(red(4, 4) == 1 && red(19, 19) == 1 && red(4, 19) == 1 && red(19, 4) == 1 && red(20, 10) == 0 && red(10, 20) == 0,
              "o quadrado de triângulos inclui a borda de cima e a da esquerda, e não as outras");
        if (ones != 256 || others) std::fprintf(stderr, "  pixels com 1: %d, com mais: %d\n", ones, others);
    }

    // ---- sprite texturizado (PSMT4 + CLUT CSM1 de 32 bits), com scissor
    std::memset(g_gsVram, 0, 2048 * 4); GsRasterVramChanged();
    {
        // CLUT em CBP 200: 16 cores 8x2; cor i = (i*16, 255-i*16, i, 0x80)
        std::vector<uint8_t> clut(16 * 4);
        for (int i = 0; i < 16; i++) { clut[i * 4] = uint8_t(i * 16); clut[i * 4 + 1] = uint8_t(255 - i * 16); clut[i * 4 + 2] = uint8_t(i); clut[i * 4 + 3] = 0x80; }
        Upload(200, 1, kPsmCt32, 8, 2, clut);
        // Textura 16x16 de 4 bits em TBP 160: índice = x (coluna)
        std::vector<uint8_t> tex(16 * 16 / 2);
        for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x += 2) tex[(y * 16 + x) / 2] = uint8_t(x | ((x + 1) << 4));
        Upload(160, 1, kPsmT4, 16, 16, tex);
        Packet p;
        p.Tag(15, 0, 1, 0xE);
        Setup(p, (1 << 16) | (1 << 17), 0, 6 | (1 << 4) | (1 << 8));  // sprite, TME, FST(UV)
        p.Ad(0x40, Scissor(0, 63, 0, 9));
        const uint64_t tex0 = uint64_t(160) | (uint64_t(1) << 14) | (uint64_t(kPsmT4) << 20) | (uint64_t(4) << 26) |
                              (uint64_t(4) << 30) | (uint64_t(1) << 34) | (uint64_t(1) << 35) /* DECAL */ |
                              (uint64_t(200) << 37) | (uint64_t(1) << 61);
        p.Ad(0x06, tex0);
        p.Ad(0x08, 0);
        p.Ad(0x01, Rgba(128, 128, 128, 128));
        p.Ad(0x03, 0);
        p.Ad(0x05, Xyz(0, 0, 0));
        p.Ad(0x03, uint64_t(16 * 16) | (uint64_t(16 * 16) << 16));
        p.Ad(0x05, Xyz(16, 16, 0));
        p.Send();
        bool ok = true;
        for (uint32_t x = 0; x < 16; x++) {
            const uint32_t want = (x * 16) | ((255 - x * 16) << 8) | (x << 16) | (0x80u << 24);
            ok &= GsReadPixel(kPsmCt32, 0, 1, x, 3) == want;
        }
        Check(ok, "sprite PSMT4 com CLUT CSM1 (DECAL)");
        Check(GsReadPixel(kPsmCt32, 0, 1, 5, 9) != 0 && GsReadPixel(kPsmCt32, 0, 1, 5, 10) == 0, "scissor em Y");
        Check(GsReadPixel(kPsmCt32, 0, 1, 16, 3) == 0, "sprite exclui a borda direita");
    }

    // ---- profundidade: GEQUAL mantém o mais próximo (Z maior)
    std::memset(g_gsVram, 0, sizeof g_gsVram); GsRasterVramChanged();
    {
        Packet p;
        p.Tag(7 + 3 + 3 + 3, 0, 1, 0xE);
        Setup(p, (1 << 16) | (2 << 17), 0, 6);
        p.Ad(0x01, Rgba(200, 0, 0, 0x80));
        p.Ad(0x05, Xyz(0, 0, 500)); p.Ad(0x05, Xyz(8, 8, 500));
        p.Ad(0x01, Rgba(0, 200, 0, 0x80));
        p.Ad(0x05, Xyz(0, 0, 100)); p.Ad(0x05, Xyz(8, 8, 100));  // atrás: some
        p.Ad(0x01, Rgba(0, 0, 200, 0x80));
        p.Ad(0x05, Xyz(4, 4, 900)); p.Ad(0x05, Xyz(8, 8, 900));  // na frente
        p.Send();
        Check((GsReadPixel(kPsmCt32, 0, 1, 1, 1) & 0xFFFFFF) == 200, "Z: o de trás não sobrescreve");
        Check((GsReadPixel(kPsmCt32, 0, 1, 5, 5) & 0xFFFFFF) == (200u << 16), "Z: o da frente sobrescreve");
        Check(GsReadPixel(kPsmZ32, 100 * 32, 1, 5, 5) == 900, "Z gravado no ZBUF");
    }

    // ---- quadro exibido: circuito 1, FBP 0, 64 de largura, 16x8
    {
        uint64_t pmode = 1, dispfb = 0 | (uint64_t(1) << 9), display = (uint64_t(15) << 32) | (uint64_t(7) << 44);
        std::memcpy(g_portGsPriv + 0x00, &pmode, 8);
        std::memcpy(g_portGsPriv + 0x70, &dispfb, 8);
        std::memcpy(g_portGsPriv + 0x80, &display, 8);
        uint32_t px[16 * 8], w = 0, h = 0;
        const bool ok = GsReadDisplay(px, 16 * 8, &w, &h);
        Check(ok && w == 16 && h == 8, "tamanho do quadro exibido");
        Check(ok && (px[5 * 16 + 5] & 0xFFFFFF) == (200u << 16), "pixel do quadro exibido");
    }

    // ---- blocos de um retângulo: GsCollectBlocks = GsBlockOf bloco a bloco, em todos os formatos
    {
        const uint32_t psms[] = {kPsmCt32, kPsmCt24, kPsmCt16, kPsmCt16S, kPsmT8, kPsmT4, kPsmT8H, kPsmT4HL, kPsmT4HH,
                                 kPsmZ32, kPsmZ24, kPsmZ16, kPsmZ16S};
        uint32_t seed = 12345;
        auto rnd = [&](uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; };
        bool ok = true;
        for (uint32_t psm : psms) {
            int bw = 8, bh = 8;
            if (psm == kPsmCt16 || psm == kPsmCt16S || psm == kPsmZ16 || psm == kPsmZ16S) { bw = 16; bh = 8; }
            else if (psm == kPsmT8) { bw = 16; bh = 16; }
            else if (psm == kPsmT4) { bw = 32; bh = 16; }
            for (int k = 0; k < 300 && ok; k++) {
                const uint32_t bp = rnd(16384), fbw = 1 + rnd(16);
                const int x0 = int(rnd(2100)), y0 = int(rnd(2100));
                const int x1 = x0 + int(rnd(300)), y1 = y0 + int(rnd(300));
                std::vector<uint16_t> want;
                for (int y = y0 & ~(bh - 1); y <= y1; y += bh)
                    for (int x = x0 & ~(bw - 1); x <= x1; x += bw)
                        want.push_back(uint16_t(GsBlockOf(psm, bp, fbw, uint32_t(x), uint32_t(y))));
                std::vector<uint16_t> got(want.size() + 1);
                const size_t n = GsCollectBlocks(psm, bp, fbw, x0, y0, x1, y1, got.data(), got.size());
                got.resize(n);
                if (got != want) ok = false;
            }
        }
        Check(ok, "GsCollectBlocks igual a GsBlockOf");
    }

    // ---- triângulos: valor constante continua constante, e o mesmo plano dá o mesmo Z em qualquer ordem
    // (as sombras do jogo dependem dos dois: alfa de destino 128 e teste de profundidade por igualdade).
    {
        std::memset(g_gsVram, 0, sizeof g_gsVram);
        GsRasterVramChanged();
        const uint64_t v[3] = {Xyz(1, 1, 5000011), Xyz(62, 3, 5777777), Xyz(23, 30, 6100003)};
        const uint64_t always = (1ull << 16) | (1ull << 17);
        Packet p;
        p.Tag(13, 0, 1, 0xE, true);
        Setup(p, always, 0, 3 | (1 << 3));
        for (int k = 0; k < 3; k++) { p.Ad(0x01, Rgba(200, 77, 33, 128)); p.Ad(0x05, v[k]); }
        p.Send();
        GsRasterFlush();
        std::vector<uint32_t> z;
        uint32_t covered = 0, wrong = 0;
        for (uint32_t y = 0; y < 32; y++)
            for (uint32_t x = 0; x < 64; x++) {
                const uint32_t c = GsReadPixel(kPsmCt32, 0, 1, x, y);
                z.push_back(GsReadPixel(kPsmZ32, 100 * 32, 1, x, y));
                if (!z.back()) continue;
                covered++;
                if (c != (200u | (77u << 8) | (33u << 16) | (128u << 24))) wrong++;
            }
        Check(covered > 700 && wrong == 0, "cor e alfa constantes exatos no triângulo");
        bool same = true;
        for (int r = 1; r < 6; r++) {
            const int order[6][3] = {{0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {2, 1, 0}, {1, 0, 2}};
            Packet q;
            q.Tag(13, 0, 1, 0xE, true);
            Setup(q, always, 0, 3 | (1 << 3));
            for (int k = 0; k < 3; k++) { q.Ad(0x01, Rgba(1, 2, 3, 128)); q.Ad(0x05, v[order[r][k]]); }
            q.Send();
            GsRasterFlush();
            for (uint32_t i = 0; i < 64 * 32; i++) same &= GsReadPixel(kPsmZ32, 100 * 32, 1, i % 64, i / 64) == z[i];
        }
        Check(same, "Z igual em qualquer ordem de vértices");
    }

    // ---- primitivas pequenas em frações de pixel, dentro, na borda e fora do scissor: cada pixel tem a cor da
    // última que o cobre, por um modelo em inteiros (o descarte das que não cobrem nada não pode perder pixel).
    {
        std::memset(g_gsVram, 0, sizeof g_gsVram);
        GsRasterVramChanged();
        uint32_t seed = 12345;
        auto rnd = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return int((seed >> 8) % n); };
        std::vector<uint32_t> want(64 * 32, 0);
        const int sx0 = 5, sx1 = 58, sy0 = 4, sy1 = 27;
        const uint64_t culledBefore = GsRasterGetStats().culled;
        uint32_t empty = 0;
        for (int i = 0; i < 6000; i++) {
            const bool sprite = i % 3 == 0;
            const int size = i % 5 == 0 ? 200 : 24;  // em 1/16 de pixel
            const int bx = rnd(64 * 16), by = rnd(32 * 16);
            int x[3], y[3];
            for (int k = 0; k < 3; k++) { x[k] = bx + rnd(uint32_t(size)); y[k] = by + rnd(uint32_t(size)); }
            if (i % 7 == 0) x[1] = x[0];
            if (i % 11 == 0) { x[0] &= ~15; y[0] &= ~15; }
            const uint32_t color = uint32_t(i + 1) | 0x80000000u;
            Packet p;
            p.Tag(sprite ? 9 : 11, 0, 1, 0xE, true);
            p.Ad(0x4C, Frame(0, 1, kPsmCt32));
            p.Ad(0x4E, (uint64_t(100)) | (1ull << 32));
            p.Ad(0x40, Scissor(uint32_t(sx0), uint32_t(sx1), uint32_t(sy0), uint32_t(sy1)));
            p.Ad(0x47, (1ull << 16) | (1ull << 17));
            p.Ad(0x00, sprite ? 6 : 3);
            for (int k = 0; k < (sprite ? 2 : 3); k++) {
                p.Ad(0x01, Rgba(color & 255, (color >> 8) & 255, (color >> 16) & 255, color >> 24));
                p.Ad(0x05, uint64_t(x[k]) | (uint64_t(y[k]) << 16) | (1ull << 32));
            }
            p.Send();
            bool any = false;
            const long long area = (long long)(x[1] - x[0]) * (y[2] - y[0]) - (long long)(x[2] - x[0]) * (y[1] - y[0]);
            for (int py = sy0; py <= sy1; py++)
                for (int px = sx0; px <= sx1; px++) {
                    const int cx = px * 16, cy = py * 16;
                    bool in = true;
                    if (sprite) {
                        in = cx >= std::min(x[0], x[1]) && cx < std::max(x[0], x[1]) && cy >= std::min(y[0], y[1]) && cy < std::max(y[0], y[1]);
                    } else if (area == 0) {
                        in = false;
                    } else {
                        for (int k = 0; k < 3 && in; k++) {
                            const int m = (k + 1) % 3, sg = area > 0 ? 1 : -1;
                            const long long ex = (long long)(x[m] - x[k]) * sg, ey = (long long)(y[m] - y[k]) * sg;
                            const long long e = ex * (cy - y[k]) - ey * (cx - x[k]);
                            in = e > 0 || (e == 0 && (ey < 0 || (ey == 0 && ex > 0)));  // em cima e à esquerda
                        }
                    }
                    if (in) { want[size_t(py * 64 + px)] = color; any = true; }
                }
            if (!any) empty++;
        }
        uint32_t wrong = 0, covered = 0;
        for (uint32_t i = 0; i < 64 * 32; i++) {
            wrong += GsReadPixel(kPsmCt32, 0, 1, i % 64, i / 64) != want[i];
            covered += want[i] != 0;
        }
        const uint64_t culled = GsRasterGetStats().culled - culledBefore;
        std::printf("primitivas pequenas: %u sem pixel, %llu descartadas antes, %u pixels cobertos, %u errados\n", empty,
                    (unsigned long long)culled, covered, wrong);
        Check(wrong == 0 && covered > 1000, "primitivas pequenas cobrem os pixels certos");
        Check(culled > 1000 && culled <= empty, "só primitivas sem pixel são descartadas");
    }

    // ---- envio de blocos inteiros: igual a escrever pixel por pixel
    {
        const struct { uint32_t psm, bits; } f[] = {{kPsmCt32, 32}, {kPsmT8, 8}, {kPsmT4, 4}};
        bool same = true, took = true;
        for (const auto& k : f) {
            const uint32_t w = 64, h = 48, x0 = 32, y0 = 16;
            std::vector<uint8_t> data(w * h * k.bits / 8);
            for (size_t i = 0; i < data.size(); i++) data[i] = uint8_t(i * 37 + (i >> 7) * 11);
            std::vector<uint32_t> result[2];
            for (int way = 0; way < 2; way++) {
                std::memset(g_gsVram, 0x5A, sizeof g_gsVram);
                if (way == 0) took &= GsWriteBlocks(k.psm, 33, 4, x0, y0, w, h, data.data(), data.size());
                else
                    for (uint32_t i = 0; i < w * h; i++) {
                        uint32_t v = 0;
                        if (k.bits == 32) std::memcpy(&v, &data[i * 4], 4);
                        else v = k.bits == 8 ? data[i] : (data[i / 2] >> ((i & 1) * 4)) & 15;
                        GsWritePixel(k.psm, 33, 4, x0 + i % w, y0 + i / w, v);
                    }
                result[way].assign(g_gsVram, g_gsVram + (1 << 20));
            }
            same &= result[0] == result[1];
        }
        Check(took && same, "envio por blocos igual ao pixel a pixel");
        Check(!GsWriteBlocks(kPsmT8, 0, 4, 8, 0, 64, 64, nullptr, 0), "envio fora da grade de blocos vai pixel a pixel");
        GsRasterVramChanged();
    }

    const GsRasterStats& s = GsRasterGetStats();
    std::printf("gs_raster: primitivas=%llu pixels=%llu transferências=%llu sem suporte=%llu\n",
                (unsigned long long)s.primitives, (unsigned long long)s.pixelsWritten,
                (unsigned long long)s.transfers, (unsigned long long)s.unsupported);
    if (g_fails) { std::fprintf(stderr, "%d falha(s)\n", g_fails); return 1; }
    std::printf("ok\n");
    return 0;
}
