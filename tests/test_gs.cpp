// Teste do leitor de pacotes GIF: FINISH liga CSR.FINISH e levanta a interrupção do GS só com
// IMR.FINISHMSK desmascarado; o qword partido entre dois blocos é remontado; IMAGE e REGLIST são
// pulados pelo tamanho certo.
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "port_gs.h"
#include "port_io.h"
#include "port_kernel.h"

extern "C" int WriteGsInterruptMask(uint64_t mask);
extern "C" int AddInterruptHandler(int cause, void (*fn)(void), int next);
extern "C" int EnableInterruptCause(int cause);
extern "C" int EnableInterrupts(void);

static int g_gsInterrupts = 0;
static void OnGs() { g_gsInterrupts++; }

static int Check(bool ok, const char* what)
{
    if (!ok) std::fprintf(stderr, "falhou: %s\n", what);
    return ok ? 0 : 1;
}

static void Put(std::vector<uint8_t>& v, uint64_t lo, uint64_t hi)
{
    uint8_t q[16];
    std::memcpy(q, &lo, 8);
    std::memcpy(q + 8, &hi, 8);
    v.insert(v.end(), q, q + 16);
}

// GIFtag: NLOOP, EOP, FLG, NREG, REGS
static void Tag(std::vector<uint8_t>& v, uint32_t nloop, uint32_t flg, uint32_t nreg, uint64_t regs)
{
    Put(v, uint64_t(nloop) | (1ull << 15) | (uint64_t(flg) << 58) | (uint64_t(nreg & 0xF) << 60), regs);
}

int main()
{
    int fails = 0;
    PortKernelInit();
    AddInterruptHandler(0, OnGs, 0);
    EnableInterruptCause(0);
    EnableInterrupts();

    std::vector<uint8_t> p;
    Tag(p, 2, 2, 0, 0);                 // IMAGE de 2 qwords (com dados que parecem um A+D)
    Put(p, 0, 0x61);
    Put(p, 0, 0x61);
    Tag(p, 3, 1, 1, 0x0);               // REGLIST, 3 registradores (2 qwords)
    Put(p, 0, 0);
    Put(p, 0, 0);
    Tag(p, 1, 0, 2, 0xEE);              // PACKED: A+D TEST_1 e A+D FINISH
    Put(p, 0, 0x47);
    Put(p, 0, 0x61);

    // Com FINISH mascarado no IMR: CSR liga, sem interrupção.
    PortGsReset();
    WriteGsInterruptMask(0x7F00);
    reinterpret_cast<uint64_t&>(PortIoWord(kPs2GsCsr)) = 0;
    PortGsConsume(p.data(), uint32_t(p.size()));
    PortKernelPoll();
    fails += Check(PortGsGetStats().finishWrites == 1, "uma escrita FINISH");
    fails += Check(PortGsGetStats().finishInterrupts == 0, "mascarado: sem interrupção");
    fails += Check((reinterpret_cast<uint64_t&>(PortIoWord(kPs2GsCsr)) & 2) != 0, "CSR.FINISH ligado");
    fails += Check(PortGsGetStats().imageBytes == 32, "IMAGE pulada pelo tamanho");
    fails += Check(PortGsGetStats().tags == 3, "três GIFtags");

    // Desmascarado e partido em pedaços de 5 bytes: a interrupção chega ao tratador.
    PortGsReset();
    WriteGsInterruptMask(0x7D00);
    for (size_t i = 0; i < p.size(); i += 5)
        PortGsConsume(p.data() + i, uint32_t(std::min<size_t>(5, p.size() - i)));
    PortKernelPoll();
    fails += Check(PortGsGetStats().finishInterrupts == 1, "desmascarado: uma interrupção");
    fails += Check(g_gsInterrupts == 1, "tratador do GS chamado uma vez");
    fails += Check(PortGsGetStats().tags == 3, "partido: três GIFtags");

    if (!fails) std::puts("gs: ok");
    return fails ? 1 : 0;
}
