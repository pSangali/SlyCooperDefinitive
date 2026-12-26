// SlyCooperDefinitive — memória de vídeo do GS (4 MB) com o arranjo do PS2.
//
// A VRAM é dividida em páginas de 8 KB (2048 palavras), cada uma com 32 blocos de 256 bytes. O
// tamanho da página em pixels depende do formato: PSMCT32 64x32, PSMCT16 64x64, PSMT8 128x64,
// PSMT4 128x128. Dentro da página os blocos seguem uma tabela própria de cada formato, e dentro do
// bloco os pixels seguem a ordem das colunas (4 colunas de 64 bytes por bloco). As tabelas abaixo
// são as do GS User's Manual (seção de "Memory arrangement"); o teste test_gs_memory confere que
// cada uma é uma permutação e que os formatos de 8 e 4 bits caem nas mesmas colunas que o de 32.
#include "port_gs_raster.h"
#include <cstring>

uint32_t g_gsVram[1024 * 1024];

namespace {

constexpr uint8_t kBlock32[4][8] = {
    {0, 1, 4, 5, 16, 17, 20, 21},
    {2, 3, 6, 7, 18, 19, 22, 23},
    {8, 9, 12, 13, 24, 25, 28, 29},
    {10, 11, 14, 15, 26, 27, 30, 31},
};
constexpr uint8_t kBlock32Z[4][8] = {
    {24, 25, 28, 29, 8, 9, 12, 13},
    {26, 27, 30, 31, 10, 11, 14, 15},
    {16, 17, 20, 21, 0, 1, 4, 5},
    {18, 19, 22, 23, 2, 3, 6, 7},
};
constexpr uint8_t kBlock16[8][4] = {
    {0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
    {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31},
};
constexpr uint8_t kBlock16S[8][4] = {
    {0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
    {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31},
};
constexpr uint8_t kBlock16Z[8][4] = {
    {24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23},
    {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7},
};
constexpr uint8_t kBlock16SZ[8][4] = {
    {24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3},
    {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7},
};
constexpr uint8_t kBlock8[4][8] = {
    {0, 1, 4, 5, 16, 17, 20, 21},
    {2, 3, 6, 7, 18, 19, 22, 23},
    {8, 9, 12, 13, 24, 25, 28, 29},
    {10, 11, 14, 15, 26, 27, 30, 31},
};
constexpr uint8_t kBlock4[8][4] = {
    {0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
    {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31},
};

constexpr uint8_t kColumn32[8][8] = {
    {0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15},
    {16, 17, 20, 21, 24, 25, 28, 29}, {18, 19, 22, 23, 26, 27, 30, 31},
    {32, 33, 36, 37, 40, 41, 44, 45}, {34, 35, 38, 39, 42, 43, 46, 47},
    {48, 49, 52, 53, 56, 57, 60, 61}, {50, 51, 54, 55, 58, 59, 62, 63},
};
constexpr uint8_t kColumn16[8][16] = {
    {0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27},
    {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31},
    {32, 34, 40, 42, 48, 50, 56, 58, 33, 35, 41, 43, 49, 51, 57, 59},
    {36, 38, 44, 46, 52, 54, 60, 62, 37, 39, 45, 47, 53, 55, 61, 63},
    {64, 66, 72, 74, 80, 82, 88, 90, 65, 67, 73, 75, 81, 83, 89, 91},
    {68, 70, 76, 78, 84, 86, 92, 94, 69, 71, 77, 79, 85, 87, 93, 95},
    {96, 98, 104, 106, 112, 114, 120, 122, 97, 99, 105, 107, 113, 115, 121, 123},
    {100, 102, 108, 110, 116, 118, 124, 126, 101, 103, 109, 111, 117, 119, 125, 127},
};
constexpr uint8_t kColumn8[16][16] = {
    {0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54},
    {8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62},
    {33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23},
    {41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31},
    {96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86},
    {104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94},
    {65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119},
    {73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127},
    {128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182},
    {136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190},
    {161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151},
    {169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159},
    {224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214},
    {232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222},
    {193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247},
    {201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255},
};
constexpr uint16_t kColumn4[16][32] = {
    {0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110},
    {16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126},
    {65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47},
    {81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63},
    {192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174},
    {208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190},
    {129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239},
    {145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255},
    {256, 264, 288, 296, 320, 328, 352, 360, 258, 266, 290, 298, 322, 330, 354, 362, 260, 268, 292, 300, 324, 332, 356, 364, 262, 270, 294, 302, 326, 334, 358, 366},
    {272, 280, 304, 312, 336, 344, 368, 376, 274, 282, 306, 314, 338, 346, 370, 378, 276, 284, 308, 316, 340, 348, 372, 380, 278, 286, 310, 318, 342, 350, 374, 382},
    {321, 329, 353, 361, 257, 265, 289, 297, 323, 331, 355, 363, 259, 267, 291, 299, 325, 333, 357, 365, 261, 269, 293, 301, 327, 335, 359, 367, 263, 271, 295, 303},
    {337, 345, 369, 377, 273, 281, 305, 313, 339, 347, 371, 379, 275, 283, 307, 315, 341, 349, 373, 381, 277, 285, 309, 317, 343, 351, 375, 383, 279, 287, 311, 319},
    {448, 456, 480, 488, 384, 392, 416, 424, 450, 458, 482, 490, 386, 394, 418, 426, 452, 460, 484, 492, 388, 396, 420, 428, 454, 462, 486, 494, 390, 398, 422, 430},
    {464, 472, 496, 504, 400, 408, 432, 440, 466, 474, 498, 506, 402, 410, 434, 442, 468, 476, 500, 508, 404, 412, 436, 444, 470, 478, 502, 510, 406, 414, 438, 446},
    {385, 393, 417, 425, 449, 457, 481, 489, 387, 395, 419, 427, 451, 459, 483, 491, 389, 397, 421, 429, 453, 461, 485, 493, 391, 399, 423, 431, 455, 463, 487, 495},
    {401, 409, 433, 441, 465, 473, 497, 505, 403, 411, 435, 443, 467, 475, 499, 507, 405, 413, 437, 445, 469, 477, 501, 509, 407, 415, 439, 447, 471, 479, 503, 511},
};

constexpr uint32_t kWordMask = 1024 * 1024 - 1;

inline uint32_t Wide(uint32_t bw) { return (bw + 1) >> 1; }  // T8/T4: páginas de 128 pixels de largura

}  // namespace

uint32_t GsAddr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    const uint32_t page = (y >> 5) * bw + (x >> 6);
    const uint32_t block = bp + page * 32 + kBlock32[(y >> 3) & 3][(x >> 3) & 7];
    return (block * 64 + kColumn32[y & 7][x & 7]) & kWordMask;
}

uint32_t GsAddr32Z(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    const uint32_t page = (y >> 5) * bw + (x >> 6);
    const uint32_t block = bp + page * 32 + kBlock32Z[(y >> 3) & 3][(x >> 3) & 7];
    return (block * 64 + kColumn32[y & 7][x & 7]) & kWordMask;
}

static uint32_t Addr16With(const uint8_t (&table)[8][4], uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    const uint32_t page = (y >> 6) * bw + (x >> 6);
    const uint32_t block = bp + page * 32 + table[(y >> 3) & 7][(x >> 4) & 3];
    return (block * 128 + kColumn16[y & 7][x & 15]) & (kWordMask * 2 + 1);
}

uint32_t GsAddr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) { return Addr16With(kBlock16, bp, bw, x, y); }
uint32_t GsAddr16S(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) { return Addr16With(kBlock16S, bp, bw, x, y); }
uint32_t GsAddr16Z(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) { return Addr16With(kBlock16Z, bp, bw, x, y); }
uint32_t GsAddr16SZ(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) { return Addr16With(kBlock16SZ, bp, bw, x, y); }

uint32_t GsAddr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    const uint32_t page = (y >> 6) * Wide(bw) + (x >> 7);
    const uint32_t block = bp + page * 32 + kBlock8[(y >> 4) & 3][(x >> 4) & 7];
    return (block * 256 + kColumn8[y & 15][x & 15]) & (kWordMask * 4 + 3);
}

uint32_t GsAddr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    const uint32_t page = (y >> 7) * Wide(bw) + (x >> 7);
    const uint32_t block = bp + page * 32 + kBlock4[(y >> 4) & 7][(x >> 5) & 3];
    return (block * 512 + kColumn4[y & 15][x & 31]) & (kWordMask * 8 + 7);
}

bool GsPsmKnown(uint32_t psm)
{
    switch (psm) {
    case kPsmCt32: case kPsmCt24: case kPsmCt16: case kPsmCt16S: case kPsmT8: case kPsmT4: case kPsmT8H:
    case kPsmT4HL: case kPsmT4HH: case kPsmZ32: case kPsmZ24: case kPsmZ16: case kPsmZ16S:
        return true;
    default:
        return false;
    }
}

// Só o bloco (256 bytes) de um pixel, sem a coluna: usado no rastreio de riscos da fila.
uint32_t GsBlockOf(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    x &= 2047;
    y &= 2047;
    switch (psm) {
    case kPsmCt16: return (bp + ((y >> 6) * bw + (x >> 6)) * 32 + kBlock16[(y >> 3) & 7][(x >> 4) & 3]) & 0x3FFF;
    case kPsmCt16S: return (bp + ((y >> 6) * bw + (x >> 6)) * 32 + kBlock16S[(y >> 3) & 7][(x >> 4) & 3]) & 0x3FFF;
    case kPsmZ16: return (bp + ((y >> 6) * bw + (x >> 6)) * 32 + kBlock16Z[(y >> 3) & 7][(x >> 4) & 3]) & 0x3FFF;
    case kPsmZ16S: return (bp + ((y >> 6) * bw + (x >> 6)) * 32 + kBlock16SZ[(y >> 3) & 7][(x >> 4) & 3]) & 0x3FFF;
    case kPsmT8: return (bp + ((y >> 6) * Wide(bw) + (x >> 7)) * 32 + kBlock8[(y >> 4) & 3][(x >> 4) & 7]) & 0x3FFF;
    case kPsmT4: return (bp + ((y >> 7) * Wide(bw) + (x >> 7)) * 32 + kBlock4[(y >> 4) & 7][(x >> 5) & 3]) & 0x3FFF;
    case kPsmZ32: case kPsmZ24: return (bp + ((y >> 5) * bw + (x >> 6)) * 32 + kBlock32Z[(y >> 3) & 3][(x >> 3) & 7]) & 0x3FFF;
    default: return (bp + ((y >> 5) * bw + (x >> 6)) * 32 + kBlock32[(y >> 3) & 3][(x >> 3) & 7]) & 0x3FFF;
    }
}

// Blocos de um retângulo (em pixels, inclusivo), na ordem linha a linha de GsBlockOf: o formato, a
// tabela e os deslocamentos são resolvidos uma vez.
size_t GsCollectBlocks(uint32_t psm, uint32_t bp, uint32_t bw, int x0, int y0, int x1, int y1, uint16_t* out, size_t max)
{
    const uint8_t* table;
    int cols, rowShift, rowMask, colShift, colMask, pageShiftX, pageShiftY, blockW, blockH;
    uint32_t pagesWide = bw;
    switch (psm) {
    case kPsmCt16: case kPsmCt16S: case kPsmZ16: case kPsmZ16S:
        table = psm == kPsmCt16 ? &kBlock16[0][0] : psm == kPsmCt16S ? &kBlock16S[0][0] : psm == kPsmZ16 ? &kBlock16Z[0][0] : &kBlock16SZ[0][0];
        cols = 4; rowShift = 3; rowMask = 7; colShift = 4; colMask = 3; pageShiftX = 6; pageShiftY = 6; blockW = 16; blockH = 8;
        break;
    case kPsmT8:
        table = &kBlock8[0][0]; cols = 8; rowShift = 4; rowMask = 3; colShift = 4; colMask = 7;
        pageShiftX = 7; pageShiftY = 6; blockW = 16; blockH = 16; pagesWide = Wide(bw);
        break;
    case kPsmT4:
        table = &kBlock4[0][0]; cols = 4; rowShift = 4; rowMask = 7; colShift = 5; colMask = 3;
        pageShiftX = 7; pageShiftY = 7; blockW = 32; blockH = 16; pagesWide = Wide(bw);
        break;
    case kPsmZ32: case kPsmZ24:
        table = &kBlock32Z[0][0]; cols = 8; rowShift = 3; rowMask = 3; colShift = 3; colMask = 7;
        pageShiftX = 6; pageShiftY = 5; blockW = 8; blockH = 8;
        break;
    default:
        table = &kBlock32[0][0]; cols = 8; rowShift = 3; rowMask = 3; colShift = 3; colMask = 7;
        pageShiftX = 6; pageShiftY = 5; blockW = 8; blockH = 8;
        break;
    }
    size_t n = 0;
    for (int y = y0 & ~(blockH - 1); y <= y1; y += blockH) {
        const uint32_t yy = uint32_t(y) & 2047;
        const uint8_t* row = table + ((yy >> rowShift) & uint32_t(rowMask)) * uint32_t(cols);
        const uint32_t rowBase = bp + (yy >> pageShiftY) * pagesWide * 32;
        for (int x = x0 & ~(blockW - 1); x <= x1; x += blockW) {
            const uint32_t xx = uint32_t(x) & 2047;
            if (n < max) out[n] = uint16_t((rowBase + (xx >> pageShiftX) * 32 + row[(xx >> colShift) & uint32_t(colMask)]) & 0x3FFF);
            n++;
        }
    }
    return n;
}

static inline uint16_t& Half(uint32_t a) { return reinterpret_cast<uint16_t*>(g_gsVram)[a]; }
static inline uint8_t& Byte(uint32_t a) { return reinterpret_cast<uint8_t*>(g_gsVram)[a]; }

uint32_t GsReadPixelFrom(const uint32_t* m, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    auto Half = [m](uint32_t a) -> uint32_t { return (m[a >> 1] >> ((a & 1) * 16)) & 0xFFFF; };
    auto Byte = [m](uint32_t a) -> uint32_t { return (m[a >> 2] >> ((a & 3) * 8)) & 0xFF; };
    switch (psm) {
    case kPsmCt32: return m[GsAddr32(bp, bw, x, y)];
    case kPsmCt24: return m[GsAddr32(bp, bw, x, y)] & 0xFFFFFF;
    case kPsmCt16: return Half(GsAddr16(bp, bw, x, y));
    case kPsmCt16S: return Half(GsAddr16S(bp, bw, x, y));
    case kPsmT8: return Byte(GsAddr8(bp, bw, x, y));
    case kPsmT4: { const uint32_t a = GsAddr4(bp, bw, x, y); return (Byte(a >> 1) >> ((a & 1) * 4)) & 0xF; }
    case kPsmT8H: return m[GsAddr32(bp, bw, x, y)] >> 24;
    case kPsmT4HL: return (m[GsAddr32(bp, bw, x, y)] >> 24) & 0xF;
    case kPsmT4HH: return m[GsAddr32(bp, bw, x, y)] >> 28;
    case kPsmZ32: return m[GsAddr32Z(bp, bw, x, y)];
    case kPsmZ24: return m[GsAddr32Z(bp, bw, x, y)] & 0xFFFFFF;
    case kPsmZ16: return Half(GsAddr16Z(bp, bw, x, y));
    case kPsmZ16S: return Half(GsAddr16SZ(bp, bw, x, y));
    default: return 0;
    }
}

uint32_t GsReadPixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    return GsReadPixelFrom(g_gsVram, psm, bp, bw, x, y);
}

// Retângulo de blocos inteiros vindo do EE (linhas em sequência), sem dar a volta na VRAM: uma tabela com a posição de
// cada texel no bloco. Falso se o caso é outro (quem chama vai pixel a pixel).
bool GsWriteBlocks(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, const uint8_t* data, size_t bytes)
{
    uint32_t cw, ch, bits;
    switch (psm) {
    case kPsmCt32: cw = 8; ch = 8; bits = 32; break;
    case kPsmT8: cw = 16; ch = 16; bits = 8; break;
    case kPsmT4: cw = 32; ch = 16; bits = 4; break;
    default: return false;
    }
    if (((x0 | w) & (cw - 1)) || ((y0 | h) & (ch - 1)) || x0 + w > 2048 || y0 + h > 2048 || bytes < size_t(w) * h * bits / 8) return false;
    // Posição de cada texel dentro do bloco, na unidade do formato (palavra, byte, nibble).
    static uint16_t in32[64], in8[256], in4[512];
    static const bool ready = [] {
        for (uint32_t i = 0; i < 64; i++) in32[i] = uint16_t(GsAddr32(0, 1, i % 8, i / 8));
        for (uint32_t i = 0; i < 256; i++) in8[i] = uint16_t(GsAddr8(0, 2, i % 16, i / 16));
        for (uint32_t i = 0; i < 512; i++) in4[i] = uint16_t(GsAddr4(0, 2, i % 32, i / 32));
        return true;
    }();
    (void)ready;
    const size_t stride = size_t(w) * bits / 8;
    for (uint32_t y = 0; y < h; y += ch)
        for (uint32_t x = 0; x < w; x += cw) {
            uint8_t* o = reinterpret_cast<uint8_t*>(g_gsVram + (GsBlockOf(psm, bp, bw, x0 + x, y0 + y) & 0x3FFF) * 64);
            const uint8_t* s = data + y * stride + size_t(x) * bits / 8;
            for (uint32_t j = 0; j < ch; j++, s += stride) {
                if (bits == 32) {
                    for (uint32_t i = 0; i < 8; i++) std::memcpy(o + in32[j * 8 + i] * 4, s + i * 4, 4);
                } else if (bits == 8) {
                    for (uint32_t i = 0; i < 16; i++) o[in8[j * 16 + i]] = s[i];
                } else {
                    for (uint32_t i = 0; i < 32; i++) {
                        const uint32_t a = in4[j * 32 + i], v = (s[i / 2] >> ((i & 1) * 4)) & 0xF;
                        uint8_t& b = o[a >> 1];
                        b = uint8_t(a & 1 ? (b & 0x0F) | (v << 4) : (b & 0xF0) | v);
                    }
                }
            }
        }
    return true;
}

void GsWritePixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v)
{
    switch (psm) {
    case kPsmCt32: g_gsVram[GsAddr32(bp, bw, x, y)] = v; return;
    case kPsmCt24: { uint32_t& w = g_gsVram[GsAddr32(bp, bw, x, y)]; w = (w & 0xFF000000u) | (v & 0xFFFFFF); return; }
    case kPsmCt16: Half(GsAddr16(bp, bw, x, y)) = uint16_t(v); return;
    case kPsmCt16S: Half(GsAddr16S(bp, bw, x, y)) = uint16_t(v); return;
    case kPsmT8: Byte(GsAddr8(bp, bw, x, y)) = uint8_t(v); return;
    case kPsmT4: {
        const uint32_t a = GsAddr4(bp, bw, x, y);
        uint8_t& b = Byte(a >> 1);
        b = (a & 1) ? uint8_t((b & 0x0F) | ((v & 0xF) << 4)) : uint8_t((b & 0xF0) | (v & 0xF));
        return;
    }
    case kPsmT8H: { uint32_t& w = g_gsVram[GsAddr32(bp, bw, x, y)]; w = (w & 0x00FFFFFFu) | (v << 24); return; }
    case kPsmT4HL: { uint32_t& w = g_gsVram[GsAddr32(bp, bw, x, y)]; w = (w & 0xF0FFFFFFu) | ((v & 0xF) << 24); return; }
    case kPsmT4HH: { uint32_t& w = g_gsVram[GsAddr32(bp, bw, x, y)]; w = (w & 0x0FFFFFFFu) | ((v & 0xF) << 28); return; }
    case kPsmZ32: g_gsVram[GsAddr32Z(bp, bw, x, y)] = v; return;
    case kPsmZ24: { uint32_t& w = g_gsVram[GsAddr32Z(bp, bw, x, y)]; w = (w & 0xFF000000u) | (v & 0xFFFFFF); return; }
    case kPsmZ16: Half(GsAddr16Z(bp, bw, x, y)) = uint16_t(v); return;
    case kPsmZ16S: Half(GsAddr16SZ(bp, bw, x, y)) = uint16_t(v); return;
    default: return;
    }
}
