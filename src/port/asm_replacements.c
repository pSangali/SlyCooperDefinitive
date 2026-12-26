/* SlyCooperDefinitive — substitutos em C das unidades de sly1-decomp src/asm/.
 * As rotinas de memória e strings são as da biblioteca C do jogo, que o original escreveu com
 * instruções de 128 bits do EE. A semântica segue os comentários do decomp; a implementação é em C
 * comum, nunca as funções do host, para manter o comportamento em casos de sobreposição.
 * O que depende de hardware fica em stubs explícitos marcados TEMPORÁRIO. */
#include "common.h"

/* memcmp: diferença do primeiro byte diferente, como unsigned char. */
s32 CompareMemory(const void* a, const void* b, u32 n)
{
    const u8* x = (const u8*)a;
    const u8* y = (const u8*)b;
    for (u32 i = 0; i < n; i++)
        if (x[i] != y[i]) return (s32)x[i] - (s32)y[i];
    return 0;
}

/* Cópia byte a byte, do primeiro ao último, mesmo com sobreposição (decomp: "the result is that of a
 * copy one byte at a time from the first byte to the last"). */
void* CopyBytes(void* dst, const void* src, u32 n)
{
    u8* d = (u8*)dst;
    const u8* s = (const u8*)src;
    for (u32 i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

/* memmove: correto com sobreposição em qualquer direção. */
void* MoveMemory(void* dst, const void* src, u32 n)
{
    u8* d = (u8*)dst;
    const u8* s = (const u8*)src;
    if (d < s) {
        for (u32 i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (u32 i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

/* memset: o byte baixo de value em n bytes. */
void* FillMemory(void* dst, s32 value, u32 n)
{
    u8* d = (u8*)dst;
    for (u32 i = 0; i < n; i++) d[i] = (u8)value;
    return dst;
}

/* strcmp: diferença do primeiro byte diferente, como unsigned char. */
s32 CompareStrings(const char* a, const char* b)
{
    const u8* x = (const u8*)a;
    const u8* y = (const u8*)b;
    while (*x && *x == *y) { x++; y++; }
    return (s32)*x - (s32)*y;
}

/* strncpy: copia até n bytes; completa com zeros depois do terminador; devolve dst. */
char* CopyStringBounded(char* dst, const char* src, u32 n)
{
    u32 i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

/* Write-back da cache de dados para DMA: no PC a memória é coerente, nada a fazer. */
void WriteBackDataCacheRangeByTag(u32 start, u32 end) { (void)start; (void)end; }
