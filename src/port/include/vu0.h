// SlyCooperDefinitive — substituto portátil de sly1-decomp include/vu0.h.
// Mesmos nomes e assinaturas; corpos em C++ puro seguindo as linhas "Computes:" do original.
//
// LIMITAÇÕES CONHECIDAS (documentadas em docs/TECHNICAL_ARCHITECTURE.md):
// - Aritmética IEEE do host, não a da VU0 (que arredonda para zero, zera denormais e satura em
//   vez de gerar inf/NaN). DivX e Sqrt reproduzem os dois casos que o decomp marca como
//   relevantes (divisão por zero saturada e raiz de negativo = raiz do módulo).
// - Lanes "não definidas" no original recebem um valor determinístico aqui (o do primeiro
//   operando ou 0); nenhum chamador as lê, segundo o decomp.
// - Microprogramas VU0 (luzes 0x60/0x168, filtro de partículas 0x10): emulados em alto nível em
//   src/port/vu0_micro.cpp (o resultado que o EE lê, sem simular os ciclos da VU0).
#ifndef VU0_H
#define VU0_H

#include "common.h"

// Um registrador de 128 bits da VU0: quatro palavras de 32 bits (x, y, z, w), alinhado a 16.
// No PS2 é um inteiro de 128 bits; no port, um agregado de 16 bytes (i686 não tem __int128).
// u128 e s128 são o mesmo tipo: o código só os copia e converte entre si.
#include "port_prelude.h"
typedef PortQuad u128;
typedef PortQuad s128;

namespace port_vu0 {
inline u128 make(f32 x, f32 y, f32 z, f32 w) { u128 r; r.f[0] = x; r.f[1] = y; r.f[2] = z; r.f[3] = w; return r; }
inline f32 recip(f32 s) {
    // vdiv: 1/0 satura no maior float finito com o sinal do divisor (+0 e -0 diferem).
    if (s == 0.0f) {
        u32 bits = 0;
        __builtin_memcpy(&bits, &s, 4);
        return (bits & 0x80000000u) ? -3.4028235e38f : 3.4028235e38f;
    }
    return 1.0f / s;
}
inline f32 sqrtAbs(f32 x) { return __builtin_sqrtf(x < 0.0f ? -x : x); }
}  // namespace port_vu0

struct Vu0 {
    struct Slot {  // alinhamento 16 implícito (port_prelude.h, PortAlignVec)
        f32 v[4];
        PortAlignVec _portAlign16[0];
    };

    template <class T> static PortQuadU& Q(T& v) { return *(PortQuadU*)&v; }
    template <class T> static const PortQuadU& Q(const T& v) { return *(const PortQuadU*)&v; }
    template <class T> static void Set(T& v, u128 x) { *(PortQuadU*)&v = x; }

    static u128 Zero() { return port_vu0::make(0, 0, 0, 0); }
    static u128 Ones() { return port_vu0::make(1, 1, 1, 1); }
    static u128 Copy(u128 a) { return a; }
    static u128 Add(u128 a, u128 b) { return port_vu0::make(a.f[0] + b.f[0], a.f[1] + b.f[1], a.f[2] + b.f[2], a.f[3] + b.f[3]); }
    static u128 Sub(u128 a, u128 b) { return port_vu0::make(a.f[0] - b.f[0], a.f[1] - b.f[1], a.f[2] - b.f[2], a.f[3] - b.f[3]); }

    // Escalares: x = f; demais lanes não lidas (aqui, 0).
    static u128 FromFloat(f32 f) { return port_vu0::make(f, 0, 0, 0); }
    static u128 FromFloatAt(const f32& f) { return FromFloat(f); }
    static u128 Scalar(f32 f) { return FromFloat(f); }
    static u128 ScalarAt(const f32& f) { return FromFloat(f); }
    static u128 ScalarAtValue(const f32 f) { return FromFloat(f); }
    static u128 FromFloatAtCall(f32 f) { return FromFloat(f); }
    static u128 ScalarAtCall(f32 f) { return FromFloat(f); }
    static u128 ScalarInGpr(f32 f) { return FromFloat(f); }
    static u128 ScalarInGprAt(const f32& f) { return FromFloat(f); }
    static u128 ScalarMovedReg(f32 f) { return FromFloat(f); }
    static u128 ScalarMoved(f32 f) { return FromFloat(f); }

    static f32 ToFloat(u128 a) { return a.f[0]; }
    static f32 ToFloatMoved(u128 a) { return a.f[0]; }
    static f32 ToFloatNow(u128 a) { return a.f[0]; }
    static u32 ToBits(u128 a) { return a.w[0]; }
    static f32 ToFloatViaBits(u128 a) { return a.f[0]; }
    template <class T> static void StoreX(T& dst, u128 a) { __builtin_memcpy(&dst, &a.w[0], 4); }
    template <class T> static void StoreX(T& dst, u32 bits) { __builtin_memcpy(&dst, &bits, 4); }
    static f32 ToFloatY(u128 a) { return a.f[1]; }
    static f32 ToFloatZ(u128 a) { return a.f[2]; }

    struct Rows {  // alinhado a 16 pelos membros u128
        u128 r[3];
    };
    static Rows Transpose(const Rows& m)
    {
        Rows y;
        for (int i = 0; i < 3; ++i)
            y.r[i] = port_vu0::make(m.r[0].f[i], m.r[1].f[i], m.r[2].f[i], 0.0f);
        return y;
    }

    static u128 Splat(f32 f) { return port_vu0::make(f, f, f, f); }
    static u128 FromFloats(f32 x, f32 y, f32 z) { return port_vu0::make(x, y, z, 0); }

    static u128 MulX(u128 a, u128 s)
    {
        const f32 k = s.f[0];
        return port_vu0::make(a.f[0] * k, a.f[1] * k, a.f[2] * k, a.f[3] * k);
    }
    // a + b*s.x, com o 1.0 de vf0 somado em w (o original soma (0,0,0,1)); chamadores usam xyz.
    static u128 MulAddX(u128 a, u128 b, u128 s)
    {
        const f32 k = s.f[0];
        return port_vu0::make(a.f[0] + b.f[0] * k, a.f[1] + b.f[1] * k, a.f[2] + b.f[2] * k, a.f[3] + 1.0f + b.f[3] * k);
    }
    static u128 MulAddX2(u128 a, u128 b, u128 s, u128 c, u128 t)
    {
        u128 r = MulAddX(a, b, s);
        for (int i = 0; i < 4; ++i) r.f[i] += c.f[i] * t.f[0];
        return r;
    }
    static u128 MulAddX2WeightFirst(u128 a, u128 s, u128 b, u128 t, u128 c) { return MulAddX2(a, b, s, c, t); }
    static u128 MulAddX3(u128 a, u128 s, u128 b, u128 t, u128 c, u128 u, u128 d)
    {
        u128 r = MulAddX2(a, b, s, c, t);
        for (int i = 0; i < 4; ++i) r.f[i] += d.f[i] * u.f[0];
        return r;
    }

    static u128 Dot(u128 a, u128 b)
    {
        return port_vu0::make(a.f[0] * b.f[0] + a.f[1] * b.f[1] + a.f[2] * b.f[2], a.f[1] * b.f[1], a.f[2] * b.f[2], 0);
    }
    static u128 DotXY(u128 a, u128 b) { return port_vu0::make(a.f[0] * b.f[0] + a.f[1] * b.f[1], a.f[1] * b.f[1], 0, 0); }
    static u128 Sqrt(u128 a) { return port_vu0::make(port_vu0::sqrtAbs(a.f[0]), 0, 0, 0); }
    static u128 DivX(u128 a, u128 s)
    {
        const f32 q = port_vu0::recip(s.f[0]);
        return port_vu0::make(a.f[0] * q, a.f[1] * q, a.f[2] * q, a.f[3] * q);
    }
    static u128 Length(u128 v) { return Sqrt(Dot(v, v)); }
    static u128 SelfDot(u128 v) { return Dot(v, v); }
    static u128 SelfLength(u128 v) { return Length(v); }
    static u128 NormalizeOr(u128 v, u128 fallback)
    {
        u128 len = Length(v);
        if (len.f[0] < 0.0001f) return fallback;
        return DivX(v, len);
    }
    static u128 NormalizeOrMoved(u128 v, u128 fallback) { return NormalizeOr(v, fallback); }
    static u128 Cross(u128 a, u128 b)
    {
        return port_vu0::make(a.f[1] * b.f[2] - a.f[2] * b.f[1], a.f[2] * b.f[0] - a.f[0] * b.f[2],
                              a.f[0] * b.f[1] - a.f[1] * b.f[0], 0);
    }
    static u128 Min(u128 a, u128 b)
    {
        u128 r = a;
        for (int i = 0; i < 3; ++i) r.f[i] = a.f[i] < b.f[i] ? a.f[i] : b.f[i];
        return r;
    }
    static u128 Max(u128 a, u128 b)
    {
        u128 r = a;
        for (int i = 0; i < 3; ++i) r.f[i] = a.f[i] > b.f[i] ? a.f[i] : b.f[i];
        return r;
    }

    // xyz = r0*v.x + r1*v.y + r2*v.z; w preservado de v (Rotate é "tied" a v).
    static u128 RotateRowsTied(u128 r0, u128 r1, u128 r2, u128 v)
    {
        u128 out = v;
        for (int i = 0; i < 3; ++i) out.f[i] = r0.f[i] * v.f[0] + r1.f[i] * v.f[1] + r2.f[i] * v.f[2];
        return out;
    }
    template <class M> static u128 Rotate(const M& m, u128 v)
    {
        const PortQuadU* r = (const PortQuadU*)&m;
        return RotateRowsTied(r[0], r[1], r[2], v);
    }
    static u128 RotateRows(u128 r0, u128 r1, u128 r2, u128 v) { return RotateRowsTied(r0, r1, r2, v); }
    template <class M> static u128 Transform(const M& m, u128 v, f32 w)
    {
        const PortQuadU* r = (const PortQuadU*)&m;
        return TransformRows(r[0], r[1], r[2], r[3], v, w);
    }
    static u128 TransformRows(u128 r0, u128 r1, u128 r2, u128 r3, u128 v, f32 w)
    {
        u128 out = port_vu0::make(0, 0, 0, 0);
        for (int i = 0; i < 3; ++i) out.f[i] = r0.f[i] * v.f[0] + r1.f[i] * v.f[1] + r2.f[i] * v.f[2] + r3.f[i] * w;
        return out;
    }
    static u128 Transform4(u128 m0, u128 m1, u128 m2, u128 m3, u128 v)
    {
        u128 out;
        for (int i = 0; i < 4; ++i) out.f[i] = m0.f[i] * v.f[0] + m1.f[i] * v.f[1] + m2.f[i] * v.f[2] + m3.f[i] * v.f[3];
        return out;
    }
    // out = transpose(a) * b em 3x3; as quatro lanes de cada linha.
    template <class M> static void MulTransposed(M& out, const M& a, const M& b)
    {
        const PortQuadU* ra = (const PortQuadU*)&a;
        const PortQuadU* rb = (const PortQuadU*)&b;
        u128 res[3];
        for (int c = 0; c < 3; ++c)
            for (int i = 0; i < 4; ++i)
                res[c].f[i] = rb[0].f[i] * ra[0].f[c] + rb[1].f[i] * ra[1].f[c] + rb[2].f[i] * ra[2].f[c];
        PortQuadU* ro = (PortQuadU*)&out;
        for (int c = 0; c < 3; ++c) ro[c] = res[c];
    }
    template <class M> static u128 RotateTransposed(const M& m, u128 v)
    {
        const PortQuadU* r = (const PortQuadU*)&m;
        u128 out = port_vu0::make(0, 0, 0, 0);
        for (int i = 0; i < 3; ++i) out.f[i] = r[i].f[0] * v.f[0] + r[i].f[1] * v.f[1] + r[i].f[2] * v.f[2];
        return out;
    }
    static u128 MulXSum(u128 a, u128 s, u128 b, u128 t)
    {
        u128 r;
        for (int i = 0; i < 4; ++i) r.f[i] = a.f[i] * s.f[0] + b.f[i] * t.f[0];
        return r;
    }
    // Bits de sinal da MAC (7=x, 6=y, 5=z, 4=w) de d_k = r0.k*v.x + r1.k*v.y + r2.k*v.z - s.x.
    static u32 PlaneSigns(u128 r0, u128 r1, u128 r2, u128 v, u128 ones, u128 s)
    {
        u32 flags = 0;
        for (int k = 0; k < 4; ++k) {
            const f32 d = r0.f[k] * v.f[0] + r1.f[k] * v.f[1] + r2.f[k] * v.f[2] - ones.f[k] * s.f[0];
            if (d < 0.0f) flags |= 0x80u >> k;
        }
        return flags;
    }
    static u128 MulXSum3(u128 a, u128 s, u128 b, u128 t, u128 c, u128 u)
    {
        u128 r = MulXSum(a, s, b, t);
        for (int i = 0; i < 4; ++i) r.f[i] += c.f[i] * u.f[0];
        return r;
    }
    static u128 MulXSum4(u128 a, u128 s, u128 b, u128 t, u128 c, u128 u, u128 d, u128 v)
    {
        u128 r = MulXSum3(a, s, b, t, c, u);
        for (int i = 0; i < 4; ++i) r.f[i] += d.f[i] * v.f[0];
        return r;
    }
    template <class M> static u128 RotateMembers(const M& m, u128 v) { return Rotate(m, v); }
    template <class M> static u128 RotateTransposedMembers(const M& m, u128 v) { return RotateTransposed(m, v); }
    template <class M> static u128 RotateUntied(const M& m, u128 v) { return Rotate(m, v); }

    struct Vec {
        u128 q;
        template <class T> static Vec Of(const T& v) { Vec r; r.q = *(const PortQuadU*)&v; return r; }
        static Vec Scalar(f32 f) { Vec r; r.q = Vu0::Scalar(f); return r; }
        static Vec ScalarInGpr(f32 f) { Vec r; r.q = Vu0::ScalarInGpr(f); return r; }
        static Vec ScalarAt(const f32& f) { Vec r; r.q = Vu0::ScalarAt(f); return r; }
        static Vec ScalarAtCall(f32 f) { Vec r; r.q = Vu0::ScalarAtCall(f); return r; }
        static Vec ScalarAtValue(const f32 f) { Vec r; r.q = Vu0::ScalarAtValue(f); return r; }
        static Vec Zero() { Vec r; r.q = Vu0::Zero(); return r; }
        static Vec FromFloat(f32 f) { Vec r; r.q = Vu0::FromFloat(f); return r; }
    };
    static Vec W(u128 q) { Vec r; r.q = q; return r; }
    static Vec Sub(Vec a, Vec b) { return W(Sub(a.q, b.q)); }
    static Vec Add(Vec a, Vec b) { return W(Add(a.q, b.q)); }
    static Vec DivX(Vec a, Vec s) { return W(DivX(a.q, s.q)); }
    static Vec MulX(Vec a, Vec s) { return W(MulX(a.q, s.q)); }
    static Vec Dot(Vec a, Vec b) { return W(Dot(a.q, b.q)); }
    static Vec Length(Vec a) { return W(Length(a.q)); }
    static Vec DotXY(Vec a, Vec b) { return W(DotXY(a.q, b.q)); }
    static Vec Sqrt(Vec a) { return W(Sqrt(a.q)); }
    static Vec Min(Vec a, Vec b) { return W(Min(a.q, b.q)); }
    static Vec Max(Vec a, Vec b) { return W(Max(a.q, b.q)); }
    static Vec Cross(Vec a, Vec b) { return W(Cross(a.q, b.q)); }
    static Vec MulAddX(Vec a, Vec b, Vec s) { return W(MulAddX(a.q, b.q, s.q)); }
    static Vec NormalizeOr(Vec v, Vec fallback) { return W(NormalizeOr(v.q, fallback.q)); }
    static Vec MulXSum(Vec a, Vec s, Vec b, Vec t) { return W(MulXSum(a.q, s.q, b.q, t.q)); }
    static Vec MulXSum3(Vec a, Vec s, Vec b, Vec t, Vec c, Vec u) { return W(MulXSum3(a.q, s.q, b.q, t.q, c.q, u.q)); }
    static Vec MulXSum4(Vec a, Vec s, Vec b, Vec t, Vec c, Vec u, Vec d, Vec v)
    {
        return W(MulXSum4(a.q, s.q, b.q, t.q, c.q, u.q, d.q, v.q));
    }
    template <class M> static Vec Rotate(const M& m, Vec v) { return W(Rotate(m, v.q)); }
    static Vec MulAddX2(Vec a, Vec b, Vec s, Vec c, Vec t) { return W(MulAddX2(a.q, b.q, s.q, c.q, t.q)); }
    static Vec MulAddX2WeightFirst(Vec a, Vec s, Vec b, Vec t, Vec c) { return W(MulAddX2WeightFirst(a.q, s.q, b.q, t.q, c.q)); }
    static Vec MulAddX3(Vec a, Vec s, Vec b, Vec t, Vec c, Vec u, Vec d) { return W(MulAddX3(a.q, s.q, b.q, t.q, c.q, u.q, d.q)); }
    template <class M> static Vec RotateUntied(const M& m, Vec v) { return W(RotateUntied(m, v.q)); }
    template <class M> static Vec RotateTransposed(const M& m, Vec v) { return W(RotateTransposed(m, v.q)); }
    static Vec RotateRowsTied(Vec r0, Vec r1, Vec r2, Vec v) { return W(RotateRowsTied(r0.q, r1.q, r2.q, v.q)); }
    static f32 ToFloatMoved(Vec a) { return a.q.f[0]; }
    static f32 ToFloatY(Vec a) { return a.q.f[1]; }
    static f32 ToFloatZ(Vec a) { return a.q.f[2]; }
    static f32 ToFloat(Vec a) { return a.q.f[0]; }
    template <class T> static f32 Distance(const T& a, const T& b) { return ToFloat(Length(Sub(Vec::Of(a), Vec::Of(b)))); }

    // Microprogramas da VU0: emulados em alto nível em src/port/vu0_micro.cpp.
    static u128 s_vf[32];
    static u32 s_vi[16];
    static u128 s_boundsBefore[2];  // vf26/vf25 antes da última execução de 0x10 (ver vu0_micro.cpp)
    static void RunMicro(u32 address);
    template <int N> static void LoadVf(const void* p) { s_vf[N] = *(const PortQuadU*)p; }
    template <int N> static void CallMs() { RunMicro(N); }
    template <int N> static void MoveToVi(u32 v) { s_vi[N] = v & 0xFFFF; }
    template <int N> static u32 ReadViWait() { return N == 0 ? 0 : s_vi[N]; }
    static u32 NextLightGroup(u32 firstSlot, u32 count)
    {
        const u32 mask = s_vi[2];
        s_vi[3] = firstSlot & 0xFFFF;
        s_vi[4] = count & 0xFFFF;
        return mask;
    }
    struct ParticleFilter {
        static void Start(u128 row0, u128 row1, u128 row2, u128 row3, u128 scale, u128 boundA, u128 boundB,
                          u128 extra, u128 pos)
        {
            s_vf[31] = row0; s_vf[30] = row1; s_vf[29] = row2; s_vf[28] = row3;
            s_vf[27] = scale; s_vf[26] = boundA; s_vf[25] = boundB;
            Next(extra, pos);
        }
        static void Next(u128 extra, u128 pos)
        {
            s_vf[24] = extra;
            s_vf[23] = pos;
            RunMicro(0x10);
        }
        static void Wait() {}
        static void Results(u128& extra, u128& pos) { extra = s_vf[22]; pos = s_vf[21]; }
        // O EE lê os limites sem esperar a última execução (a do slot depois da última partícula).
        static void Bounds(u128& boundA, u128& boundB) { boundA = s_boundsBefore[0]; boundB = s_boundsBefore[1]; }
    };
};

#endif
