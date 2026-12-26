// Teste dos leitores de códigos VIF (VIF0: UNPACK na memória da VU0). VIF1: tamanhos de UNPACK (com e sem preenchimento), MPG na memória de
// microprograma, DIRECT entregue ao GS (FINISH chega pelo PATH2), bit i e fluxo partido em pedaços.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "port_gs.h"
#include "port_kernel.h"
#include "port_vif.h"
#include "port_io.h"
#include "port_host.h"

extern "C" int WriteGsInterruptMask(uint64_t mask);
extern "C" int AddInterruptHandler(int cause, void (*fn)(void), int next);
extern "C" int EnableInterruptCause(int cause);
extern "C" int EnableInterrupts(void);
extern "C" int DisableInterrupts(void);

static int g_vifInterrupts = 0;
static void OnVif1() { g_vifInterrupts++; }

static int Check(bool ok, const char* what)
{
    if (!ok) std::fprintf(stderr, "falhou: %s\n", what);
    return ok ? 0 : 1;
}

static uint32_t VifCode(uint32_t cmd, uint32_t num, uint32_t imm) { return (cmd << 24) | (num << 16) | imm; }

static std::vector<uint8_t> Build()
{
    std::vector<uint32_t> w;
    w.push_back(VifCode(0x01, 0, 0x0404));               // STCYCL CL=4 WL=4
    w.push_back(VifCode(0x6C, 3, 0));                    // UNPACK V4-32, 3 qwords: 12 palavras
    for (int i = 0; i < 12; i++) w.push_back(0xAAAAAAAA);
    w.push_back(VifCode(0x01, 0, 0x0401));               // STCYCL CL=1 WL=4 (preenchimento)
    w.push_back(VifCode(0x6E, 9, 0));                    // UNPACK V4-8, NUM 9: (9/4)*1+min(1,1)=3 elementos: 3 palavras
    for (int i = 0; i < 3; i++) w.push_back(0xBBBBBBBB);
    w.push_back(VifCode(0x4A, 1, 2));                    // MPG 1 instrução em 16 bytes
    w.push_back(0x11223344);
    w.push_back(0x55667788);
    w.push_back(VifCode(0x14, 0, 0));                    // MSCAL
    w.push_back(0x80000000u | VifCode(0x00, 0, 0));      // NOP com bit i
    w.push_back(VifCode(0x50, 0, 2));                    // DIRECT 2 qwords: GIFtag PACKED A+D + FINISH
    const uint64_t tag = 1ull | (1ull << 15) | (1ull << 60);
    w.push_back(uint32_t(tag)); w.push_back(uint32_t(tag >> 32)); w.push_back(0xE); w.push_back(0);
    w.push_back(0); w.push_back(0); w.push_back(0x61); w.push_back(0);
    std::vector<uint8_t> b(w.size() * 4);
    std::memcpy(b.data(), w.data(), b.size());
    return b;
}

std::vector<uint32_t> g_seen;
void OnVif1ReadVu1() { g_seen.push_back(*reinterpret_cast<uint32_t*>(uintptr_t(PortIoAddress(0x1100C000u + 5 * 16)))); }

int main()
{
    int fails = 0;
    PortRegisterMainThread();
    PortKernelInit();
    AddInterruptHandler(5, OnVif1, 0);
    EnableInterruptCause(5);
    EnableInterrupts();
    WriteGsInterruptMask(0x7D00);

    const auto b = Build();
    for (uint32_t piece : {uint32_t(b.size()), 8u, 4u}) {
        PortVif1Reset();
        PortGsReset();
        g_vifInterrupts = 0;
        for (size_t i = 0; i < b.size(); i += piece)
            PortVif1Consume(b.data() + i, uint32_t(std::min<size_t>(piece, b.size() - i)));
        PortKernelPoll();
        const auto& s = PortVif1GetStats();
        fails += Check(s.unpacks == 2 && s.unpackWords == 15, "UNPACK pulado pelo tamanho certo");
        fails += Check(s.mpgs == 1 && s.microCalls == 1, "MPG e MSCAL contados");
        fails += Check(PortVu1MicroMemory()[16] == 0x44 && PortVu1MicroMemory()[23] == 0x55, "MPG na memória da VU1");
        fails += Check(s.directs == 1 && s.directBytes == 32, "DIRECT entregue ao GS");
        fails += Check(PortGsGetStats().finishInterrupts == 1, "FINISH pelo PATH2");
        fails += Check(s.interrupts == 1 && g_vifInterrupts == 1, "bit i: interrupção do VIF1");
    }
    // VIF0: UNPACK V4-32 de 2 qwords no endereço 3 da memória de dados da VU0, em pedaços de 4 bytes.
    {
        std::vector<uint32_t> w;
        w.push_back(VifCode(0x01, 0, 0x0404));           // STCYCL CL=4 WL=4
        w.push_back(VifCode(0x6C, 2, 3));                // UNPACK V4-32, 2 qwords, endereço 3
        for (uint32_t i = 0; i < 8; i++) w.push_back(0x1000 + i);
        PortVif0Reset();
        for (uint32_t x : w) PortVif0Consume(reinterpret_cast<const uint8_t*>(&x), 4);
        uint32_t got[8];
        std::memcpy(got, PortVu0DataMemory() + 3 * 16, sizeof got);
        bool same = true;
        for (uint32_t i = 0; i < 8; i++) same = same && got[i] == 0x1000 + i;
        uint32_t before;
        std::memcpy(&before, PortVu0DataMemory() + 2 * 16 + 12, 4);
        fails += Check(same && before == 0, "VIF0: UNPACK V4-32 na memória de dados da VU0");
        fails += Check(PortVif0GetStats().unpacks == 1 && PortVif0GetStats().unpackWords == 8, "VIF0: contagem do UNPACK");
    }
    // O EE lê em 0x1100C000 a memória em que o VIF1 e a VU1 escrevem, e o tratador do bit i roda antes
    // do código seguinte, mesmo com interrupções desligadas (CaptureStaticLighting depende disso).
    {
        std::vector<uint32_t> w;
        w.push_back(VifCode(0x01, 0, 0x0404));
        for (uint32_t v : {0x111u, 0x222u}) {
            w.push_back(VifCode(0x6C, 1, 5));
            for (uint32_t i = 0; i < 4; i++) w.push_back(v);
            w.push_back(VifCode(0x10, 0, 0) | 0x80000000u);
        }
        PortVif1Reset();
        g_seen.clear();
        AddInterruptHandler(5, OnVif1ReadVu1, 0);
        DisableInterrupts();
        PortVif1Consume(reinterpret_cast<const uint8_t*>(w.data()), uint32_t(w.size() * 4));
        EnableInterrupts();
        fails += Check(g_seen == std::vector<uint32_t>{0x111u, 0x222u}, "tratador do VIF1 lê a VU1 a cada parada");
    }
    if (!fails) std::puts("vif: ok");
    return fails ? 1 : 0;
}
