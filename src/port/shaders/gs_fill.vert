#version 450
// SlyCooperDefinitive — primitivas do GS pelo circuito 3D da placa: posição e atributos de cada vértice, lidos do arena.
// A imagem tem kScaleX x kScaleY amostras por pixel do PS2; a amostra (sx, sy) do pixel (x, y) fica em x + sx / kScaleX,
// y + sy / kScaleY, os mesmos pontos de gs_draw.comp. As regras de borda da placa são as do PS2 (em cima e à esquerda).
#extension GL_GOOGLE_include_directive : require
#define GS_READONLY
#include "gs_shade.glsl"
#include "gs_fill.glsl"

layout(location = 0) noperspective out vec4 oColor;   // 0 a 255
layout(location = 1) noperspective out vec4 oTexture;  // s t q (ou u v) e neblina
layout(location = 2) flat out uvec4 oParam[3];        // as kParamWords palavras do estado
layout(location = 5) flat out uint oSprite;            // índice da primitiva + 1 se é sprite
layout(location = 6) flat out ivec4 oGlyphBox;
layout(location = 7) flat out vec2 oGlyphStep;
layout(location = 8) noperspective out float oLineAt;  // linha suave: distância à linha ideal, em amostras
layout(location = 9) flat out float oLineHalf;         // e a meia espessura; 0 se não é linha suave
invariant gl_Position;

void main()
{
    uint perPrim = kQuads != 0u ? 6u : 3u;
    uint prim = uint(gl_VertexIndex) / perPrim, k = uint(gl_VertexIndex) % perPrim;
    uvec4 head = arena4[(pc.primOffset + prim * kPrimWords) >> 2];
    uint type = head[kPrimType], pr = head[kPrimParam];
    bool iip = (P(pr, kFlags) & kFlagIip) != 0u;
    uint at = (pc.paramOffset + pr * kParamWords) >> 2;
    oParam[0] = arena4[at];
    oParam[1] = arena4[at + 1u];
    oParam[2] = arena4[at + 2u];
    oSprite = 0u;
    oGlyphBox = ivec4(0);
    oGlyphStep = vec2(1.0);
    oLineAt = 0.0;
    oLineHalf = 0.0;
    bool glyph = kScreen == 0u && P(pr, kGlyph) != 0u;
    V v;
    if (kQuads == 0u) {
        v = LoadVertex(prim, k);
        if (!iip) { V last = LoadVertex(prim, 2u); v.r = last.r; v.g = last.g; v.b = last.b; v.a = last.a; }
        if (glyph) {  // letra girada ou inclinada: ver Triangle em gs_draw.comp
            V a = LoadVertex(prim, 0u), b = LoadVertex(prim, 1u), c = LoadVertex(prim, 2u);
            vec2 lo = vec2(min(a.u, min(b.u, c.u)), min(a.v, min(b.v, c.v))), hi = vec2(max(a.u, max(b.u, c.u)), max(a.v, max(b.v, c.v)));
            ivec2 first = ivec2(floor(lo + 0.03125));
            oGlyphBox = ivec4(first, max(first, ivec2(ceil(hi - 0.03125)) - 1));
            vec2 e1 = vec2(b.x - a.x, b.y - a.y), e2 = vec2(c.x - a.x, c.y - a.y), t1 = vec2(b.u - a.u, b.v - a.v), t2 = vec2(c.u - a.u, c.v - a.v);
            float area = e1.x * e2.y - e2.x * e1.y;
            oGlyphStep = vec2(length((t1 * e2.y - t2 * e1.y) / area / float(kScaleX)), length((t2 * e1.x - t1 * e2.x) / area / float(kScaleY)));
        }
    } else {
        // Dois triângulos: cantos 0 1 2 e 2 1 3.
        uint corner = k < 3u ? k : k == 3u ? 2u : k == 4u ? 1u : 3u;
        bool right = (corner & 1u) != 0u, down = (corner & 2u) != 0u;
        V a = LoadVertex(prim, 0u);
        if (type == 0u) {  // ponto: o pixel inteiro
            v = a;
            v.x = floor(a.x + 0.5) + (right ? 1.0 : 0.0);
            v.y = floor(a.y + 0.5) + (down ? 1.0 : 0.0);
        } else {
            V b = LoadVertex(prim, 1u);
            if (type == 6u) {
                v = b;
                v.x = right ? max(a.x, b.x) : min(a.x, b.x);
                v.y = down ? max(a.y, b.y) : min(a.y, b.y);
                oSprite = prim + 1u;
                if (glyph) {
                    vec2 lo = vec2(min(a.u, b.u), min(a.v, b.v)), hi = vec2(max(a.u, b.u), max(a.v, b.v));
                    ivec2 first = ivec2(floor(lo + 0.03125));
                    oGlyphBox = ivec4(first, max(first, ivec2(ceil(hi - 0.03125)) - 1));
                    oGlyphStep = vec2(abs(b.u - a.u) / max(abs(b.x - a.x), 0.01), abs(b.v - a.v) / max(abs(b.y - a.y), 0.01)) / vec2(float(kScaleX), float(kScaleY));
                }
            } else {  // linha: 1 pixel de espessura em volta da linha ideal
                bool wide = abs(b.x - a.x) >= abs(b.y - a.y);
                V last = b;
                if (right) v = b; else v = a;
                if (!iip) { v.r = last.r; v.g = last.g; v.b = last.b; v.a = last.a; }
                float away = 0.5;
                if (P(pr, kLineAa) != 0u) {  // meia amostra a mais de cada lado, para a borda que some aos poucos
                    float samples = float(wide ? kScaleY : kScaleX);
                    away += 0.5 / samples;
                    oLineHalf = 0.5 * samples;
                    oLineAt = (down ? away : -away) * samples;
                }
                if (wide) v.y += down ? away : -away; else v.x += down ? away : -away;
            }
        }
    }
    vec2 size = vec2(float(P(pr, kFbw) * 64u * kScaleX), float(kFillRows * kScaleY));
    vec2 place = (vec2(v.x, v.y) * vec2(float(kScaleX), float(kScaleY)) + 0.5) / size * 2.0 - 1.0;
    // Profundidade: a imagem de 24 bits arredonda ao inteiro mais próximo; o PS2 corta. Descendo quase meio, dá no mesmo.
    float z = max(float(min(v.z, kFillZMax)) - 0.4375, 0.0) / float(kFillZMax);
    gl_Position = vec4(place, z, 1.0);
    oColor = vec4(v.r, v.g, v.b, v.a);
    oTexture = vec4(v.s, v.t, v.q, v.f);
}
