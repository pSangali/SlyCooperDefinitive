// SlyCooperDefinitive — os microprogramas da VU0 (src/vu/vu0.vsm, docs/VU_MICROCODE.md "VU0"),
// emulados em alto nível: cada entrada calcula o mesmo resultado que o EE lê, sem simular ciclos.
//
//   0x000  partida: termina na hora.
//   0x010  passo de partícula (Vu0::ParticleFilter): vf22 = a velocidade pelas linhas da matriz
//          (vf31..vf29) mais a translação (vf28), w = vf24.w; vf21 = posição + vf22 * vf27.x,
//          w = vf23.w; vf26/vf25 = mínimo/máximo (xyz) com vf21. O EE lê os limites sem esperar a
//          última execução (que é a do slot depois da última partícula), então Bounds devolve os
//          limites de antes da execução mais recente (s_boundsBefore).
//   0x060  luzes pontuais: para cada luz k (um qword na memória de dados a partir de vi3: posição
//          negada, alcance), bit count-1-k de vi2 quando |centro - posição|² - (alcance + raio)² < 0.
//   0x168  luzes de volume: seis planos (normal, distância) por luz; bit count-1-k quando o maior
//          de normal·centro + distância, menos o raio, é < 0.
// Os bits de vi2 acima de count ficam como estão (o EE só lê os count de baixo). Comparações
// estritas como as do programa (o bit de sinal do MAC, não o de zero).
// Compilado com o jogo (-nostdinc): sem a biblioteca padrão; a memória de dados vem de vif.cpp.
#include "common.h"
#include "vu0.h"

extern "C" void PortUnimplemented(const char* what, unsigned value);
const unsigned char* PortVu0DataMemory();  // src/port/vif.cpp (port_vif.h)

u128 Vu0::s_vf[32];
u32 Vu0::s_vi[16];
u128 Vu0::s_boundsBefore[2];

namespace {

struct V4 {
    float x, y, z, w;
};

V4 Get(int n)
{
    V4 v;
    __builtin_memcpy(&v, &Vu0::s_vf[n], 16);
    return v;
}

void Set(int n, const V4& v) { __builtin_memcpy(&Vu0::s_vf[n], &v, 16); }

V4 DataQuad(u32 index)
{
    V4 v;
    __builtin_memcpy(&v, PortVu0DataMemory() + (index & 0xFF) * 16, 16);
    return v;
}

void ParticleStep()
{
    const V4 r0 = Get(31), r1 = Get(30), r2 = Get(29), r3 = Get(28);
    const V4 step = Get(27), vel = Get(24), pos = Get(23);
    V4 v;
    v.x = r0.x * vel.x + r1.x * vel.y + r2.x * vel.z + r3.x;
    v.y = r0.y * vel.x + r1.y * vel.y + r2.y * vel.z + r3.y;
    v.z = r0.z * vel.x + r1.z * vel.y + r2.z * vel.z + r3.z;
    v.w = vel.w;
    V4 p;
    p.x = v.x * step.x + pos.x;
    p.y = v.y * step.x + pos.y;
    p.z = v.z * step.x + pos.z;
    p.w = pos.w;
    Set(22, v);
    Set(21, p);
    Vu0::s_boundsBefore[0] = Vu0::s_vf[26];
    Vu0::s_boundsBefore[1] = Vu0::s_vf[25];
    V4 lo = Get(26), hi = Get(25);
    lo.x = p.x < lo.x ? p.x : lo.x; lo.y = p.y < lo.y ? p.y : lo.y; lo.z = p.z < lo.z ? p.z : lo.z;
    hi.x = p.x > hi.x ? p.x : hi.x; hi.y = p.y > hi.y ? p.y : hi.y; hi.z = p.z > hi.z ? p.z : hi.z;
    Set(26, lo);
    Set(25, hi);
}

void PointLightTest()
{
    const V4 s = Get(31);
    const u32 first = Vu0::s_vi[3], count = Vu0::s_vi[4];
    u32 mask = Vu0::s_vi[2];
    for (u32 k = 0; k < count; k++) {
        const V4 q = DataQuad(first + k);
        const float dx = q.x + s.x, dy = q.y + s.y, dz = q.z + s.z, r = q.w + s.w;
        const bool hit = (dx * dx + dy * dy + dz * dz) - r * r < 0.0f;
        mask = (mask << 1) | (hit ? 1u : 0u);
    }
    Vu0::s_vi[2] = mask & 0xFFFF;
}

void VolumeLightTest()
{
    const V4 s = Get(31);
    const u32 first = Vu0::s_vi[3], count = Vu0::s_vi[4];
    u32 mask = Vu0::s_vi[2];
    for (u32 k = 0; k < count; k++) {
        float most = 0.0f;
        for (u32 j = 0; j < 6; j++) {
            const V4 plane = DataQuad(first + k * 6 + j);
            const float d = plane.x * s.x + plane.y * s.y + plane.z * s.z + plane.w;
            most = (j == 0 || d > most) ? d : most;
        }
        mask = (mask << 1) | (most - s.w < 0.0f ? 1u : 0u);
    }
    Vu0::s_vi[2] = mask & 0xFFFF;
}

}  // namespace

void Vu0::RunMicro(u32 address)
{
    switch (address) {
    case 0x000: return;
    case 0x010: ParticleStep(); return;
    case 0x060: PointLightTest(); return;
    case 0x168: VolumeLightTest(); return;
    default: PortUnimplemented("microprograma da VU0", address);
    }
}
