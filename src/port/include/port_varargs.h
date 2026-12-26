// SlyCooperDefinitive — argumentos variáveis no layout do PS2.
// No EABI do EE cada argumento variável ocupa um slot de 8 bytes (inteiros estendidos a 64 bits,
// ponteiros na palavra baixa, floats promovidos a double), e o código do jogo lê esses slots por
// endereço (__builtin_next_arg com deslocamentos fixos). O port lê os argumentos reais com va_arg
// e os reempacota nesse layout: o código original continua lendo do mesmo jeito.
// Usado pelas substituições de tools/port/patches.py.
#ifndef PORT_VARARGS_H
#define PORT_VARARGS_H

#include "common.h"

typedef __builtin_va_list PortVaList;
#define PORT_VA_START(va, last) __builtin_va_start(va, last)
#define PORT_VA_ARG(va, T) __builtin_va_arg(va, T)
#define PORT_VA_END(va) __builtin_va_end(va)

static inline u64 PortSlotInt(s32 v) { return (u64)(s64)v; }
static inline u64 PortSlotPtr(const void* p) { return (u64)(uptr)p; }
static inline u64 PortSlotDouble(double d)
{
    u64 bits;
    __builtin_memcpy(&bits, &d, 8);
    return bits;
}

// Empacota os argumentos de uma string de formato do formatador do jogo (text_format.cpp):
// conversões % c s p n d i u o x b e f g, flags -+ #0, '*' em largura e precisão,
// comprimentos h l ll L q e os vetores/matrizes v V m M (um ponteiro). Devolve o número de slots.
// Aborta (__builtin_trap) se faltar espaço: nunca lê além dos argumentos reais.
s32 PortPackFormatArgs(const char* fmt, PortVaList* va, u64* slots, s32 maxSlots);

#define PORT_FORMAT_SLOTS 64
// Dentro de uma função variádica: monta os slots a partir dos argumentos depois de `last`.
#define PORT_PACK_FORMAT(slots, fmt, last)                          \
    do {                                                            \
        PortVaList port_va_;                                        \
        PORT_VA_START(port_va_, last);                              \
        PortPackFormatArgs(fmt, &port_va_, slots, PORT_FORMAT_SLOTS); \
        PORT_VA_END(port_va_);                                      \
    } while (0)

#endif
