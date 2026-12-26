#version 450
// SlyCooperDefinitive — pixel do GS pelo circuito 3D da placa. Profundidade, recorte, máscaras e a mistura com o destino são
// da placa (o estado é escolhido em gs_raster.cpp); aqui ficam textura, neblina e os testes de alfa.
#extension GL_GOOGLE_include_directive : require
#define GS_READONLY
#define HD_SET 2
layout(location = 2) flat in uvec4 iParam[3];
#define GS_PARAM_WORD(i) iParam[(i) >> 2][(i) & 3u]
#include "gs_shade.glsl"
#include "gs_fill.glsl"
layout(input_attachment_index = 0, set = 1, binding = 0) uniform subpassInput frame;

layout(location = 0) noperspective in vec4 iColor;
layout(location = 1) noperspective in vec4 iTexture;
layout(location = 5) flat in uint iSprite;
layout(location = 6) flat in ivec4 iGlyphBox;
layout(location = 7) flat in vec2 iGlyphStep;
layout(location = 8) noperspective in float iLineAt;
layout(location = 9) flat in float iLineHalf;
// A placa faz: destino = oColor.rgb (já com o seu peso) +/- destino * peso, com o peso em oWeight.
layout(location = 0, index = 0) out vec4 oColor;
layout(location = 0, index = 1) out vec4 oWeight;

bool AlphaPasses(uint atst, uint a, uint aref)
{
    switch (atst) {
    case 0u: return false;
    case 1u: return true;
    case 2u: return a < aref;
    case 3u: return a <= aref;
    case 4u: return a == aref;
    case 5u: return a >= aref;
    case 6u: return a > aref;
    default: return a != aref;
    }
}

// Coordenada de textura de um sprite: a mesma conta de Sprite em gs_draw.comp.
vec2 SpriteCoord(uint pr, uint prim, vec2 at, out float q)
{
    V a = LoadVertex(prim, 0u), b = LoadVertex(prim, 1u);
    float x0 = min(a.x, b.x), x1 = max(a.x, b.x), y0 = min(a.y, b.y), y1 = max(a.y, b.y);
    V l = a.x <= b.x ? a : b, r = a.x <= b.x ? b : a, tp = a.y <= b.y ? a : b, bt = a.y <= b.y ? b : a;
    float dx = r.x - l.x, dy = bt.y - tp.y;
    bool rendered = (P(pr, kFlags) & kFlagRendered) != 0u;
    if (rendered) at = floor(at);
    else if (!gGlyph) at = clamp(at, ceil(vec2(x0, y0)), max(ceil(vec2(x0, y0)), ceil(vec2(x1, y1)) - 1.0));
    float ty = dy > 0.0 ? (at.y - tp.y) / dy : 0.0, tx = dx > 0.0 ? (at.x - l.x) / dx : 0.0;
    vec2 t = vec2(l.s + (r.s - l.s) * tx, tp.t + (bt.t - tp.t) * ty);  // s e t, ou u e v: o mesmo campo no arena
    if (rendered && (P(pr, kFlags) & kFlagFst) != 0u && r.u - l.u == dx && bt.v - tp.v == dy) t = floor(t + 0.03125) + 0.5;
    q = b.q;
    return t;
}

void main()
{
    uint pr = 0u, flags = P(pr, kFlags);
    // O teste do alfa de destino só lê; quem desenha com ele não escreve alfa.
    if ((kDestAlpha & 1u) != 0u && (subpassLoad(frame).a >= 0.5) != ((flags & kFlagDatm) != 0u)) discard;
    vec4 color = iColor + 0.015625;  // a interpolação da placa pode dar 127,9999 onde os três vértices têm 128
    int R = int(color.r), G = int(color.g), B = int(color.b), A = int(color.a);
    if ((flags & kFlagTme) != 0u) {
        uvec2 sampleAt = uvec2(gl_FragCoord.xy);
        gGlyph = kScreen == 0u && P(pr, kGlyph) != 0u;
        gGlyphBox = iGlyphBox;
        gGlyphStep = iGlyphStep;
        bool rendered = (flags & kFlagRendered) != 0u;
        // Cada plano tem a sua cópia do que o GS desenhou; os envios são iguais em todos, e ler sempre do primeiro
        // aproveita o cache.
        uvec2 sub = sampleAt % uvec2(kScaleX, kScaleY);
        if (rendered) SetPlane(sub.y * kScaleX + sub.x);
        vec2 t = iTexture.xy;
        float q = iTexture.z;
        if (kQuads != 0u && iSprite != 0u) t = SpriteCoord(pr, iSprite - 1u, vec2(sampleAt) / vec2(float(kScaleX), float(kScaleY)), q);
        else gFineTexture = rendered;
        if ((flags & kFlagFst) == 0u) t *= (q != 0.0 ? 1.0 / q : 0.0) * vec2(float(TexW(pr)), float(TexH(pr)));
#ifdef HD_TEXTURES
        gGradX = dFdx(t);
        gGradY = dFdy(t);
        uint hd = P(pr, kHdTexture);
        uint tc = hd != 0u ? SampleHd(pr, hd, t.x, t.y) : gGlyph ? SampleGlyph(pr, t.x, t.y) : Sample(pr, t.x, t.y);
#else
        uint tc = gGlyph ? SampleGlyph(pr, t.x, t.y) : Sample(pr, t.x, t.y);
#endif
        int tr = int(tc & 0xFFu), tg = int((tc >> 8) & 0xFFu), tb = int((tc >> 16) & 0xFFu), ta = int(tc >> 24);
        bool tcc = (flags & kFlagTcc) != 0u;
        uint tfx = P(pr, kTfx);
        if (tfx == 1u) {
            R = tr; G = tg; B = tb; A = tcc ? ta : A;
        } else {
            int add = tfx == 0u ? 0 : A;
            R = min(255, ((tr * R) >> 7) + add); G = min(255, ((tg * G) >> 7) + add); B = min(255, ((tb * B) >> 7) + add);
            if (tcc) A = tfx == 0u ? min(255, (ta * A) >> 7) : tfx == 2u ? min(255, ta + A) : ta;
        }
    }
    if (kAlphaPass != 0u && AlphaPasses(P(pr, kAtst), uint(A), P(pr, kAref)) != (kAlphaPass == 1u)) discard;
    if ((flags & kFlagFge) != 0u) {
        int f = int(clamp(iTexture.w + 0.015625, 0.0, 255.0));
        R = (f * R + (255 - f) * int(P(pr, kFogR))) >> 8;
        G = (f * G + (255 - f) * int(P(pr, kFogG))) >> 8;
        B = (f * B + (255 - f) * int(P(pr, kFogB))) >> 8;
    }
    float weight = 1.0, k = 0.0, down = 0.0;
    if ((flags & kFlagAbe) != 0u) {
        // (A - B) * C + D: aqui o peso da cor nova; o do destino é escolhido em GpuBlend (gs_raster.cpp).
        k = float(P(pr, kAlphaC) == 0u ? A : int(P(pr, kAlphaFix))) / 128.0;
        // Linha com AA1: no PS2 o alfa da borda é a parte coberta do pixel; aqui, a da amostra.
        if (kQuads != 0u && iLineHalf > 0.0) k *= clamp(iLineHalf + 0.5 - abs(iLineAt), 0.0, 1.0);
        if ((kDestAlpha & 2u) != 0u) k = min(floor(subpassLoad(frame).a * 255.0 + 0.5) / 128.0, 1.0);
        uint a = P(pr, kAlphaA), b = P(pr, kAlphaB);
        weight = abs(((a == 0u ? 1.0 : 0.0) - (b == 0u ? 1.0 : 0.0)) * k + (P(pr, kAlphaD) == 0u ? 1.0 : 0.0));
        // O PS2 corta a fração da mistura e a placa arredonda: sem o desconto, dezenas de camadas de fumaça clareavam
        // ~13 níveis. Menos de meio: com 0,49 a precisão da placa já escurecia os resultados exatos. Na subtração (A = 2, B = 0) o sinal vira.
        down = a != 0u && b == 0u && P(pr, kAlphaD) != 0u ? -0.4 : 0.4;
    }
    uint outA = uint(A) & 0xFFu;
    if ((flags & kFlagFba) != 0u) outA |= 0x80u;
    oColor = vec4(vec3(float(R), float(G), float(B)) * weight / 255.0 - down / 255.0, float(outA) / 255.0);
    oWeight = vec4(k);
    // Destino * (1 + k): a placa multiplica o que sai daqui pelo destino (kFillScale).
    if ((flags & kFlagAbe) != 0u && P(pr, kAlphaA) == 1u && P(pr, kAlphaB) >= 2u && P(pr, kAlphaD) == 1u) oColor.rgb = vec3(min(k, 1.0));
}
