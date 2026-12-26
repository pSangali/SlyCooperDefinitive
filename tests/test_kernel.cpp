// Testes do kernel do EE em alto nível (src/port/kernel.cpp), sem o jogo.
#include <cstdio>
#include <cstring>
#include <string>

#include "port_kernel.h"

extern "C" {
int AddInterruptHandler(int cause, void (*fn)(void), int next);
int EnableInterruptCause(int cause);
int GetCurrentThreadId(void);
int MakeThread(void* params);
void RunThread(int thread, void* arg);
int EndOwnThread(void);
void SetThreadPriority(int thread, int priority);
int NewSemaphore(void* params);
int AwaitSemaphore(int sema);
int PostSemaphore(int sema);
void PostSemaphoreFromInterrupt(int sema);
}

struct ThreadParams { int f00; void (*entry)(void*); void* stack; int stackSize; void* gp; int priority; char pad[0x18]; };
struct SemaParams { int count, maxCount, initCount, waitThreads; unsigned attr, option; };

static std::string g_log;
static int g_failures = 0;
#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        if ((a) != (b)) {                                                                  \
            std::printf("FALHA %s:%d: '%s' != '%s'\n", __FILE__, __LINE__, std::string(a).c_str(), \
                        std::string(b).c_str());                                           \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (0)

static int Sema(int init, int max)
{
    SemaParams p{};
    p.initCount = init;
    p.maxCount = max;
    return NewSemaphore(&p);
}
static int Thread(void (*fn)(void*), int prio)
{
    ThreadParams p{};
    p.entry = fn;
    p.priority = prio;
    return MakeThread(&p);
}

// 1. Prioridade maior preempta ao ser iniciada e ao ser acordada por SignalSema.
static int s_wake;
static void HighWorker(void*)
{
    g_log += "H1 ";
    AwaitSemaphore(s_wake);
    g_log += "H2 ";
}

// 2. Prioridade igual não preempta: só roda quando a atual bloqueia.
static int s_block;
static void EqualWorker(void*) { g_log += "E "; }

// 3. VBLANK acorda uma thread quando todas estão bloqueadas.
static int s_vblankSema;
static int s_vblanks;
static void OnVblank() { ++s_vblanks; PostSemaphoreFromInterrupt(s_vblankSema); }

int main()
{
    PortKernelInit();
    CHECK_EQ(std::to_string(GetCurrentThreadId()), "1");
    SetThreadPriority(1, 4);

    s_wake = Sema(0, 1);
    const int high = Thread(HighWorker, 2);
    g_log += "M1 ";
    RunThread(high, nullptr);  // preempta: H1, depois bloqueia
    g_log += "M2 ";
    PostSemaphore(s_wake);     // acorda H (prioridade 2 > 4): roda já
    g_log += "M3";
    CHECK_EQ(g_log, "M1 H1 M2 H2 M3");

    g_log.clear();
    s_block = Sema(0, 1);
    const int eq = Thread(EqualWorker, 4);
    RunThread(eq, nullptr);    // mesma prioridade: não preempta
    g_log += "M ";
    PostSemaphore(s_block);    // ainda não cede
    AwaitSemaphore(s_block);   // count 1 -> não bloqueia
    g_log += "M' ";
    CHECK_EQ(g_log, "M M' ");
    s_block = Sema(0, 1);
    const int helper = Thread([](void*) { g_log += "E2 "; PostSemaphore(s_block); }, 4);
    RunThread(helper, nullptr);
    AwaitSemaphore(s_block);   // bloqueia: roda E e E2 (ordem de chegada), E2 libera
    g_log += "M''";
    CHECK_EQ(g_log, "M M' E E2 M''");

    s_vblankSema = Sema(0, 1);
    AddInterruptHandler(PORT_INTC_VBLANK_START, OnVblank, 0);
    EnableInterruptCause(PORT_INTC_VBLANK_START);
    for (int i = 0; i < 30; i++) AwaitSemaphore(s_vblankSema);  // ~0,5 s de VBLANKs
    CHECK_EQ(std::to_string(s_vblanks >= 30), "1");

    std::printf("kernel: %s (vblanks=%d)\n", g_failures ? "FALHOU" : "ok", s_vblanks);
    return g_failures ? 1 : 0;
}
