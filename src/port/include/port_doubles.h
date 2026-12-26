// SlyCooperDefinitive — contas com double por software, em double nativo.
//
// O decomp define estas funções (src/sdk/soft_float*.c) com os bits do double num u64 e as declara, em
// quem chama, com double. No EE os dois vão no mesmo registrador; no x86 o u64 volta em EDX:EAX e o
// double em ST(0): quem chamava lia lixo (os pesos das animações do Sly viravam infinito e o corpo
// dele sumia). Incluído depois das declarações, troca as chamadas por contas nativas.
#ifndef PORT_DOUBLES_H
#define PORT_DOUBLES_H

static inline double PortAddDoubles(double a, double b) { return a + b; }
static inline double PortSubtractDoubles(double a, double b) { return a - b; }
static inline double PortMultiplyDoubles(double a, double b) { return a * b; }
static inline double PortDivideDoubles(double a, double b) { return a / b; }
static inline double PortConvertFloatToDouble(float x) { return x; }
static inline double PortConvertS32ToDouble(int x) { return x; }
// Só FormatExponent chama: os bits do inteiro lidos como double, como no EE.
static inline double PortConvertDoubleToU64(double a)
{
    union { unsigned long long i; double d; } bits;
    bits.i = a < 0 ? 0 : (unsigned long long)a;
    return bits.d;
}

#define ConvertDoubleToU64 PortConvertDoubleToU64
#define AddDoubles PortAddDoubles
#define SubtractDoubles PortSubtractDoubles
#define MultiplyDoubles PortMultiplyDoubles
#define DivideDoubles PortDivideDoubles
#define ConvertFloatToDouble PortConvertFloatToDouble
#define ConvertS32ToDouble PortConvertS32ToDouble

#endif
