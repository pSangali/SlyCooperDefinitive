// SlyCooperDefinitive — kernel do EE em alto nível: threads, semáforos e interrupções.
// Desenho e limitações: docs/TECHNICAL_ARCHITECTURE.md ("Kernel do EE").
//
// - Um núcleo, sem preempção por tempo: cada thread do jogo é uma fibra do Windows, e só uma roda
//   por vez, sobre a thread do host que chamou PortKernelInit.
// - Prioridade: número menor roda primeiro (como no EE). Uma thread só perde a CPU quando bloqueia
//   ou quando outra de prioridade estritamente maior fica pronta (StartThread, SignalSema,
//   ChangeThreadPriority, retorno de interrupção). Entre iguais, ordem de chegada.
// - Interrupções: entregues nas chamadas ao kernel e quando todas as threads estão bloqueadas.
//   A VBLANK vem do relógio do host a 59,94 Hz; as demais causas, de PortRaiseInterrupt.
#include "port_kernel.h"
#include "port_gs_thread.h"
#include "port_host.h"
#include "port_host.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <vector>

extern "C" int g_frameCount __attribute__((weak));  // o contador de quadros do jogo (diagnóstico; ausente nos testes)

namespace {

// Espelhos das structs do jogo (include/thread_params.h, include/semaphore_params.h).
struct GameThreadParams {
    int32_t f00;
    void (*entry)(void*);
    uint8_t* stack;
    int32_t stackSize;
    uint8_t* gp;
    int32_t priority;
    uint8_t pad18[0x18];
};
static_assert(sizeof(GameThreadParams) == 0x30, "ThreadParams do jogo tem 0x30 bytes");

struct GameSemaphoreParams {
    int32_t count, maxCount, initCount, waitThreads;
    uint32_t attr, option;
};
static_assert(sizeof(GameSemaphoreParams) == 0x18, "SemaphoreParams do jogo tem 0x18 bytes");

enum class State { Free, Dormant, Ready, Running, Waiting, Ended };

struct Thread {
    State state = State::Free;
    int priority = 0;
    void* fiber = nullptr;
    void (*entry)(void*) = nullptr;
    void* arg = nullptr;
    uint64_t readySeq = 0;  // ordem de chegada entre prioridades iguais
};

struct Semaphore {
    bool used = false;
    int count = 0;
    int maxCount = 0;
    std::deque<int> waiters;
};

struct Handler {
    int id;
    int cause;
    void (*fn)(void);
};

constexpr int kMaxThreads = 256;
constexpr int kMaxSemaphores = 256;
constexpr int kMainThread = 1;          // o EE dá id 1 à thread principal
constexpr int kInitialMainPriority = 1;  // o jogo a muda para 4 em CreateRenderThread
constexpr size_t kFiberStack = 1 << 20;  // a pilha do PS2 que o jogo passa não é usada
constexpr double kVblankHz = 60000.0 / 1001.0;

Thread g_threads[kMaxThreads];
Semaphore g_semas[kMaxSemaphores];
std::vector<Handler> g_handlers;
uint32_t g_enabledCauses = 0;
int g_nextHandlerId = 1;
uint64_t g_gsInterruptMask = 0;
int g_videoMode[3] = {0, 0, 0};  // entrelaçado, modo, campo (SetGsCrt)
uint32_t g_pendingCauses = 0;
bool g_interruptsEnabled = true;
bool g_inInterrupt = false;
int g_current = 0;
uint64_t g_seq = 0;
long long g_freq = 0, g_nextVblank = 0;
double g_idleSeconds = 0;  // todas as threads paradas esperando o VBLANK (para o trace)
std::vector<int> g_toDelete;  // fibras de threads encerradas, apagadas por outra fibra

[[noreturn]] void Fatal(const char* what, int value)
{
    std::fprintf(stderr, "[kernel] erro fatal: %s (%d)\n", what, value);
    std::fflush(stderr);
    PortExit(71);
}

int Best()
{
    int best = 0;
    for (int i = 1; i < kMaxThreads; i++) {
        const Thread& t = g_threads[i];
        if (t.state != State::Ready) continue;
        if (!best || t.priority < g_threads[best].priority ||
            (t.priority == g_threads[best].priority && t.readySeq < g_threads[best].readySeq))
            best = i;
    }
    return best;
}

void MakeReady(int id)
{
    g_threads[id].state = State::Ready;
    g_threads[id].readySeq = ++g_seq;
}

void SwitchTo(int id)
{
    const int from = g_current;
    g_current = id;
    g_threads[id].state = State::Running;
    if (id != from) PortFiberSwitch(g_threads[id].fiber);
    // De volta nesta fibra: apaga as fibras de threads que terminaram.
    for (int dead : g_toDelete) {
        if (dead != g_current && g_threads[dead].fiber) {
            PortFiberDelete(g_threads[dead].fiber);
            g_threads[dead] = Thread{};
        }
    }
    g_toDelete.clear();
}

void DeliverInterrupts();
int g_logSignals = 0;
int g_runningCause = -1;

// SLY_IDLE_LOG=n (diagnóstico): as primeiras n esperas de todas as threads com mais de 3 ms, a partir do
// quadro SLY_IDLE_LOG_FROM, com cada thread parada (entrada, prioridade) e o semáforo em que espera.
void LogIdle(long long since)
{
    static int left = [] { const char* v = std::getenv("SLY_IDLE_LOG"); return v ? std::atoi(v) : 0; }();
    static const int from = [] { const char* v = std::getenv("SLY_IDLE_LOG_FROM"); return v ? std::atoi(v) : 0; }();
    const int frame = &g_frameCount ? g_frameCount : 0;
    if (left <= 0 || frame < from) return;
    const double ms = double(PortClockNow() - since) * 1000.0 / double(g_freq);
    if (ms < 3.0) return;
    left--;
    std::fprintf(stderr, "[ocioso] quadro %d: %.1f ms, causas pendentes %X |", frame, ms, g_pendingCauses);
    for (int t = 1; t < kMaxThreads; t++) {
        if (g_threads[t].state != State::Waiting) continue;
        int sema = -1;
        for (int i = 0; i < kMaxSemaphores && sema < 0; i++)
            for (int w : g_semas[i].waiters)
                if (w == t) { sema = i; break; }
        std::fprintf(stderr, " t%d(pri %d, entrada %p, sema %d)", t, g_threads[t].priority,
                     reinterpret_cast<void*>(g_threads[t].entry), sema);
    }
    std::fprintf(stderr, "\n");
    g_logSignals = 6;  // as próximas sinalizações mostram quem acordou o jogo
}

// Escolhe a próxima thread. Se a atual ainda pode rodar, só cede para prioridade estritamente maior.
void Reschedule()
{
    for (;;) {
        DeliverInterrupts();
        Thread& cur = g_threads[g_current];
        const int next = Best();
        if (cur.state == State::Running) {
            if (next && g_threads[next].priority < cur.priority) {
                MakeReady(g_current);
                SwitchTo(next);
            }
            return;
        }
        if (next) {
            SwitchTo(next);
            return;
        }
        // Todas bloqueadas: espera a próxima interrupção (VBLANK) sem gastar CPU.
        const long long now = PortClockNow();
        if (now < g_nextVblank) {
            const double ms = double(g_nextVblank - now) * 1000.0 / double(g_freq);
            if (ms >= 1.0) {
                PortGsThreadIdleWait(unsigned(ms));  // acorda antes se a thread do GS mandar um evento
                g_idleSeconds += double(PortClockNow() - now) / double(g_freq);
                LogIdle(now);
            }
        }
        if (!g_interruptsEnabled) Fatal("todas as threads bloqueadas com interrupções desligadas", g_current);
    }
}

void RunHandlers(uint32_t cause)
{
    g_inInterrupt = true;
    for (size_t i = 0; i < g_handlers.size(); i++)  // um handler pode remover outro
        if (uint32_t(g_handlers[i].cause) == cause) { g_runningCause = int(cause); g_handlers[i].fn(); g_runningCause = -1; }
    g_inInterrupt = false;
}

void DeliverInterrupts()
{
    if (!g_interruptsEnabled || g_inInterrupt) return;
    PortGsThreadPoll();  // FINISH e interrupções do VIF1 vindos da thread do GS
    const long long now = PortClockNow();
    const long long period = (long long)(double(g_freq) / kVblankHz);
    if (now >= g_nextVblank) {
        g_nextVblank += period;
        if (now >= g_nextVblank) g_nextVblank = now + period;  // atraso: não acumula
        g_pendingCauses |= 1u << PORT_INTC_VBLANK_START;
    }
    // Uma causa por vez: um tratador pode chamar PortKernelRunCauseNow, que já atende a do VIF1.
    for (uint32_t c = 0; c < 32; c++) {
        if (!(g_pendingCauses & g_enabledCauses & (1u << c))) continue;
        g_pendingCauses &= ~(1u << c);
        RunHandlers(c);
    }
    PortGsThreadAck();  // os tratadores rodaram: o VIF1 parado na interrupção segue
}

}  // namespace

bool PortKernelRunCauseNow(int cause)
{
    if (!PortOnMainThread() || !(g_enabledCauses & (1u << cause))) return false;
    const bool enabled = g_interruptsEnabled, inside = g_inInterrupt;
    const int running = g_runningCause;
    g_pendingCauses &= ~(1u << cause);
    RunHandlers(uint32_t(cause));
    g_interruptsEnabled = enabled;
    g_inInterrupt = inside;
    g_runningCause = running;
    return true;
}

bool PortKernelDeliverNow()
{
    if (!PortOnMainThread() || !g_interruptsEnabled || g_inInterrupt) return false;
    DeliverInterrupts();
    return true;
}

namespace {

extern "C" int EndOwnThread(void);

void FiberMain(void* param)
{
    const int id = int(intptr_t(param));
    g_threads[id].entry(g_threads[id].arg);
    EndOwnThread();  // a entrada voltou: ExitThread
}

int AllocSemaphore()
{
    for (int i = 1; i < kMaxSemaphores; i++)
        if (!g_semas[i].used) return i;
    Fatal("semáforos esgotados", kMaxSemaphores);
}

}  // namespace

// ---- API do port ----

void PortKernelInit()
{
    if (g_threads[kMainThread].fiber) return;
    g_freq = PortClockFrequency();
    g_nextVblank = PortClockNow();
    g_threads[kMainThread].fiber = PortFiberFromThread();
    if (!g_threads[kMainThread].fiber) Fatal("ConvertThreadToFiber falhou", int(PortLastError()));
    g_threads[kMainThread].priority = kInitialMainPriority;
    g_threads[kMainThread].state = State::Running;
    g_current = kMainThread;
}

void PortRaiseInterrupt(int cause)
{
    g_pendingCauses |= 1u << cause;
}

void PortKernelPoll()
{
    Reschedule();
}

// Laço de espera ativa do jogo (inserido por tools/port/prepare_decomp.py, spin_waits): no PS2 uma
// interrupção interrompe o laço e pode passar a vez a uma thread de prioridade maior (a de render
// em DrainRenderFrames). Aqui o kernel é cooperativo: este é o ponto onde isso acontece. Dentro de
// um tratador de interrupção não faz nada.
extern "C" void PortSpinWait(void)
{
    if (g_inInterrupt) return;
    const int before = g_current;
    Reschedule();
    if (g_current == before) PortSleepMs(0);  // nada mudou: cede o processador do host
}

// ---- chamadas de kernel do jogo (src/asm/system_calls.s) ----

extern "C" {

int AddInterruptHandler(int cause, void (*fn)(void), int next)
{
    (void)next;  // o jogo sempre passa 0: adiciona ao fim da cadeia
    const int id = g_nextHandlerId++;
    g_handlers.push_back({id, cause, fn});
    return id;
}

int RemoveInterruptHandler(int cause, int id)
{
    for (size_t i = 0; i < g_handlers.size(); i++) {
        if (g_handlers[i].id == id && g_handlers[i].cause == cause) {
            g_handlers.erase(g_handlers.begin() + long(i));
            return 0;
        }
    }
    return -1;
}

int DisableInterruptCause(int cause)
{
    g_enabledCauses &= ~(1u << cause);
    return 1;
}

// Modo de vídeo (SetGsCrt): guardado para o backend de vídeo; não há CRT a programar.
void SetVideoModeSyscall(int interlace, int mode, int field)
{
    g_videoMode[0] = interlace;
    g_videoMode[1] = mode;
    g_videoMode[2] = field;
}

// IMR do GS (GsGetIMR/GsPutIMR): quais interrupções do GS estão mascaradas.
int ReadGsInterruptMask(void) { return int(g_gsInterruptMask); }
int WriteGsInterruptMask(uint64_t mask)
{
    g_gsInterruptMask = mask;
    return 0;
}

int EnableInterruptCause(int cause)
{
    g_enabledCauses |= 1u << cause;
    return 1;
}
int PortEnableInterruptCause(int cause) { return EnableInterruptCause(cause); }

int DisableInterrupts(void)
{
    const int was = g_interruptsEnabled;
    g_interruptsEnabled = false;
    return was;
}

int EnableInterrupts(void)
{
    const int was = g_interruptsEnabled;
    g_interruptsEnabled = true;
    return was;
}

void SyncDataCache(int mode) { (void)mode; }  // memória do PC é coerente

int GetCurrentThreadId(void) { return g_current; }

int MakeThread(void* params)
{
    const auto* p = static_cast<const GameThreadParams*>(params);
    for (int id = 2; id < kMaxThreads; id++) {
        if (g_threads[id].state != State::Free) continue;
        Thread& t = g_threads[id];
        t.entry = p->entry;
        t.priority = p->priority;
        t.fiber = PortFiberCreate(kFiberStack, FiberMain, (void*)intptr_t(id));
        if (!t.fiber) Fatal("CreateFiber falhou", int(PortLastError()));
        t.state = State::Dormant;
        return id;
    }
    Fatal("threads esgotadas", kMaxThreads);
}

void RunThread(int thread, void* arg)
{
    Thread& t = g_threads[thread];
    if (t.state != State::Dormant) Fatal("StartThread em thread não dormente", thread);
    t.arg = arg;
    MakeReady(thread);
    Reschedule();
}

int EndOwnThread(void)
{
    const int me = g_current;
    g_threads[me].state = State::Ended;
    g_toDelete.push_back(me);
    Reschedule();
    Fatal("thread encerrada voltou a rodar", me);
}

void SetThreadPriority(int thread, int priority)
{
    g_threads[thread].priority = priority;
    if (g_threads[thread].state == State::Ready) g_threads[thread].readySeq = ++g_seq;
    if (!g_inInterrupt) Reschedule();
}

int NewSemaphore(void* params)
{
    const auto* p = static_cast<const GameSemaphoreParams*>(params);
    const int id = AllocSemaphore();
    g_semas[id] = Semaphore{true, p->initCount, p->maxCount, {}};
    return id;
}

int AwaitSemaphore(int sema)
{
    Semaphore& s = g_semas[sema];
    if (!s.used) Fatal("WaitSema em semáforo inexistente", sema);
    if (g_inInterrupt) Fatal("WaitSema dentro de interrupção", sema);
    if (s.count > 0) {
        s.count--;
        DeliverInterrupts();
        return sema;
    }
    s.waiters.push_back(g_current);
    g_threads[g_current].state = State::Waiting;
    Reschedule();
    return sema;
}

static void Signal(int sema)
{
    Semaphore& s = g_semas[sema];
    if (!s.used) Fatal("SignalSema em semáforo inexistente", sema);
    if (g_logSignals > 0) {
        g_logSignals--;
        std::fprintf(stderr, "[ocioso]   sinal no sema %d (esperas %zu) por %s %d, thread atual t%d\n", sema, s.waiters.size(),
                     g_runningCause >= 0 ? "interrupção" : "thread", g_runningCause >= 0 ? g_runningCause : g_current, g_current);
    }
    if (!s.waiters.empty()) {
        const int woken = s.waiters.front();
        s.waiters.pop_front();
        MakeReady(woken);
    } else if (s.count < s.maxCount) {
        s.count++;
    }
}

int PostSemaphore(int sema)
{
    Signal(sema);
    if (!g_inInterrupt) Reschedule();
    return sema;
}

void PostSemaphoreFromInterrupt(int sema) { Signal(sema); }

}  // extern "C"


double PortKernelIdleSeconds() { return g_idleSeconds; }
