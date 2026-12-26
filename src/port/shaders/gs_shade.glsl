// SlyCooperDefinitive — o que os dois desenhos do GS têm em comum: os estados e vértices no arena e a leitura de textura.
// Usado por gs_draw.comp (o GS em computação, exato no plano 0) e por gs_fill.vert/.frag (pelo circuito 3D da placa).
#ifdef HD_TEXTURES  // variante usada só com um pacote de texturas (SLY_TEXTURES)
#extension GL_EXT_nonuniform_qualifier : require
#ifndef HD_SET
#define HD_SET 1
#endif
layout(set = HD_SET, binding = 0) uniform sampler hdSamplers[4];  // bit 0: repete em U; bit 1: repete em V
layout(set = HD_SET, binding = 1) uniform texture2D hdTextures[];
#endif

#include "gs_common.glsl"
#include "gs_layout.glsl"

layout(std430, binding = 1) readonly buffer Arena { uint arena[]; };
layout(std430, binding = 1) readonly buffer Arena4 { uvec4 arena4[]; };  // o mesmo, de 4 em 4 palavras
layout(std430, binding = 2) readonly buffer Cluts { uint clut[]; };

layout(push_constant) uniform Push {
    uint primOffset;   // em palavras no arena
    uint paramOffset;
    uint binStart;     // tabela de início de cada ladrilho (tilesX*tilesY+1 palavras)
    uint binList;      // índices de primitivas
    int originX, originY;  // pixel do canto do ladrilho 0
    uint tilesX;
} pc;

// Divisão com o arredondamento da CPU (a da GPU pode errar 2,5 ULP): o resto exato, por fma, corrige o quociente.
// Fora da amostra exata a divisão comum basta.
float Div(float a, float b)
{
    precise float q = a / b;
    if (Fine() || isinf(q) || q == 0.0) return q;
    precise float inv = 1.0 / b;
    precise float e = fma(-inv, b, 1.0);
    precise float y = fma(e, inv, inv);
    precise float r = fma(-q, b, a);
    precise float q1 = fma(r, y, q);
    precise float r1 = fma(-q1, b, a);
    precise float q2 = fma(r1, y, q1);
    return q2;
}
vec2 gSub = vec2(0.0);  // deslocamento da amostra dentro do pixel (0 no plano 0)

// --- leitura das estruturas do arena (gs_layout.glsl dá os deslocamentos) ---
// Variante para o caso comum, escolhida por lote na CPU: cor em PSMCT32 e profundidade em PSMZ32. Com o formato fixo o
// programa cai quase à metade.
layout(constant_id = 3) const uint kScreen = 0u;
// Um campo do estado de desenho. Lido do arena a cada uso, sem guardar: cópias por amostra enchem os registradores
// e a placa roda menos amostras ao mesmo tempo.
uint P(uint param, uint field)
{
    if (kScreen != 0u && field == kFpsm) return kPsmCt32;
    if (kScreen != 0u && field == kZpsm) return kPsmZ32;
#ifdef GS_PARAM_WORD  // o programa de pixel já recebe as palavras do estado
    uint word = GS_PARAM_WORD(field >> 16), bits = field & 0xFFu;
#else
    uint word = arena[pc.paramOffset + param * kParamWords + (field >> 16)], bits = field & 0xFFu;
#endif
    return bits == 32u ? word : (word >> ((field >> 8) & 0xFFu)) & ((1u << bits) - 1u);
}
uint TexW(uint param) { return 1u << P(param, kTw); }
uint TexH(uint param) { return 1u << P(param, kTh); }

struct V {
    float x, y; uint z; float f, r, g, b, a, s, t, q, u, v;
};
uint VertexAt(uint prim, uint k) { return (pc.primOffset + prim * kPrimWords + kPrimVertex + k * kVertexWords) >> 2; }
V Unpack(uvec4 p, uvec4 q)
{
    V v;
    v.x = uintBitsToFloat(p.x); v.y = uintBitsToFloat(p.y); v.z = p.z;
    v.r = float(p.w & 0xFFu); v.g = float((p.w >> 8) & 0xFFu); v.b = float((p.w >> 16) & 0xFFu); v.a = float(p.w >> 24);
    v.s = v.u = uintBitsToFloat(q.x); v.t = v.v = uintBitsToFloat(q.y); v.q = uintBitsToFloat(q.z); v.f = uintBitsToFloat(q.w);
    return v;
}
V LoadVertex(uint prim, uint k) { uint at = VertexAt(prim, k); return Unpack(arena4[at], arena4[at + 1u]); }

// --- textura ---
// Letra ou ícone da interface (kGlyph).
bool gGlyph = false;
ivec4 gGlyphBox = ivec4(0);   // texels da letra (inclusive): fora dela é a vizinha no atlas
#ifdef HD_TEXTURES
// Quanto a coordenada de textura (em texels do PS2) muda até a amostra vizinha em x e em y: escolhe o mipmap.
vec2 gGradX = vec2(0.0), gGradY = vec2(0.0);
uint SampleHd(uint pr, uint hd, float u, float v)
{
    vec2 size = vec2(float(TexW(pr)), float(TexH(pr)));
    if (P(pr, kWms) == 2u) u = clamp(u, float(P(pr, kMinU)) + 0.25, float(P(pr, kMaxU)) + 0.75);
    if (P(pr, kWmt) == 2u) v = clamp(v, float(P(pr, kMinV)) + 0.25, float(P(pr, kMaxV)) + 0.75);
    // Letra: o limite é o dela na imagem (fora é a vizinha no atlas), não o pixel do PS2, que repetiria a borda.
    if (gGlyph) { u = clamp(u, float(gGlyphBox.x) + 0.25, float(gGlyphBox.z) + 0.75); v = clamp(v, float(gGlyphBox.y) + 0.25, float(gGlyphBox.w) + 0.75); }
    uint image = (hd & 0xFFFFu) - 1u;
    vec2 at = vec2(u, v) / size, gx = gGradX / size, gy = gGradY / size;
#define HD_AT(p, x, y) textureGrad(sampler2D(hdTextures[nonuniformEXT(image)], hdSamplers[nonuniformEXT((hd >> 16) & 3u)]), p, x, y)
    vec4 c;
    if ((hd & (1u << 19)) != 0u) {  // logo e ícones: quatro leituras por amostra, nítido e sem tremido nas bordas
        c = vec4(0.0);
        for (int k = 0; k < 4; k++) {
            vec4 t = HD_AT(at + gx * (float(k & 1) - 0.5) * 0.5 + gy * (float(k >> 1) - 0.5) * 0.5, gx * 0.5, gy * 0.5);
            c += vec4(t.rgb * t.a, t.a);
        }
        c = c.a > 0.0 ? vec4(c.rgb / c.a, c.a * 0.25) : HD_AT(at, gx, gy);
    } else {
        c = HD_AT(at, gx, gy);
    }
    uvec4 i = uvec4(c * 255.0 + 0.5);
    // Pacotes ampliados trazem ruído em volta de 128 (opaco no PS2). O bit 7 do alfa decide testes de destino: um 127 fura
    // as sombras. Perto de 128 vale 128.
    if (i.a >= 124u && i.a <= 132u) i.a = 128u;
    if ((hd & (1u << 18)) != 0u) i.a = min(i.a, 128u);
    return i.r | (i.g << 8) | (i.b << 16) | (i.a << 24);
}
#endif
bool gFineTexture = false;  // ver Sample
uvec4 Wrap(uint mode, ivec4 x, uint size, uint lo, uint hi)
{
    if (mode == 0u) return uvec4(x) & (size - 1u);
    if (mode == 1u) return uvec4(clamp(x, 0, int(size) - 1));
    if (mode == 2u) return uvec4(clamp(x, int(lo), int(hi)));
    return (uvec4(x) & lo) | hi;
}

// Quatro texels de uma vez (os do filtro bilinear); base: o plano de cada um.
uvec4 Texels(uint pr, ivec4 x, ivec4 y, uvec4 base)
{
    uvec4 u = Wrap(P(pr, kWms), x, TexW(pr), P(pr, kMinU), P(pr, kMaxU));
    uvec4 v = Wrap(P(pr, kWmt), y, TexH(pr), P(pr, kMinV), P(pr, kMaxV));
    uint psm = P(pr, kTpsm);
    uvec4 shift; uint mask;
    uvec4 at = Locate(psm, P(pr, kTbp), P(pr, kTbw), u, v, shift, mask) + base;
    uvec4 raw = (P(pr, kFlags) & kFlagFeedback) != 0u ? uvec4(scratch[at.x], scratch[at.y], scratch[at.z], scratch[at.w])
                                                      : uvec4(vram[at.x], vram[at.y], vram[at.z], vram[at.w]);
    raw = (raw >> shift) & mask;
    uint texaLo = P(pr, kTexa0) | (P(pr, kTexaAem) << 15), texaHi = P(pr, kTexa1);
    switch (psm) {
    case kPsmCt32: return raw;
    case kPsmCt24: {
        bool aem = ((texaLo >> 15) & 1u) != 0u;
        return raw | mix(uvec4((texaLo & 0xFFu) << 24), uvec4(0u), equal(raw, uvec4(aem ? 0u : ~0u)));
    }
    case kPsmCt16: case kPsmCt16S:
        return uvec4(Expand16(raw.x, texaLo, texaHi, true), Expand16(raw.y, texaLo, texaHi, true),
                     Expand16(raw.z, texaLo, texaHi, true), Expand16(raw.w, texaLo, texaHi, true));
    case kPsmT8: case kPsmT8H: case kPsmT4: case kPsmT4HL: case kPsmT4HH: {
        uint first = psm == kPsmT8 || psm == kPsmT8H ? 0u : P(pr, kCsa) * 16u;
        uvec4 i = P(pr, kClutSlot) * 256u + ((raw + first) & 0xFFu);
        return uvec4(clut[i.x], clut[i.y], clut[i.z], clut[i.w]);
    }
    default: return uvec4(0u);
    }
}

// Sombra: a silhueta de 64x64 é desenhada em alta com borda dura, e o filtro bilinear entre amostras vizinhas deixava a serra
// à mostra. Média das amostras numa janela do tamanho de um texel do PS2 (a largura que o filtro dele já suavizava).
uint SampleShadow(uint pr, float u, float v)
{
    int sx = int(kScaleX), sy = int(kScaleY);
    float left = (u - 0.5) * float(sx), top = (v - 0.5) * float(sy);
    int x0 = int(floor(left)), y0 = int(floor(top));
    vec4 sum = vec4(0.0);
    for (int j = 0; j <= sy; j++) {
        int Y = y0 + j, y = int(floor(float(Y) / float(sy)));
        float wy = min(float(Y + 1), top + float(sy)) - max(float(Y), top);
        for (int i = 0; i <= sx; i += 4) {
            ivec4 X = x0 + i + ivec4(0, 1, 2, 3), x = ivec4(floor(vec4(X) / float(sx)));
            vec4 w = max(min(vec4(X + 1), left + float(sx)) - max(vec4(X), left), 0.0) * wy;
            uvec4 c = Texels(pr, x, ivec4(y), uvec4((Y - y * sy) * sx + (X - x * sx)) * kPlaneWords);
            for (int k = 0; k < 4; k++) sum += w[k] * vec4((uvec4(c[k]) >> uvec4(0u, 8u, 16u, 24u)) & 0xFFu);
        }
    }
    uvec4 o = uvec4(sum / float(sx * sy) + 0.5);
    return o.x | (o.y << 8) | (o.z << 16) | (o.w << 24);
}

uint Sample(uint pr, float u, float v)
{
    if (gFineTexture && TexW(pr) <= 128u && (P(pr, kFlags) & kFlagBilinear) != 0u) return SampleShadow(pr, u, v);
    // Triângulo com textura desenhada pelo GS (sombra): lê a imagem em alta, não o mesmo texel de cada plano. Os texels são
    // contados na grade das amostras: o pixel e o plano que guardam aquele ponto.
    if (gFineTexture) { u = (u - 0.5) * float(kScaleX) + 0.5; v = (v - 0.5) * float(kScaleY) + 0.5; }
    bool bilinear = (P(pr, kFlags) & kFlagBilinear) != 0u;
    precise float uu = bilinear ? u - 0.5 : u, vv = bilinear ? v - 0.5 : v;
    precise float fu = floor(uu), fv = floor(vv);
    ivec4 x = int(fu) + ivec4(0, 1, 0, 1), y = int(fv) + ivec4(0, 0, 1, 1);
    precise float au = uu - fu, av = vv - fv;
    uvec4 base = uvec4(gBase);
    if (gFineTexture) {
        ivec4 X = x, Y = y;
        int sx = int(kScaleX), sy = int(kScaleY);
        x = ivec4(floor(vec4(X) / float(sx))); y = ivec4(floor(vec4(Y) / float(sy)));
        base = uvec4((Y - y * sy) * sx + (X - x * sx)) * kPlaneWords;
    }
    uvec4 c = Texels(pr, x, y, base);
    if (!bilinear) return c.x;
    precise vec4 c0 = vec4((uvec4(c.x) >> uvec4(0u, 8u, 16u, 24u)) & 0xFFu), c1 = vec4((uvec4(c.y) >> uvec4(0u, 8u, 16u, 24u)) & 0xFFu);
    precise vec4 c2 = vec4((uvec4(c.z) >> uvec4(0u, 8u, 16u, 24u)) & 0xFFu), c3 = vec4((uvec4(c.w) >> uvec4(0u, 8u, 16u, 24u)) & 0xFFu);
    precise vec4 a = c0 * (1.0 - au) + c1 * au;
    precise vec4 b = c2 * (1.0 - au) + c3 * au;
    precise vec4 m = a * (1.0 - av) + b * av;
    precise vec4 whole = floor(m);
    uvec4 o = uvec4(whole) + uvec4(greaterThanEqual(m - whole, vec4(0.5)));  // como std::lround (valores >= 0)
    return o.x | (o.y << 8) | (o.z << 16) | (o.w << 24);
}

// Letra da interface (kGlyph), só nas amostras livres: a imagem original tem uns 16 texels de largura por letra e o bilinear
// mostra cada degrau. A curva B-spline sobre 4x4 texels dá um contorno liso, mas borrado; a borda volta a ser nítida
// esticando o contraste entre o menor e o maior valor em volta, na medida da ampliação. A variante kScreen não tem isto.
vec2 gGlyphStep = vec2(1.0);  // texels por amostra
vec4 Spline(float f)
{
    float g = 1.0 - f;
    return vec4(g * g * g, 4.0 - 6.0 * f * f + 3.0 * f * f * f, 4.0 - 6.0 * g * g + 3.0 * g * g * g, f * f * f) / 6.0;
}
uint SampleGlyph(uint pr, float u, float v)
{
    vec2 at = vec2(u, v) - 0.5, whole = floor(at);
    vec4 wx = Spline(at.x - whole.x), wy = Spline(at.y - whole.y);
    ivec4 x = clamp(int(whole.x) + ivec4(-1, 0, 1, 2), gGlyphBox.x, gGlyphBox.z);
    vec4 sum = vec4(0.0), lo = vec4(255.0), hi = vec4(0.0);  // cor vezes alfa, e alfa
    for (int j = 0; j < 4; j++) {
        uvec4 c = Texels(pr, x, ivec4(clamp(int(whole.y) - 1 + j, gGlyphBox.y, gGlyphBox.w)), uvec4(gBase));
        for (int i = 0; i < 4; i++) {
            vec4 t = vec4((uvec4(c[i]) >> uvec4(0u, 8u, 16u, 24u)) & 0xFFu);
            float w = wx[i] * wy[j];
            sum += vec4(t.rgb * t.a, t.a) * w;
            // Cor de texel transparente não conta.
            lo = min(lo, vec4(t.a > 0.0 ? t.rgb : vec3(255.0), t.a));
            hi = max(hi, vec4(t.a > 0.0 ? t.rgb : vec3(0.0), t.a));
        }
    }
    if (sum.a <= 0.0) return 0u;
    vec4 c = vec4(sum.rgb / sum.a, sum.a);
    float zoom = 1.0 / max(max(gGlyphStep.x, gGlyphStep.y), 0.01);  // amostras por texel
    float gain = clamp(zoom * 1.3, 1.0, 4.0);
    vec4 span = max(hi - lo, vec4(1.0));
    c = lo + span * clamp(((c - lo) / span - 0.5) * gain + 0.5, 0.0, 1.0);
    uvec4 o = uvec4(clamp(c, 0.0, 255.0) + 0.5);
    return o.x | (o.y << 8) | (o.z << 16) | (o.w << 24);
}
