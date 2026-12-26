// Teste da VU1 (vu1.cpp) pelo VIF1 (vif.cpp): MPG, UNPACK na memória de dados (formatos, máscara,
// STMOD, escrita com salto, endereço relativo a TOPS), MSCAL com TOP em buffer duplo e o tempo do
// pipeline: slot de atraso do desvio e do bit E, Q antes e depois de WAITQ, flags MAC 4 ciclos
// depois, espera do FMAC antes de um SQ, e o XGKICK entregando o pacote ao GS pelo PATH1.
//
// O programa foi montado com third_party/sly1-decomp/tools/vu.py (CC0) a partir deste texto:
//         nop                          | iaddiu vi1, vi0, 3
//         nop                          | lq.xyzw vf2, 0(vi0)
//         addw.xyzw vf3, vf2, vf0      | iaddiu vi2, vi0, 0
// loop:   nop                          | iaddi vi1, vi1, -1
//         nop                          | ibne vi1, vi0, loop
//         nop                          | iaddiu vi2, vi2, 1
//         mul.xyzw vf4, vf3, vf3       | div q, vf3.x, vf2.y
//         nop                          | sq.xyzw vf3, 1(vi0)
//         addq.x vf5, vf0, q           | nop
//         nop                          | waitq
//         addq.x vf6, vf0, q           | sq.xyzw vf4, 2(vi0)
//         subw.w vf7, vf0, vf0         | nop
//         nop                          | fmand vi3, vi4
//         nop                          | nop            (três vezes)
//         nop                          | fmand vi5, vi4
//         nop                          | xtop vi6
//         nop                          | xgkick vi6
//         nop[e]                       | iaddiu vi7, vi0, 9
//         nop                          | iaddiu vi8, vi0, 7
//         nop                          | iaddiu vi9, vi0, 5
// (`.mpg` em VIF codes: NOP, MPG de 22 pares no endereço 0.)
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "port_gs.h"
#include "port_kernel.h"
#include "port_vif.h"
#include "port_vu1.h"

static const uint32_t kProgram[] = {
    0x00000000, 0x4A160000, 0x10010003, 0x000002FF, 0x01E20000, 0x000002FF,
    0x10020000, 0x01E010C3, 0x80010FF2, 0x000002FF, 0x520107FE, 0x000002FF,
    0x10021001, 0x000002FF, 0x80821BBC, 0x01E3192A, 0x03E01801, 0x000002FF,
    0x8000033C, 0x0100015C, 0x800003BF, 0x000002FF, 0x03E02002, 0x010001A0,
    0x8000033C, 0x002001C7, 0x34032000, 0x000002FF, 0x8000033C, 0x000002FF,
    0x8000033C, 0x000002FF, 0x8000033C, 0x000002FF, 0x34052000, 0x000002FF,
    0x800606BC, 0x000002FF, 0x800036FC, 0x000002FF, 0x10070009, 0x400002FF,
    0x10080007, 0x000002FF, 0x10090005, 0x000002FF,
};

static int g_fails = 0;
static void Check(bool ok, const char* what)
{
    if (!ok) { std::fprintf(stderr, "falhou: %s\n", what); g_fails++; }
}

static uint32_t VifCode(uint32_t cmd, uint32_t num, uint32_t imm) { return (cmd << 24) | (num << 16) | imm; }
static uint32_t Bits(float f) { uint32_t b; std::memcpy(&b, &f, 4); return b; }
static float Float(uint32_t b) { float f; std::memcpy(&f, &b, 4); return f; }

static void Send(const std::vector<uint32_t>& w) { PortVif1Consume(reinterpret_cast<const uint8_t*>(w.data()), uint32_t(w.size() * 4)); }

static const uint32_t* Mem(uint32_t qw) { return reinterpret_cast<const uint32_t*>(PortVu1DataMemory() + qw * 16); }

static void TestProgram()
{
    PortVif1Reset();
    PortGsReset();
    Send(std::vector<uint32_t>(kProgram, kProgram + sizeof(kProgram) / 4));

    std::vector<uint32_t> w;
    w.push_back(VifCode(0x01, 0, 0x0101));                       // STCYCL 1,1
    w.push_back(VifCode(0x6C, 1, 0));                            // UNPACK V4-32 1 qword em 0
    for (float f : {1.0f, 4.0f, 3.0f, 4.0f}) w.push_back(Bits(f));
    w.push_back(VifCode(0x03, 0, 0x20));                         // BASE 0x20
    w.push_back(VifCode(0x02, 0, 0));                            // OFFSET 0: TOPS = 0x20
    // pacote GIF em TOPS+0 (bit FLG): GIFtag PACKED NLOOP 1 EOP NREG 1 A+D, depois FINISH
    w.push_back(VifCode(0x6C, 2, 0x8000));
    const uint64_t tag = 1ull | (1ull << 15) | (1ull << 60);
    w.insert(w.end(), {uint32_t(tag), uint32_t(tag >> 32), 0xE, 0, 0, 0, 0x61, 0});
    Send(w);
    Check(Mem(0x20)[0] == 0x8001, "UNPACK relativo a TOPS");

    PortVu1GetState().vi[4] = 0xFFFF;
    const uint64_t finishBefore = PortGsGetStats().finishWrites;
    Send({VifCode(0x14, 0, 0)});                                 // MSCAL 0

    const PortVu1State& s = PortVu1GetState();
    Check(s.vi[1] == 0 && s.vi[2] == 3, "laço com slot de atraso (vi1 0, vi2 3)");
    Check(Float(Mem(1)[0]) == 2.0f && Float(Mem(1)[1]) == 5.0f && Float(Mem(1)[3]) == 5.0f, "vf3 = vf2 + vf0.w guardado");
    Check(Float(Mem(2)[0]) == 4.0f && Float(Mem(2)[1]) == 25.0f && Float(Mem(2)[2]) == 16.0f,
          "SQ espera o MUL (vf4 = vf3 * vf3)");
    Check(s.vf[5][0] == 0, "Q lido antes do fim do DIV é o antigo");
    Check(Float(s.vf[6][0]) == 0.5f, "Q depois de WAITQ = 2/4");
    Check(s.vi[3] == 0x8, "FMAND logo depois vê a flag antiga (Z de vf5.x)");
    Check(s.vi[5] == 0x1, "FMAND 4 ciclos depois vê Z de vf7.w");
    Check(s.vi[6] == 0x20, "XTOP = TOPS do MSCAL");
    Check(s.vi[7] == 9 && s.vi[8] == 7 && s.vi[9] == 0, "bit E executa o par seguinte e para");
    Check(PortVu1GetStats().kicks == 1 && PortVu1GetStats().kickBytes == 32, "XGKICK de um pacote de 32 bytes");
    Check(PortGsGetStats().finishWrites == finishBefore + 1, "FINISH chegou ao GS pelo PATH1");
}

static void TestUnpack()
{
    PortVif1Reset();
    std::vector<uint32_t> w;
    // V3-16 com sinal, CL 2 WL 1 (escreve 1 a cada 2 qwords), STMOD 1 (soma ROW).
    w.push_back(VifCode(0x01, 0, 0x0102));
    w.push_back(VifCode(0x30, 0, 0));                            // STROW
    w.insert(w.end(), {10, 20, 30, 40});
    w.push_back(VifCode(0x05, 0, 1));                            // STMOD offset
    w.push_back(VifCode(0x69, 2, 0x100));                        // UNPACK V3-16, NUM 2, em 0x100
    // elementos (1, -2, 3) e (4, 5, -6): 6 meias palavras = 3 palavras
    w.push_back(0xFFFE0001u); w.push_back(0x00040003u); w.push_back(0xFFFA0005u);
    w.push_back(VifCode(0x05, 0, 0));
    // S-8 sem sinal (bit 14), com máscara: x dado, y ROW, z COL, w protegido.
    w.push_back(VifCode(0x01, 0, 0x0101));
    w.push_back(VifCode(0x20, 0, 0)); w.push_back(0xE4E4E4E4u);  // STMASK: 00 01 10 11 em cada linha
    w.push_back(VifCode(0x31, 0, 0)); w.push_back(77); w.push_back(0); w.push_back(0); w.push_back(0);  // STCOL
    w.push_back(VifCode(0x72, 1, 0x4000 | 0x110));               // UNPACK S-8 com máscara, NUM 1
    w.push_back(0x000000F0u);
    std::vector<uint8_t> raw(w.size() * 4);
    std::memcpy(raw.data(), w.data(), raw.size());
    // Pré-escreve o w do destino do S-8 para ver a proteção.
    std::memset(PortVu1DataMemory() + 0x110 * 16 + 12, 0x5A, 4);
    for (size_t i = 0; i < raw.size(); i += 8) PortVif1Consume(raw.data() + i, uint32_t(std::min<size_t>(8, raw.size() - i)));

    const int32_t* a = reinterpret_cast<const int32_t*>(Mem(0x100));
    const int32_t* b = reinterpret_cast<const int32_t*>(Mem(0x102));
    Check(a[0] == 11 && a[1] == 18 && a[2] == 33, "V3-16 com sinal + ROW (primeiro elemento)");
    Check(b[0] == 14 && b[1] == 25 && b[2] == 24, "CL 2 WL 1: segundo elemento dois qwords depois");
    Check(Mem(0x101)[0] == 0, "qword pulado não é escrito");
    const uint32_t* c = Mem(0x110);
    Check(c[0] == 0xF0, "S-8 sem sinal no campo de dado");
    Check(c[1] == 20, "máscara 1: ROW.y");
    Check(c[2] == 77, "máscara 2: COL da linha 0");
    Check(c[3] == 0x5A5A5A5Au, "máscara 3: campo protegido");
}

int main()
{
    PortKernelInit();
    TestProgram();
    TestUnpack();
    if (g_fails == 0) std::printf("vu1: ok\n");
    return g_fails ? 1 : 0;
}
