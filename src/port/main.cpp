// SlyCooperDefinitive — ponto de entrada no PC (faz o papel de src/asm/entry.cpp).
//
// O entry.cpp original zera o .bss (no PC o runtime C já faz), prepara o heap do kernel do EE (o
// heap do jogo é o de heap.cpp, sobre g_portHeap), inicia a biblioteca do kernel (semáforos, a
// thread de pedidos e os patches de kernel, que servem a partes do SDK substituídas no PC: aqui não
// há o que iniciar), liga as interrupções e chama RunMainLoop, que não volta.
//
// Uso: sly_game.exe [caminho da ISO]   (ou a variável SLY_ISO; sem nenhum dos dois, launch.cpp a procura). A ISO só é lida.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include <chrono>

#include "port_cdvd.h"
#include "port_dma.h"
#include "port_gs.h"
#include "port_gs_dump.h"
#include "port_gs_raster.h"
#include "port_gs_vulkan.h"
#include "port_gs_textures.h"
#include "port_window.h"
#include "port_video.h"
#include "port_vif.h"
#include "port_vu1.h"
#include "port_host.h"
#include "port_launch.h"
#include "port_kernel.h"
#include "port_input.h"
#include "port_memcard.h"
#include "port_memory_image.h"
#include "port_overlay.h"
#include "port_stats.h"
#include "port_gs_thread.h"

extern "C" void RunMainLoop(int argumentCount, int arguments);
void PortInstallLevelHarness();  // level_harness.cpp: SLY_LEVEL
void PortInstallInputScript();   // level_harness.cpp: SLY_INPUT
extern "C" int AddInterruptHandler(int cause, void (*fn)(void), int next);

// O controle do PC, lido a cada VBLANK (causa 2 do INTC), entre quadros do jogo.
static void OnVblankHostInput() { PortInputPoll(); }
static void OnVblankWindow() { PortWindowFrame(/*input=*/true); }
// Com roteiro de entradas: a janela só mostra (a entrada do teclado não é entregue ao jogo).
static void OnVblankWindowOnly() { PortWindowFrame(/*input=*/false); }

static void OnVblankDisplayBench()
{
    static std::vector<uint32_t> pixels(1024 * 1024);
    uint32_t w = 0, h = 0;
    if (GsRasterOnGpu()) {
        GsDisplaySubmit();
        if (pixels.size() < GsDisplayMaxPixels()) pixels.resize(GsDisplayMaxPixels());
        GsDisplayFetch(pixels.data(), uint32_t(pixels.size()), &w, &h);
    } else {
        GsReadDisplay(pixels.data(), uint32_t(pixels.size()), &w, &h);
    }
}

// SLY_FRAMES=<pasta>: liga o rasterizador de referência e grava o quadro exibido em BMP a cada
// SLY_FRAMES_EVERY VBLANKs (padrão 60), como <pasta>/frame_NNNNNN.bmp.
static std::string g_frameDir;
static int g_frameEvery = 60;
static void OnVblankDumpFrame()
{
    static int vblanks = 0;
    if (++vblanks % g_frameEvery) return;
    char path[512];
    std::snprintf(path, sizeof path, "%s/frame_%06d.bmp", g_frameDir.c_str(), vblanks);
    if (!GsDumpDisplayBmp(path)) std::fprintf(stderr, "[gs] VBLANK %d: nenhum circuito de leitura ligado\n", vblanks);
}

static void OnVblankGsDump() { PortGsDumpVblank(PortGsBetweenPackets()); }

// Globais do jogo lidas pelo rastreio (variáveis de namespace não têm nome decorado no C++).
extern uint8_t g_portGsPriv[0x2000];             // io.cpp: registradores privilegiados do GS
extern "C" int g_frameCount;                     // render_frame.cpp: passes do laço principal
extern "C" void* g_currentWorld;                 // world.cpp: a fase carregada, ou NULL
extern "C" int g_worldLoadRequest;               // camera_zone.cpp: WorldLoadRequest::state (+0)

namespace {
// SLY_HITCH=1: uma linha por quadro do jogo que passou de 25 ms, com o que mudou nele. Só diagnóstico, como SLY_TRACE.
void StartHitchLog()
{
    const char* v = std::getenv("SLY_HITCH");
    if (!v || v[0] == '0') return;
    std::thread([] {
        using Clock = std::chrono::steady_clock;
        const auto t0 = Clock::now();
        auto last = t0;
        int frame = g_frameCount;
        unsigned sectors = PortDiscSectorsRead();
        double idle = PortKernelIdleSeconds(), gpu = GsVkWaitSeconds();
        GsRasterStats rs = GsRasterGetStats();
        PortVifStats vif = PortVif1GetStats();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (g_frameCount == frame) continue;
            const auto now = Clock::now();
            const double ms = std::chrono::duration<double, std::milli>(now - last).count();
            const unsigned s = PortDiscSectorsRead();
            const double i = PortKernelIdleSeconds(), g = GsVkWaitSeconds();
            const GsRasterStats r = GsRasterGetStats();
            const PortVifStats f = PortVif1GetStats();
            if (ms > 25.0 && g_currentWorld)
                std::fprintf(stderr, "[atraso] t=%.2f quadro=%d %.0f ms | espera vblank %.0f, gpu %.0f | setores %u prims %llu transf %lluB mscal %llu\n",
                             std::chrono::duration<double>(now - t0).count(), g_frameCount, ms, (i - idle) * 1000, (g - gpu) * 1000, s - sectors,
                             (unsigned long long)(r.primitives - rs.primitives), (unsigned long long)(r.transferBytes - rs.transferBytes),
                             (unsigned long long)(f.microCalls - vif.microCalls));
            last = now; frame = g_frameCount; sectors = s; idle = i; gpu = g; rs = r; vif = f;
        }
    }).detach();
}

// SLY_TRACE=1: a cada 2 s, uma linha com quadros, setores lidos da ISO e o estado da fase. Lê de
// outra thread sem sincronizar (palavras alinhadas de 32 bits): é só diagnóstico.
void StartTrace()
{
    const char* v = std::getenv("SLY_TRACE");
    if (!v || v[0] == '0') return;
    std::thread([] {
        const auto t0 = std::chrono::steady_clock::now();
        int lastFrames = -1;
        unsigned lastSectors = ~0u;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "[trace] t=%.0fs quadros=%d setores=%u mundo=%p carga=%d | espera: vblank %.1fs, gpu %.1fs\n", t,
                         g_frameCount, PortDiscSectorsRead(), g_currentWorld, g_worldLoadRequest, PortKernelIdleSeconds(),
                         GsVkWaitSeconds());
            if (PortGsThreadActive()) {
                char text[400];
                PortGsThreadDescribe(text, sizeof text);
                std::fprintf(stderr, "[trace]   %s\n", text);
            }
            const PortGsStats& gs = PortGsGetStats();
            const PortVifStats& vif = PortVif1GetStats();
            std::fprintf(stderr, "[trace]   gs: tags=%llu finish=%llu int=%llu img=%lluB | vif1: códigos=%llu direct=%llu mscal=%llu unpack=%llu\n",
                         (unsigned long long)gs.tags, (unsigned long long)gs.finishWrites,
                         (unsigned long long)gs.finishInterrupts, (unsigned long long)gs.imageBytes,
                         (unsigned long long)vif.codes, (unsigned long long)vif.directs,
                         (unsigned long long)vif.microCalls, (unsigned long long)vif.unpacks);
            if (GsRasterEnabled()) {
                const GsRasterStats& rs = GsRasterGetStats();
                uint64_t pmode, dispfb1, dispfb2, display1, smode2;
                std::memcpy(&pmode, g_portGsPriv + 0x00, 8);
                std::memcpy(&smode2, g_portGsPriv + 0x20, 8);
                std::memcpy(&dispfb1, g_portGsPriv + 0x70, 8);
                std::memcpy(&display1, g_portGsPriv + 0x80, 8);
                std::memcpy(&dispfb2, g_portGsPriv + 0x90, 8);
                std::fprintf(stderr, "[trace]   raster: prims=%llu testados=%llu escritos=%llu transf=%llu (%lluB) cópias=%llu semsuporte=%llu | pmode=%llX smode2=%llX dispfb1=%llX dispfb2=%llX display1=%llX\n",
                             (unsigned long long)rs.primitives, (unsigned long long)rs.pixelsTested,
                             (unsigned long long)rs.pixelsWritten, (unsigned long long)rs.transfers,
                             (unsigned long long)rs.transferBytes, (unsigned long long)rs.localCopies,
                             (unsigned long long)rs.unsupported, (unsigned long long)pmode, (unsigned long long)smode2,
                             (unsigned long long)dispfb1, (unsigned long long)dispfb2, (unsigned long long)display1);
                std::fprintf(stderr, "[trace]   %s\n", GsRasterDescribe());
                std::fprintf(stderr, "[trace]   fila: esvaziamentos=%llu (risco %llu, transf %llu, cheia %llu, leitura %llu) desenho=%.1fs (gpu: montar %.1fs, rodar %.1fs) feedback=%llu\n",
                             (unsigned long long)rs.flushes, (unsigned long long)rs.flushByHazard,
                             (unsigned long long)rs.flushByTransfer, (unsigned long long)rs.flushByFull,
                             (unsigned long long)rs.flushByRead, rs.flushSeconds, rs.gpuBuildSeconds, rs.gpuRunSeconds,
                             (unsigned long long)rs.feedbackDraws);
                std::fprintf(stderr, "[trace]   riscos: blocos visitados %llu, envios antecipados à GPU %llu\n",
                             (unsigned long long)rs.blocksVisited, (unsigned long long)rs.gpuChunks);
            }
            char times[400];
            if (GsVkDescribeTimes(times, sizeof times)) std::fprintf(stderr, "[trace]   placa: %s\n", times);
            if (GsTexturesActive()) { GsTexturesDescribe(times, sizeof times); std::fprintf(stderr, "[trace]   texturas HD: %s\n", times); }
            std::fprintf(stderr, "[trace]   paletas: carregadas %llu, reaproveitadas %llu | descartadas sem pixel %llu\n", (unsigned long long)GsRasterGetStats().clutLoads,
                         (unsigned long long)GsRasterGetStats().clutReused, (unsigned long long)GsRasterGetStats().culled);
            const PortVu1Stats& vu1 = PortVu1GetStats();
            char p1[96];
            PortGsDescribe(1, p1, sizeof p1);
            std::fprintf(stderr, "[trace]   vu1: programas=%llu pares=%llu ciclos=%llu kicks=%llu kickB=%llu tempo=%.1fs (gs %.1fs) jit=%llu blocos/%llu reaproveitados/%llu volta | %s\n",
                         (unsigned long long)vu1.runs, (unsigned long long)vu1.pairs,
                         (unsigned long long)vu1.cycles, (unsigned long long)vu1.kicks,
                         (unsigned long long)vu1.kickBytes, vu1.seconds, vu1.kickSeconds,
                         (unsigned long long)vu1.jitBlocks, (unsigned long long)vu1.jitRevived, (unsigned long long)vu1.jitFallbacks, p1);
            char p2[96], p3[96];
            PortGsDescribe(2, p2, sizeof p2);
            PortGsDescribe(3, p3, sizeof p3);
            const PortDmaStats& dma = PortDmaGetStats();
            unsigned firstUnaligned = 0;
            const unsigned unaligned = PortDmaUnalignedAddresses(&firstUnaligned);
            if (unaligned) std::fprintf(stderr, "[trace]   dma: %u endereços fora de qword (primeiro 0x%08X)\n", unaligned, firstUnaligned);
            std::fprintf(stderr, "[trace]   %s | %s | dma vif1 %llu tags %lluB, gif %llu tags %lluB\n", p2, p3,
                         (unsigned long long)dma.tags[1], (unsigned long long)dma.bytes[1],
                         (unsigned long long)dma.tags[2], (unsigned long long)dma.bytes[2]);
            // Nada avançou desde a última linha: onde a thread principal está.
            if (g_frameCount == lastFrames && PortDiscSectorsRead() == lastSectors) PortSampleMainThread();
            lastFrames = g_frameCount;
            lastSectors = PortDiscSectorsRead();
        }
    }).detach();
}
}  // namespace
extern "C" int EnableInterrupts(void);

extern "C" void PortUnimplemented(const char* what, unsigned value)
{
    std::fprintf(stderr, "[port] ainda não implementado: %s (0x%X)\n", what, value);
    std::fflush(stderr);
    PortExit(70);
}

extern "C" void PortProfilerStart();

int main(int argc, char** argv)
{
    const std::string exeDir = PortLaunchFolder();
    PortProfilerStart();  // SLY_PROFILE=<arquivo>
    PortInstallCrashHandler();
    PortRegisterMainThread();
    if (!PortMakeConstantsWritable()) {
        std::fprintf(stderr, "não foi possível liberar escrita em .rdata\n");
        return 5;
    }
    PortVideoInit(exeDir.c_str());  // antes do launcher, que mostra as opções
    // SLY_SAVES=<pasta>: outro cartão de memória (os testes não mexem no do jogador). O launcher também mostra os saves.
    const char* savesEnv = std::getenv("SLY_SAVES");
    const std::string saves = savesEnv && *savesEnv ? std::string(savesEnv) : exeDir + "/saves";
    PortCardSetRoot(saves.c_str());
    const auto asked = [](const char* name) { const char* v = std::getenv(name); return v && *v ? v : nullptr; };
    const char* iniVar = asked("SLY_INPUT_INI");  // outro mapa de botões, para testes
    const std::string ini = iniVar ? std::string(iniVar) : exeDir + "/input.ini";
    const bool tested = asked("SLY_INPUT") || asked("SLY_LEVEL");
    if (!tested) PortInputLoadBindings(ini.c_str());  // o launcher mostra e muda as opções dos controles
    // Estatísticas e fotos: nos testes, só com um lugar próprio.
    if (const char* v = asked("SLY_STATS")) PortStatsOpen(std::filesystem::u8path(v));
    else if (!tested) PortStatsOpen(std::filesystem::u8path(exeDir) / L"estatisticas.ini");
    if (const char* v = asked("SLY_PHOTOS")) PortPhotoFolder(std::filesystem::u8path(v));
    else if (!tested) PortPhotoFolder(std::filesystem::u8path(exeDir) / L"fotos");
    const std::string disc = PortLaunchDisc(argc > 1 ? argv[1] : std::getenv("SLY_ISO"));
    const char* iso = disc.c_str();
    if (disc.empty()) {
        std::fprintf(stderr, "uso: %s <caminho da ISO do Sly Cooper (NTSC-U)>  (ou SLY_ISO)\n", argv[0]);
        return 2;
    }
    if (!PortDiscOpen(iso)) return PortLaunchFailed(), 3;
    if (!PortLoadCodeImage(iso)) return PortLaunchFailed(), 4;
    PortStatsStart();
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    PortKernelInit();
    PortDmaSetSink(PortGsDmaSink);  // o que sai pelos canais GIF e VIF1 vai ao GS
    PortDmaSetChainEnd(PortGsDmaChainEnd);
    StartTrace();    
    StartHitchLog();
    PortInstallLevelHarness();
    PortInstallInputScript();
    // Controle do PC (XInput) com o mapa input.ini ao lado do executável; um roteiro SLY_INPUT tem a vez.
    // Janela SDL3 (padrão): mostra o quadro do GS e lê teclado e controles (Xbox, PlayStation, Switch).
    // Desligada com SLY_WINDOW=0 e nos modos de diagnóstico (SLY_LEVEL); nesse caso o controle vem do
    // XInput. Um roteiro SLY_INPUT tem a vez sobre a entrada do PC nos dois casos.
    {
        const char* script = std::getenv("SLY_INPUT");
        const bool scripted = script && *script;
        const char* windowVar = std::getenv("SLY_WINDOW");
        const char* level = std::getenv("SLY_LEVEL");
        const bool forced = windowVar && windowVar[0] == '1';  // SLY_WINDOW=1: também com SLY_LEVEL
        const bool wantWindow = forced || (!(windowVar && windowVar[0] == '0') && !(level && *level));
        if (wantWindow && PortWindowOpen("SlyCooperDefinitive", 2)) {
            GsRasterEnable(true);
            if (!scripted) PortInputLoadBindings(ini.c_str());
            AddInterruptHandler(2, scripted ? OnVblankWindowOnly : OnVblankWindow, 0);
        } else if (!scripted && PortInputOpen(ini.c_str())) {
            AddInterruptHandler(2, OnVblankHostInput, 0);
        }
    }
    // SLY_DISPLAY_BENCH=1: faz a cada VBLANK o que a janela faz com o quadro, sem abrir a janela
    // (medir e, com SLY_DISPLAY_VERIFY=1, conferir o quadro composto na GPU contra a CPU).
    if (const char* bench = std::getenv("SLY_DISPLAY_BENCH"); bench && *bench == '1') {
        GsRasterEnable(true);
        AddInterruptHandler(2, OnVblankDisplayBench, 0);
    }
    if (const char* dir = std::getenv("SLY_FRAMES"); dir && *dir) {
        g_frameDir = dir;
        if (const char* every = std::getenv("SLY_FRAMES_EVERY")) g_frameEvery = std::max(1, std::atoi(every));
        GsRasterEnable(true);
        AddInterruptHandler(2, OnVblankDumpFrame, 0);
    }
    if (PortGsDumpWanted()) {
        GsRasterEnable(true);
        AddInterruptHandler(2, OnVblankGsDump, 0);
    }
    EnableInterrupts();
    RunMainLoop(0, 0);
    return 0;
}
