// SlyCooperDefinitive — codificador mínimo de x86 de 32 bits + SSE2, para o recompilador da VU1
// (src/port/vu1_jit.inc). Só o que o recompilador usa; operandos de memória são absolutos
// (variáveis globais: endereço de 32 bits) ou registrador-base + deslocamento.
#ifndef PORT_X86_EMIT_H
#define PORT_X86_EMIT_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace x86 {

enum Reg : uint8_t { EAX = 0, ECX = 1, EDX = 2, EBX = 3, ESP = 4, EBP = 5, ESI = 6, EDI = 7, NOREG = 0xFF };
enum Cond : uint8_t { kO = 0, kNO = 1, kB = 2, kAE = 3, kE = 4, kNE = 5, kBE = 6, kA = 7,
                      kS = 8, kNS = 9, kL = 0xC, kGE = 0xD, kLE = 0xE, kG = 0xF };
enum Alu : uint8_t { ADD = 0, OR = 1, ADC = 2, SBB = 3, AND = 4, SUB = 5, XOR = 6, CMP = 7 };
enum Sh : uint8_t { SHL = 4, SHR = 5, SAR = 7 };

struct Mem {
    Reg base;
    int32_t disp;
};
inline Mem Abs(const void* p) { return {NOREG, int32_t(reinterpret_cast<uintptr_t>(p))}; }
inline Mem At(Reg base, const void* p) { return {base, int32_t(reinterpret_cast<uintptr_t>(p))}; }

class Emitter {
public:
    Emitter(uint8_t* buffer, size_t capacity) : buf_(buffer), cap_(capacity) {}
    size_t Size() const { return pos_; }
    bool Overflow() const { return overflow_; }

    void Byte(uint8_t v) { if (pos_ < cap_) buf_[pos_++] = v; else overflow_ = true; }
    void Dword(uint32_t v) { for (int i = 0; i < 4; i++) Byte(uint8_t(v >> (i * 8))); }

    // Inteiros
    void MovRM(Reg r, Mem m) { Byte(0x8B); ModRM(r, m); }
    void MovMR(Mem m, Reg r) { Byte(0x89); ModRM(r, m); }
    void MovRR(Reg d, Reg s) { Byte(0x8B); ModRR(d, s); }
    void MovRI(Reg r, uint32_t v) { Byte(uint8_t(0xB8 + r)); Dword(v); }
    void MovMI(Mem m, uint32_t v) { Byte(0xC7); ModRM(0, m); Dword(v); }
    void Movzx16(Reg r, Mem m) { Byte(0x0F); Byte(0xB7); ModRM(r, m); }
    void Movsx16(Reg r, Mem m) { Byte(0x0F); Byte(0xBF); ModRM(r, m); }
    void Mov16MR(Mem m, Reg r) { Byte(0x66); Byte(0x89); ModRM(r, m); }
    void AluRI(Alu op, Reg r, uint32_t v)
    {
        if (int32_t(v) >= -128 && int32_t(v) <= 127) { Byte(0x83); ModRR(op, r); Byte(uint8_t(v)); }
        else { Byte(0x81); ModRR(op, r); Dword(v); }
    }
    void AluMI(Alu op, Mem m, uint32_t v)
    {
        if (int32_t(v) >= -128 && int32_t(v) <= 127) { Byte(0x83); ModRM(op, m); Byte(uint8_t(v)); }
        else { Byte(0x81); ModRM(op, m); Dword(v); }
    }
    void AluRR(Alu op, Reg d, Reg s) { Byte(uint8_t(op * 8 + 3)); ModRR(d, s); }
    void AluRM(Alu op, Reg d, Mem m) { Byte(uint8_t(op * 8 + 3)); ModRM(d, m); }
    void TestRR(Reg a, Reg b) { Byte(0x85); ModRR(b, a); }
    void TestRI(Reg r, uint32_t v) { if (r == EAX) { Byte(0xA9); } else { Byte(0xF7); ModRR(0, r); } Dword(v); }
    void ImulRRI(Reg d, Reg s, int8_t v) { Byte(0x6B); ModRR(d, s); Byte(uint8_t(v)); }
    void Shift(Sh op, Reg r, uint8_t n) { Byte(0xC1); ModRR(op, r); Byte(n); }
    void SetccM(Cond c, Mem m) { Byte(0x0F); Byte(uint8_t(0x90 + c)); ModRM(0, m); }
    void Push(Reg r) { Byte(uint8_t(0x50 + r)); }
    void Pop(Reg r) { Byte(uint8_t(0x58 + r)); }
    void PushI(uint32_t v) { Byte(0x68); Dword(v); }
    void Ret() { Byte(0xC3); }
    void Call(const void* fn) { MovRI(EAX, uint32_t(reinterpret_cast<uintptr_t>(fn))); Byte(0xFF); ModRR(2, EAX); }
    void AddEsp(uint32_t n) { AluRI(ADD, ESP, n); }

    // Desvios curtos para a frente: Jcc8/Jmp8 devolvem o ponto a completar com Bind8.
    size_t Jcc8(Cond c) { Byte(uint8_t(0x70 + c)); Byte(0); return pos_; }
    size_t Jmp8() { Byte(0xEB); Byte(0); return pos_; }
    void Bind8(size_t at)
    {
        const size_t d = pos_ - at;
        if (d > 127) { std::fprintf(stderr, "[vu1 jit] desvio curto longo demais (%u)\n", unsigned(d)); std::abort(); }
        if (at <= cap_) buf_[at - 1] = uint8_t(d);
    }

    // Desvios longos para a frente: Jmp32/Jcc32 + Bind32.
    size_t Jcc32(Cond c) { Byte(0x0F); Byte(uint8_t(0x80 + c)); Dword(0); return pos_; }
    size_t Jmp32() { Byte(0xE9); Dword(0); return pos_; }
    void Jmp32To(size_t target)  // salto para uma posição já emitida (ou conhecida) do mesmo buffer
    {
        Byte(0xE9);
        Dword(uint32_t(int32_t(target) - int32_t(pos_ + 4)));
    }
    void Bind32(size_t at)
    {
        const int32_t d = int32_t(pos_ - at);
        if (at <= cap_) std::memcpy(buf_ + at - 4, &d, 4);
    }

    // SSE2 (xmm0..7 como inteiros 0..7)
    void MovdXR(int x, Reg r) { Byte(0x66); Byte(0x0F); Byte(0x6E); ModRR(uint8_t(x), r); }
    void MovdRX(Reg r, int x) { Byte(0x66); Byte(0x0F); Byte(0x7E); ModRR(uint8_t(x), r); }
    void Cvtss2sd(int d, int s) { SseRR(0xF3, 0x5A, d, s); }
    void Cvtsd2ss(int d, int s) { SseRR(0xF2, 0x5A, d, s); }
    void Addsd(int d, int s) { SseRR(0xF2, 0x58, d, s); }
    void Mulsd(int d, int s) { SseRR(0xF2, 0x59, d, s); }
    void Divsd(int d, int s) { SseRR(0xF2, 0x5E, d, s); }
    void Subsd(int d, int s) { SseRR(0xF2, 0x5C, d, s); }
    void Minsd(int d, int s) { SseRR(0xF2, 0x5D, d, s); }
    void Maxsd(int d, int s) { SseRR(0xF2, 0x5F, d, s); }
    void Xorpd(int d, int s) { SseRR(0x66, 0x57, d, s); }
    void Ucomisd(int a, int b) { SseRR(0x66, 0x2E, a, b); }
    void UcomisdM(int a, Mem m) { Byte(0x66); Byte(0x0F); Byte(0x2E); ModRM(uint8_t(a), m); }
    // SSE/SSE2 empacotado. pre 0 = sem prefixo.
    void PRR(uint8_t pre, uint8_t op, int d, int src) { if (pre) Byte(pre); Byte(0x0F); Byte(op); ModRR(uint8_t(d), Reg(src)); }
    void PRM(uint8_t pre, uint8_t op, int d, Mem m) { if (pre) Byte(pre); Byte(0x0F); Byte(op); ModRM(uint8_t(d), m); }
    void MovupsXM(int x, Mem m) { PRM(0, 0x10, x, m); }
    void MovupsMX(Mem m, int x) { PRM(0, 0x11, x, m); }
    void Movaps(int d, int src) { PRR(0, 0x28, d, src); }
    void Cvtps2pd(int d, int src) { PRR(0, 0x5A, d, src); }
    void Cvtpd2ps(int d, int src) { PRR(0x66, 0x5A, d, src); }
    void Movhlps(int d, int src) { PRR(0, 0x12, d, src); }
    void Movlhps(int d, int src) { PRR(0, 0x16, d, src); }
    // As quatro pistas em precisão simples.
    void Addps(int d, int src) { PRR(0, 0x58, d, src); }
    void Subps(int d, int src) { PRR(0, 0x5C, d, src); }
    void Maxps(int d, int src) { PRR(0, 0x5F, d, src); }
    void Minps(int d, int src) { PRR(0, 0x5D, d, src); }
    void PcmpgtdM(int d, Mem m) { PRM(0x66, 0x66, d, m); }
    // FMA3 (só com suporte do processador): d = d + a * b, e d = d - a * b, com um arredondamento só.
    void Vfmadd231ps(int d, int a, int b) { Vex231(0xB8, d, a, b); }
    void Vfnmadd231ps(int d, int a, int b) { Vex231(0xBC, d, a, b); }
    void Vex231(uint8_t op, int d, int a, int b)
    {
        Byte(0xC4); Byte(0xE2); Byte(uint8_t(((~a & 15) << 3) | 1)); Byte(op); ModRR(uint8_t(d), Reg(b));
    }
    void Addpd(int d, int src) { PRR(0x66, 0x58, d, src); }
    void Mulpd(int d, int src) { PRR(0x66, 0x59, d, src); }
    void Subpd(int d, int src) { PRR(0x66, 0x5C, d, src); }
    void Minpd(int d, int src) { PRR(0x66, 0x5D, d, src); }
    void Maxpd(int d, int src) { PRR(0x66, 0x5F, d, src); }
    void Cmppd(int d, int src, uint8_t pred) { PRR(0x66, 0xC2, d, src); Byte(pred); }
    void Cvtdq2ps(int d, int src) { PRR(0, 0x5B, d, src); }
    void Cvttps2dq(int d, int src) { PRR(0xF3, 0x5B, d, src); }
    void Mulps(int d, int src) { PRR(0, 0x59, d, src); }
    void PsradI(int x, uint8_t imm) { Byte(0x66); Byte(0x0F); Byte(0x72); ModRR(4, Reg(x)); Byte(imm); }
    void Cmpps(int d, int src, uint8_t pred) { PRR(0, 0xC2, d, src); Byte(pred); }
    void Shufps(int d, int src, uint8_t imm) { PRR(0, 0xC6, d, src); Byte(imm); }
    void Pshufd(int d, int src, uint8_t imm) { PRR(0x66, 0x70, d, src); Byte(imm); }
    void Movmskps(Reg r, int x) { Byte(0x0F); Byte(0x50); ModRR(uint8_t(r), Reg(x)); }
    void Packssdw(int d, int src) { PRR(0x66, 0x6B, d, src); }
    void Packsswb(int d, int src) { PRR(0x66, 0x63, d, src); }
    void Pmovmskb(Reg r, int x) { Byte(0x66); Byte(0x0F); Byte(0xD7); ModRR(uint8_t(r), Reg(x)); }
    void Pand(int d, int src) { PRR(0x66, 0xDB, d, src); }
    void PandM(int d, Mem m) { PRM(0x66, 0xDB, d, m); }   // m alinhado em 16
    void Pandn(int d, int src) { PRR(0x66, 0xDF, d, src); }
    void Por(int d, int src) { PRR(0x66, 0xEB, d, src); }
    void PorM(int d, Mem m) { PRM(0x66, 0xEB, d, m); }
    void Pxor(int d, int src) { PRR(0x66, 0xEF, d, src); }
    void Pcmpeqd(int d, int src) { PRR(0x66, 0x76, d, src); }
    void PcmpeqdM(int d, Mem m) { PRM(0x66, 0x76, d, m); }
    void MovapsXM(int x, Mem m) { PRM(0, 0x28, x, m); }  // m alinhado em 16
    void Movzx8(Reg r, Mem m) { Byte(0x0F); Byte(0xB6); ModRM(r, m); }

    void MovsdMX(Mem m, int x) { Byte(0xF2); Byte(0x0F); Byte(0x11); ModRM(uint8_t(x), m); }

private:
    void ModRR(uint8_t reg, Reg rm) { Byte(uint8_t(0xC0 | (reg << 3) | rm)); }
    void ModRM(uint8_t reg, Mem m)
    {
        if (m.base == NOREG) { Byte(uint8_t(0x05 | (reg << 3))); Dword(uint32_t(m.disp)); return; }
        if (m.base == ESP) { std::fprintf(stderr, "[vu1 jit] base ESP não suportada\n"); std::abort(); }
        if (m.disp >= -128 && m.disp <= 127) { Byte(uint8_t(0x40 | (reg << 3) | m.base)); Byte(uint8_t(m.disp)); return; }
        Byte(uint8_t(0x80 | (reg << 3) | m.base));
        Dword(uint32_t(m.disp));
    }
    void SseRR(uint8_t prefix, uint8_t op, int d, int s) { Byte(prefix); Byte(0x0F); Byte(op); ModRR(uint8_t(d), Reg(s)); }

    uint8_t* buf_;
    size_t cap_;
    size_t pos_ = 0;
    bool overflow_ = false;
};

}  // namespace x86

#endif
