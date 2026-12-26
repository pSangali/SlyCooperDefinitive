// SlyCooperDefinitive — grava os comandos do GS no formato de gravação do PCSX2 (.gs), para comparar o desenho dos dois
// com a mesma entrada (src/port/include/port_gs_dump.h).
//
// O arquivo começa com a VRAM e os registradores do momento e segue com os pacotes GIF e os VBLANKs. O estado vai na versão 8,
// com os registradores gerais em zero: os valores vêm logo depois, num pacote A+D. A paleta já carregada não vai no
// estado; comparar a partir do segundo ou terceiro quadro. Usar com SLY_GS_THREAD=0 e SLY_SCALE=1x1.
// Em cada VBLANK gravado, <arquivo>_NNN.bmp é o quadro exibido pelo port.
#include "port_gs_dump.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "port_gs.h"
#include "port_gs_raster.h"
#include "port_host.h"

extern uint8_t g_portGsPriv[0x2000];
bool g_portGsDumping = false;

namespace {

FILE* g_file = nullptr;
std::vector<uint8_t> g_run;
int g_runPath = -1;
uint64_t g_regs[0x64] = {};
bool g_written[0x64] = {};

void Put(const void* p, size_t n) { std::fwrite(p, 1, n, g_file); }
void Put8(uint8_t v) { Put(&v, 1); }
void Put32(uint32_t v) { Put(&v, 4); }
void Zeros(size_t n) { const std::vector<uint8_t> z(n); Put(z.data(), n); }

void FlushRun()
{
    if (!g_run.empty()) {
        Put8(0);
        Put8(uint8_t(g_runPath + 1));
        Put32(uint32_t(g_run.size()));
        Put(g_run.data(), g_run.size());
        g_run.clear();
    }
    g_runPath = -1;
}

void PutState()
{
    static const char serial[] = "SCUS-97198";
    constexpr uint32_t kSerial = 10, kHeader = 36, kVram = 4u << 20;
    constexpr uint32_t kBefore = 4 + 15 * 8 + 2 * 12 * 8 + 40 + 8;  // versão, gerais, contextos, vértice, envio
    constexpr uint32_t kAfter = 4 * 20 + 4;                         // leitor de cada caminho e Q
    Put32(0xFFFFFFFFu);
    Put32(kHeader + kSerial);
    const uint32_t header[9] = {8, kBefore + kVram + kAfter, kHeader, kSerial, 0, 0, 0, 0, 0};
    Put(header, sizeof header);
    Put(serial, kSerial);
    Put32(8);
    Zeros(kBefore - 4);
    GsRasterFlushRange(0, kVram / 4);
    Put(g_gsVram, kVram);
    Zeros(kAfter);
    Put(g_portGsPriv, sizeof g_portGsPriv);

    std::vector<uint64_t> ad;
    for (unsigned a = 0x06; a < 0x53; a++)
        if (g_written[a] && a != 0x0A && a != 0x0C && a != 0x0D && a != 0x3F) { ad.push_back(g_regs[a]); ad.push_back(a); }
    if (g_written[0]) { ad.push_back(g_regs[0]); ad.push_back(0); }
    const uint64_t tag[2] = {uint64_t(ad.size() / 2) | (1ull << 15) | (1ull << 60), 0xE};
    Put8(0);
    Put8(3);
    Put32(uint32_t(sizeof tag + ad.size() * 8));
    Put(tag, sizeof tag);
    Put(ad.data(), ad.size() * 8);
}

}  // namespace

bool PortGsDumpWanted()
{
    static const bool on = [] { const char* v = std::getenv("SLY_GS_DUMP"); return v && *v; }();
    return on;
}

void PortGsDumpReg(uint8_t address, uint64_t v)
{
    if (address >= 0x64) return;
    if (address == 0x16 || address == 0x17) {  // TEX2 muda parte do TEX0
        constexpr uint64_t mask = (0x3Full << 20) | (~0ull << 37);
        uint64_t& t = g_regs[address - 0x10];
        t = (t & ~mask) | (v & mask);
        g_written[address - 0x10] = true;
        return;
    }
    g_regs[address] = v;
    g_written[address] = true;
}

void PortGsDumpQword(int path, const uint8_t* q)
{
    if (path != g_runPath) FlushRun();
    g_runPath = path;
    g_run.insert(g_run.end(), q, q + 16);
}

// O PCSX2 para de ler um envio do PATH1 no primeiro EOP: cada pacote vai no seu próprio envio.
void PortGsDumpPacketEnd(int path) { if (path == 0) FlushRun(); }

void PortGsDumpVblank(bool betweenPackets)
{
    static const std::string name = std::getenv("SLY_GS_DUMP");
    static const int from = [] { const char* v = std::getenv("SLY_GS_DUMP_FROM"); return v ? std::atoi(v) : 600; }();
    static const int frames = [] { const char* v = std::getenv("SLY_GS_DUMP_FRAMES"); return v ? std::atoi(v) : 8; }();
    static int vblanks = 0, done = 0;
    vblanks++;
    if (!g_portGsDumping) {
        if (done || vblanks < from) return;
        if (!betweenPackets) {
            static int waits = 0;
            if (++waits <= 3) {
                char d[3][96];
                for (int p = 0; p < 3; p++) PortGsDescribe(p + 1, d[p], sizeof d[p]);
                std::fprintf(stderr, "[gravação] VBLANK %d no meio de um pacote: %s | %s | %s\n", vblanks, d[0], d[1], d[2]);
            }
            return;
        }
        g_file = std::fopen(name.c_str(), "wb");
        if (!g_file) { std::fprintf(stderr, "[gravação] não abriu %s\n", name.c_str()); PortExit(4); }
        PutState();
        g_portGsDumping = true;
        return;
    }
    FlushRun();
    Put8(3);
    Put(g_portGsPriv, sizeof g_portGsPriv);
    Put8(1);
    Put8(uint8_t((g_portGsPriv[0x1001] >> 5) & 1));
    char bmp[512];
    std::snprintf(bmp, sizeof bmp, "%s_%03d.bmp", name.c_str(), done);
    GsDumpDisplayBmp(bmp);
    if (++done < frames) return;
    g_portGsDumping = false;
    const bool ok = !std::ferror(g_file);
    std::fclose(g_file);
    std::fprintf(stderr, "[gravação] %d quadros em %s%s\n", done, name.c_str(), ok ? "" : " (ERRO ao escrever)");
    PortExit(ok ? 0 : 4);
}
