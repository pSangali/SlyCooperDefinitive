// SlyCooperDefinitive — incluído à força (-include) em cada unidade C++ do jogo.
// Os operadores de mínimo e máximo do g++ 2.95 (a <? b, a >? b) são reescritos por
// tools/port/prepare_decomp.py para `a <=> PortMin() <=> b` / `a <=> PortMax() <=> b`.
// O operador <=> fica entre deslocamento e relacionais, a mesma precedência do MIN_MAX do
// g++ 2.95, e é associativo à esquerda como ele. O resultado segue as conversões aritméticas usuais.
#ifndef PORT_PRELUDE_H
#define PORT_PRELUDE_H
/* Membro de tamanho zero que dá alinhamento 16 a um tipo sem um atributo aligned explícito
 * (tools/port/prepare_decomp.py, implicit_alignment). Com -fmax-type-align=4 o compilador não
 * presume esse alinhamento num acesso por ponteiro (o EE alinhava os dados, o PC nem sempre), mas o
 * layout (tamanho, offsets, alinhamento dos objetos) continua o mesmo. */
typedef float PortAlignVec __attribute__((vector_size(16)));

/* Ponto de espera dos laços de espera ativa (src/port/kernel.cpp). */
#ifdef __cplusplus
extern "C"
#endif
void PortSpinWait(void);

#ifdef __cplusplus

// Valor de 128 bits do EE (registrador da VU0 / quadword do GPR): agregado de 16 bytes alinhado,
// pois o i686 não tem inteiros de 128 bits. vu0.h dá os nomes u128/s128; os quadwords locais que
// as unidades declaram com mode(TI) viram este tipo em tools/port/prepare_decomp.py.
// O alinhamento 16 é implícito (PortAlignVec): um objeto u128 fica alinhado, mas uma referência ou
// ponteiro para u128 não promete 16 com -fmax-type-align=4. Com aligned(16) explícito, uma função
// que devolve u128& (Vu0::Q) marcava o retorno como alinhado, e o otimizador gerava movaps sobre
// dados que o EE alinhava e o PC não (um Mat4 local visto como Mat4A).
struct PortQuad {
    union {
        unsigned int w[4];
        float f[4];
        unsigned long long d[2];
    };
    PortAlignVec _portAlign16[0];
};
static_assert(sizeof(PortQuad) == 16 && alignof(PortQuad) == 16, "PortQuad: 16 bytes, alinhado a 16");

struct PortMin {};
struct PortMax {};
template <class T> struct PortMinLhs { T a; };
template <class T> struct PortMaxLhs { T a; };

template <class T> inline PortMinLhs<T> operator<=>(T a, PortMin) { return {a}; }
template <class T> inline PortMaxLhs<T> operator<=>(T a, PortMax) { return {a}; }
template <class T, class U> inline auto operator<=>(PortMinLhs<T> l, U b) -> decltype(l.a + b)
{
    return b < l.a ? b : l.a;
}
template <class T, class U> inline auto operator<=>(PortMaxLhs<T> l, U b) -> decltype(l.a + b)
{
    return l.a < b ? b : l.a;
}

#endif
// Quadword lido/escrito por ponteiro: o EE alinhava os dados em 16 e a lq usa esse alinhamento;
// no PC a memória apontada pode não estar alinhada (ex.: um f32[4] global), e um acesso SSE
// alinhado (movaps) falharia. Este tipo gera movups, que aceita qualquer endereço.
typedef PortQuad PortQuadU __attribute__((aligned(1)));

#endif
