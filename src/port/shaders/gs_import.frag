#version 450
// SlyCooperDefinitive — traz da VRAM (os planos) para a imagem em alta uma cor PSMCT32 ou uma profundidade PSMZ32.
#extension GL_GOOGLE_include_directive : require
#define GS_READONLY
#include "gs_common.glsl"
#include "gs_fill.glsl"
layout(push_constant) uniform Push { uint bp, bw, depth; } pc;
layout(location = 0) out vec4 oColor;

void main()
{
    uvec2 at = uvec2(gl_FragCoord.xy), scale = uvec2(kScaleX, kScaleY), pixel = at / scale, sub = at % scale;
    SetPlane(sub.y * kScaleX + sub.x);
    uint v = ReadPixel(pc.depth != 0u ? kPsmZ32 : kPsmCt32, pc.bp, pc.bw, pixel.x, pixel.y);
    oColor = unpackUnorm4x8(v);
    gl_FragDepth = float(min(v, kFillZMax)) / float(kFillZMax);
}
