/* SlyCooperDefinitive — as instruções multimídia de 128 bits do EE usadas pela compensação de
 * movimento do MPEG (src/asm/mpeg_motion_compensation.c do decomp), em C portável.
 * tools/port/prepare_decomp.py troca o bloco de assembly daquele arquivo por este cabeçalho; as
 * rotinas continuam as do decomp, com os mesmos resultados. Semântica conforme o manual do EE:
 *   qfsrv: 16 bytes a partir de SA bytes no valor de 32 bytes (rs alto, rt baixo); mtsab: SA = valor & 15;
 *   pextlb/pextub com zero: bytes baixos/altos estendidos a meias-palavras; paddh/psubh: meias-palavras
 *   com volta; psrlh: deslocamento lógico; pcgth/pminh/pmaxh: comparações com sinal; ppacb: byte baixo
 *   de cada meia-palavra, rt e depois rs; pcpyld: metades baixas (rt baixo, rs alto); pcpyud: metade alta. */
#ifndef PORT_MMI_H
#define PORT_MMI_H

typedef struct { u8 b[16]; } PortQuadU;
typedef PortQuadU u128;

static __inline__ u128 PortQuadBytes(const void* p)
{
    u128 r;
    __builtin_memcpy(r.b, p, 16);
    return r;
}

static __inline__ u16 PortLane(u128 v, int i) { return (u16)(v.b[2 * i] | (v.b[2 * i + 1] << 8)); }
static __inline__ void PortSetLane(u128* v, int i, u16 x) { v->b[2 * i] = (u8)x; v->b[2 * i + 1] = (u8)(x >> 8); }

static __inline__ u128 FunnelShift(u128 high, u128 low, s32 bytes)
{
    u8 all[32];
    u128 r;
    int k, s = bytes & 15;
    __builtin_memcpy(all, low.b, 16);
    __builtin_memcpy(all + 16, high.b, 16);
    for (k = 0; k < 16; k++) r.b[k] = all[s + k];
    return r;
}

static __inline__ void FunnelShiftBoth(u128 high, u128 low, s32 bytes, u128* forward, u128* backward)
{
    *forward = FunnelShift(high, low, bytes);
    *backward = FunnelShift(low, high, bytes);
}

typedef s32 Shift;
static __inline__ Shift SetShift(s32 bytes) { return bytes & 15; }
static __inline__ u128 Funnel(u128 high, u128 low, Shift sa) { return FunnelShift(high, low, sa); }

static __inline__ u128 LoadDouble(const u8* p)
{
    u128 r;
    __builtin_memset(r.b, 0, 16);
    __builtin_memcpy(r.b, p, 8);
    return r;
}

static __inline__ u128 CombineLow(u128 high, u128 low)
{
    u128 r;
    __builtin_memcpy(r.b, low.b, 8);
    __builtin_memcpy(r.b + 8, high.b, 8);
    return r;
}

static __inline__ u128 BytesLow(u128 v)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, v.b[i]);
    return r;
}

static __inline__ u128 BytesHigh(u128 v)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, v.b[8 + i]);
    return r;
}

static __inline__ u128 AddH(u128 a, u128 b)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, (u16)(PortLane(a, i) + PortLane(b, i)));
    return r;
}

static __inline__ u128 SubH(u128 a, u128 b)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, (u16)(PortLane(a, i) - PortLane(b, i)));
    return r;
}

static __inline__ u128 PortShiftRightH(u128 v, int n)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, (u16)(PortLane(v, i) >> n));
    return r;
}
static __inline__ u128 ShiftRightH1(u128 v) { return PortShiftRightH(v, 1); }
static __inline__ u128 ShiftRightH2(u128 v) { return PortShiftRightH(v, 2); }
static __inline__ u128 ShiftRightH8(u128 v) { return PortShiftRightH(v, 8); }
static __inline__ u128 ShiftRightH15(u128 v) { return PortShiftRightH(v, 15); }

static __inline__ u128 AllBits(void)
{
    u128 r;
    __builtin_memset(r.b, 0xFF, 16);
    return r;
}

static __inline__ u128 PositiveH(u128 v)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, (s16)PortLane(v, i) > 0 ? 0xFFFF : 0);
    return r;
}

static __inline__ u128 MinH(u128 a, u128 b)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) {
        s16 x = (s16)PortLane(a, i), y = (s16)PortLane(b, i);
        PortSetLane(&r, i, (u16)(x < y ? x : y));
    }
    return r;
}

static __inline__ u128 NonNegativeH(u128 v)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) {
        s16 x = (s16)PortLane(v, i);
        PortSetLane(&r, i, (u16)(x > 0 ? x : 0));
    }
    return r;
}

static __inline__ u128 PackBytes(u128 high, u128 low)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) {
        r.b[i] = low.b[2 * i];
        r.b[8 + i] = high.b[2 * i];
    }
    return r;
}

static __inline__ u64 LowDwordDownByte(u128 v)
{
    u64 x;
    __builtin_memcpy(&x, v.b, 8);
    return x >> 8;
}

static __inline__ u64 HighDword(u128 v)
{
    u64 x;
    __builtin_memcpy(&x, v.b + 8, 8);
    return x;
}

static __inline__ u128 BytesLowOf(u64 v)
{
    u128 r;
    int i;
    for (i = 0; i < 8; i++) PortSetLane(&r, i, (u16)((v >> (8 * i)) & 0xFF));
    return r;
}

#endif
