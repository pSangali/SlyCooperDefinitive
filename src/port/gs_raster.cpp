// SlyCooperDefinitive — registradores gerais do GS e rasterizador de referência em CPU.
//
// Segue o GS User's Manual: montagem de primitivas (pontos, linhas, faixas, triângulos, leques e
// sprites), XYOFFSET, scissor, textura (TEX0/TEX1/CLAMP, CLUT CSM1 e CSM2, TEXA), função de textura
// (TFX/TCC), neblina, testes de alfa, de alfa de destino e de profundidade, blend (ALPHA, PABE,
// COLCLAMP, FBA), máscaras FBMSK/ZMSK e as transferências BITBLTBUF/TRXPOS/TRXREG/TRXDIR.
// Conferido contra o PCSX2 nas 46 fases (gs_dump.cpp). Diferenças conhecidas: sem antisserrilhado (AA1) em 1x1, sem
// dithering (DTHE), sem escolha de mipmap (sempre o nível 0, com o filtro de ampliação), regra de
// cobertura dos triângulos pelos centros inteiros com o critério superior-esquerdo em ponto flutuante.
//
// Fluxo de operações: tudo o que toca a VRAM vira uma operação numa lista em ordem (lote de
// desenhos, envio do EE, cópia VRAM→VRAM, carga de CLUT numa "vaga" nova). A lista é executada
// quando alguém precisa da VRAM (leitura do quadro, GsRasterFlush) ou fica grande. É a mesma lista
// que um backend de GPU executa. Num lote, cada thread (SLY_GS_THREADS, padrão metade dos núcleos,
// até 16) desenha todas as primitivas só nas suas faixas de 4 linhas: cada pixel é sempre da mesma
// thread, então a ordem por pixel é a do GS. Um lote fecha antes de uma primitiva que lê (textura)
// um bloco de 8x8 que o próprio lote escreve, ou que escreve com outro arranjo sobre bloco do lote.
#include "port_gs_raster.h"
#include "port_gs_dump.h"
#include "port_gs_thread.h"
#include "port_gs_vulkan.h"
#include "port_gs_textures.h"
#include "port_host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <xmmintrin.h>
#include <unordered_map>
#include <vector>
#include <array>
#include <bit>

namespace {

struct Context {
    uint64_t tex0 = 0, clamp = 0, tex1 = 0, xyoffset = 0, scissor = 0, alpha = 0, test = 0, fba = 0, frame = 0, zbuf = 0;
};

struct Vertex {
    float x, y;       // pixels, já sem o XYOFFSET
    uint32_t z;
    uint8_t r, g, b, a;
    float s, t, q;    // STQ
    float u, v;       // UV em texels (FST)
    uint8_t f;
};

struct State {
    Context ctx[2];
    uint64_t prim = 0, prmode = 0, prmodecont = 1;
    uint8_t r = 0, g = 0, b = 0, a = 0x80;
    float q = 1.0f, s = 0, t = 0;
    float u = 0, v = 0;
    uint8_t fog = 0;
    uint64_t texa = 0, fogcol = 0, colclamp = 1, pabe = 0, dthe = 0, dimx = 0, texclut = 0, scanmsk = 0;
    uint64_t bitbltbuf = 0, trxpos = 0, trxreg = 0, trxdir = 3;
    Vertex queue[3];
    int count = 0;       // vértices na fila
    int stripParity = 0;
    bool transferring = false;  // envio do EE para a VRAM recebendo dados (AppendTransfer)
    // CLUT carregada (até 256 cores RGBA8888) e os CBP guardados pelos modos CLD 2..5.
    uint32_t cbp0 = ~0u, cbp1 = ~0u;
};

State g;
const bool g_dumpRegs = PortGsDumpWanted();  // SLY_GS_DUMP
GsRasterStats g_stats;
bool g_enabled = false;

// CLUT: cada carga escreve uma vaga nova (cópia da anterior com as cores carregadas por cima); os
// desenhos guardam o número da vaga. Depois de executar a lista a vaga atual vira a 0.
std::vector<std::array<uint32_t, 256>> g_slots(1);
uint32_t g_slotCount = 1;
uint32_t g_curSlot = 0;
// Versão do estado que MakeDraw lê: muda a cada escrita de registrador que não é dado de vértice e a
// cada troca de vaga da CLUT. Kick só refaz o Draw quando ela (ou o PRIM) muda.
uint32_t g_stateSerial = 1;
uint32_t g_drawId = 0;  // identificador do último Draw montado (comandos iguais em sequência)
const std::array<uint32_t, 256>* g_slotData = nullptr;  // durante a execução

// Contadores por thread de desenho, somados no fim de cada esvaziamento.
thread_local uint64_t t_tested = 0, t_written = 0, t_unsupported = 0;
std::atomic<uint64_t> g_tested{0}, g_written{0}, g_unsupportedDraw{0};
// Faixa de linhas da thread atual.
thread_local int t_band = 0;
thread_local int t_bands = 1;
inline bool Mine(int y) { return t_bands == 1 || ((y >> 2) % t_bands) == t_band; }

void Execute();

constexpr unsigned kFtzDaz = 0x8040;  // MXCSR: flush-to-zero e denormals-are-zero

inline uint32_t Bits(uint64_t v, int lo, int n) { return uint32_t((v >> lo) & ((1ull << n) - 1)); }

// ---------------------------------------------------------------- CLUT

uint32_t Expand16(uint32_t c, uint64_t texa, bool useTexa)
{
    const uint32_t r = (c & 0x1F) << 3, gg = ((c >> 5) & 0x1F) << 3, b = ((c >> 10) & 0x1F) << 3;
    uint32_t a;
    if (useTexa) {
        const bool aem = Bits(texa, 15, 1);
        a = (c & 0x8000) ? Bits(texa, 32, 8) : ((aem && (c & 0x7FFF) == 0) ? 0 : Bits(texa, 0, 8));
    } else {
        a = (c & 0x8000) ? 0x80 : 0;
    }
    return r | (gg << 8) | (b << 16) | (a << 24);
}

void PushClut(uint64_t tex0);

void LoadClut(uint64_t tex0)
{
    const uint32_t cbp = Bits(tex0, 37, 14);
    const uint32_t cld = Bits(tex0, 61, 3);
    bool load = false;
    switch (cld) {
    case 0: break;
    case 1: load = true; break;
    case 2: load = true; g.cbp0 = cbp; break;
    case 3: load = true; g.cbp1 = cbp; break;
    case 4: if (cbp != g.cbp0) { load = true; g.cbp0 = cbp; } break;
    case 5: if (cbp != g.cbp1) { load = true; g.cbp1 = cbp; } break;
    default: break;
    }
    const uint32_t psm = Bits(tex0, 20, 6);
    const bool indexed = psm == kPsmT8 || psm == kPsmT8H || psm == kPsmT4 || psm == kPsmT4HL || psm == kPsmT4HH;
    if (load && indexed) PushClut(tex0);
}

// Execução de uma carga de CLUT: a vaga dst recebe a src com as cores lidas da VRAM por cima.
void ExecClut(uint32_t dst, uint32_t src, uint64_t tex0, uint64_t texclut)
{
    uint32_t* out = g_slots[dst].data();
    std::copy_n(g_slots[src].data(), 256, out);
    const uint32_t psm = Bits(tex0, 20, 6);
    const uint32_t cbp = Bits(tex0, 37, 14);
    const uint32_t cpsm = Bits(tex0, 51, 4);
    const uint32_t csm = Bits(tex0, 55, 1);
    const uint32_t csa = Bits(tex0, 56, 5);
    const bool eight = psm == kPsmT8 || psm == kPsmT8H;
    const uint32_t entries = eight ? 256 : 16;
    const uint32_t clutPsm = cpsm == 0 ? kPsmCt32 : cpsm == 2 ? kPsmCt16 : cpsm == 10 ? kPsmCt16S : kPsmCt32;
    const uint32_t base = eight ? 0 : (cpsm == 0 ? (csa & 15) * 16 : csa * 16) & 0xFF;
    for (uint32_t i = 0; i < entries; i++) {
        uint32_t raw;
        if (csm == 0) {  // CSM1: 8 bits em 16x16 com os bits 3 e 4 trocados; 4 bits em 8x2
            uint32_t x, y;
            if (eight) {
                const uint32_t j = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
                x = j & 15; y = j >> 4;
            } else {
                x = i & 7; y = i >> 3;
            }
            raw = GsReadPixel(clutPsm, cbp, 1, x, y);
        } else {  // CSM2: linha única a partir de TEXCLUT (CBW, COU, COV)
            const uint32_t cbw = Bits(texclut, 0, 6), cou = Bits(texclut, 6, 6) * 16, cov = Bits(texclut, 12, 10);
            raw = GsReadPixel(clutPsm, cbp, cbw, cou + i, cov);
        }
        out[(base + i) & 0xFF] = clutPsm == kPsmCt32 ? raw : Expand16(raw, 0, false);
    }
}

// ---------------------------------------------------------------- textura

struct Tex {
    uint32_t tbp, tbw, psm, tw, th, tcc, tfx, cpsm, csa;
    uint32_t wms, wmt, minu, maxu, minv, maxv;
    uint64_t texa;
    bool bilinear;
    uint32_t clutSlot;
    uint32_t alphaMin = 0;  // menor alfa das cores usadas, até 128; 0 se não se sabe (MakeFill)
    uint32_t hd;    // textura HD (kHdTexture), 0 sem
    bool rendered;  // a textura foi desenhada pelo GS (kFlagRendered)
    bool feedback;  // lê blocos que o próprio desenho escreve: lê do instantâneo tirado antes do lote
};

std::vector<uint32_t> g_snapshot;  // VRAM no início do lote que tem desenho com feedback

uint32_t Texel(const Tex& t, const uint32_t* clut, int x, int y)
{
    auto wrap = [](int c, uint32_t mode, uint32_t size, uint32_t mn, uint32_t mx) -> uint32_t {
        switch (mode) {
        case 0: return uint32_t(c) & (size - 1);
        case 1: return uint32_t(std::clamp(c, 0, int(size) - 1));
        case 2: return uint32_t(std::clamp(c, int(mn), int(mx)));
        default: return (uint32_t(c) & mn) | mx;  // região repetida: UMSK e UFIX
        }
    };
    const uint32_t u = wrap(x, t.wms, t.tw, t.minu, t.maxu);
    const uint32_t v = wrap(y, t.wmt, t.th, t.minv, t.maxv);
    const uint32_t raw = t.feedback ? GsReadPixelFrom(g_snapshot.data(), t.psm, t.tbp, t.tbw, u, v)
                                    : GsReadPixel(t.psm, t.tbp, t.tbw, u, v);
    switch (t.psm) {
    case kPsmCt32: return raw;
    case kPsmCt24: {
        const bool aem = Bits(t.texa, 15, 1);
        const uint32_t a = (aem && raw == 0) ? 0 : Bits(t.texa, 0, 8);
        return raw | (a << 24);
    }
    case kPsmCt16: case kPsmCt16S: return Expand16(raw, t.texa, true);
    case kPsmT8: case kPsmT8H: {
        return clut[raw & 0xFF];  // CLUT de 16 bits já foi expandida na carga
    }
    case kPsmT4: case kPsmT4HL: case kPsmT4HH: return clut[(t.csa * 16 + raw) & 0xFF];
    default: t_unsupported++; return 0;
    }
}

uint32_t Sample(const Tex& t, const uint32_t* clut, float u, float v)
{
    if (!t.bilinear) return Texel(t, clut, int(std::floor(u)), int(std::floor(v)));
    u -= 0.5f; v -= 0.5f;
    const float fu = std::floor(u), fv = std::floor(v);
    const int x0 = int(fu), y0 = int(fv);
    const float au = u - fu, av = v - fv;
    const uint32_t c00 = Texel(t, clut, x0, y0), c10 = Texel(t, clut, x0 + 1, y0), c01 = Texel(t, clut, x0, y0 + 1),
                   c11 = Texel(t, clut, x0 + 1, y0 + 1);
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        const float a = float((c00 >> sh) & 0xFF) * (1 - au) + float((c10 >> sh) & 0xFF) * au;
        const float b = float((c01 >> sh) & 0xFF) * (1 - au) + float((c11 >> sh) & 0xFF) * au;
        out |= uint32_t(std::lround(a * (1 - av) + b * av)) << sh;
    }
    return out;
}

// ---------------------------------------------------------------- pixel

struct Draw {
    bool tme, fge, abe, fst, iip, aa1;
    Tex tex;
    uint32_t fbp, fbw, fpsm, fbmsk;
    uint32_t zbp, zpsm;
    bool zmsk;
    int scx0, scx1, scy0, scy1;
    // TEST
    bool ate, date, datm, zte;
    uint32_t atst, aref, afail, ztst;
    uint32_t alphaA, alphaB, alphaC, alphaD, alphaFix;
    bool fba, colclamp, pabe;
    uint8_t fogR, fogG, fogB;
};

uint32_t ReadFrame(const Draw& d, int x, int y)
{
    const uint32_t raw = GsReadPixel(d.fpsm, d.fbp, d.fbw, uint32_t(x), uint32_t(y));
    if (d.fpsm == kPsmCt16 || d.fpsm == kPsmCt16S) return Expand16(raw, 0, false);
    if (d.fpsm == kPsmCt24) return raw | 0x80000000u;
    return raw;
}

void Pixel(const Draw& d, int x, int y, uint32_t z, int r, int gg, int b, int a, uint8_t f)
{
    t_tested++;
    if (!Mine(y)) return;
    if (x < d.scx0 || x > d.scx1 || y < d.scy0 || y > d.scy1) return;
    if (x < 0 || y < 0) return;
    bool writeFb = true, writeZ = !d.zmsk, writeA = true;
    // Teste de alfa.
    if (d.ate) {
        bool pass;
        switch (d.atst) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = uint32_t(a) < d.aref; break;
        case 3: pass = uint32_t(a) <= d.aref; break;
        case 4: pass = uint32_t(a) == d.aref; break;
        case 5: pass = uint32_t(a) >= d.aref; break;
        case 6: pass = uint32_t(a) > d.aref; break;
        default: pass = uint32_t(a) != d.aref; break;
        }
        if (!pass) {
            switch (d.afail) {
            case 0: return;
            case 1: writeZ = false; break;                     // FB_ONLY
            case 2: writeFb = false; break;                    // ZB_ONLY
            default: writeZ = false; writeA = false; break;    // RGB_ONLY
            }
        }
    }
    // Teste de alfa de destino.
    uint32_t dst = 0;
    bool dstRead = false;
    if (d.date && (d.fpsm == kPsmCt32 || d.fpsm == kPsmCt16 || d.fpsm == kPsmCt16S)) {
        const uint32_t raw = GsReadPixel(d.fpsm, d.fbp, d.fbw, uint32_t(x), uint32_t(y));
        const bool bit = d.fpsm == kPsmCt32 ? (raw >> 31) & 1 : (raw >> 15) & 1;
        if (bit != d.datm) return;
    }
    // Profundidade.
    if (d.zte) {
        if (d.ztst == 0) return;
        if (d.ztst >= 2) {
            uint32_t zmax = d.zpsm == kPsmZ32 ? 0xFFFFFFFFu : d.zpsm == kPsmZ24 ? 0xFFFFFFu : 0xFFFFu;
            const uint32_t zz = std::min(z, zmax);
            const uint32_t old = GsReadPixel(d.zpsm, d.zbp, d.fbw, uint32_t(x), uint32_t(y));
            if (d.ztst == 2 ? zz < old : zz <= old) return;
            z = zz;
        }
    }
    if (writeZ) {
        const uint32_t zmax = d.zpsm == kPsmZ32 ? 0xFFFFFFFFu : d.zpsm == kPsmZ24 ? 0xFFFFFFu : 0xFFFFu;
        GsWritePixel(d.zpsm, d.zbp, d.fbw, uint32_t(x), uint32_t(y), std::min(z, zmax));
    }
    if (!writeFb) return;
    // Neblina.
    if (d.fge) {
        r = (f * r + (255 - f) * d.fogR) >> 8;
        gg = (f * gg + (255 - f) * d.fogG) >> 8;
        b = (f * b + (255 - f) * d.fogB) >> 8;
    }
    // Blend.
    if (d.abe && (!d.pabe || (a & 0x80))) {
        dst = ReadFrame(d, x, y);
        dstRead = true;
        const int cd[3] = {int(dst & 0xFF), int((dst >> 8) & 0xFF), int((dst >> 16) & 0xFF)};
        const int ad = int(dst >> 24);
        const int cs[3] = {r, gg, b};
        const int cc = d.alphaC == 0 ? a : d.alphaC == 1 ? ad : int(d.alphaFix);
        int out[3];
        for (int i = 0; i < 3; i++) {
            const int A = d.alphaA == 0 ? cs[i] : d.alphaA == 1 ? cd[i] : 0;
            const int B = d.alphaB == 0 ? cs[i] : d.alphaB == 1 ? cd[i] : 0;
            const int D = d.alphaD == 0 ? cs[i] : d.alphaD == 1 ? cd[i] : 0;
            out[i] = (((A - B) * cc) >> 7) + D;
        }
        r = out[0]; gg = out[1]; b = out[2];
    }
    if (d.colclamp) {
        r = std::clamp(r, 0, 255); gg = std::clamp(gg, 0, 255); b = std::clamp(b, 0, 255);
    } else {
        r &= 0xFF; gg &= 0xFF; b &= 0xFF;
    }
    uint32_t outA = uint32_t(a) & 0xFF;
    if (d.fba) outA |= 0x80;
    uint32_t color = uint32_t(r) | (uint32_t(gg) << 8) | (uint32_t(b) << 16) | (outA << 24);
    if (!writeA) {
        if (!dstRead) dst = ReadFrame(d, x, y);
        color = (color & 0xFFFFFF) | (dst & 0xFF000000u);
    }
    uint32_t value;
    if (d.fpsm == kPsmCt16 || d.fpsm == kPsmCt16S) {
        value = ((color >> 3) & 0x1F) | (((color >> 11) & 0x1F) << 5) | (((color >> 19) & 0x1F) << 10) | ((color >> 31) << 15);
        const uint32_t m = ((d.fbmsk >> 3) & 0x1F) | (((d.fbmsk >> 11) & 0x1F) << 5) | (((d.fbmsk >> 19) & 0x1F) << 10) | ((d.fbmsk >> 31) << 15);
        if (m) value = (value & ~m) | (GsReadPixel(d.fpsm, d.fbp, d.fbw, uint32_t(x), uint32_t(y)) & m);
    } else {
        value = color;
        if (d.fpsm == kPsmCt24) value &= 0xFFFFFF;
        if (d.fbmsk) value = (value & ~d.fbmsk) | (GsReadPixel(d.fpsm, d.fbp, d.fbw, uint32_t(x), uint32_t(y)) & d.fbmsk);
    }
    if (d.fbmsk == 0xFFFFFFFFu) return;
    GsWritePixel(d.fpsm, d.fbp, d.fbw, uint32_t(x), uint32_t(y), value);
    t_written++;
}

// Cor final de um fragmento com a textura (TFX/TCC).
void Shade(const Draw& d, int x, int y, uint32_t z, float r, float gg, float b, float a, float s, float t, float q,
           float u, float v, float f)
{
    int R = int(r), G = int(gg), B = int(b), A = int(a);
    if (d.tme) {
        float tu, tv;
        if (d.fst) { tu = u; tv = v; }
        else {
            const float iq = q != 0.0f ? 1.0f / q : 0.0f;
            tu = s * iq * float(d.tex.tw);
            tv = t * iq * float(d.tex.th);
        }
        const uint32_t tc = Sample(d.tex, g_slotData[d.tex.clutSlot].data(), tu, tv);
        const int tr = int(tc & 0xFF), tg = int((tc >> 8) & 0xFF), tb = int((tc >> 16) & 0xFF), ta = int(tc >> 24);
        switch (d.tex.tfx) {
        case 0:  // MODULATE
            R = std::min(255, (tr * R) >> 7); G = std::min(255, (tg * G) >> 7); B = std::min(255, (tb * B) >> 7);
            A = d.tex.tcc ? std::min(255, (ta * A) >> 7) : A;
            break;
        case 1:  // DECAL
            R = tr; G = tg; B = tb; A = d.tex.tcc ? ta : A;
            break;
        case 2:  // HIGHLIGHT
            R = std::min(255, ((tr * R) >> 7) + A); G = std::min(255, ((tg * G) >> 7) + A);
            B = std::min(255, ((tb * B) >> 7) + A);
            A = d.tex.tcc ? std::min(255, ta + A) : A;
            break;
        default:  // HIGHLIGHT2
            R = std::min(255, ((tr * R) >> 7) + A); G = std::min(255, ((tg * G) >> 7) + A);
            B = std::min(255, ((tb * B) >> 7) + A);
            A = d.tex.tcc ? ta : A;
            break;
        }
    }
    Pixel(d, x, y, z, R, G, B, A, uint8_t(std::clamp(int(f), 0, 255)));
}

bool ShadowVram();
void IdentifyTexture(Tex& t);  // texturas HD

Draw MakeDraw(uint64_t attrs)
{
    Draw d{};
    d.iip = Bits(attrs, 3, 1);
    d.tme = Bits(attrs, 4, 1);
    d.fge = Bits(attrs, 5, 1);
    d.abe = Bits(attrs, 6, 1);
    d.fst = Bits(attrs, 8, 1);
    d.aa1 = Bits(attrs, 7, 1);
    const Context& c = g.ctx[Bits(attrs, 9, 1)];
    d.fbp = Bits(c.frame, 0, 9) * 32;
    d.fbw = Bits(c.frame, 16, 6);
    d.fpsm = Bits(c.frame, 24, 6);
    d.fbmsk = Bits(c.frame, 32, 32);
    d.zbp = Bits(c.zbuf, 0, 9) * 32;
    d.zpsm = Bits(c.zbuf, 24, 4) | 0x30;
    d.zmsk = Bits(c.zbuf, 32, 1);
    d.scx0 = int(Bits(c.scissor, 0, 11)); d.scx1 = int(Bits(c.scissor, 16, 11));
    d.scy0 = int(Bits(c.scissor, 32, 11)); d.scy1 = int(Bits(c.scissor, 48, 11));
    d.ate = Bits(c.test, 0, 1); d.atst = Bits(c.test, 1, 3); d.aref = Bits(c.test, 4, 8); d.afail = Bits(c.test, 12, 2);
    d.date = Bits(c.test, 14, 1); d.datm = Bits(c.test, 15, 1); d.zte = Bits(c.test, 16, 1); d.ztst = Bits(c.test, 17, 2);
    d.alphaA = Bits(c.alpha, 0, 2); d.alphaB = Bits(c.alpha, 2, 2); d.alphaC = Bits(c.alpha, 4, 2);
    d.alphaD = Bits(c.alpha, 6, 2); d.alphaFix = Bits(c.alpha, 32, 8);
    d.fba = Bits(c.fba, 0, 1);
    d.colclamp = Bits(g.colclamp, 0, 1);
    d.pabe = Bits(g.pabe, 0, 1);
    d.fogR = uint8_t(Bits(g.fogcol, 0, 8)); d.fogG = uint8_t(Bits(g.fogcol, 8, 8)); d.fogB = uint8_t(Bits(g.fogcol, 16, 8));
    if (!GsPsmKnown(d.fpsm) || d.fpsm >= kPsmT8) { g_stats.unsupported++; d.fbmsk = 0xFFFFFFFFu; }
    if (d.tme) {
        Tex& t = d.tex;
        t.tbp = Bits(c.tex0, 0, 14); t.tbw = Bits(c.tex0, 14, 6); t.psm = Bits(c.tex0, 20, 6);
        t.tw = 1u << std::min(Bits(c.tex0, 26, 4), 10u); t.th = 1u << std::min(Bits(c.tex0, 30, 4), 10u);
        t.tcc = Bits(c.tex0, 34, 1); t.tfx = Bits(c.tex0, 35, 2); t.cpsm = Bits(c.tex0, 51, 4); t.csa = Bits(c.tex0, 56, 5);
        t.wms = Bits(c.clamp, 0, 2); t.wmt = Bits(c.clamp, 2, 2);
        t.minu = Bits(c.clamp, 4, 10); t.maxu = Bits(c.clamp, 14, 10); t.minv = Bits(c.clamp, 24, 10); t.maxv = Bits(c.clamp, 34, 10);
        t.texa = g.texa;
        t.bilinear = Bits(c.tex1, 5, 1);
        t.clutSlot = g_curSlot;
        if (!GsPsmKnown(t.psm)) { g_stats.unsupported++; d.tme = false; }
        else if (ShadowVram()) IdentifyTexture(t);
    }
    return d;
}

// ---------------------------------------------------------------- primitivas

void DrawSprite(const Draw& d, const Vertex& a, const Vertex& b)
{
    const float x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x);
    const float y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
    const int ix0 = std::max(int(std::ceil(x0)), d.scx0), ix1 = std::min(int(std::ceil(x1)) - 1, d.scx1);
    const int iy0 = std::max(int(std::ceil(y0)), d.scy0), iy1 = std::min(int(std::ceil(y1)) - 1, d.scy1);
    if (ix0 > ix1 || iy0 > iy1) return;
    const Vertex& l = a.x <= b.x ? a : b;  const Vertex& r = a.x <= b.x ? b : a;
    const Vertex& tp = a.y <= b.y ? a : b; const Vertex& bt = a.y <= b.y ? b : a;
    const float dx = r.x - l.x, dy = bt.y - tp.y;
    for (int y = iy0; y <= iy1; y++) {
        if (!Mine(y)) continue;
        const float ty = dy > 0 ? (float(y) - tp.y) / dy : 0;
        const float tv = d.fst ? tp.v + (bt.v - tp.v) * ty : tp.t + (bt.t - tp.t) * ty;
        for (int x = ix0; x <= ix1; x++) {
            const float tx = dx > 0 ? (float(x) - l.x) / dx : 0;
            const float tu = d.fst ? l.u + (r.u - l.u) * tx : l.s + (r.s - l.s) * tx;
            // O sprite usa a cor, Z, Q e neblina do segundo vértice.
            Shade(d, x, y, b.z, b.r, b.g, b.b, b.a, d.fst ? 0 : tu, d.fst ? 0 : tv, b.q, d.fst ? tu : 0, d.fst ? tv : 0, b.f);
        }
    }
}

// Profundidade exata do pixel (truncada). As posições são ponto fixo 12.4, então em double as arestas e a soma
// não arredondam (Z de até 24 bits): o mesmo plano dá o mesmo Z em qualquer ordem de vértices. O jogo desenha
// as sombras por cima do chão com o teste de igualdade; com pesos em float o Z oscilava e elas saíam furadas.
uint32_t TriangleZ(const Vertex& v0, const Vertex& v1, const Vertex& v2, int x, int y)
{
    const double x0 = v0.x, y0 = v0.y, x1 = v1.x, y1 = v1.y, x2 = v2.x, y2 = v2.y, px = x, py = y;
    double area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    double e0 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
    double e1 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
    if (area < 0) { area = -area; e0 = -e0; e1 = -e1; }
    const double n = e0 * double(v0.z) + e1 * double(v1.z) + (area - e0 - e1) * double(v2.z);
    double q = std::floor(n / area);
    const double r = n - q * area;  // corrige a divisão se ela arredondou para o inteiro vizinho
    if (r < 0) q -= 1;
    else if (r >= area) q += 1;
    return uint32_t(std::clamp(q, 0.0, 4294967295.0));
}

void DrawTriangle(const Draw& d, const Vertex& v0, const Vertex& v1, const Vertex& v2)
{
    const float area = (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
    if (area == 0.0f) return;
    const float minx = std::min({v0.x, v1.x, v2.x}), maxx = std::max({v0.x, v1.x, v2.x});
    const float miny = std::min({v0.y, v1.y, v2.y}), maxy = std::max({v0.y, v1.y, v2.y});
    const int ix0 = std::max(int(std::ceil(minx)), d.scx0), ix1 = std::min(int(std::floor(maxx)), d.scx1);
    const int iy0 = std::max(int(std::ceil(miny)), d.scy0), iy1 = std::min(int(std::floor(maxy)), d.scy1);
    if (ix0 > ix1 || iy0 > iy1) return;
    const float inv = 1.0f / area;
    // Arestas com o critério superior-esquerdo (no sentido da área).
    auto edge = [&](const Vertex& a, const Vertex& b, float px, float py) {
        return ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) * (area > 0 ? 1.0f : -1.0f);
    };
    auto topLeft = [&](const Vertex& a, const Vertex& b) {
        float ex = b.x - a.x, ey = b.y - a.y;
        if (area < 0) { ex = -ex; ey = -ey; }
        return (ey == 0 && ex > 0) || ey < 0;  // área > 0 é sentido horário na tela: em cima vai para a direita, à esquerda sobe
    };
    const bool tl0 = topLeft(v1, v2), tl1 = topLeft(v2, v0), tl2 = topLeft(v0, v1);
    const Vertex& flat = v2;  // sem IIP, a cor é a do último vértice
    // Cada aresta é linear em x numa linha: E(x) = ex*x + ey. O intervalo onde as três são >= 0 é
    // calculado direto, com um pixel de folga de cada lado; o teste exato por pixel continua valendo.
    const float sign = area > 0 ? 1.0f : -1.0f;
    const Vertex* ea[3] = {&v1, &v2, &v0};
    const Vertex* eb[3] = {&v2, &v0, &v1};
    for (int y = iy0; y <= iy1; y++) {
        if (!Mine(y)) continue;
        float lo = float(ix0), hi = float(ix1);
        bool empty = false;
        for (int k = 0; k < 3 && !empty; k++) {
            const Vertex& A = *ea[k];
            const Vertex& B = *eb[k];
            const float slope = -(B.y - A.y) * sign;                     // dE/dx
            const float at = ((B.x - A.x) * (float(y) - A.y) + (B.y - A.y) * A.x) * sign;  // E(0)
            if (slope > 0) lo = std::max(lo, -at / slope);
            else if (slope < 0) hi = std::min(hi, -at / slope);
            else if (at < 0) empty = true;
        }
        if (empty || lo > hi + 1.0f) continue;
        const int xs = std::max(ix0, int(std::floor(lo)) - 1);
        const int xe = std::min(ix1, int(std::ceil(hi)) + 1);
        for (int x = xs; x <= xe; x++) {
            const float px = float(x), py = float(y);
            const float w0 = edge(v1, v2, px, py), w1 = edge(v2, v0, px, py), w2 = edge(v0, v1, px, py);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !tl0) || (w1 == 0 && !tl1) || (w2 == 0 && !tl2)) continue;
            const float a = std::fabs(area);
            const float b0 = w0 / a, b1 = w1 / a;
            // A partir de v2: valor igual nos três vértices sai exato. Com p0*b0 + p1*b1 + p2*b2 um alfa 128 virava
            // 127 em alguns pixels, e a sombra (que só pinta onde o alfa de destino tem o bit 7) saía hachurada.
            auto lerp = [&](float p0, float p1, float p2) { return p2 + ((p0 - p2) * b0 + (p1 - p2) * b1); };
            float r, gg, bb, aa;
            if (d.iip) {
                r = lerp(v0.r, v1.r, v2.r); gg = lerp(v0.g, v1.g, v2.g); bb = lerp(v0.b, v1.b, v2.b); aa = lerp(v0.a, v1.a, v2.a);
            } else {
                r = flat.r; gg = flat.g; bb = flat.b; aa = flat.a;
            }
            Shade(d, x, y, TriangleZ(v0, v1, v2, x, y), r, gg, bb, aa, lerp(v0.s, v1.s, v2.s), lerp(v0.t, v1.t, v2.t),
                  lerp(v0.q, v1.q, v2.q), lerp(v0.u, v1.u, v2.u), lerp(v0.v, v1.v, v2.v), lerp(v0.f, v1.f, v2.f));
        }
    }
    (void)inv;
}

void DrawLine(const Draw& d, const Vertex& a, const Vertex& b)
{
    const float dx = b.x - a.x, dy = b.y - a.y;
    const int steps = int(std::ceil(std::max(std::fabs(dx), std::fabs(dy))));
    for (int i = 0; i < steps; i++) {  // o último pixel fica de fora
        const float t = steps ? float(i) / float(steps) : 0;
        auto L = [&](float p, float q) { return p + (q - p) * t; };
        const Vertex& c = d.iip ? a : b;
        Shade(d, int(std::lround(L(a.x, b.x))), int(std::lround(L(a.y, b.y))), uint32_t(L(float(a.z), float(b.z))),
              d.iip ? L(a.r, b.r) : c.r, d.iip ? L(a.g, b.g) : c.g, d.iip ? L(a.b, b.b) : c.b, d.iip ? L(a.a, b.a) : c.a,
              L(a.s, b.s), L(a.t, b.t), L(a.q, b.q), L(a.u, b.u), L(a.v, b.v), L(a.f, b.f));
    }
}

// ---------------------------------------------------------------- fila e threads

// O estado de desenho fica à parte, uma vez por mudança: com milhares de primitivas por estado, copiá-lo em cada uma
// custava mais que todo o resto da fila.
std::vector<Draw> g_draws;
struct Command {
    uint32_t draw;  // em g_draws; mesmo índice = mesmo estado
    uint32_t type;
    Vertex v[3];
    int box[4];  // x0 y0 x1 y1 (inclusivo) já cortado pelo scissor: para as listas por ladrilho da GPU
    const Draw& State() const { return g_draws[draw]; }
};

std::vector<Command> g_commands;
constexpr size_t kMaxCommands = 65536;
constexpr size_t kGpuChunk = 3000;  // primitivas por envio antecipado à GPU

enum class OpKind : uint8_t { Draw, Upload, Copy, Clut, ClutCheck };  // ClutCheck: só no verify, confere uma paleta reaproveitada
struct Op {
    OpKind kind;
    bool open = false;          // lote de desenho ainda recebendo primitivas
    uint32_t first = 0, count = 0;  // Draw: primitivas; Upload: bytes em g_payload
    uint64_t area = 0;          // Draw: soma das caixas (para decidir as threads)
    uint64_t bitbltbuf = 0, trxpos = 0, trxreg = 0;  // Upload/Copy
    uint32_t dst = 0, src = 0;  // Clut: vagas
    uint64_t tex0 = 0, texclut = 0;
    bool snapshot = false;      // Draw: algum desenho do lote lê o que ele mesmo escreve
    uint32_t snapLo = 0, snapHi = 0;  // blocos que esses desenhos leem
    uint32_t readFirst = 0, readCount = 0;  // Draw: em g_drawnReads, blocos desenhados pelo GS que o lote lê como textura
};
std::vector<Op> g_ops;
std::vector<uint8_t> g_payload;
std::vector<uint16_t> g_drawnReads;
constexpr size_t kMaxPayload = 32u << 20;
uint64_t g_uploadRemaining = 0;  // bytes que o envio atual ainda espera

// Blocos da VRAM (256 bytes, 16.384 no total) que os desenhos na fila escrevem, com o arranjo de
// quem escreve (base, largura e formato). Uma geração por esvaziamento evita limpar o mapa.
constexpr uint32_t kBlocks = 16384;
uint32_t g_blockGen[kBlocks];
uint32_t g_blockReadGen[kBlocks];  // blocos lidos como textura pelo lote aberto
uint32_t g_blockLayout[kBlocks];
uint32_t g_generation = 1;

struct Rect { int x0, y0, x1, y1; };  // inclusivo

// Reaproveitamento de paletas: o jogo recarrega a CLUT a cada troca de textura (milhares por quadro), quase
// sempre com cores que já estão numa vaga. Cada carga tem um id de conteúdo (de onde veio e quando), válido
// enquanto nada escreve nos blocos de origem; a vaga é descrita pelos ids dos seus 16 bancos de 16 cores.
constexpr uint32_t kClutSlots = 4096, kClutReset = 2048;
using ClutState = std::array<uint64_t, 16>;
struct ClutHash {
    size_t operator()(const ClutState& s) const
    {
        uint64_t h = 1469598103934665603ull;
        for (uint64_t v : s) h = (h ^ v) * 1099511628211ull;
        return size_t(h ^ (h >> 32));
    }
};
struct ClutSource { uint64_t clock = 0; };
uint64_t g_clutClock = 1;            // sobe a cada conteúdo novo; serve de id
uint64_t g_clutAllWritten = 0;       // a VRAM inteira pode ter mudado até aqui
bool g_blockDrawn[kBlocks];          // a última escrita foi de um desenho (não de um envio)
uint64_t g_blockWritten[kBlocks];    // relógio da última escrita em cada bloco
std::unordered_map<uint64_t, ClutSource> g_clutSources;
std::unordered_map<ClutState, uint32_t, ClutHash> g_clutStates;
ClutState g_clutState{};             // conteúdo da vaga atual

void ClutVramChanged() { g_clutAllWritten = g_clutClock; }

// Dimensões do bloco (em pixels) e o bloco de um pixel para cada formato.
void BlockDims(uint32_t psm, int* w, int* h)
{
    switch (psm) {
    case kPsmCt16: case kPsmCt16S: case kPsmZ16: case kPsmZ16S: *w = 16; *h = 8; return;
    case kPsmT8: *w = 16; *h = 16; return;
    case kPsmT4: *w = 32; *h = 16; return;
    default: *w = 8; *h = 8; return;  // 32 bits, 24 bits e os de 8/4 bits na parte alta da palavra
    }
}

inline uint32_t BlockOf(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    return GsBlockOf(psm, bp, bw, x, y);
}

// Blocos de um retângulo (com repetição quando a área dá a volta: inofensivo para os mapas).
void CollectBlocks(uint32_t psm, uint32_t bp, uint32_t bw, const Rect& r, std::vector<uint16_t>& out)
{
    static uint16_t buffer[4096];
    const size_t n = GsCollectBlocks(psm, bp, bw, r.x0, r.y0, r.x1, r.y1, buffer, 4096);
    if (n <= 4096) {
        out.assign(buffer, buffer + n);
    } else {  // retângulo enorme (raro): direto no vetor
        out.resize(n);
        GsCollectBlocks(psm, bp, bw, r.x0, r.y0, r.x1, r.y1, out.data(), n);
    }
    g_stats.blocksVisited += n;
}

template <typename F>
bool AnyBlock(uint32_t psm, uint32_t bp, uint32_t bw, const Rect& r, F f)
{
    int bwPx, bhPx;
    BlockDims(psm, &bwPx, &bhPx);
    for (int y = r.y0 & ~(bhPx - 1); y <= r.y1; y += bhPx)
        for (int x = r.x0 & ~(bwPx - 1); x <= r.x1; x += bwPx)
            if (f(BlockOf(psm, bp, bw, uint32_t(x), uint32_t(y)) & (kBlocks - 1))) return true;
    return false;
}

// Resolução interna (GsVkScaleX/Y; 1 na CPU).
int g_scaleX = 1, g_scaleY = 1;

uint32_t LayoutId(uint32_t bp, uint32_t bw, uint32_t psm) { return (bp ^ (bw << 14) ^ (psm << 20)) + 1; }

// Ler esta área conflita com um desenho pendente?
bool ReadHazard(uint32_t psm, uint32_t bp, uint32_t bw, const Rect& r)
{
    return AnyBlock(psm, bp, bw, r, [](uint32_t b) { return g_blockGen[b] == g_generation; });
}

// O retângulo de texels que a primitiva pode ler: o dos vértices, ou a textura inteira quando ela
// se repete ou a coordenada sai dela. UV (FST) é exato: o último texel lido é o anterior à borda (no
// bilinear o vizinho de fora entra com peso zero); com STQ a perspectiva pede uma folga de um texel.
Rect TextureRect(const Draw& d, const Vertex* v, int n)
{
    const Tex& t = d.tex;
    const Rect whole{0, 0, int(t.tw) - 1, int(t.th) - 1};
    float vmin = 1e30f, vmax = -1e30f, umin = 1e30f, umax = -1e30f;
    for (int i = 0; i < n; i++) {
        float uu, vv;
        if (d.fst) { uu = v[i].u; vv = v[i].v; }
        else if (v[i].q > 0) { uu = v[i].s / v[i].q * float(t.tw); vv = v[i].t / v[i].q * float(t.th); }
        else return whole;
        umin = std::min(umin, uu); umax = std::max(umax, uu);
        vmin = std::min(vmin, vv); vmax = std::max(vmax, vv);
    }
    const bool outside = umin < -1 || umax > float(t.tw) + 1 || vmin < -1 || vmax > float(t.th) + 1;
    if (outside && (t.wms == 0 || t.wmt == 0 || t.wms == 3 || t.wmt == 3)) return whole;
    const int m = d.fst && (n == 2 || g_scaleX * g_scaleY == 1) ? 0 : 1;  // nas subposições o vizinho pesa
    Rect r;
    r.x0 = std::clamp(int(std::floor(umin)) - m, 0, int(t.tw) - 1);
    r.x1 = std::clamp(int(std::ceil(umax)) - 1 + m, 0, int(t.tw) - 1);
    r.y0 = std::clamp(int(std::floor(vmin)) - m, 0, int(t.th) - 1);
    r.y1 = std::clamp(int(std::ceil(vmax)) - 1 + m, 0, int(t.th) - 1);
    if (t.wms == 2) { r.x0 = std::min(r.x0, int(t.minu)); r.x1 = std::max(r.x1, int(t.maxu)); }
    if (t.wmt == 2) { r.y0 = std::min(r.y0, int(t.minv)); r.y1 = std::max(r.y1, int(t.maxv)); }
    r.x1 = std::max(r.x1, r.x0);
    r.y1 = std::max(r.y1, r.y0);
    return r;
}

void RunCommands(uint32_t first, uint32_t count, int band, int bands)
{
    t_band = band;
    t_bands = bands;
    for (uint32_t i = first; i < first + count; i++) {
        const Command& c = g_commands[i];
        switch (c.type) {
        case 0:
            Shade(c.State(), int(std::lround(c.v[0].x)), int(std::lround(c.v[0].y)), c.v[0].z, c.v[0].r, c.v[0].g, c.v[0].b,
                  c.v[0].a, c.v[0].s, c.v[0].t, c.v[0].q, c.v[0].u, c.v[0].v, c.v[0].f);
            break;
        case 1: case 2: DrawLine(c.State(), c.v[0], c.v[1]); break;
        case 6: DrawSprite(c.State(), c.v[0], c.v[1]); break;
        default: DrawTriangle(c.State(), c.v[0], c.v[1], c.v[2]); break;
        }
    }
    g_tested += t_tested;
    g_written += t_written;
    g_unsupportedDraw += t_unsupported;
    t_tested = t_written = t_unsupported = 0;
    t_bands = 1;
}

struct Workers {
    std::vector<std::thread> threads;
    std::mutex m;
    std::condition_variable start, done;
    uint64_t generation = 0;
    int remaining = 0;
    int bands = 1;
    uint32_t first = 0, count = 0;

    void Init()
    {
        int n = int(std::thread::hardware_concurrency()) / 2;
        if (const char* v = std::getenv("SLY_GS_THREADS")) n = std::atoi(v);
        bands = std::clamp(n, 1, 16);
        for (int i = 1; i < bands; i++) threads.emplace_back([this, i] { Loop(i); });
    }
    void Loop(int band)
    {
        _mm_setcsr(_mm_getcsr() | kFtzDaz);
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> l(m);
                start.wait(l, [&] { return generation != seen; });
                seen = generation;
            }
            RunCommands(first, count, band, bands);
            std::lock_guard<std::mutex> l(m);
            if (--remaining == 0) done.notify_one();
        }
    }
    void Run(uint32_t f, uint32_t c)
    {
        if (bands == 1) { RunCommands(f, c, 0, 1); return; }
        {
            std::lock_guard<std::mutex> l(m);
            first = f;
            count = c;
            remaining = bands - 1;
            generation++;
        }
        start.notify_all();
        RunCommands(f, c, 0, bands);
        std::unique_lock<std::mutex> l(m);
        done.wait(l, [&] { return remaining == 0; });
    }
};
Workers* g_workers = nullptr;

void ExecUpload(const Op& op);
void ExecCopy(const Op& op);

uint64_t g_verifyRuns = 0, g_verifyBad = 0;
uint64_t g_clutChecks = 0, g_clutBad = 0;
void CheckClut(const Op& op)  // a vaga reaproveitada (dst) é igual à carga feita agora?
{
    ExecClut(kClutSlots, op.src, op.tex0, op.texclut);
    g_clutChecks++;
    if (g_slots[kClutSlots] != g_slots[op.dst] && ++g_clutBad <= 20)
        std::fprintf(stderr, "[verify] paleta reaproveitada errada: tex0 %016llX vaga %u\n", (unsigned long long)op.tex0, op.dst);
    if ((g_clutChecks & 0x3FFFF) == 0)
        std::fprintf(stderr, "[verify] paletas conferidas %llu, erradas %llu, execuções %llu\n", (unsigned long long)g_clutChecks,
                     (unsigned long long)g_clutBad, (unsigned long long)g_verifyRuns);
}

// Executa a lista inteira na CPU, em ordem.
void ExecuteCpu()
{
    // Sem denormais, como o PS2 (e a GPU): FTZ/DAZ nesta thread enquanto desenha, depois volta.
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | kFtzDaz);
    struct Restore { unsigned v; ~Restore() { _mm_setcsr(v); } } restore{csr};
    if (!g_workers) { g_workers = new Workers; g_workers->Init(); }
    if (g_slots.size() < kClutSlots + 1) g_slots.resize(kClutSlots + 1);  // a última é de CheckClut
    g_slotData = g_slots.data();
    for (const Op& op : g_ops) {
        switch (op.kind) {
        case OpKind::Draw:
            if (op.count == 0) break;
            if (op.snapshot) g_snapshot.assign(g_gsVram, g_gsVram + (1u << 20));
            // Poucos pixels: acordar as threads custa mais que desenhar aqui mesmo.
            if (op.area <= 4096) RunCommands(op.first, op.count, 0, 1);
            else g_workers->Run(op.first, op.count);
            g_stats.flushes++;
            break;
        case OpKind::Upload: ExecUpload(op); break;
        case OpKind::Copy: ExecCopy(op); break;
        case OpKind::Clut: ExecClut(op.dst, op.src, op.tex0, op.texclut); break;
        case OpKind::ClutCheck: CheckClut(op); break;
        }
    }
}

void ExecuteGpu(uint32_t* vramOut, bool compactSlots = true);
uint32_t TransferBits(uint32_t psm);
bool ShadowVram();  // texturas HD: a CPU guarda uma cópia dos envios e das paletas

// Modo do GS (SLY_GS): vulkan (padrão; sem GPU cai na CPU), cpu, ou verify (os dois, comparando a VRAM;
// SLY_GS_VERIFY_DIAG=1 acha a primitiva que diverge, SLY_GS_VERIFY_STRICT=1 encerra com erro).
enum class Backend { Cpu, Vulkan, Verify };
Backend g_backend = Backend::Cpu;
std::vector<uint32_t> g_gpuVram;

void CompareVram()
{
    uint32_t bad = 0, first = 0;
    for (uint32_t i = 0; i < (1u << 20); i++)
        if (g_gpuVram[i] != g_gsVram[i]) { if (!bad) first = i; bad++; }
    g_verifyRuns++;
    if (!bad) return;
    g_verifyBad++;
    static const bool strict = std::getenv("SLY_GS_VERIFY_STRICT") != nullptr;
    if (g_verifyBad <= 20 || (g_verifyBad & (g_verifyBad - 1)) == 0)
        std::fprintf(stderr, "[verify] execução %llu: %u palavras diferentes (primeira 0x%05X: cpu %08X gpu %08X, bloco %u)\n",
                     (unsigned long long)g_verifyRuns, bad, first, g_gsVram[first], g_gpuVram[first], first / 64);
    if (strict) { std::fprintf(stderr, "[verify] divergência com SLY_GS_VERIFY_STRICT: encerrando\n"); PortExit(3); }
    GsVkWriteVram(g_gsVram);  // volta a GPU ao estado da CPU para não acumular
}

// Diagnóstico de uma execução divergente: refaz a lista uma operação (e uma primitiva) por vez nos dois
// lados, a partir do estado anterior, e mostra a primeira que diverge.
void DescribeDraw(const Command& c)
{
    const Draw& d = c.State();
    std::fprintf(stderr, "  prim %u box %d,%d-%d,%d | fbp %X fbw %u fpsm %02X fbmsk %08X zbp %X zpsm %02X zmsk %d zte %d ztst %u\n"
                         "  tme %d fst %d iip %d abe %d (%u%u%u%u fix %u) pabe %d fge %d ate %d atst %u aref %u afail %u date %d fba %d colclamp %d\n",
                 c.type, c.box[0], c.box[1], c.box[2], c.box[3], d.fbp, d.fbw, d.fpsm, d.fbmsk, d.zbp, d.zpsm, d.zmsk, d.zte,
                 d.ztst, d.tme, d.fst, d.iip, d.abe, d.alphaA, d.alphaB, d.alphaC, d.alphaD, d.alphaFix, d.pabe, d.fge, d.ate,
                 d.atst, d.aref, d.afail, d.date, d.fba, d.colclamp);
    if (d.tme)
        std::fprintf(stderr, "  tex tbp %X tbw %u psm %02X %ux%u tfx %u tcc %u wrap %u/%u bilinear %d slot %u\n", d.tex.tbp,
                     d.tex.tbw, d.tex.psm, d.tex.tw, d.tex.th, d.tex.tfx, d.tex.tcc, d.tex.wms, d.tex.wmt, d.tex.bilinear,
                     d.tex.clutSlot);
    for (int i = 0; i < 3; i++) {
        const Vertex& v = c.v[i];
        std::fprintf(stderr, "  v%d xy %.4f,%.4f z %u rgba %u,%u,%u,%u stq %g,%g,%g uv %.4f,%.4f f %u\n", i, v.x, v.y, v.z,
                     v.r, v.g, v.b, v.a, v.s, v.t, v.q, v.u, v.v, v.f);
    }
}

uint32_t CountDiff(uint32_t* first)
{
    uint32_t bad = 0;
    for (uint32_t w = 0; w < (1u << 20); w++)
        if (g_gpuVram[w] != g_gsVram[w]) { if (!bad) *first = w; bad++; }
    return bad;
}

// Roda `ops` nos dois lados a partir do estado atual da CPU (a GPU recebe a mesma VRAM e a vaga 0).
uint32_t RunBoth(const std::vector<Op>& ops, uint32_t* first)
{
    GsVkWriteVram(g_gsVram);
    GsVkWriteClut(0, g_slots[0].data());
    g_ops = ops;
    ExecuteGpu(g_gpuVram.data(), false);
    ExecuteCpu();
    return CountDiff(first);
}

void DiagnoseDivergence(const std::vector<uint32_t>& vramBefore, const std::array<uint32_t, 256>& slot0)
{
    const std::vector<Op> all = g_ops;
    std::vector<uint32_t> state(vramBefore);
    std::memcpy(g_gsVram, state.data(), 4u << 20);
    g_slots[0] = slot0;
    std::vector<std::array<uint32_t, 256>> slots;
    for (size_t i = 0; i < all.size(); i++) {
        slots = g_slots;
        uint32_t first = 0;
        const uint32_t bad = RunBoth({all[i]}, &first);
        if (!bad) { state.assign(g_gsVram, g_gsVram + (1u << 20)); continue; }
        const Op& op = all[i];
        std::fprintf(stderr, "[verify] op %zu/%zu (tipo %d, %u prims, snapshot %d): %u palavras, primeira 0x%05X cpu %08X gpu %08X\n",
                     i, all.size(), int(op.kind), op.kind == OpKind::Draw ? op.count : 0, op.snapshot, bad, first,
                     g_gsVram[first], g_gpuVram[first]);
        if (op.kind == OpKind::Draw) {
            // Menor prefixo do lote que já diverge.
            for (uint32_t k = 1; k <= op.count; k++) {
                std::memcpy(g_gsVram, state.data(), 4u << 20);
                g_slots = slots;
                Op part = op;
                part.count = k;
                part.area = 0;
                if (RunBoth({part}, &first)) {
                    std::fprintf(stderr, "[verify] diverge ao incluir a prim %u do lote (0x%05X cpu %08X gpu %08X):\n", k - 1, first,
                                 g_gsVram[first], g_gpuVram[first]);
                    DescribeDraw(g_commands[op.first + k - 1]);
                    const Command& c = g_commands[op.first + k - 1];
                    // Pixel do quadro da primeira diferença e as primitivas do prefixo que o cobrem.
                    for (uint32_t yy = 0; yy < 1024; yy++)
                        for (uint32_t xx = 0; xx < c.State().fbw * 64u; xx++)
                            if (GsAddr32(c.State().fbp, c.State().fbw, xx, yy) == first || GsAddr32Z(c.State().zbp, c.State().fbw, xx, yy) == first) {
                                std::fprintf(stderr, "  pixel %u,%u (%s); prims que cobrem:", xx, yy,
                                             GsAddr32(c.State().fbp, c.State().fbw, xx, yy) == first ? "cor" : "z");
                                for (uint32_t j = 0; j < k; j++) {
                                    const Command& o = g_commands[op.first + j];
                                    if (int(xx) >= o.box[0] && int(xx) <= o.box[2] && int(yy) >= o.box[1] && int(yy) <= o.box[3])
                                        std::fprintf(stderr, " %u(t%u fbp %X)", j, o.type, o.State().fbp);
                                }
                                std::fprintf(stderr, "\n");
                                yy = 1024;
                                break;
                            }
                    for (uint32_t j = 0; j + 1 < k; j++) {
                        const Command& o = g_commands[op.first + j];
                        if (o.box[0] <= c.box[2] && c.box[0] <= o.box[2] && o.box[1] <= c.box[3] && c.box[1] <= o.box[3]) {
                            std::fprintf(stderr, "  sobrepõe a prim %u:\n", j);
                            DescribeDraw(o);
                            break;
                        }
                    }
                    break;
                }
            }
        }
        g_ops = all;
        return;
    }
    std::fprintf(stderr, "[verify] op por op não diverge\n");
    g_ops = all;
}

// SLY_GS_CLUT_REUSE=0 carrega toda paleta de novo. Fora também na CPU e no diagnóstico (refaz as listas).
bool ClutReuse()
{
    static const bool off = [] { const char* v = std::getenv("SLY_GS_CLUT_REUSE"); return (v && v[0] == '0') || std::getenv("SLY_GS_VERIFY_DIAG"); }();
    return !off && g_backend != Backend::Cpu;
}

void Execute()
{
    if (g_ops.empty()) return;
    const auto t0 = std::chrono::steady_clock::now();
    // As vagas de paleta ficam de um envio para o outro; quando enchem, a atual vira a 0 e o resto se perde.
    const bool resetSlots = !ClutReuse() || g_slotCount >= kClutReset;
    if (g_backend == Backend::Cpu) {
        ExecuteCpu();
    } else if (g_backend == Backend::Vulkan) {
        if (GsTexturesActive()) GsTexturesPump();
        ExecuteGpu(nullptr, resetSlots);  // sem esperar: a VRAM só volta para a CPU em GsRasterFlush
    } else {
        static const bool diag = std::getenv("SLY_GS_VERIFY_DIAG") != nullptr;
        static int diagnosed = 0;
        static std::vector<uint32_t> before;
        static std::array<uint32_t, 256> slot0;
        if (diag && diagnosed < 8) { before.assign(g_gsVram, g_gsVram + (1u << 20)); slot0 = g_slots[0]; }
        g_gpuVram.resize(1u << 20);
        ExecuteGpu(g_gpuVram.data(), resetSlots);
        ExecuteCpu();
        const uint64_t badBefore = g_verifyBad;
        CompareVram();
        if (diag && diagnosed < 8 && g_verifyBad != badBefore) {
            diagnosed++;
            DiagnoseDivergence(before, slot0);
            GsVkWriteVram(g_gsVram);
        }
    }
    g_stats.flushSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    g_ops.clear();
    g_commands.clear();
    g_draws.clear();
    g_payload.clear();
    g_drawnReads.clear();
    if (resetSlots) {
        if (g_backend != Backend::Vulkan || ShadowVram()) g_slots[0] = g_slots[g_curSlot];  // só no Vulkan a GPU guarda as vagas
        g_curSlot = 0;
        g_slotCount = 1;
        g_clutStates.clear();
        g_clutStates[g_clutState] = 0;
    }
    g_stateSerial++;
    if (++g_generation == 0) { std::memset(g_blockGen, 0, sizeof g_blockGen); std::memset(g_blockReadGen, 0, sizeof g_blockReadGen); g_generation = 1; }
}

// ---------------------------------------------------------------- tradução para a GPU

namespace gpu {
using uint = uint32_t;
#include "shaders/gs_layout.glsl"
#include "shaders/gs_fill.glsl"
}

uint32_t FloatBits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// Letras, números e ícones da interface: o jogo os desenha com AA1 e coordenada UV (font.cpp), e quase só eles. A imagem
// original é minúscula; na resolução interna alta o shader a amplia com contorno liso.
bool IsGlyph(const Draw& d)
{
    return d.aa1 && d.tme && d.fst && d.abe && d.tex.bilinear && !d.tex.rendered && g_scaleX * g_scaleY > 1;
}

// Estado das linhas suaves (AA1, com mistura): o contorno dos personagens e objetos e os traços do Binocucom.
bool IsSoftLine(const Draw& d) { return d.aa1 && d.abe && !d.tme && d.alphaC == 0; }

void PutParam(std::vector<uint32_t>& a, const Draw& d)
{
    using namespace gpu;
    uint32_t p[kParamWords] = {};
    // O scissor não vai: a caixa de cada primitiva já vem cortada por ele.
    auto set = [&](uint32_t field, uint32_t v) {
        const uint32_t bits = field & 0xFF;
        p[field >> 16] |= (bits == 32 ? v : v & ((1u << bits) - 1)) << ((field >> 8) & 0xFF);
    };
    set(kFlags, (d.tme ? kFlagTme : 0) | (d.fge ? kFlagFge : 0) | (d.abe ? kFlagAbe : 0) | (d.fst ? kFlagFst : 0) |
                (d.iip ? kFlagIip : 0) | (d.zmsk ? kFlagZmsk : 0) | (d.ate ? kFlagAte : 0) | (d.date ? kFlagDate : 0) |
                (d.datm ? kFlagDatm : 0) | (d.zte ? kFlagZte : 0) | (d.fba ? kFlagFba : 0) |
                (d.colclamp ? kFlagColclamp : 0) | (d.pabe ? kFlagPabe : 0) | (d.tex.bilinear ? kFlagBilinear : 0) |
                (d.tex.tcc ? kFlagTcc : 0) | (d.tex.feedback ? kFlagFeedback : 0) | (d.tex.rendered ? kFlagRendered : 0));
    set(kFbp, d.fbp); set(kFbw, d.fbw); set(kFpsm, d.fpsm); set(kFbmsk, d.fbmsk);
    set(kZbp, d.zbp); set(kZbw, d.fbw); set(kZpsm, d.zpsm);
    set(kAtst, d.atst); set(kAref, d.aref); set(kAfail, d.afail); set(kZtst, d.ztst);
    set(kAlphaA, d.alphaA); set(kAlphaB, d.alphaB); set(kAlphaC, d.alphaC); set(kAlphaD, d.alphaD); set(kAlphaFix, d.alphaFix);
    set(kFogR, d.fogR); set(kFogG, d.fogG); set(kFogB, d.fogB);
    set(kGlyph, IsGlyph(d));
    set(kLineAa, IsSoftLine(d));
    if (d.tme) {
        const Tex& t = d.tex;
        set(kTbp, t.tbp); set(kTbw, t.tbw); set(kTpsm, t.psm); set(kTw, uint32_t(std::countr_zero(t.tw))); set(kTh, uint32_t(std::countr_zero(t.th))); set(kTfx, t.tfx);
        set(kCsa, t.csa); set(kWms, t.wms); set(kWmt, t.wmt);
        set(kMinU, t.minu); set(kMaxU, t.maxu); set(kMinV, t.minv); set(kMaxV, t.maxv);
        set(kTexa0, uint32_t(t.texa) & 0xFF); set(kTexaAem, uint32_t(t.texa >> 15) & 1); set(kTexa1, uint32_t(t.texa >> 32) & 0xFF); set(kClutSlot, t.clutSlot);
        set(kHdTexture, t.hd);
    }
    a.insert(a.end(), p, p + kParamWords);
}

void PutVertex(uint32_t* o, const Vertex& v, bool fst)
{
    o[0] = FloatBits(v.x); o[1] = FloatBits(v.y); o[2] = v.z;
    o[3] = uint32_t(v.r) | uint32_t(v.g) << 8 | uint32_t(v.b) << 16 | uint32_t(v.a) << 24;
    o[4] = FloatBits(fst ? v.u : v.s); o[5] = FloatBits(fst ? v.v : v.t); o[6] = FloatBits(v.q); o[7] = FloatBits(float(v.f));
}

struct GpuPrim { uint32_t words[gpu::kPrimWords]; int box[4]; };

// As linhas viram pontos, como o DrawLine da CPU os calcula.
void ExpandPrims(const Command& c, uint32_t param, std::vector<GpuPrim>& out)
{
    using namespace gpu;
    auto put = [&](uint32_t type, const Vertex* v, int n, const int* box) {
        GpuPrim p{};
        p.words[kPrimType] = type;
        p.words[kPrimParam] = param;
        for (int i = 0; i < n; i++) PutVertex(p.words + kPrimVertex + i * kVertexWords, v[i], c.State().fst);
        std::memcpy(p.box, box, sizeof p.box);
        p.words[kPrimBoxMin] = uint32_t(box[0] & 0xFFFF) | (uint32_t(box[1]) << 16);
        p.words[kPrimBoxMax] = uint32_t(box[2] & 0xFFFF) | (uint32_t(box[3]) << 16);
        out.push_back(p);
    };
    // O shader não testa o scissor, só a caixa: um ponto fora dele não entra na lista.
    const Draw& d = c.State();
    auto inside = [&](const int* box) {
        return box[0] >= std::max(0, d.scx0) && box[0] <= d.scx1 && box[1] >= std::max(0, d.scy0) && box[1] <= d.scy1;
    };
    if (c.type == 0) {
        Vertex v = c.v[0];
        v.x = float(std::lround(v.x));
        v.y = float(std::lround(v.y));
        const int box[4] = {int(v.x), int(v.y), int(v.x), int(v.y)};
        if (inside(box)) put(0, &v, 1, box);
    } else if (c.type == 1 || c.type == 2) {
        const Vertex& a = c.v[0];
        const Vertex& b = c.v[1];
        const float dx = b.x - a.x, dy = b.y - a.y;
        const int steps = int(std::ceil(std::max(std::fabs(dx), std::fabs(dy))));
        const bool scaled = g_scaleX * g_scaleY > 1, exact = g_backend == Backend::Verify;
        for (int i = 0; i < steps && (exact || !scaled); i++) {
            const float t = steps ? float(i) / float(steps) : 0;
            auto L = [&](float p, float q) { return p + (q - p) * t; };
            const Vertex& col = c.State().iip ? a : b;
            Vertex v;
            v.x = float(std::lround(L(a.x, b.x)));
            v.y = float(std::lround(L(a.y, b.y)));
            v.z = uint32_t(L(float(a.z), float(b.z)));
            v.r = uint8_t(c.State().iip ? L(a.r, b.r) : col.r); v.g = uint8_t(c.State().iip ? L(a.g, b.g) : col.g);
            v.b = uint8_t(c.State().iip ? L(a.b, b.b) : col.b); v.a = uint8_t(c.State().iip ? L(a.a, b.a) : col.a);
            v.s = L(a.s, b.s); v.t = L(a.t, b.t); v.q = L(a.q, b.q); v.u = L(a.u, b.u); v.v = L(a.v, b.v);
            v.f = uint8_t(L(a.f, b.f));
            const int box[4] = {int(v.x), int(v.y), int(v.x), int(v.y)};
            if (inside(box)) put(scaled ? kPrimLinePoint : 0, &v, 1, box);
        }
        if (scaled && steps) put(kPrimLine, c.v, 2, c.box);
    } else if (c.type == 6) {
        put(6, c.v, 2, c.box);
    } else {
        put(3, c.v, 3, c.box);
    }
}

// ---------------------------------------------------------------- circuito 3D da placa
// As telas do GS (cor PSMCT32 e profundidade PSMZ32) são desenhadas em imagens da placa pelo circuito 3D dela
// (gs_fill.vert/.frag), muitas vezes mais barato que o rasterizador em computação (gs_draw.comp). Este continua com o que o
// circuito não faz (mistura pelo alfa de destino, efeitos em áreas pequenas), com 1x1 e com o modo verify.
// A VRAM da placa continua sendo o lugar das texturas, envios e cópias: cada bloco de uma imagem está em dia nos dois
// lados, ou só na imagem (dirty: volta para a VRAM antes de alguém ler) ou só na VRAM (stale: vem antes de desenhar em cima).
struct Surface {
    int image = -1;
    bool depth = false;
    uint32_t bp = 0, bw = 0;
    std::vector<uint16_t> block;   // de cada célula (bloco de 8x8 pixels da imagem, bw * 8 por linha) para o bloco da VRAM
    std::vector<int16_t> cell;     // o inverso; -1 fora da imagem
    std::vector<uint8_t> dirty, stale;
    uint32_t dirtyCount = 0;
};
std::vector<Surface> g_surfaces;
bool g_showing = false;  // o quadro vai ser exibido depois deste envio: as telas voltam junto
uint32_t g_surfaceEpoch = 0;

Surface* FindSurface(bool depth, uint32_t bp, uint32_t bw)
{
    for (Surface& s : g_surfaces) if (s.depth == depth && s.bp == bp && s.bw == bw) return &s;
    const int image = GsVkSurface(depth, bw, bp);
    if (image < 0) return nullptr;
    Surface s;
    s.image = image;
    s.depth = depth;
    s.bp = bp;
    s.bw = bw;
    const uint32_t cols = bw * 8, rows = gpu::kFillRows / 8;
    s.block.resize(size_t(cols) * rows);
    s.cell.assign(kBlocks, -1);
    for (uint32_t y = 0; y < rows; y++)
        for (uint32_t x = 0; x < cols; x++) {
            const uint32_t b = GsBlockOf(depth ? kPsmZ32 : kPsmCt32, bp, bw, x * 8, y * 8) & (kBlocks - 1);
            s.block[y * cols + x] = uint16_t(b);
            s.cell[b] = int16_t(y * cols + x);
        }
    s.dirty.assign(s.block.size(), 0);
    s.stale.assign(s.block.size(), 1);
    g_surfaces.push_back(std::move(s));
    return &g_surfaces.back();
}

void PushDispatch(std::vector<GsVkDispatch>& ds, uint32_t pipeline, std::initializer_list<uint32_t> push, uint32_t gx = 0, uint32_t gy = 0)
{
    GsVkDispatch d{};
    d.pipeline = pipeline;
    uint32_t i = 0;
    for (uint32_t v : push) d.push[i++] = v;
    d.groupsX = gx;
    d.groupsY = gy;
    ds.push_back(d);
}

// Leva para a VRAM o que só está na imagem, em retângulos de blocos (quase sempre um só). `area`: só dentro dela, em células.
void ExportSurface(std::vector<GsVkDispatch>& ds, Surface& s, const Rect* area = nullptr)
{
    if (!s.dirtyCount) return;
    const uint32_t width = s.bw * 8, height = uint32_t(s.dirty.size()) / width;
    const uint32_t left = area ? uint32_t(area->x0) : 0, top = area ? uint32_t(area->y0) : 0;
    const uint32_t cols = area ? uint32_t(area->x1) + 1 : width, rows = area ? uint32_t(area->y1) + 1 : height;
    auto at = [&](uint32_t x, uint32_t y) -> uint8_t& { return s.dirty[y * width + x]; };
    for (uint32_t y = top; y < rows; y++)
        for (uint32_t x = left; x < cols; x++) {
            if (!at(x, y)) continue;
            uint32_t w = 1, h = 1;
            while (x + w < cols && at(x + w, y)) w++;
            auto full = [&](uint32_t row) {
                for (uint32_t i = 0; i < w; i++) if (!at(x + i, row)) return false;
                return true;
            };
            while (y + h < rows && full(y + h)) h++;
            for (uint32_t j = 0; j < h; j++) std::memset(&at(x, y + j), 0, w);
            s.dirtyCount -= w * h;
            PushDispatch(ds, kGsVkExport, {uint32_t(s.image), s.depth, s.bp, s.bw, x, y, w, h});
        }
}

// Alguém fora das imagens vai ler (ou gravar) estes blocos da VRAM. `self` é a imagem que está sendo desenhada.
void TouchBlocks(std::vector<GsVkDispatch>& ds, const uint16_t* blocks, size_t n, bool write, const Surface* self = nullptr)
{
    for (Surface& s : g_surfaces) {
        if (&s == self) continue;
        if (s.dirtyCount) {
            Rect area{1 << 30, 1 << 30, -1, -1};
            const int cols = int(s.bw * 8);
            for (size_t i = 0; i < n; i++) {
                const int cell = s.cell[blocks[i]];
                if (cell < 0 || !s.dirty[size_t(cell)]) continue;
                area = {std::min(area.x0, cell % cols), std::min(area.y0, cell / cols), std::max(area.x1, cell % cols), std::max(area.y1, cell / cols)};
            }
            if (area.x1 >= 0) ExportSurface(ds, s, &area);
        }
        if (write)
            for (size_t i = 0; i < n; i++)
                if (s.cell[blocks[i]] >= 0) s.stale[size_t(s.cell[blocks[i]])] = 1;
    }
}

void TouchRect(std::vector<GsVkDispatch>& ds, uint32_t psm, uint32_t bp, uint32_t bw, const Rect& r, bool write)
{
    static std::vector<uint16_t> blocks;
    if (g_surfaces.empty() || r.x1 < r.x0 || r.y1 < r.y0) return;
    blocks.clear();
    CollectBlocks(psm, bp, bw, r, blocks);
    for (uint16_t& b : blocks) b &= kBlocks - 1;
    TouchBlocks(ds, blocks.data(), blocks.size(), write);
}

// Vai desenhar na imagem dentro de `r`: busca o que está velho nela e avisa as outras que dividem a memória.
void PrepareSurface(std::vector<GsVkDispatch>& before, std::vector<GsVkDispatch>& imports, Surface& s, const Rect& r, bool write)
{
    static std::vector<uint16_t> blocks;
    blocks.clear();
    const uint32_t cols = s.bw * 8;
    const uint32_t x0 = uint32_t(r.x0) / 8, x1 = uint32_t(r.x1) / 8, y0 = uint32_t(r.y0) / 8, y1 = uint32_t(r.y1) / 8;
    bool stale = false;
    for (uint32_t y = y0; y <= y1; y++)
        for (uint32_t x = x0; x <= x1; x++) {
            stale = stale || s.stale[y * cols + x];
            blocks.push_back(s.block[y * cols + x]);
        }
    TouchBlocks(before, blocks.data(), blocks.size(), write, &s);
    if (stale) {
        ExportSurface(before, s);
        PushDispatch(imports, kGsVkImport, {s.depth, s.bp, s.bw, x0 * 8, y0 * 8, x1 * 8 + 7, y1 * 8 + 7});
        for (uint32_t y = y0; y <= y1; y++) std::memset(&s.stale[y * cols + x0], 0, x1 - x0 + 1);
    }
    if (write)
        for (uint32_t y = y0; y <= y1; y++)
            for (uint32_t x = x0; x <= x1; x++)
                if (!s.dirty[y * cols + x]) { s.dirty[y * cols + x] = 1; s.dirtyCount++; }
}

// Tudo o que só está nas imagens volta para a VRAM (a profundidade só se `depth`), num envio à parte.
void SubmitExports(bool depth)
{
    static std::vector<GsVkDispatch> ds;
    ds.clear();
    for (Surface& s : g_surfaces) if (depth || !s.depth) ExportSurface(ds, s);
    if (!ds.empty()) GsVkSubmit(nullptr, 0, ds.data(), ds.size());
}

// Como um estado de desenho do GS fica no circuito 3D.
struct FillState {
    bool ok = false, usesZ = false, writesZ = false, writesColor = false, serial = false;
    uint32_t passes = 0, key[2] = {};
    uint32_t opaqueKey = 0;    // se nenhum pixel falha no teste de alfa, um passe só com este
    uint32_t alphaMin = 256;   // com alfa mínimo dos vértices a partir daqui ninguém falha; 256: não se sabe
    uint32_t solidMin = 256;   // e a partir daqui todo pixel é opaco: cobre o que estava atrás
};

FillState MakeFill(const Draw& d)
{
    FillState f;
    if (d.fpsm != kPsmCt32 || d.zpsm != kPsmZ32 || d.fbw < 4 || d.fbw > 32 || d.pabe || !d.colclamp) return f;
    const uint32_t maskRgb = d.fbmsk & 0xFFFFFF, maskA = d.fbmsk >> 24;
    if ((maskRgb && maskRgb != 0xFFFFFF) || (maskA && maskA != 0xFF)) return f;
    uint32_t base = IsGlyph(d) ? uint32_t(kFillGeneral) : 0u;
    bool color = !maskRgb;
    const bool alpha = !maskA;
    if (d.abe) {
        const int ks = int(d.alphaA == 0) - int(d.alphaB == 0), kd = int(d.alphaA == 1) - int(d.alphaB == 1);
        const bool ds = d.alphaD == 0, dd = d.alphaD == 1;
        const bool destWeight = d.alphaC == 1 && (ks || kd);
        if (destWeight) base |= kFillDestAlpha | kFillDestWeight;
        uint32_t weight;
        if (kd == 0) weight = dd ? 1 : 0;
        else if (kd == 1 && !dd) weight = 2;
        else if (kd == -1 && dd) weight = 3;
        else if (kd == 1 && ks == 0) { weight = 1; base |= kFillScale; }  // destino * (1 + peso): o reflexo da água da fase 9
        else return f;
        if (ks == -1 && ds && !destWeight && !(d.alphaC == 2 && d.alphaFix <= 128)) return f;  // o alfa das telas não passa de 128
        if (ks == -1 && !ds) base |= kFillSubtract;
        if (ks == 0 && kd == 0 && !ds && weight == 1) color = false;  // a cor fica como estava
        base |= kFillBlend | weight << kFillWeightShift;
    }
    const uint32_t ztst = d.zte ? d.ztst : 1;
    if (ztst == 0) { f.ok = true; return f; }  // nunca passa
    base |= (ztst - 1) << kFillZShift;
    const bool zWrite = !d.zmsk;
    auto add = [&](uint32_t alphaPass, bool rgb, bool a, bool z) {
        const uint32_t k = base | alphaPass << kFillAlphaShift | (rgb ? uint32_t(kFillColor) : 0u) | (a ? uint32_t(kFillAlpha) : 0u) | (z ? uint32_t(kFillZWrite) : 0u);
        if (!(k & (kFillColor | kFillAlpha | kFillZWrite))) return;
        f.key[f.passes++] = k;
        f.writesZ = f.writesZ || z;
        f.writesColor = f.writesColor || rgb || a;
    };
    const uint32_t atst = d.ate ? d.atst : 1;
    auto fails = [&](uint32_t alphaPass) {  // o que ainda grava quem falha
        if (d.afail == 1) add(alphaPass, color, alpha, false);
        else if (d.afail == 2) add(alphaPass, false, false, zWrite);
        else if (d.afail == 3) add(alphaPass, color, false, false);
    };
    if (atst == 1) {
        add(0, color, alpha, zWrite);
    } else if (atst == 0) {
        fails(0);
    } else {
        add(1, color, alpha, zWrite);
        f.opaqueKey = f.passes ? f.key[0] & ~(3u << kFillAlphaShift) : 0;
        fails(2);
    }
    const uint32_t texel = d.tex.alphaMin;  // 0: não se sabe
    auto vertexAlpha = [&](uint32_t want) -> uint32_t {  // que alfa de vértice garante `want` no pixel
        if (!d.tme || !d.tex.tcc) return want;
        if (d.tex.tfx == 0 && texel) return std::min(256u, (want * 128 + texel - 1) / texel);
        if (d.tex.tfx == 1 && texel >= want) return 0;
        return 256;
    };
    if (atst == 5 && f.passes) f.alphaMin = vertexAlpha(d.aref);
    // Opaco: a cor nova toma o lugar da antiga, com profundidade.
    const bool replaces = !d.abe || (d.alphaA == 0 && d.alphaB == 1 && d.alphaC == 0 && d.alphaD == 1);
    if (replaces && color && alpha && zWrite && ztst >= 2 && !d.date && (atst == 1 || atst == 5)) {
        if (atst == 1) f.opaqueKey = f.key[0];
        f.solidMin = std::max(vertexAlpha(128), f.alphaMin < 256 ? f.alphaMin : 0u);
        if (!d.abe) f.solidMin = atst == 1 ? 0 : f.alphaMin;
        if (atst == 5 && f.alphaMin >= 256) f.solidMin = 256;
    }
    if (d.date) {
        for (uint32_t i = 0; i < f.passes; i++) f.key[i] |= kFillDestAlpha | kFillDestTest;
        f.opaqueKey |= kFillDestAlpha | kFillDestTest;
    }
    // Quem lê o alfa de destino lê o que já foi desenhado; se também grava alfa, vai uma primitiva por vez.
    for (uint32_t i = 0; i < f.passes; i++) f.serial = f.serial || ((f.key[i] & kFillDestAlpha) && (f.key[i] & kFillAlpha));
    f.usesZ = f.writesZ || ztst >= 2;
    f.ok = true;
    return f;
}

std::vector<uint32_t> g_fillOrder;  // primitivas do trecho na ordem de saída

// Um trecho de um lote pelo circuito 3D: primitivas seguidas com o mesmo estado da placa saem num comando só.
bool FillSegment(std::vector<GsVkDispatch>& ds, const std::vector<GpuPrim>& prims, const std::vector<uint32_t>& owner, const std::vector<uint32_t>& paramOf,
                 const std::vector<FillState>& fills, uint32_t first, uint32_t last, uint32_t primOffset, uint32_t paramOffset,
                 std::vector<uint32_t>& arena)
{
    using namespace gpu;
    const Draw& target = g_commands[owner[first]].State();
    Surface* color = FindSurface(false, target.fbp, target.fbw);
    Surface* depth = color ? FindSurface(true, target.zbp, target.fbw) : nullptr;
    if (!depth) return false;
    Rect box{1 << 30, 1 << 30, -1, -1};
    bool usesZ = false, writesZ = false, writesColor = false;
    for (uint32_t i = first; i < last; i++) {
        const FillState& f = fills[paramOf[i]];
        if (!f.passes) continue;
        const int* b = g_commands[owner[i]].box;
        box = {std::min(box.x0, b[0]), std::min(box.y0, b[1]), std::max(box.x1, b[2]), std::max(box.y1, b[3])};
        usesZ |= f.usesZ;
        writesZ |= f.writesZ;
        writesColor |= f.writesColor;
    }
    box.x0 = std::max(box.x0, 0);
    box.y0 = std::max(box.y0, 0);
    if (box.x1 < box.x0 || box.y1 < box.y0) return true;
    static std::vector<GsVkDispatch> imports;
    imports.clear();
    g_fillOrder.clear();
    PrepareSurface(ds, imports, *color, box, writesColor);
    if (usesZ) PrepareSurface(ds, imports, *depth, box, writesZ);
    PushDispatch(ds, kGsVkFillPass, {uint32_t(color->image), uint32_t(depth->image)});
    ds.insert(ds.end(), imports.begin(), imports.end());
    // O jogo pinta cada malha e logo depois a luz dela (soma, só onde a profundidade é a da própria malha). Trocar de estado
    // a cada uma custa mais que desenhar: as malhas opacas saem juntas e as luzes delas depois. O resultado é o mesmo: a malha
    // que passa na frente depois cobre tudo, e a luz de quem ficou atrás não passa no teste de profundidade. Só é adiada a
    // luz de um triângulo que este grupo já desenhou opaco; qualquer outra primitiva fecha o grupo.
    struct Run { uint32_t key[2], passes, first, count, vertices, clip[4]; };  // first: posição em g_fillOrder
    auto emit = [&](const Run& r) {
        for (uint32_t k = 0; k < r.passes && r.count; k++)
            PushDispatch(ds, kGsVkFill, {r.key[k], (first + r.first) * r.vertices, r.count * r.vertices, primOffset, paramOffset, r.clip[0], r.clip[1], r.clip[2], r.clip[3]});
    };
    Run run{};
    auto draw = [&](uint32_t prim, const uint32_t* key, uint32_t passes, uint32_t vertices, const uint32_t* clip, bool alone) {
        if (!run.count || alone || passes != run.passes || key[0] != run.key[0] || (passes > 1 && key[1] != run.key[1]) ||
            vertices != run.vertices || std::memcmp(clip, run.clip, sizeof run.clip)) {
            emit(run);
            run = Run{{key[0], key[1]}, passes, uint32_t(g_fillOrder.size()), 0, vertices, {clip[0], clip[1], clip[2], clip[3]}};
        }
        run.count++;
        g_fillOrder.push_back(prim);
    };
    struct Late { uint32_t prim, key, clip[4]; };
    static std::vector<Late> late;
    static std::vector<uint64_t> solid(1u << 14);  // triângulos opacos do grupo: o resumo de cada um, com o número do grupo
    static uint64_t group = 0;
    late.clear();
    group++;
    auto digest = [&](const GpuPrim& p) {
        uint64_t h = group * 0x9E3779B97F4A7C15ull;
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t* v = p.words + kPrimVertex + k * kVertexWords;
            h = (h ^ (uint64_t(v[0]) << 32 | v[1])) * 0xD6E8FEB86659FD93ull;
            h = (h ^ (h >> 32) ^ v[2]) * 0xD6E8FEB86659FD93ull;
        }
        return h ^ (h >> 29);
    };
    auto closeGroup = [&] {
        for (const Late& l : late) { const uint32_t key[2] = {l.key, 0}; draw(l.prim, key, 1, 3, l.clip, false); }
        late.clear();
        group++;
    };
    uint32_t state = ~0u, clip[4] = {};
    for (uint32_t i = first; i < last; i++) {
        const Command& c = g_commands[owner[i]];
        const FillState& f = fills[paramOf[i]];
        if (!f.passes) continue;
        if (state != paramOf[i]) {
            state = paramOf[i];
            const Draw& d = c.State();
            clip[0] = uint32_t(std::max(d.scx0, 0));
            clip[1] = uint32_t(std::max(d.scy0, 0));
            clip[2] = uint32_t(std::min(d.scx1, int(d.fbw * 64) - 1));
            clip[3] = uint32_t(std::min(d.scy1, int(kFillRows) - 1));
        }
        const uint32_t type = prims[i].words[kPrimType];
        const bool quads = type == 0 || type == 6 || type == kPrimLine;
        uint32_t key[2] = {f.key[0], f.key[1]}, passes = f.passes;
        if (f.alphaMin < 256 || f.solidMin < 256) {
            const bool iip = c.State().iip && !quads;
            const uint32_t n = quads ? 2 : 3;
            uint32_t low = c.v[n - 1].a;
            if (type == 0) low = c.v[0].a;
            else if (iip || type == kPrimLine) for (uint32_t k = 0; k < n; k++) low = std::min<uint32_t>(low, c.v[k].a);
            if (low >= f.alphaMin) { key[0] = f.opaqueKey; passes = 1; }
            if (low >= f.solidMin && !quads) {
                key[0] = f.opaqueKey & ~(kFillBlend | 3u << kFillWeightShift);  // o que estava atrás não conta: sem mistura
                const uint64_t h = digest(prims[i]);
                solid[h & (solid.size() - 1)] = h;
                draw(i, key, 1, 3, clip, false);
                continue;
            }
        }
        constexpr uint32_t kLight = kFillColor | kFillBlend | 1u << kFillZShift | 1u << kFillWeightShift;
        if (passes == 1 && key[0] == kLight && !quads) {
            const uint64_t h = digest(prims[i]);
            if (solid[h & (solid.size() - 1)] == h) { late.push_back({i, key[0], {clip[0], clip[1], clip[2], clip[3]}}); continue; }
        }
        closeGroup();
        for (uint32_t k = 0; k < passes; k++) key[k] |= quads ? uint32_t(kFillQuads) : 0u;
        // A borda suave (AA1) não grava profundidade no PS2: o jogo manda depois a mesma linha só para isso.
        if (type == kPrimLine && IsSoftLine(c.State())) for (uint32_t k = 0; k < passes; k++) key[k] &= ~uint32_t(kFillZWrite);
        draw(i, key, passes, quads ? 6 : 3, clip, f.serial);
    }
    closeGroup();
    emit(run);
    // As primitivas do trecho no arena, na ordem em que saem.
    uint32_t* out = &arena[primOffset + size_t(first) * kPrimWords];
    for (uint32_t prim : g_fillOrder) { std::memcpy(out, prims[prim].words, sizeof prims[prim].words); out += kPrimWords; }
    g_stats.flushes++;
    return true;
}

void ExecuteGpu(uint32_t* vramOut, bool compactSlots)
{
    using namespace gpu;
    static std::vector<uint32_t> a;
    static std::vector<GsVkDispatch> ds;
    static std::vector<GpuPrim> prims;
    static std::vector<uint32_t> counts;
    const auto t0 = std::chrono::steady_clock::now();
    a.clear();
    ds.clear();
    auto dispatch = [&](uint32_t pipeline, std::initializer_list<uint32_t> push, uint32_t gx, uint32_t gy) { PushDispatch(ds, pipeline, push, gx, gy); };
    const bool fill = g_backend == Backend::Vulkan && GsVkFillReady();
    if (g_surfaceEpoch != GsVkSurfaceEpoch()) { g_surfaces.clear(); g_surfaceEpoch = GsVkSurfaceEpoch(); }
    if (g_surfaces.capacity() < 8) g_surfaces.reserve(8);  // os endereços não mudam
    struct Segment { uint32_t first, last; bool fill; uint32_t command; };  // primitivas [first, last) do lote
    static std::vector<Segment> segments;
    static std::vector<uint32_t> owner;           // comando de cada primitiva
    static std::vector<FillState> fills;          // por parâmetro do lote
    static std::vector<uint32_t> paramOf;
    for (const Op& op : g_ops) {
        switch (op.kind) {
        case OpKind::Draw: {
            if (!op.count) break;
            // Parâmetros (um por estado distinto em sequência) e primitivas.
            prims.clear();
            a.resize((a.size() + 3) & ~size_t(3));
            const uint32_t paramOffset = uint32_t(a.size());
            uint32_t params = 0;
            uint32_t lastDraw = 0;
            segments.clear();
            owner.clear();
            fills.clear();
            paramOf.clear();
            for (uint32_t i = op.first; i < op.first + op.count; i++) {
                const Command& c = g_commands[i];
                if (!params || c.draw != lastDraw) {
                    lastDraw = c.draw;
                    PutParam(a, c.State());
                    if (fill) fills.push_back(MakeFill(c.State()));
                    params++;
                }
                ExpandPrims(c, params - 1, prims);
                if (prims.size() == owner.size()) continue;
                // Trechos seguidos do mesmo caminho e, no circuito 3D, da mesma tela.
                const Draw& d = c.State();
                const bool here = fill && fills.back().ok && c.box[2] < int(d.fbw * 64) && c.box[3] < int(kFillRows);
                const uint32_t first = uint32_t(owner.size());
                owner.resize(prims.size(), i);
                paramOf.resize(prims.size(), params - 1);
                bool same = !segments.empty() && segments.back().fill == here;
                if (same && here) {
                    const Draw& o = g_commands[segments.back().command].State();
                    same = o.fbp == d.fbp && o.zbp == d.zbp && o.fbw == d.fbw;
                }
                if (same) segments.back().last = uint32_t(prims.size());
                else segments.push_back({first, uint32_t(prims.size()), here, i});
            }
            if (prims.empty()) break;
            const uint32_t primOffset = uint32_t(a.size());
            for (const GpuPrim& p : prims) a.insert(a.end(), p.words, p.words + kPrimWords);
            if (op.readCount) TouchBlocks(ds, &g_drawnReads[op.readFirst], op.readCount, false);
            if (op.snapshot) dispatch(kGsVkSnapshot, {op.snapLo * 64, (op.snapHi - op.snapLo) * 64}, 0, 0);
            for (const Segment& seg : segments) {
            if (seg.fill && FillSegment(ds, prims, owner, paramOf, fills, seg.first, seg.last, primOffset, paramOffset, a)) continue;
            bool screen = true;  // todos em PSMCT32 e PSMZ32: a variante mais rápida do shader
            for (uint32_t i = seg.first; i < seg.last; i++) {
                const Draw& d = g_commands[owner[i]].State();
                screen = screen && d.fpsm == 0x00 && d.zpsm == 0x30 && !IsGlyph(d);
                if (!g_surfaces.empty()) {
                    const int* box = g_commands[owner[i]].box;
                    TouchRect(ds, d.fpsm, d.fbp, d.fbw, {box[0], box[1], box[2], box[3]}, true);
                    if (d.zte) TouchRect(ds, d.zpsm, d.zbp, d.fbw, {box[0], box[1], box[2], box[3]}, true);
                }
            }
            // Ladrilhos (kTile x kTile: curtos, o personagem põe milhares de primitivas em poucos) sobre a caixa do lote; lista de primitivas por ladrilho, em ordem.
            int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
            for (uint32_t i = seg.first; i < seg.last; i++) {
                const GpuPrim& p = prims[i];
                x0 = std::min(x0, p.box[0]); y0 = std::min(y0, p.box[1]);
                x1 = std::max(x1, p.box[2]); y1 = std::max(y1, p.box[3]);
            }
            constexpr int kT = int(kTile);
            x0 = std::max(x0, 0) & ~(kT - 1);
            y0 = std::max(y0, 0) & ~(kT - 1);
            if (x1 < x0 || y1 < y0) continue;
            const uint32_t tx = uint32_t((x1 - x0) / kT + 1), ty = uint32_t((y1 - y0) / kT + 1);
            counts.assign(size_t(tx) * ty + 1, 0);
            auto tiles = [&](const GpuPrim& p, auto&& f) {
                const int a0 = std::max(0, (p.box[0] - x0) / kT), a1 = std::min(int(tx) - 1, (p.box[2] - x0) / kT);
                const int b0 = std::max(0, (p.box[1] - y0) / kT), b1 = std::min(int(ty) - 1, (p.box[3] - y0) / kT);
                for (int yy = b0; yy <= b1; yy++)
                    for (int xx = a0; xx <= a1; xx++) f(uint32_t(yy) * tx + uint32_t(xx));
            };
            for (uint32_t i = seg.first; i < seg.last; i++) {
                const GpuPrim& p = prims[i];
                if (p.box[2] < x0 || p.box[3] < y0) continue;
                tiles(p, [&](uint32_t t) { counts[t + 1]++; });
            }
            for (size_t i = 1; i < counts.size(); i++) counts[i] += counts[i - 1];
            const uint32_t binStart = uint32_t(a.size());
            a.insert(a.end(), counts.begin(), counts.end());
            const uint32_t binList = uint32_t(a.size());
            a.resize(a.size() + counts.back());
            {
                std::vector<uint32_t> cursor(counts.begin(), counts.end() - 1);
                for (uint32_t i = seg.first; i < seg.last; i++) {
                    const GpuPrim& p = prims[i];
                    if (p.box[2] < x0 || p.box[3] < y0) continue;
                    tiles(p, [&](uint32_t t) { a[binList + cursor[t]++] = i; });
                }
            }
            dispatch(screen ? kGsVkDrawScreen : kGsVkDraw, {primOffset, paramOffset, binStart, binList, uint32_t(x0), uint32_t(y0), tx}, tx, ty);
            }
            g_stats.flushes++;
            break;
        }
        case OpKind::Upload: {
            const uint32_t dpsm = Bits(op.bitbltbuf, 56, 6), bits = TransferBits(dpsm);
            const uint32_t w = Bits(op.trxreg, 0, 12), h = Bits(op.trxreg, 32, 12);
            if (!bits || !w) break;
            { const int x = int(Bits(op.trxpos, 32, 11)), y = int(Bits(op.trxpos, 48, 11)); TouchRect(ds, dpsm, Bits(op.bitbltbuf, 32, 14), Bits(op.bitbltbuf, 48, 6), {x, y, x + int(w) - 1, y + int(h) - 1}, true); }
            const uint32_t pixels = uint32_t(std::min<uint64_t>(uint64_t(w) * h, uint64_t(op.count) * 8 / bits));
            const uint32_t offset = uint32_t(a.size());
            a.resize(a.size() + (op.count + 3) / 4, 0);
            std::memcpy(a.data() + offset, g_payload.data() + op.first, op.count);
            dispatch(kGsVkUpload, {offset * 4, pixels, Bits(op.bitbltbuf, 32, 14), Bits(op.bitbltbuf, 48, 6), dpsm,
                                   Bits(op.trxpos, 32, 11), Bits(op.trxpos, 48, 11), w, bits},
                     (pixels + 255) / 256, 1);
            break;
        }
        case OpKind::Copy: {
            const uint32_t w = Bits(op.trxreg, 0, 12), h = Bits(op.trxreg, 32, 12);
            const uint32_t n = w * h;
            if (!n) break;
            const int sx = int(Bits(op.trxpos, 0, 11)), sy = int(Bits(op.trxpos, 16, 11)), dx = int(Bits(op.trxpos, 32, 11)), dy = int(Bits(op.trxpos, 48, 11));
            TouchRect(ds, Bits(op.bitbltbuf, 24, 6), Bits(op.bitbltbuf, 0, 14), Bits(op.bitbltbuf, 16, 6), {sx, sy, sx + int(w) - 1, sy + int(h) - 1}, false);
            TouchRect(ds, Bits(op.bitbltbuf, 56, 6), Bits(op.bitbltbuf, 32, 14), Bits(op.bitbltbuf, 48, 6), {dx, dy, dx + int(w) - 1, dy + int(h) - 1}, true);
            for (uint32_t pass = 0; pass < 2; pass++)
                dispatch(kGsVkCopy, {pass, w, h, Bits(op.bitbltbuf, 0, 14), Bits(op.bitbltbuf, 16, 6), Bits(op.bitbltbuf, 24, 6),
                                     Bits(op.trxpos, 0, 11), Bits(op.trxpos, 16, 11), Bits(op.bitbltbuf, 32, 14),
                                     Bits(op.bitbltbuf, 48, 6), Bits(op.bitbltbuf, 56, 6), Bits(op.trxpos, 32, 11),
                                     Bits(op.trxpos, 48, 11)},
                         (n + 255) / 256, 1);
            break;
        }
        case OpKind::ClutCheck: break;
        case OpKind::Clut: {
            const uint64_t t0 = op.tex0;
            const uint32_t psm = Bits(t0, 20, 6), cpsm = Bits(t0, 51, 4), csa = Bits(t0, 56, 5);
            const bool eight = psm == kPsmT8 || psm == kPsmT8H;
            const uint32_t clutPsm = cpsm == 0 ? kPsmCt32 : cpsm == 2 ? kPsmCt16 : cpsm == 10 ? kPsmCt16S : kPsmCt32;
            const uint32_t base = eight ? 0 : (cpsm == 0 ? (csa & 15) * 16 : csa * 16) & 0xFF;
            if (Bits(t0, 55, 1)) TouchRect(ds, clutPsm, Bits(t0, 37, 14), std::max<uint32_t>(uint32_t(Bits(op.texclut, 0, 6)), 1), {0, 0, 1023, 1023}, false);
            else TouchRect(ds, clutPsm, Bits(t0, 37, 14), 1, {0, 0, 15, 15}, false);
            dispatch(kGsVkClut, {op.dst, op.src, eight ? 256u : 16u, clutPsm, Bits(t0, 37, 14), Bits(t0, 55, 1), base,
                                 Bits(op.texclut, 0, 6), Bits(op.texclut, 6, 6) * 16, Bits(op.texclut, 12, 10)},
                     1, 1);
            break;
        }
        }
    }
    if (compactSlots && g_curSlot != 0) dispatch(kGsVkClut, {0, g_curSlot, 0, 0, 0, 0, 0, 0, 0, 0}, 1, 1);  // vaga atual vira a 0
    if (g_showing) for (Surface& s : g_surfaces) if (!s.depth) ExportSurface(ds, s);
    const auto t1 = std::chrono::steady_clock::now();
    GsVkRun(reinterpret_cast<const uint8_t*>(a.data()), a.size() * 4, ds.data(), ds.size(), vramOut);
    g_stats.gpuBuildSeconds += std::chrono::duration<double>(t1 - t0).count();
    g_stats.gpuRunSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
}

// Fecha o lote de desenho aberto (o próximo desenho abre outro e zera o mapa de blocos).
void SealDraws()
{
    if (!g_ops.empty() && g_ops.back().kind == OpKind::Draw) g_ops.back().open = false;
}

Op& PushOp(OpKind kind)
{
    SealDraws();
    if (g_ops.size() >= 16384) Execute();
    g_ops.push_back(Op{});
    g_ops.back().kind = kind;
    return g_ops.back();
}

// ---------------------------------------------------------------- texturas HD
// Com pacote (ou gravação) ligado no Vulkan, g_gsVram acompanha os envios do EE e g_slots as paletas: é dali que sai a
// impressão digital. O que o próprio GS desenhou não está lá (g_blockDrawn), e não é trocado.
uint32_t g_uploadClock = 1;
uint32_t g_blockUpload[kBlocks];  // envio que escreveu cada bloco
// O circuito 3D também usa as paletas daqui, para saber quais texturas são opacas (MakeFill).
bool ShadowVram() { return g_backend == Backend::Vulkan && (GsTexturesActive() || GsVkFillReady()); }

void IdentifyTexture(Tex& t)
{
    struct Known { uint32_t clock = 0; bool drawn = false; uint64_t hash = 0; std::array<bool, 256> used{}; };
    static std::unordered_map<uint64_t, Known> known;
    const uint32_t tw = uint32_t(std::countr_zero(t.tw)), th = uint32_t(std::countr_zero(t.th));
    const bool eight = t.psm == kPsmT8 || t.psm == kPsmT8H, indexed = eight || t.psm == kPsmT4 || t.psm == kPsmT4HL || t.psm == kPsmT4HH;
    std::array<uint32_t, 16> pal;
    GsTexSource s{t.tbp, t.tbw, t.psm, tw, th, t.texa, nullptr};
    if (indexed) {
        const uint32_t* slot = g_slots[g_curSlot].data();
        s.clut = slot;
        if (!eight) {
            for (uint32_t i = 0; i < 16; i++) pal[i] = slot[(t.csa * 16 + i) & 0xFF];
            s.clut = pal.data();
        }
    }
    Known& k = known[t.tbp | (uint64_t(t.tbw) << 14) | (uint64_t(t.psm) << 20) | (uint64_t(tw) << 26) | (uint64_t(th) << 30)];
    if (k.clock != g_uploadClock) {
        const Rect all{0, 0, int(t.tw) - 1, int(t.th) - 1};
        if (!k.clock || AnyBlock(t.psm, t.tbp, t.tbw, all, [&](uint32_t b) { return g_blockUpload[b] > k.clock || g_blockDrawn[b] != k.drawn; })) {
            k.drawn = AnyBlock(t.psm, t.tbp, t.tbw, all, [](uint32_t b) { return g_blockDrawn[b]; });
            if (!k.drawn) {
                if (GsTexturesActive()) k.hash = GsTextureDataHash(s);
                if (indexed) GsTextureColorsUsed(s, k.used.data());
            }
        }
        k.clock = g_uploadClock;
    }
    if (k.drawn) return;
    if (indexed) {  // só as cores que a textura usa: as paletas têm sobras transparentes
        uint32_t low = 128;
        for (uint32_t i = 0; i < (eight ? 256u : 16u); i++) if (k.used[i]) low = std::min(low, s.clut[i] >> 24);
        t.alphaMin = low;
    }
    if (!GsTexturesActive()) return;
    const GsTexName name = GsTextureName(s, k.hash);
    if (GsTexturesDumping()) GsTextureDump(s, name);
    if (!GsTexturesHavePack() || t.wms == 3 || t.wmt == 3) return;  // repetição por região: só a original
    if (const uint32_t hd = GsTextureReplacement(s, name)) {
        // Se nenhuma cor da original passa de 128 (opaco), a nova também não pode passar: seria brilho a mais nas bordas.
        bool opaqueTop = indexed;
        for (uint32_t i = 0; opaqueTop && i < (eight ? 256u : 16u); i++) opaqueTop = (s.clut[i] >> 24) <= 128;
        t.hd = hd | (t.wms == 0 ? 1u << 16 : 0) | (t.wmt == 0 ? 1u << 17 : 0) | (opaqueTop ? 1u << 18 : 0);
    }
}

// Atualiza g_clutState com esta carga; true se alguma vaga já tem esse conteúdo.
bool FindClut(uint64_t tex0, uint32_t* slot)
{
    const uint32_t psm = Bits(tex0, 20, 6), cbp = Bits(tex0, 37, 14), cpsm = Bits(tex0, 51, 4), csa = Bits(tex0, 56, 5);
    const bool eight = psm == kPsmT8 || psm == kPsmT8H, csm2 = Bits(tex0, 55, 1);
    ClutSource fresh;
    ClutSource& s = csm2 ? fresh : g_clutSources[cbp | (cpsm << 14) | (uint32_t(eight) << 18)];
    bool valid = s.clock > g_clutAllWritten;
    if (valid) {
        const uint32_t clutPsm = cpsm == 2 ? kPsmCt16 : cpsm == 10 ? kPsmCt16S : kPsmCt32;
        const Rect area = eight ? Rect{0, 0, 15, 15} : Rect{0, 0, 7, 1};
        valid = !AnyBlock(clutPsm, cbp, 1, area, [&](uint32_t b) { return g_blockWritten[b] >= s.clock; });
    }
    if (!valid) s.clock = ++g_clutClock;
    if (eight) for (uint32_t i = 0; i < 16; i++) g_clutState[i] = s.clock * 16 + i;
    else g_clutState[(cpsm == 0 ? csa & 15 : csa) & 15] = s.clock * 16;
    if (!ClutReuse()) return false;
    const auto it = g_clutStates.find(g_clutState);
    if (it == g_clutStates.end()) return false;
    *slot = it->second;
    return true;
}

void PushClut(uint64_t tex0)
{
    if (g_slotCount >= kClutSlots) Execute();
    Op op{};
    op.kind = OpKind::Clut;
    op.src = g_curSlot;
    const bool found = FindClut(tex0, &op.dst);
    if (found) {
        g_stats.clutReused++;
        if (g_backend != Backend::Verify) {
            if (g_curSlot != op.dst) g_stateSerial++;
            g_curSlot = op.dst;
            return;
        }
        op.kind = OpKind::ClutCheck;
    } else {
        op.dst = g_slotCount++;
        if (ShadowVram()) {
            if (g_slots.size() < kClutSlots + 1) g_slots.resize(kClutSlots + 1);
            ExecClut(op.dst, op.src, tex0, g.texclut);
        }
        g_clutStates[g_clutState] = op.dst;
        g_stats.clutLoads++;
    }
    op.tex0 = tex0;
    op.texclut = g.texclut;
    g_curSlot = op.dst;
    g_stateSerial++;
    // O jogo recarrega a CLUT a cada troca de textura. Se o lote aberto não escreve os blocos da
    // CLUT, ler antes dele dá o mesmo resultado: a carga entra antes do lote, que continua aberto.
    const bool open = !g_ops.empty() && g_ops.back().kind == OpKind::Draw && g_ops.back().open;
    const uint32_t cbp = Bits(tex0, 37, 14);
    const bool csm2 = Bits(tex0, 55, 1);
    const Rect area = csm2 ? Rect{0, 0, 2047, 0} : Rect{0, 0, 15, 15};
    const bool hazard = csm2 ? true : ReadHazard(kPsmCt32, cbp, 1, area);
    if (open && !hazard) {
        g_ops.insert(g_ops.end() - 1, op);
        return;
    }
    PushOp(op.kind) = op;
}

// Blocos já conferidos e marcados neste lote, com este estado: um retângulo contido num deles não muda marca nenhuma e
// não cria risco novo, então a lista nem é montada (primitivas vizinhas quase sempre tocam os mesmos blocos).
struct Covered {
    static constexpr int kMax = 4;
    uint32_t generation = 0, draw = 0;
    uint64_t clock = 0;
    int count = 0, next = 0, shiftX = 3, shiftY = 3;
    Rect rect[kMax];     // em blocos
    bool drawn[kMax];    // textura: algum bloco foi desenhado pelo GS
    bool rendered[kMax]; // textura: o do meio foi
    void Begin(uint32_t psmA, uint32_t psmB)
    {
        if (generation == g_generation && draw == g_drawId && clock == g_clutClock) return;
        generation = g_generation; draw = g_drawId; clock = g_clutClock;
        count = next = 0;
        int wa, ha, wb, hb;
        BlockDims(psmA, &wa, &ha);
        BlockDims(psmB, &wb, &hb);
        shiftX = std::countr_zero(uint32_t(std::min(wa, wb)));
        shiftY = std::countr_zero(uint32_t(std::min(ha, hb)));
    }
    Rect Blocks(const Rect& r) const { return {r.x0 >> shiftX, r.y0 >> shiftY, r.x1 >> shiftX, r.y1 >> shiftY}; }
    // Com bloco desenhado só vale o retângulo igual: `rendered` depende do bloco do meio.
    int Find(const Rect& b) const
    {
        for (int i = 0; i < count; i++) {
            const Rect& r = rect[i];
            if (b.x0 < r.x0 || b.y0 < r.y0 || b.x1 > r.x1 || b.y1 > r.y1) continue;
            if (!drawn[i] || (b.x0 == r.x0 && b.y0 == r.y0 && b.x1 == r.x1 && b.y1 == r.y1)) return i;
        }
        return -1;
    }
    void Add(const Rect& b, bool anyDrawn, bool middle)
    {
        rect[next] = b; drawn[next] = anyDrawn; rendered[next] = middle;
        next = (next + 1) % kMax;
        count = std::min(count + 1, kMax);
    }
};
Covered g_coveredTarget, g_coveredTexture;

void Enqueue(const Draw& d, uint32_t type, const Vertex* v)
{
    if (d.fbmsk == 0xFFFFFFFFu && (d.zmsk || !d.zte)) return;  // não escreve nada
    const int n = type == 0 ? 1 : (type == 1 || type == 2 || type == 6) ? 2 : 3;
    float ymin = v[0].y, ymax = v[0].y, xmin = v[0].x, xmax = v[0].x;
    for (int i = 1; i < n; i++) {
        ymin = std::min(ymin, v[i].y); ymax = std::max(ymax, v[i].y);
        xmin = std::min(xmin, v[i].x); xmax = std::max(xmax, v[i].x);
    }
    Rect box;
    if (n == 3 || type == 6) {
        // Os pixels que DrawTriangle/DrawSprite percorrem, exatos. Fora do scissor, entre dois centros de pixel ou
        // sem área não desenha nada: sai antes de custar qualquer coisa (~25% das primitivas na fase 32).
        // Com resolução interna maior contam as amostras dentro do pixel: a conta é na grade delas.
        const int sx = g_scaleX, sy = g_scaleY;
        auto first = [](float v, int s) { return int(std::ceil(v * float(s))); };
        auto last = [&](float v, int s) { return type == 6 ? int(std::ceil(v * float(s))) - 1 : int(std::floor(v * float(s))); };
        auto pixel = [](int a, int s) { return a >= 0 ? a / s : -((-a + s - 1) / s); };  // para baixo, também nos negativos
        const int ax = first(xmin, sx), ay = first(ymin, sy), bx = last(xmax, sx), by = last(ymax, sy);
        box.x0 = std::max(pixel(ax, sx), d.scx0);
        box.y0 = std::max(pixel(ay, sy), d.scy0);
        box.x1 = std::min(pixel(bx, sx), d.scx1);
        box.y1 = std::min(pixel(by, sy), d.scy1);
        if (ax > bx || ay > by || box.x0 > box.x1 || box.y0 > box.y1 ||
            (n == 3 && (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y) == 0.0f)) {
            g_stats.culled++;
            return;
        }
    } else {
        box.x0 = std::clamp(int(std::floor(xmin)) - 1, d.scx0, d.scx1);
        box.x1 = std::clamp(int(std::ceil(xmax)) + 1, d.scx0, d.scx1);
        box.y0 = std::clamp(int(std::floor(ymin)) - 1, d.scy0, d.scy1);
        box.y1 = std::clamp(int(std::ceil(ymax)) + 1, d.scy0, d.scy1);
    }
    const bool writesFb = d.fbmsk != 0xFFFFFFFFu;
    // Com o teste de alfa em NEVER só a falha conta, e ela só grava a profundidade em ZB_ONLY (2). Importa: a tabela da
    // fonte divide a memória com a profundidade, e o texto (NEVER, FB_ONLY) a marcaria como desenhada pelo GS.
    const bool writesZ = d.zte && !d.zmsk && !(d.ate && d.atst == 0 && d.afail != 2);
    const bool readsZ = d.zte && d.ztst >= 2;
    // Blocos de cada superfície, calculados uma vez: o teste de risco e a marcação usam a lista.
    static std::vector<uint16_t> fbBlocks, zBlocks, texBlocks;
    fbBlocks.clear(); zBlocks.clear(); texBlocks.clear();
    auto collectTarget = [&] {
        if (writesFb) CollectBlocks(d.fpsm, d.fbp, d.fbw, box, fbBlocks);
        if (writesZ || readsZ) CollectBlocks(d.zpsm, d.zbp, d.fbw, box, zBlocks);
    };
    const Rect texRect = d.tme ? TextureRect(d, v, n) : Rect{};
    auto collectTexture = [&] { if (d.tme) CollectBlocks(d.tex.psm, d.tex.tbp, d.tex.tbw, texRect, texBlocks); };
    // O lote pode acabar logo abaixo quando a lista de comandos enche: aí as marcas recomeçam e nada é pulado.
    bool knownTarget = false;
    int knownTexture = -1;
    if (!g_ops.empty() && g_ops.back().kind == OpKind::Draw && g_ops.back().open && g_commands.size() < kGpuChunk) {
        g_coveredTarget.Begin(d.fpsm, d.zpsm);
        knownTarget = g_coveredTarget.Find(g_coveredTarget.Blocks(box)) >= 0;
        if (d.tme) {
            g_coveredTexture.Begin(d.tex.psm, d.tex.psm);
            knownTexture = g_coveredTexture.Find(g_coveredTexture.Blocks(texRect));
        }
    }
    if (!knownTarget) collectTarget();
    if (knownTexture < 0) collectTexture();
    const uint32_t gen = g_generation;
    const uint32_t fbId = LayoutId(d.fbp, d.fbw, d.fpsm), zId = LayoutId(d.zbp, d.fbw, d.zpsm);
    bool hazard = false;
    // Escrita com outro arranjo sobre bloco pendente, ou sobre bloco que o lote lê como textura.
    for (uint16_t b : fbBlocks)
        if ((g_blockGen[b] == gen && g_blockLayout[b] != fbId) || g_blockReadGen[b] == gen) { hazard = true; break; }
    if (!hazard)
        for (uint16_t b : zBlocks)
            if ((g_blockGen[b] == gen && g_blockLayout[b] != zId) || (writesZ && g_blockReadGen[b] == gen)) { hazard = true; break; }
    // Textura sobre bloco que o lote escreve.
    if (!hazard)
        for (uint16_t b : texBlocks)
            if (g_blockGen[b] == gen) { hazard = true; break; }
    if (g_commands.size() >= kMaxCommands) { g_stats.flushByFull++; Execute(); }
    // Com a GPU, envia a lista aos pedaços durante o quadro: ela desenha enquanto a CPU segue.
    else if (g_backend == Backend::Vulkan && g_commands.size() >= kGpuChunk) { g_stats.gpuChunks++; Execute(); }
    const bool open = !g_ops.empty() && g_ops.back().kind == OpKind::Draw && g_ops.back().open;
    if (open && hazard) {
        g_stats.flushByHazard++;
        SealDraws();
    }
    if (!(!g_ops.empty() && g_ops.back().kind == OpKind::Draw && g_ops.back().open)) {
        if (knownTarget) { knownTarget = false; collectTarget(); }
        if (knownTexture >= 0) { knownTexture = -1; collectTexture(); }
        Op& op = PushOp(OpKind::Draw);
        op.open = true;
        op.first = uint32_t(g_commands.size());
        op.readFirst = uint32_t(g_drawnReads.size());
        if (++g_generation == 0) { std::memset(g_blockGen, 0, sizeof g_blockGen); std::memset(g_blockReadGen, 0, sizeof g_blockReadGen); g_generation = 1; }
    }
    g_commands.push_back(Command{0, type, {v[0], v[1], v[2]}, {box.x0, box.y0, box.x1, box.y1}});
    g_ops.back().count++;
    g_ops.back().area += uint64_t(box.x1 - box.x0 + 1) * uint64_t(box.y1 - box.y0 + 1);
    const uint32_t now = g_generation;
    for (uint16_t b : fbBlocks) { g_blockGen[b] = now; g_blockLayout[b] = fbId; g_blockWritten[b] = g_clutClock; g_blockDrawn[b] = true; }
    if (writesZ) for (uint16_t b : zBlocks) { g_blockGen[b] = now; g_blockLayout[b] = zId; g_blockWritten[b] = g_clutClock; g_blockDrawn[b] = true; }
    // Desenho que lê a própria saída (efeitos de borrão sobre o mesmo buffer): a textura vem do
    // instantâneo da VRAM tirado antes do lote, nos dois backends (sem corrida entre pixels).
    bool feedback = false, rendered = false;
    if (!knownTarget) {
        // Cor e profundidade no mesmo bloco (ou profundidade só lida sobre a cor) são risco a cada primitiva: não guarda.
        bool shared = false;
        if (writesFb && (writesZ || readsZ)) {
            for (uint16_t b : fbBlocks) shared |= g_blockLayout[b] != fbId;
            for (uint16_t b : zBlocks) shared |= g_blockGen[b] == now && g_blockLayout[b] != zId;
        }
        g_coveredTarget.Begin(d.fpsm, d.zpsm);
        if (!shared) g_coveredTarget.Add(g_coveredTarget.Blocks(box), false, false);
    }
    if (knownTexture >= 0) {
        rendered = g_coveredTexture.rendered[knownTexture];
    } else if (d.tme) {
        rendered = !texBlocks.empty() && g_blockDrawn[texBlocks[texBlocks.size() / 2]];
        for (uint16_t b : texBlocks)
            if (g_blockGen[b] == now) { feedback = true; break; }
        if (rendered || feedback) {
            for (uint16_t b : texBlocks)
                if (g_blockDrawn[b] && g_blockReadGen[b] != now) { g_drawnReads.push_back(b); g_ops.back().readCount++; }
        }
        if (feedback) {
            Op& op = g_ops.back();
            if (!op.snapshot) { op.snapLo = kBlocks; op.snapHi = 0; }
            op.snapshot = true;
            for (uint16_t b : texBlocks) { op.snapLo = std::min<uint32_t>(op.snapLo, b); op.snapHi = std::max<uint32_t>(op.snapHi, b + 1u); }
            g_stats.feedbackDraws++;
        } else {
            bool anyDrawn = false;
            for (uint16_t b : texBlocks) { g_blockReadGen[b] = now; anyDrawn |= g_blockDrawn[b]; }
            g_coveredTexture.Begin(d.tex.psm, d.tex.psm);
            g_coveredTexture.Add(g_coveredTexture.Blocks(texRect), anyDrawn, rendered);
        }
    }
    static uint32_t lastId = 0;
    if (g_draws.empty() || lastId != g_drawId || g_draws.back().tex.feedback != feedback || g_draws.back().tex.rendered != rendered) {
        lastId = g_drawId;
        g_draws.push_back(d);
        g_draws.back().tex.feedback = feedback;
        g_draws.back().tex.rendered = rendered;
    }
    g_commands.back().draw = uint32_t(g_draws.size() - 1);
}

uint64_t Attributes() { return Bits(g.prmodecont, 0, 1) ? g.prim : ((g.prim & 7) | (g.prmode & ~7ull)); }

void Kick(bool drawing, uint32_t x, uint32_t y, uint32_t z, uint8_t fog)
{
    const uint64_t attrs = Attributes();
    const Context& c = g.ctx[Bits(attrs, 9, 1)];
    Vertex vx;
    vx.x = (float(x) - float(Bits(c.xyoffset, 0, 16))) / 16.0f;
    vx.y = (float(y) - float(Bits(c.xyoffset, 32, 16))) / 16.0f;
    vx.z = z;
    vx.r = g.r; vx.g = g.g; vx.b = g.b; vx.a = g.a;
    vx.s = g.s; vx.t = g.t; vx.q = g.q;
    vx.u = g.u; vx.v = g.v;
    vx.f = fog;
    const uint32_t type = Bits(g.prim, 0, 3);
    int need = 0;
    switch (type) {
    case 0: need = 1; break;
    case 1: case 2: case 6: need = 2; break;
    case 3: case 4: case 5: need = 3; break;
    default: g.count = 0; return;
    }
    g.queue[g.count++] = vx;
    if (g.count < need) return;
    if (drawing && g_enabled) {
        g_stats.primitives++;
        static Draw cached;
        static uint32_t cachedSerial = 0;
        static uint64_t cachedAttrs = 0;
        if (cachedSerial != g_stateSerial || cachedAttrs != attrs) {
            cached = MakeDraw(attrs);
            cachedSerial = g_stateSerial;
            cachedAttrs = attrs;
            g_drawId++;
        }
        Enqueue(cached, type, g.queue);
    }
    switch (type) {
    case 0: case 1: case 3: case 6: g.count = 0; break;
    case 2: g.queue[0] = g.queue[1]; g.count = 1; break;
    case 4: g.queue[0] = g.queue[1]; g.queue[1] = g.queue[2]; g.count = 2; break;
    case 5: g.queue[1] = g.queue[2]; g.count = 2; break;
    }
}

// ---------------------------------------------------------------- transferências

void ExecCopy(const Op& op)
{
    const uint32_t sbp = Bits(op.bitbltbuf, 0, 14), sbw = Bits(op.bitbltbuf, 16, 6), spsm = Bits(op.bitbltbuf, 24, 6);
    const uint32_t dbp = Bits(op.bitbltbuf, 32, 14), dbw = Bits(op.bitbltbuf, 48, 6), dpsm = Bits(op.bitbltbuf, 56, 6);
    const uint32_t ssax = Bits(op.trxpos, 0, 11), ssay = Bits(op.trxpos, 16, 11);
    const uint32_t dsax = Bits(op.trxpos, 32, 11), dsay = Bits(op.trxpos, 48, 11), dir = Bits(op.trxpos, 59, 2);
    const uint32_t w = Bits(op.trxreg, 0, 12), h = Bits(op.trxreg, 32, 12);
    for (uint32_t j = 0; j < h; j++) {
        const uint32_t yy = (dir & 2) ? h - 1 - j : j;
        for (uint32_t i = 0; i < w; i++) {
            const uint32_t xx = (dir & 1) ? w - 1 - i : i;
            GsWritePixel(dpsm, dbp, dbw, (dsax + xx) & 2047, (dsay + yy) & 2047,
                         GsReadPixel(spsm, sbp, sbw, (ssax + xx) & 2047, (ssay + yy) & 2047));
        }
    }
}

// Bits por pixel de um envio (0 = formato sem suporte).
uint32_t TransferBits(uint32_t psm)
{
    switch (psm) {
    case kPsmCt32: case kPsmZ32: return 32;
    case kPsmCt24: case kPsmZ24: return 24;
    case kPsmCt16: case kPsmCt16S: case kPsmZ16: case kPsmZ16S: return 16;
    case kPsmT8: case kPsmT8H: return 8;
    case kPsmT4: case kPsmT4HL: case kPsmT4HH: return 4;
    default: return 0;
    }
}

void ExecUpload(const Op& op)
{
    const uint32_t dbp = Bits(op.bitbltbuf, 32, 14), dbw = Bits(op.bitbltbuf, 48, 6), dpsm = Bits(op.bitbltbuf, 56, 6);
    const uint32_t dsax = Bits(op.trxpos, 32, 11), dsay = Bits(op.trxpos, 48, 11);
    const uint32_t w = Bits(op.trxreg, 0, 12), h = Bits(op.trxreg, 32, 12);
    const uint32_t bits = TransferBits(dpsm);
    if (!bits || !w) return;
    const uint8_t* p = g_payload.data() + op.first;
    if (GsWriteBlocks(dpsm, dbp, dbw, dsax, dsay, w, h, p, op.count)) return;
    const uint64_t pixels = std::min<uint64_t>(uint64_t(w) * h, uint64_t(op.count) * 8 / bits);
    for (uint64_t i = 0; i < pixels; i++) {
        uint32_t v;
        switch (bits) {
        case 32: std::memcpy(&v, p + i * 4, 4); break;
        case 24: v = uint32_t(p[i * 3]) | (uint32_t(p[i * 3 + 1]) << 8) | (uint32_t(p[i * 3 + 2]) << 16); break;
        case 16: { uint16_t h16; std::memcpy(&h16, p + i * 2, 2); v = h16; break; }
        case 8: v = p[i]; break;
        default: v = (p[i / 2] >> ((i & 1) * 4)) & 0xF; break;
        }
        const uint32_t x = uint32_t(i % w), y = uint32_t(i / w);
        GsWritePixel(dpsm, dbp, dbw, (dsax + x) & 2047, (dsay + y) & 2047, v);
    }
}

// A área que um envio ou cópia escreve invalida as paletas que vieram dela.
void MarkTransferWritten()
{
    const uint32_t x = Bits(g.trxpos, 32, 11), y = Bits(g.trxpos, 48, 11), w = Bits(g.trxreg, 0, 12), h = Bits(g.trxreg, 32, 12);
    if (!w || !h) return;
    g_uploadClock++;
    if (x + w > 2048 || y + h > 2048) { ClutVramChanged(); return; }
    AnyBlock(Bits(g.bitbltbuf, 56, 6), Bits(g.bitbltbuf, 32, 14), Bits(g.bitbltbuf, 48, 6), Rect{int(x), int(y), int(x + w - 1), int(y + h - 1)},
             [](uint32_t b) { g_blockWritten[b] = g_clutClock; g_blockDrawn[b] = false; g_blockUpload[b] = g_uploadClock; return false; });
}

void StartTransfer()
{
    const uint32_t xdir = Bits(g.trxdir, 0, 2);
    g.transferring = false;
    g_uploadRemaining = 0;
    if (xdir == 0) {
        const uint32_t dpsm = Bits(g.bitbltbuf, 56, 6);
        const uint32_t bits = TransferBits(dpsm);
        const uint64_t w = Bits(g.trxreg, 0, 12), h = Bits(g.trxreg, 32, 12);
        g_stats.transfers++;
        if (!bits) { g_stats.unsupported++; return; }
        if (g_payload.size() + (w * h * bits + 7) / 8 > kMaxPayload) Execute();
        Op& op = PushOp(OpKind::Upload);
        MarkTransferWritten();
        op.bitbltbuf = g.bitbltbuf;
        op.trxpos = g.trxpos;
        op.trxreg = g.trxreg;
        op.first = uint32_t(g_payload.size());
        g_uploadRemaining = (w * h * bits + 7) / 8;
        g.transferring = g_uploadRemaining > 0;
    } else if (xdir == 2) {
        g_stats.localCopies++;
        if (!GsPsmKnown(Bits(g.bitbltbuf, 24, 6)) || !GsPsmKnown(Bits(g.bitbltbuf, 56, 6))) { g_stats.unsupported++; return; }
        Op& op = PushOp(OpKind::Copy);
        MarkTransferWritten();
        op.bitbltbuf = g.bitbltbuf;
        op.trxpos = g.trxpos;
        op.trxreg = g.trxreg;
    } else if (xdir == 1) {
        g_stats.unsupported++;  // VRAM → EE: não usado pelo jogo até aqui
    }
}

// Dados do envio em andamento (do IMAGE ou do HWREG).
void AppendTransfer(const uint8_t* data, uint32_t bytes)
{
    if (!g.transferring) return;
    const uint32_t take = uint32_t(std::min<uint64_t>(bytes, g_uploadRemaining));
    // O envio aberto é sempre a última operação (nada mais entra no meio de um IMAGE).
    if (g_ops.empty() || g_ops.back().kind != OpKind::Upload) { g.transferring = false; return; }
    g_payload.insert(g_payload.end(), data, data + take);
    g_ops.back().count += take;
    g_uploadRemaining -= take;
    if (!g_uploadRemaining) {
        g.transferring = false;
        if (ShadowVram()) ExecUpload(g_ops.back());
    }
}

}  // namespace

void GsRasterWriteImage(const uint8_t* q)
{
    g_stats.transferBytes += 16;
    AppendTransfer(q, 16);
}

void GsRasterWriteReg(uint8_t address, uint64_t v)
{
    if (g_dumpRegs) PortGsDumpReg(address, v);
    // Dados de vértice (RGBAQ, ST, UV, XYZ*, FOG) e HWREG não mudam o estado do desenho.
    if (address > 0x05 && address != 0x0A && address != 0x0C && address != 0x0D && address != 0x54) g_stateSerial++;
    else if (address == 0x00) g_stateSerial++;
    switch (address) {
    case 0x00:  // PRIM
        g.prim = v;
        g.count = 0;
        break;
    case 0x01: g.r = uint8_t(v); g.g = uint8_t(v >> 8); g.b = uint8_t(v >> 16); g.a = uint8_t(v >> 24);
        { uint32_t qb = uint32_t(v >> 32); std::memcpy(&g.q, &qb, 4); } break;
    case 0x02: { uint32_t s = uint32_t(v), t = uint32_t(v >> 32); std::memcpy(&g.s, &s, 4); std::memcpy(&g.t, &t, 4); } break;
    case 0x03: g.u = float(Bits(v, 0, 14)) / 16.0f; g.v = float(Bits(v, 16, 14)) / 16.0f; break;
    case 0x04: Kick(true, Bits(v, 0, 16), Bits(v, 16, 16), Bits(v, 32, 24), uint8_t(v >> 56)); break;   // XYZF2
    case 0x05: Kick(true, Bits(v, 0, 16), Bits(v, 16, 16), uint32_t(v >> 32), g.fog); break;              // XYZ2
    case 0x0C: Kick(false, Bits(v, 0, 16), Bits(v, 16, 16), Bits(v, 32, 24), uint8_t(v >> 56)); break;  // XYZF3
    case 0x0D: Kick(false, Bits(v, 0, 16), Bits(v, 16, 16), uint32_t(v >> 32), g.fog); break;             // XYZ3
    case 0x06: case 0x07: g.ctx[address - 0x06].tex0 = v; LoadClut(v); break;
    case 0x08: case 0x09: g.ctx[address - 0x08].clamp = v; break;
    case 0x0A: g.fog = uint8_t(v >> 56); break;
    case 0x14: case 0x15: g.ctx[address - 0x14].tex1 = v; break;
    case 0x16: case 0x17: {  // TEX2: só PSM e os campos da CLUT
        uint64_t& t = g.ctx[address - 0x16].tex0;
        const uint64_t mask = (0x3Full << 20) | (~0ull << 37);
        t = (t & ~mask) | (v & mask);
        LoadClut(t);
        break;
    }
    case 0x18: case 0x19: g.ctx[address - 0x18].xyoffset = v; break;
    case 0x1A: g.prmodecont = v; break;
    case 0x1B: g.prmode = v; break;
    case 0x1C: g.texclut = v; break;
    case 0x22: g.scanmsk = v; break;
    case 0x3B: g.texa = v; break;
    case 0x3D: g.fogcol = v; break;
    case 0x40: case 0x41: g.ctx[address - 0x40].scissor = v; break;
    case 0x42: case 0x43: g.ctx[address - 0x42].alpha = v; break;
    case 0x44: g.dimx = v; break;
    case 0x45: g.dthe = v; break;
    case 0x46: g.colclamp = v; break;
    case 0x47: case 0x48: g.ctx[address - 0x47].test = v; break;
    case 0x49: g.pabe = v; break;
    case 0x4A: case 0x4B: g.ctx[address - 0x4A].fba = v; break;
    case 0x4C: case 0x4D: g.ctx[address - 0x4C].frame = v; break;
    case 0x4E: case 0x4F: g.ctx[address - 0x4E].zbuf = v; break;
    case 0x50: g.bitbltbuf = v; break;
    case 0x51: g.trxpos = v; break;
    case 0x52: g.trxreg = v; break;
    case 0x53: g.trxdir = v; StartTransfer(); break;
    case 0x54: {  // HWREG: 8 bytes de dados do envio por registrador
        uint8_t q[8];
        std::memcpy(q, &v, 8);
        AppendTransfer(q, 8);
        break;
    }
    default: break;  // TEXFLUSH, MIPTBP, SIGNAL/FINISH/LABEL (tratados em gs.cpp) etc.
    }
}

void GsRasterWritePacked(uint8_t descriptor, const uint8_t* q)
{
    uint32_t w[4];
    std::memcpy(w, q, 16);
    switch (descriptor) {
    case 0x0: GsRasterWriteReg(0x00, w[0] & 0x7FF); break;
    case 0x1:
        g.r = uint8_t(w[0]); g.g = uint8_t(w[1]); g.b = uint8_t(w[2]); g.a = uint8_t(w[3]);
        // Q vem do último ST do PACKED (guardado em g.q pelo descritor 2).
        break;
    case 0x2: std::memcpy(&g.s, &w[0], 4); std::memcpy(&g.t, &w[1], 4); std::memcpy(&g.q, &w[2], 4); break;
    case 0x3: g.u = float(w[0] & 0x3FFF) / 16.0f; g.v = float(w[1] & 0x3FFF) / 16.0f; break;
    case 0x4: {  // XYZF2 (ADC no bit 111 → XYZF3)
        const bool adc = (w[3] >> 15) & 1;
        Kick(!adc, w[0] & 0xFFFF, w[1] & 0xFFFF, (w[2] >> 4) & 0xFFFFFF, uint8_t((w[3] >> 4) & 0xFF));
        break;
    }
    case 0x5: {
        const bool adc = (w[3] >> 15) & 1;
        Kick(!adc, w[0] & 0xFFFF, w[1] & 0xFFFF, w[2], g.fog);
        break;
    }
    case 0x6: case 0x7: case 0x8: case 0x9: {
        uint64_t v;
        std::memcpy(&v, q, 8);
        GsRasterWriteReg(uint8_t(descriptor), v);
        break;
    }
    case 0xA: g.fog = uint8_t((w[3] >> 4) & 0xFF); break;
    case 0xC: Kick(false, w[0] & 0xFFFF, w[1] & 0xFFFF, (w[2] >> 4) & 0xFFFFFF, uint8_t((w[3] >> 4) & 0xFF)); break;
    case 0xD: Kick(false, w[0] & 0xFFFF, w[1] & 0xFFFF, w[2], g.fog); break;
    default: break;  // 0xB reservado, 0xF NOP
    }
}

void GsRasterReset()
{
    PortGsThreadSync();
    Execute();
    g_slots.assign(1, std::array<uint32_t, 256>{});
    g_curSlot = 0;
    g_slotCount = 1;
    g_clutStates.clear();
    ClutVramChanged();
    g = State{};
    g_stateSerial++;
    g_stats = GsRasterStats{};
}

void GsRasterVramChanged()
{
    ClutVramChanged();
    if (g_backend != Backend::Cpu) GsVkWriteVram(g_gsVram);
    for (Surface& s : g_surfaces) {  // vale o que a CPU escreveu
        std::fill(s.dirty.begin(), s.dirty.end(), uint8_t(0));
        std::fill(s.stale.begin(), s.stale.end(), uint8_t(1));
        s.dirtyCount = 0;
    }
}

static void ReadScale()
{
    g_scaleX = int(GsVkScaleX());
    g_scaleY = int(GsVkScaleY());
}

void GsRasterApplyScale()
{
    if (g_backend != Backend::Vulkan) return;
    int x = 1, y = 1;
    GsVkWantedScale(&x, &y);
    if (x != g_scaleX || y != g_scaleY) SubmitExports(true);  // a troca guarda a VRAM
    if (GsVkApplyScale()) ReadScale();
}

void GsRasterEnable(bool on)
{
    g_enabled = on;
    static bool chosen = false;
    if (!on || chosen) return;
    chosen = true;
    const char* v = std::getenv("SLY_GS");
    const std::string mode = v ? v : "vulkan";  // padrão: GPU, com a CPU de reserva
    if (mode == "vulkan" || mode == "verify") {
        if (GsVkInit(mode == "verify" || std::getenv("SLY_DISPLAY_VERIFY"), mode == "vulkan" && GsTexturesHavePack())) {
            GsVkWriteVram(g_gsVram);
            g_backend = mode == "vulkan" ? Backend::Vulkan : Backend::Verify;
            ReadScale();
        } else {
            std::fprintf(stderr, "[gs] Vulkan indisponível: desenho na CPU\n");
        }
    }
}
bool GsRasterEnabled() { return g_enabled; }
const GsRasterStats& GsRasterGetStats()
{
    g_stats.pixelsTested = g_tested;
    g_stats.pixelsWritten = g_written;
    return g_stats;
}

void GsRasterFlushRange(uint32_t firstWord, uint32_t words)
{
    PortGsThreadSync();
    if (!g_ops.empty()) g_stats.flushByRead++;
    Execute();
    if (g_backend == Backend::Vulkan) {  // a CPU vai ler a VRAM: espera a GPU e traz a cópia do trecho
        const auto t0 = std::chrono::steady_clock::now();
        SubmitExports(true);
        GsVkReadVramRange(g_gsVram, firstWord, words);
        g_stats.gpuRunSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
}

void GsRasterFlush() { GsRasterFlushRange(0, 1u << 20); }

bool GsRasterOnGpu() { return g_enabled && g_backend == Backend::Vulkan; }

void GsRasterSubmit()
{
    if (g_ops.empty()) { SubmitExports(false); return; }
    g_showing = true;
    Execute();
    g_showing = false;
}

const char* GsRasterDescribe()
{
    static char text[320];
    std::snprintf(text, sizeof text, "ctx1 frame=%llX zbuf=%llX test=%llX scissor=%llX xyoff=%llX | ctx2 frame=%llX | prim=%llX",
                  (unsigned long long)g.ctx[0].frame, (unsigned long long)g.ctx[0].zbuf, (unsigned long long)g.ctx[0].test,
                  (unsigned long long)g.ctx[0].scissor, (unsigned long long)g.ctx[0].xyoffset,
                  (unsigned long long)g.ctx[1].frame, (unsigned long long)g.prim);
    return text;
}
