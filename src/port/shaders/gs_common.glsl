// SlyCooperDefinitive — VRAM do GS na GPU: endereços com o arranjo do PS2 e leitura/escrita de pixel.
// Mesma lógica de src/port/gs_memory.cpp (as tabelas vêm de gs_tables.glsl, gerado dela).
// A VRAM é um buffer de 1M palavras de 32 bits no binding 0.

// Sem `coherent` (impediria o cache nas leituras de textura): num lote cada pixel é de uma invocação só, quem
// divide uma palavra usa atômicas, e entre despachos há barreira.
#ifdef GS_READONLY  // nos shaders de vértice e fragmento
#define GS_ACCESS readonly
#else
#define GS_ACCESS
#endif
layout(std430, binding = 0) GS_ACCESS buffer Vram { uint vram[]; };
// Rascunho: cópia da VRAM para texturas com feedback (gs_draw) ou pixels da cópia VRAM→VRAM (gs_copy).
layout(std430, binding = 3) GS_ACCESS buffer Scratch { uint scratch[]; };

// Resolução interna: kScaleX x kScaleY cópias da VRAM (planos), cada uma o GS inteiro desenhado com o ponto de
// amostra deslocado dentro do pixel; o quadro exibido junta todos. Com kExact (verify) o plano 0 é o do PS2, exato.
layout(constant_id = 0) const uint kScaleX = 1u;
layout(constant_id = 1) const uint kScaleY = 1u;
layout(constant_id = 2) const uint kExact = 0u;
const uint kPlaneWords = 1024u * 1024u;
uint gPlane = 0u, gBase = 0u;
bool Fine() { return kScaleX * kScaleY > 1u && (kExact == 0u || gPlane != 0u); }  // amostra livre do resultado do PS2
void SetPlane(uint p) { gPlane = p; gBase = p * kPlaneWords; }

#include "gs_tables.glsl"

const uint kPsmCt32 = 0x00u, kPsmCt24 = 0x01u, kPsmCt16 = 0x02u, kPsmCt16S = 0x0Au;
const uint kPsmT8 = 0x13u, kPsmT4 = 0x14u, kPsmT8H = 0x1Bu, kPsmT4HL = 0x24u, kPsmT4HH = 0x2Cu;
const uint kPsmZ32 = 0x30u, kPsmZ24 = 0x31u, kPsmZ16 = 0x32u, kPsmZ16S = 0x3Au;
const uint kWordMask = 1024u * 1024u - 1u;

uint Wide(uint bw) { return (bw + 1u) >> 1; }

// kBlock32/kBlock8 [y & 3][x & 7], kBlock4/kBlock16 [y & 7][x & 3] e kColumn32 [y & 7][x & 7] são bits entrelaçados:
// a conta sai mais barata que a tabela. As outras (kBlock16*, kColumn16/8/4 de gs_memory.cpp) também são só XOR de
// bits. Uma tabela constante indexada, em GLSL, vira uma cópia inteira dela a cada consulta: era quase todo o custo
// de desenhar.
uvec4 Block32(uvec4 x, uvec4 y) { return (x & 1u) | ((y & 1u) << 1) | ((x & 2u) << 1) | ((y & 2u) << 2) | ((x & 4u) << 2); }
uvec4 Block4(uvec4 x, uvec4 y) { return (y & 1u) | ((x & 1u) << 1) | ((y & 2u) << 1) | ((x & 2u) << 2) | ((y & 4u) << 2); }
uvec4 Column32(uvec4 x, uvec4 y) { return (x & 1u) | ((y & 1u) << 1) | ((x & 6u) << 1) | ((y & 6u) << 3); }

uvec4 Block16(uint table, uvec4 x, uvec4 y)
{
    uvec4 b = (table & 1u) == 0u ? Block4(x, y)
                                : (y & 1u) | ((x & 1u) << 1) | (y & 4u) | ((y & 2u) << 2) | ((x & 2u) << 3);
    return table >= 2u ? b ^ 24u : b;
}
uvec4 Column16(uvec4 x, uvec4 y) { return ((x & 1u) << 1) ^ ((x & 6u) << 2) ^ ((x & 8u) >> 3) ^ ((y & 1u) << 2) ^ ((y & 6u) << 4); }
uvec4 Column8(uvec4 x, uvec4 y) { return ((x & 1u) << 2) ^ ((x & 6u) << 3) ^ ((x & 8u) >> 2) ^ ((y & 1u) << 3) ^ (((y >> 1) & 1u) * 33u) ^ (((y >> 2) & 1u) * 96u) ^ ((y & 8u) << 4); }
uvec4 Column4(uvec4 x, uvec4 y) { return ((x & 1u) << 3) ^ ((x & 6u) << 4) ^ ((x & 24u) >> 2) ^ ((y & 1u) << 4) ^ (((y >> 1) & 1u) * 65u) ^ (((y >> 2) & 1u) * 192u) ^ ((y & 8u) << 5); }

uvec4 Addr32(uint bp, uint bw, uvec4 x, uvec4 y)
{
    uvec4 page = (y >> 5) * bw + (x >> 6);
    uvec4 block = bp + page * 32u + Block32(x >> 3, y >> 3);
    return (block * 64u + Column32(x, y)) & kWordMask;
}
uvec4 Addr32Z(uint bp, uint bw, uvec4 x, uvec4 y)
{
    uvec4 page = (y >> 5) * bw + (x >> 6);
    uvec4 block = bp + page * 32u + (Block32(x >> 3, y >> 3) ^ 24u);
    return (block * 64u + Column32(x, y)) & kWordMask;
}
uvec4 Addr16Table(uint table, uint bp, uint bw, uvec4 x, uvec4 y)  // meia palavra
{
    uvec4 page = (y >> 6) * bw + (x >> 6);
    uvec4 block = bp + page * 32u + Block16(table, x >> 4, y >> 3);
    return (block * 128u + Column16(x, y)) & (kWordMask * 2u + 1u);
}
uvec4 Addr8(uint bp, uint bw, uvec4 x, uvec4 y)  // byte
{
    uvec4 page = (y >> 6) * Wide(bw) + (x >> 7);
    uvec4 block = bp + page * 32u + Block32(x >> 4, y >> 4);
    return (block * 256u + Column8(x, y)) & (kWordMask * 4u + 3u);
}
uvec4 Addr4(uint bp, uint bw, uvec4 x, uvec4 y)  // nibble
{
    uvec4 page = (y >> 7) * Wide(bw) + (x >> 7);
    uvec4 block = bp + page * 32u + Block4(x >> 5, y >> 4);
    return (block * 512u + Column4(x, y)) & (kWordMask * 8u + 7u);
}

uint Table16(uint psm) { return psm == kPsmCt16 ? 0u : psm == kPsmCt16S ? 1u : psm == kPsmZ16 ? 2u : 3u; }

// Onde estão quatro pixels: palavra da VRAM, deslocamento e máscara dentro dela. De quatro em quatro porque é o que o filtro
// de textura lê: com os endereços prontos as leituras saem juntas, e a placa espera a memória uma vez e não quatro.
// Para um pixel só, repete-se a coordenada e usa-se .x (o compilador descarta o resto).
uvec4 Locate(uint psm, uint bp, uint bw, uvec4 x, uvec4 y, out uvec4 shift, out uint mask)
{
    x &= 2047u;
    y &= 2047u;
    shift = uvec4(0u);
    mask = 0xFFFFFFFFu;
    uvec4 a;
    switch (psm) {
    case kPsmCt16: case kPsmCt16S: case kPsmZ16: case kPsmZ16S:
        a = Addr16Table(Table16(psm), bp, bw, x, y); shift = (a & 1u) * 16u; mask = 0xFFFFu; return a >> 1;
    case kPsmT8: a = Addr8(bp, bw, x, y); shift = (a & 3u) * 8u; mask = 0xFFu; return a >> 2;
    case kPsmT4: a = Addr4(bp, bw, x, y); shift = (a & 7u) * 4u; mask = 0xFu; return a >> 3;
    case kPsmZ32: return Addr32Z(bp, bw, x, y);
    case kPsmZ24: mask = 0xFFFFFFu; return Addr32Z(bp, bw, x, y);
    case kPsmCt32: break;
    case kPsmCt24: mask = 0xFFFFFFu; break;
    case kPsmT8H: shift = uvec4(24u); mask = 0xFFu; break;
    case kPsmT4HL: shift = uvec4(24u); mask = 0xFu; break;
    case kPsmT4HH: shift = uvec4(28u); mask = 0xFu; break;
    default: mask = 0u; return uvec4(0u);
    }
    return Addr32(bp, bw, x, y);
}

uint ReadPixel(uint psm, uint bp, uint bw, uint x, uint y)
{
    uvec4 shift; uint mask;
    uint word = Locate(psm, bp, bw, uvec4(x), uvec4(y), shift, mask).x;
    return (vram[gBase + word] >> shift.x) & mask;
}

#ifndef GS_READONLY
void WritePixel(uint psm, uint bp, uint bw, uint x, uint y, uint v)
{
    uvec4 shift; uint mask;
    uint word = Locate(psm, bp, bw, uvec4(x), uvec4(y), shift, mask).x;
    if (mask == 0xFFFFFFFFu) vram[gBase + word] = v;
    else if (mask != 0u) {  // com atômicas, porque outro pixel pode dividir a palavra
        atomicAnd(vram[gBase + word], ~(mask << shift.x));
        atomicOr(vram[gBase + word], (v & mask) << shift.x);
    }
}
#endif

uint Expand16(uint c, uint texaLo, uint texaHi, bool useTexa)
{
    uint r = (c & 0x1Fu) << 3, g = ((c >> 5) & 0x1Fu) << 3, b = ((c >> 10) & 0x1Fu) << 3;
    uint a;
    if (useTexa) {
        bool aem = ((texaLo >> 15) & 1u) != 0u;
        a = (c & 0x8000u) != 0u ? (texaHi & 0xFFu) : ((aem && (c & 0x7FFFu) == 0u) ? 0u : (texaLo & 0xFFu));
    } else {
        a = (c & 0x8000u) != 0u ? 0x80u : 0u;
    }
    return r | (g << 8) | (b << 16) | (a << 24);
}
