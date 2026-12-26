// SlyCooperDefinitive — VIF1/VU1 e GS em threads do host (como o MTVU do PCSX2, em duas etapas).
//
// No PS2 o EE dispara o DMA e segue; o VIF1, a VU1 e o GS trabalham ao mesmo tempo. No port eles
// rodavam dentro de StartDmaChain, na thread do jogo. Aqui, com o GS na GPU (o padrão):
//   EE ──anel 1──▶ thread VU (VIF1 + VU1) ──anel 2──▶ thread GS (leitor GIF, montagem, GPU)
// O anel 1 leva o que sai pelos canais GIF e VIF1 (copiado no disparo) e as apresentações do VBLANK.
// A thread VU repassa ao anel 2, na ordem em que acontecem, o PATH1 (XGKICK), o PATH2 (DIRECT), o
// PATH3 (canal GIF) e as apresentações.
//
// O que volta ao EE (eventos, entregues em DeliverInterrupts):
// - FINISH do GS: o EE liga o bit no CSR e levanta a interrupção se não estiver mascarada.
// - interrupção do VIF1 (bit i de um código): a thread VU para, como o VIF1 no hardware, até os
//   tratadores rodarem (CaptureStaticLighting lê a memória da VU1 nesse momento e retoma o VIF1 com
//   FBRST.STC). Antes o port entregava a interrupção depois da cadeia inteira.
// - o quadro exibido: a apresentação leva os registradores de exibição do momento do VBLANK e é
//   feita quando o GS chega a esse ponto do fluxo.
//
// Pontos de espera (o EE aguarda os dois anéis esvaziarem): WaitGsPaths, ResetGsPaths, reset do
// GS/VIF1 e qualquer leitura da VRAM pela CPU (GsRasterFlush). SLY_GS_THREAD=0 desliga tudo;
// SLY_GS_THREAD=1 usa uma thread só (VU e GS juntos).
#include <windows.h>
#include <immintrin.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "port_dma.h"
#include "port_gs.h"
#include "port_gs_raster.h"
#include "port_gs_thread.h"
#include "port_host.h"
#include "port_vif.h"

extern uint8_t g_portGsPriv[0x2000];
extern "C" void PortProfilerRetargetHere(int which);

namespace {

constexpr uint32_t kRingBytes = 32u << 20;
constexpr uint32_t kMaxPiece = 1u << 20;   // pedaços maiores são divididos (os leitores são fluxos)
constexpr uint32_t kPrivSnapshot = 0x100;  // PMODE..BGCOLOR
constexpr uint32_t kStageFlush = 256u << 10;
constexpr uint32_t kStageEnough = 32u << 10;  // já vale entregar ao GS, sem esperar a fila acabar

// Registros: cabeçalho de 16 bytes + dados até múltiplo de 16.
enum Kind : uint32_t { kWrap = 0, kGif = 1, kVif1 = 2, kPresent = 3, kPath1 = 4, kPath2 = 5, kPath3 = 6 };
struct Header {
    uint32_t kind;
    uint32_t bytes;
    uint32_t pad[2];
};
static_assert(sizeof(Header) == 16, "cabeçalho de 16 bytes");

uint32_t Align16(uint32_t n) { return (n + 15u) & ~15u; }

std::mutex g_lock;                  // protege as esperas (condition variables) e os eventos
void Mark(char kind, int64_t extra);
std::condition_variable g_spaceCv;  // quem escreve espera espaço; o EE espera os anéis esvaziarem
std::atomic<uint32_t> g_spaceWaiters{0};  // quantos esperam em g_spaceCv: sem ninguém, Pop não trava nem avisa
struct SpaceWaiter {
    SpaceWaiter() { g_spaceWaiters.fetch_add(1, std::memory_order_seq_cst); }
    ~SpaceWaiter() { g_spaceWaiters.fetch_sub(1, std::memory_order_relaxed); }
};
std::condition_variable g_eventCv;  // o EE (ocioso) espera um evento
std::condition_variable g_ackCv;    // a thread VU espera a entrega de uma interrupção que a parou

// Anel de um produtor e um consumidor. As posições crescem sem parar; o índice é mod tamanho.
struct Ring {
    // Nunca liberado: as threads VU/GS seguem vivas durante o std::exit (destrutores estáticos).
    uint8_t* buf = nullptr;
    std::atomic<uint32_t> head{0}, tail{0};
    std::condition_variable workCv;
    std::atomic<bool> waiting{false};  // o consumidor está (ou vai estar) dormindo em workCv

    uint32_t Used() const { return head.load(std::memory_order_acquire) - tail.load(std::memory_order_acquire); }
    bool Empty() const { return Used() == 0; }

    uint8_t* Reserve(uint32_t bytes, bool fromEe)
    {
        for (;;) {
            const uint32_t h = head.load(std::memory_order_relaxed);
            const uint32_t at = h % kRingBytes;
            const uint32_t wrap = at + bytes > kRingBytes ? kRingBytes - at : 0;
            if (Used() + wrap + bytes <= kRingBytes) {
                if (wrap) {
                    Header w{kWrap, wrap - 16, {}};
                    std::memcpy(buf + at, &w, 16);
                    head.store(h + wrap, std::memory_order_release);
                }
                return buf + head.load(std::memory_order_relaxed) % kRingBytes;
            }
            // Cheio: o EE entrega eventos (a thread VU pode estar parada numa interrupção) e espera.
            if (fromEe) PortGsThreadPoll();
            else Mark('R', 0);
            std::unique_lock<std::mutex> l(g_lock);
            SpaceWaiter waiter;
            g_spaceCv.wait_for(l, std::chrono::milliseconds(1));  // um aviso perdido custa no máximo isto
        }
    }

    void Publish(uint32_t bytes)
    {
        // seq_cst nos dois lados (aqui e em `waiting` no consumidor): ou o consumidor vê o head novo
        // antes de dormir, ou este lado o vê esperando e acorda (sob o mutex, sem perder o aviso).
        head.fetch_add(bytes, std::memory_order_seq_cst);
        if (waiting.load(std::memory_order_seq_cst)) {
            std::lock_guard<std::mutex> l(g_lock);
            workCv.notify_one();
        }
    }

    void Push(Kind kind, const void* data, uint32_t bytes, bool fromEe)
    {
        const uint32_t total = 16 + Align16(bytes);
        uint8_t* p = Reserve(total, fromEe);
        Header h{kind, bytes, {}};
        std::memcpy(p, &h, 16);
        std::memcpy(p + 16, data, bytes);
        Publish(total);
    }

    bool waited = false;  // só do consumidor: o último Next() encontrou o anel vazio

    // Consumidor: espera um registro. Devolve o cabeçalho e os dados; Pop() depois de tratar.
    const uint8_t* Next(Header* h)
    {
        waited = false;
        for (;;) {
            const uint32_t t = tail.load(std::memory_order_relaxed);
            if (head.load(std::memory_order_acquire) == t) {
                waited = true;
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    g_spaceCv.notify_all();  // vazio: quem espera esvaziar pode seguir
                }
                // O produtor costuma mandar o próximo pedaço em microssegundos (a cadeia de DMA é
                // copiada aos pedaços): espera ativa curta antes de dormir, sem pagar o acordar do SO.
                const auto spinUntil = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
                bool arrived = false;
                while (std::chrono::steady_clock::now() < spinUntil) {
                    for (int i = 0; i < 64; i++) _mm_pause();
                    if (head.load(std::memory_order_acquire) != t) { arrived = true; break; }
                }
                if (arrived) continue;
                std::unique_lock<std::mutex> l(g_lock);
                waiting.store(true, std::memory_order_seq_cst);
                workCv.wait(l, [&] { return head.load(std::memory_order_seq_cst) != t; });
                waiting.store(false, std::memory_order_relaxed);
                continue;
            }
            const uint8_t* p = buf + t % kRingBytes;
            std::memcpy(h, p, 16);
            if (h->kind == kWrap) {
                tail.store(t + 16 + Align16(h->bytes), std::memory_order_release);
                continue;
            }
            return p + 16;
        }
    }

    bool Last(const Header& h) const { return Used() == 16 + Align16(h.bytes); }  // não há outro depois deste

    // São milhares por quadro (a cadeia de DMA chega aos pedaços): travar e avisar em todos custava ~5 ms na fase 16.
    void Pop(const Header& h)
    {
        tail.fetch_add(16 + Align16(h.bytes), std::memory_order_seq_cst);
        if (g_spaceWaiters.load(std::memory_order_seq_cst) && Used() < kRingBytes / 2) {
            std::lock_guard<std::mutex> l(g_lock);
            g_spaceCv.notify_all();
        }
    }
};

Ring g_toVu, g_toGs;
std::atomic<bool> g_active{false};
bool g_split = true;  // duas threads (VU e GS); com SLY_GS_THREAD=1, uma só
DWORD g_vuId = 0, g_gsId = 0;

enum class EventKind { Finish, Interrupt };
struct Event {
    EventKind kind;
    int cause;
    bool stall;
    std::chrono::steady_clock::time_point posted{};
};
std::deque<Event> g_events;
std::atomic<bool> g_hasEvents{false};
uint64_t g_ackWanted = 0, g_ackDone = 0;  // interrupções que pararam a thread VU / já entregues
bool g_stallRaised = false;               // EE: levantou a interrupção que parou a thread, falta o retorno

// Estatísticas (SLY_TRACE).
// Latência do pipeline: do primeiro envio do EE com as threads paradas até o FINISH seguinte.
std::atomic<int64_t> g_burstStart{0};
std::atomic<uint64_t> g_burstUs{0}, g_burstMaxUs{0}, g_bursts{0};
// Diagnóstico: SLY_GS_TIMELINE=<arquivo> grava eventos com tempo (µs): V (VBLANK do EE), S (primeiro
// envio de um lote), F (FINISH), I (interrupção do VIF1), D (thread GS terminou um registro e esvaziou).
FILE* Timeline()
{
    static FILE* f = [] { const char* v = std::getenv("SLY_GS_TIMELINE"); return v && *v ? std::fopen(v, "w") : nullptr; }();
    return f;
}
int64_t NowUs();
void Mark(char kind, int64_t extra)
{
    static std::mutex m;
    static int64_t t0 = 0;
    FILE* f = Timeline();
    if (!f) return;
    std::lock_guard<std::mutex> l(m);
    if (!t0) t0 = NowUs();
    std::fprintf(f, "%c %lld %lld\n", kind, (long long)(NowUs() - t0), (long long)extra);
}
int64_t NowUs() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::atomic<uint64_t> g_eventLatUs{0}, g_eventMaxUs{0}, g_eventCount{0};
std::atomic<uint64_t> g_vuBusyNs{0}, g_gsBusyNs{0}, g_stalls{0}, g_syncs{0}, g_syncUs{0}, g_stallUs{0};

bool OnVu() { return g_vuId && GetCurrentThreadId() == g_vuId; }
bool OnGs() { return g_gsId && GetCurrentThreadId() == g_gsId; }
bool OnWorker() { return OnVu() || OnGs(); }

thread_local const uint8_t* t_priv = nullptr;

// Thread VU: junta o que vai para o GS em pedaços contíguos por caminho antes de pôr no anel 2.
std::vector<uint8_t>& g_stage = *new std::vector<uint8_t>;  // nunca liberado (ver Ring::buf)
Kind g_stageKind = kWrap;

void FlushStage()
{
    if (g_stage.empty()) return;
    g_toGs.Push(g_stageKind, g_stage.data(), uint32_t(g_stage.size()), false);
    g_stage.clear();
}

void Stage(Kind kind, const uint8_t* data, uint32_t bytes)
{
    if (kind != g_stageKind || g_stage.size() + bytes > kStageFlush) FlushStage();
    g_stageKind = kind;
    g_stage.insert(g_stage.end(), data, data + bytes);
}

void RunGs(Kind kind, const uint8_t* data, uint32_t bytes)
{
    switch (kind) {
    case kPath1: PortGsConsumePath(1, data, bytes); break;
    case kPath2: PortGsConsumePath(2, data, bytes); break;
    case kPath3: case kGif: PortGsConsumePath(3, data, bytes); break;
    case kPresent:
        t_priv = data;
        GsDisplaySubmit();
        t_priv = nullptr;
        break;
    default: break;
    }
}

uint64_t Micros(std::chrono::steady_clock::time_point t0)
{
    return uint64_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
}

// Tempo ocupado de uma thread: do fim do registro anterior ao fim deste (o custo do anel entra na conta), a não ser
// que ela tenha esperado. Em nanossegundos: a maioria dos registros leva menos de 1 µs.
struct BusyClock {
    std::chrono::steady_clock::time_point last{};
    void Begin(bool waited) { if (waited) last = std::chrono::steady_clock::now(); }
    uint64_t End(std::atomic<uint64_t>& total)  // µs deste registro
    {
        const auto now = std::chrono::steady_clock::now();
        const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count());
        last = now;
        total.fetch_add(ns, std::memory_order_relaxed);
        return ns / 1000;
    }
};

void VuThread()
{
    BusyClock clock;
    for (;;) {
        Header h;
        const uint8_t* data = g_toVu.Next(&h);
        clock.Begin(g_toVu.waited);
        if (h.kind == kVif1) {
            PortVif1Consume(data, h.bytes);
        } else if (!g_split) {
            RunGs(Kind(h.kind), data, h.bytes);
        } else {
            Stage(h.kind == kGif ? kPath3 : Kind(h.kind), data, h.bytes);
        }
        // Antes do Pop do último: com os dois anéis vazios, quem espera (Idle) conta com tudo já entregue.
        if (g_split && (g_stage.size() >= kStageEnough || g_toVu.Last(h))) FlushStage();
        const uint64_t us = clock.End(g_vuBusyNs);
        if (us >= 500) Mark('W', int64_t(us) * 10 + h.kind);  // trabalho longo da VU: duração (µs) e tipo
        g_toVu.Pop(h);
        if (g_toVu.Empty()) Mark('U', 0);
    }
}

void GsThread()
{
    BusyClock clock;
    for (;;) {
        Header h;
        const uint8_t* data = g_toGs.Next(&h);
        clock.Begin(g_toGs.waited);
        RunGs(Kind(h.kind), data, h.bytes);
        const uint64_t us = clock.End(g_gsBusyNs);
        if (us >= 500) Mark('G', int64_t(us) * 10 + h.kind);  // trabalho longo do GS: duração (µs) e tipo
        g_toGs.Pop(h);
        if (g_toGs.Empty() && g_toVu.Empty()) Mark('D', 0);
    }
}

void Start()
{
    const char* v = std::getenv("SLY_GS_THREAD");
    g_split = !(v && v[0] == '1');
    g_toVu.buf = new uint8_t[kRingBytes];
    if (g_split) g_toGs.buf = new uint8_t[kRingBytes];
    std::thread([] {
        g_vuId = GetCurrentThreadId();
        PortHighPerformanceThread();
        PortProfilerRetargetHere(1);
        VuThread();
    }).detach();
    if (g_split) {
        std::thread([] {
            g_gsId = GetCurrentThreadId();
        PortHighPerformanceThread();
            PortProfilerRetargetHere(2);
            GsThread();
        }).detach();
    }
    while (!g_vuId || (g_split && !g_gsId)) Sleep(0);
    g_active = true;
}

// Thread VU ou GS: entrega um evento ao EE; com `stall`, espera ele ser tratado.
void PostEvent(const Event& e)
{
    if (e.stall && g_split && OnVu()) FlushStage();
    if (e.stall && OnVu()) FlushStage();
    Mark(e.kind == EventKind::Finish ? 'F' : 'I', 0);
    if (e.kind == EventKind::Finish) {
        const int64_t start = g_burstStart.exchange(0);
        if (start) {
            const uint64_t us = uint64_t(NowUs() - start);
            g_burstUs += us;
            g_bursts++;
            if (us > g_burstMaxUs) g_burstMaxUs = us;
        }
    }  // o GS segue com o que já saiu enquanto o EE trata
    std::unique_lock<std::mutex> l(g_lock);
    g_events.push_back(e);
    g_events.back().posted = std::chrono::steady_clock::now();
    g_hasEvents.store(true, std::memory_order_release);
    g_eventCv.notify_all();
    g_spaceCv.notify_all();
    if (!e.stall) return;
    const uint64_t wanted = ++g_ackWanted;
    const auto t0 = std::chrono::steady_clock::now();
    Mark('A', 0);
    g_ackCv.wait(l, [&] { return g_ackDone >= wanted; });
    Mark('a', 0);
    g_stalls++;
    g_stallUs += Micros(t0);
}

bool Idle() { return g_toVu.Empty() && (!g_split || g_toGs.Empty()); }

}  // namespace

bool PortGsThreadActive() { return g_active.load(std::memory_order_relaxed); }

bool PortGsThreadMaybeStart()
{
    static bool decided = false;
    if (decided) return g_active;
    decided = true;
    const char* v = std::getenv("SLY_GS_THREAD");
    if (v && v[0] == '0') return false;
    if (!GsRasterOnGpu()) return false;
    Start();
    return true;
}

bool PortGsThreadSubmit(int channel, const uint8_t* data, uint32_t bytes)
{
    if (channel != PORT_DMA_GIF && channel != PORT_DMA_VIF1) return false;
    if (!g_active && !PortGsThreadMaybeStart()) return false;
    const Kind kind = channel == PORT_DMA_GIF ? kGif : kVif1;
    if (!g_burstStart.load(std::memory_order_relaxed)) { g_burstStart = NowUs(); Mark('S', channel); }
    if (g_toVu.Empty()) Mark('K', channel * 100000 + int64_t(bytes));
    if (bytes >= 65536) Mark('B', int64_t(bytes));
    { static const bool all = std::getenv("SLY_GS_TIMELINE_ALL") != nullptr; if (all) Mark('P', channel * 100000 + int64_t(bytes)); }  // SLY_GS_TIMELINE_ALL=1: todo envio
    while (bytes) {
        const uint32_t n = bytes > kMaxPiece ? kMaxPiece : bytes;
        g_toVu.Push(kind, data, n, true);
        data += n;
        bytes -= n;
    }
    return true;
}

bool PortGsThreadPath(int path, const uint8_t* data, uint32_t bytes)
{
    if (!g_split || !OnVu()) return false;
    Stage(path == 1 ? kPath1 : kPath2, data, bytes);
    return true;
}

bool PortGsThreadPresent()
{
    if (!g_active || OnWorker()) return false;
    Mark('V', 0);
    g_toVu.Push(kPresent, g_portGsPriv, kPrivSnapshot, true);
    return true;
}

const uint8_t* PortGsThreadPrivOverride() { return t_priv; }

bool PortGsThreadOnWorker() { return OnWorker(); }

void PortGsThreadEvent(int cause, bool stall)
{
    if (!OnWorker()) {
        if (cause < 0) PortGsApplyFinish();
        // Sem threads: o VIF1 para na interrupção, então o tratador roda antes do próximo código.
        else if (!(stall && PortKernelRunCauseNow(cause))) PortRaiseInterrupt(cause);
        return;
    }
    PostEvent(Event{cause < 0 ? EventKind::Finish : EventKind::Interrupt, cause, stall && OnVu()});
}

void PortGsThreadPoll()
{
    if (!g_hasEvents.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> l(g_lock);
    while (!g_events.empty() && !g_stallRaised) {
        const Event e = g_events.front();
        g_events.pop_front();
        l.unlock();
        {
            const uint64_t us = Micros(e.posted);
            g_eventLatUs += us;
            g_eventCount++;
            if (us > g_eventMaxUs) g_eventMaxUs = us;
        }
        if (e.kind == EventKind::Finish) PortGsApplyFinish();
        else PortRaiseInterrupt(e.cause);
        l.lock();
        if (e.stall) g_stallRaised = true;  // o retorno vem depois dos tratadores (PortGsThreadAck)
    }
    g_hasEvents.store(!g_events.empty() || g_stallRaised, std::memory_order_release);
}

void PortGsThreadAck()
{
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_stallRaised) return;
    g_stallRaised = false;
    g_ackDone++;
    g_hasEvents.store(!g_events.empty(), std::memory_order_release);
    g_ackCv.notify_all();
}

void PortGsThreadSync()
{
    if (!g_active || OnWorker() || !PortOnMainThread()) return;
    static bool warned = false;
    g_syncs++;
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        // Eventos pendentes: se não dá para rodar os tratadores agora (dentro de outro tratador ou
        // com interrupções desligadas), só o tratador do VIF1 roda aqui e então o VIF1 é liberado.
        if (!PortKernelDeliverNow() && g_hasEvents.load(std::memory_order_acquire)) {
            PortGsThreadPoll();
            bool raised;
            {
                std::lock_guard<std::mutex> l(g_lock);
                raised = g_stallRaised;
            }
            if (raised) {
                // O tratador (CaptureStaticLighting) tem de ler a VU1 antes de ela seguir.
                if (!PortKernelRunCauseNow(5) && !warned) {
                    warned = true;
                    std::fprintf(stderr, "[gs-thread] espera da fila sem poder entregar a interrupção do VIF1\n");
                }
                PortGsThreadAck();
            }
        }
        if (Idle()) {
            PortGsThreadPoll();  // o último evento pode ter chegado junto com o fim da fila
            if (!g_hasEvents.load(std::memory_order_acquire)) break;
            continue;
        }
        std::unique_lock<std::mutex> l(g_lock);
        SpaceWaiter waiter;
        g_spaceCv.wait_for(l, std::chrono::milliseconds(1), [] { return g_hasEvents.load() || Idle(); });
    }
    g_syncUs += Micros(t0);
}

void PortGsThreadIdleWait(unsigned ms)
{
    if (!g_active) {
        PortSleepMs(ms);
        return;
    }
    std::unique_lock<std::mutex> l(g_lock);
    g_eventCv.wait_for(l, std::chrono::milliseconds(ms), [] { return g_hasEvents.load(); });
}

void PortGsThreadDescribe(char* out, unsigned size)
{
    std::snprintf(out, size,
                  "threads: VU ocupada %.1fs, GS ocupada %.1fs, paradas no VIF1 %llu (%.2fs), esperas do EE %llu (%.2fs), "
                  "anéis %u/%u KB, eventos %llu (atraso médio %.2f ms, máx %.1f ms), envio→FINISH %.1f ms (máx %.1f)",
                  double(g_vuBusyNs) / 1e9, double(g_gsBusyNs) / 1e9, (unsigned long long)g_stalls.load(),
                  double(g_stallUs) / 1e6, (unsigned long long)g_syncs.load(), double(g_syncUs) / 1e6,
                  g_toVu.Used() / 1024, g_split ? g_toGs.Used() / 1024 : 0, (unsigned long long)g_eventCount.load(),
                  g_eventCount ? double(g_eventLatUs) / 1e3 / double(g_eventCount) : 0.0, double(g_eventMaxUs) / 1e3,
                  g_bursts ? double(g_burstUs) / 1e3 / double(g_bursts) : 0.0, double(g_burstMaxUs) / 1e3);
}
