// SlyCooperDefinitive — chamadas do Win32 usadas pela camada do port.
// Ficam isoladas aqui porque o kernel do EE exporta funções com nomes que windows.h também
// declara (GetCurrentThreadId, SetThreadPriority).
#include "port_stats.h"
#include "port_host.h"
#include "port_launch.h"
#include <cstdlib>

#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

// SLY_FP_TRAP=1 (diagnóstico): o processador para em cada conta da thread do jogo que cria um NaN ou divide por zero
// (no PS2 não há NaN nem infinito: x/0 dá o maior finito) e o endereço sai no log, uma vez cada: "[fp] tipo, bytes da
// instrução, +offset e a pilha", para llvm-symbolizer. Depois a conta segue como sem o diagnóstico.
#if defined(__i386__)
constexpr DWORD kFpTraps = 0x280;  // MXCSR: máscaras de operação inválida e divisão por zero
static DWORD g_fpThread = 0;
static LONG CALLBACK FpTrap(EXCEPTION_POINTERS* info)
{
    CONTEXT* c = info->ContextRecord;
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (GetCurrentThreadId() != g_fpThread) return EXCEPTION_CONTINUE_SEARCH;
    DWORD& mxcsr = *reinterpret_cast<DWORD*>(c->ExtendedRegisters + 24);
    static bool stepping = false;
    if (code == EXCEPTION_SINGLE_STEP && stepping) {
        stepping = false;
        mxcsr &= ~(kFpTraps | 0x3F);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    const bool fp = code == 0xC00002B4 || code == 0xC00002B5 || (code >= 0xC000008D && code <= 0xC0000093);
    if (!fp) return EXCEPTION_CONTINUE_SEARCH;
    static struct { DWORD eip, n; } seen[512];
    static unsigned count = 0;
    const DWORD base = DWORD(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    unsigned i = 0;
    while (i < count && seen[i].eip != c->Eip) i++;
    if (i == count && count < 512) {
        seen[count++] = {c->Eip, 0};
        const auto* b = reinterpret_cast<const uint8_t*>(c->Eip);
        std::fprintf(stderr, "[fp] %s %02X%02X%02X%02X +0x%lX pilha", mxcsr & 4 ? "zero" : "inválida", b[0], b[1], b[2], b[3], c->Eip - base);
        auto frame = reinterpret_cast<const uintptr_t*>(c->Ebp);
        for (int n = 0; n < 6 && frame && !IsBadReadPtr(frame, 8); n++) {
            std::fprintf(stderr, " +0x%lX", static_cast<unsigned long>(frame[1] - base));
            frame = reinterpret_cast<const uintptr_t*>(frame[0]);
        }
        std::fprintf(stderr, "\n");
    }
    mxcsr = (mxcsr | kFpTraps) & ~0x3Fu;
    c->EFlags |= 0x100;  // só esta instrução com as exceções mascaradas
    stepping = true;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void FpTrapStart()
{
    if (!std::getenv("SLY_FP_TRAP")) return;
    g_fpThread = GetCurrentThreadId();
    AddVectoredExceptionHandler(1, FpTrap);
    DWORD csr;
    __asm__ volatile("stmxcsr %0" : "=m"(csr));
    csr &= ~(kFpTraps | 0x3F);
    __asm__ volatile("ldmxcsr %0" : : "m"(csr));
    // Autoteste: esta linha tem de sair sempre; sem ela, nenhuma outra não prova nada.
    std::fprintf(stderr, "[fp] detector ligado; a próxima é o autoteste\n");
    float zero = 0.0f;
    __asm__ volatile("divss %0, %0" : "+x"(zero));
}
#else
static void FpTrapStart() {}
#endif

void* PortFiberFromThread()
{
    FpTrapStart();
    return ConvertThreadToFiber(nullptr);
}
void* PortFiberCreate(size_t stackBytes, void (*fn)(void*), void* arg)
{
    return CreateFiber(stackBytes, reinterpret_cast<LPFIBER_START_ROUTINE>(fn), arg);
}
void PortFiberSwitch(void* fiber) { SwitchToFiber(fiber); }
void* PortFiberCurrent() { return GetCurrentFiber(); }
void PortFiberDelete(void* fiber) { DeleteFiber(fiber); }
unsigned long PortLastError() { return GetLastError(); }

long long PortClockNow()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
long long PortClockFrequency()
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f.QuadPart;
}
void PortSleepMs(unsigned ms) { Sleep(ms); }

// O que fecha o jogo, ou quase, vai para o console e para falhas.txt, ao lado do executável (a janela do console some).
static void Report(const char* format, ...)
{
    char text[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    std::fputs(text, stderr);
    std::fflush(stderr);
    static char path[MAX_PATH] = "";
    const bool first = !path[0];
    if (first) {
        GetModuleFileNameA(nullptr, path, MAX_PATH - 16);
        char* slash = std::strrchr(path, '\\');
        std::strcpy(slash ? slash + 1 : path, "falhas.txt");
    }
    FILE* f = std::fopen(path, "a");
    if (!f) return;
    if (first) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        std::fprintf(f, "\n== %04d-%02d-%02d %02d:%02d:%02d\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    }
    std::fputs(text, f);
    std::fclose(f);
}

// O anel de fogo ou choque ficou sem nenhum ponto válido (patches.py, player_hurt.cpp): guarda de onde vieram as contas,
// em float e em hexadecimal, para achar a causa. Só as 3 primeiras vezes.
extern "C" int PortRingInvalid(const float* at, const float* cameraPos, const float* rotation, float scaleX, float scaleY, int anchors)
{
    static int times = 0;
    if (++times > 3) return 0;
    auto row = [](const char* name, const float* v, int n) {
        Report("[anel]   %s:", name);
        for (int i = 0; i < n; i++) {
            uint32_t bits;
            std::memcpy(&bits, v + i, 4);
            Report(" %g(%08X)", double(v[i]), unsigned(bits));
        }
        Report("\n");
    };
    const float scale[2] = {scaleX, scaleY};
    Report("[anel] sem ponto válido, %d peças\n", anchors);
    row("centro", at, 3);
    row("câmera", cameraPos, 3);
    row("rotação", rotation, 12);
    row("escala", scale, 2);
    return 1;
}
extern "C" void PortRingAnchor(int id, const float* pos, float reach)
{
    uint32_t b[4];
    std::memcpy(b, pos, 12);
    std::memcpy(b + 3, &reach, 4);
    Report("[anel]   peça %X: %g %g %g alcance %g (%08X %08X %08X %08X)\n", unsigned(id), double(pos[0]), double(pos[1]), double(pos[2]),
           double(reach), unsigned(b[0]), unsigned(b[1]), unsigned(b[2]), unsigned(b[3]));
}

// Falhas do processo: imprime o código da exceção, a instrução e o endereço acessado, para
// traduzir com llvm-addr2line (o build do jogo tem informação de depuração).
static LONG WINAPI PortCrashFilter(EXCEPTION_POINTERS* info)
{
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    HMODULE module = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCSTR>(r->ExceptionAddress), &module);
    char name[MAX_PATH] = "?";
    if (module) GetModuleFileNameA(module, name, MAX_PATH);
    Report("[falha] exceção 0x%08lX em %p (%s + 0x%lX)", r->ExceptionCode, r->ExceptionAddress, name,
                 static_cast<unsigned long>(reinterpret_cast<uintptr_t>(r->ExceptionAddress) -
                                            reinterpret_cast<uintptr_t>(module)));
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        Report(", %s em 0x%08lX", r->ExceptionInformation[0] ? "escrita" : "leitura",
                     static_cast<unsigned long>(r->ExceptionInformation[1]));
#if defined(_M_IX86) || defined(__i386__)
    const CONTEXT* c = info->ContextRecord;
    Report("\n[falha] eax=%08lX ebx=%08lX ecx=%08lX edx=%08lX esi=%08lX edi=%08lX ebp=%08lX esp=%08lX",
                 c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    // Cadeia de quadros por EBP: os endereços de retorno relativos ao executável, para addr2line.
    Report("\n[falha] pilha (offsets em sly_game.exe):");
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    auto frame = reinterpret_cast<const uintptr_t*>(info->ContextRecord->Ebp);
    for (int i = 0; i < 24 && frame && !IsBadReadPtr(frame, 8); i++) {
        Report(" +0x%lX", static_cast<unsigned long>(frame[1] - base));
        frame = reinterpret_cast<const uintptr_t*>(frame[0]);
    }
#endif
    Report("\n");
    PortLaunchFailed();
    return EXCEPTION_EXECUTE_HANDLER;
}

void PortInstallCrashHandler() { SetUnhandledExceptionFilter(PortCrashFilter); }

// Diagnóstico: a thread principal (o jogo roda nela, em fibras) e uma amostra da sua pilha.
static HANDLE g_mainThread = nullptr;
static DWORD g_mainThreadId = 0;

bool PortOnMainThread() { return GetCurrentThreadId() == g_mainThreadId; }

// Desempenho: sem isto o Windows pode tratar o processo (sobretudo sem janela em primeiro plano) como
// trabalho de eficiência (EcoQoS) e pôr as threads nos núcleos E dos processadores híbridos, ~1,7x mais
// lentos. Desliga a limitação de velocidade de execução, como jogos fazem. SLY_ECOQOS=1: padrão do SO.
namespace {
struct PowerThrottling { ULONG version, controlMask, stateMask; };
constexpr ULONG kThrottleExecutionSpeed = 0x1;
bool EcoAllowed() { const char* v = std::getenv("SLY_ECOQOS"); return v && v[0] == '1'; }
}  // namespace

void PortHighPerformanceThread()
{
    if (EcoAllowed()) return;
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    static const Fn set = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadInformation"));
    PowerThrottling t{1, kThrottleExecutionSpeed, 0};
    if (set) set(GetCurrentThread(), 3 /* ThreadPowerThrottling */, &t, sizeof t);
    ::SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
}

static void HighPerformanceProcess()
{
    if (EcoAllowed()) return;
    using Fn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
    const Fn set = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation"));
    PowerThrottling t{1, kThrottleExecutionSpeed, 0};
    if (set) set(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &t, sizeof t);
}

void PortExit(int code)
{
    PortStatsSave();
    if (code) PortLaunchFailed();
    std::fflush(nullptr);
    std::_Exit(code);
}

void PortRegisterMainThread()
{
    HighPerformanceProcess();
    g_mainThreadId = GetCurrentThreadId();
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_mainThread,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
}

void PortSampleMainThread()
{
#if defined(_M_IX86) || defined(__i386__)
    if (!g_mainThread) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    CONTEXT c = {};
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (SuspendThread(g_mainThread) == static_cast<DWORD>(-1)) return;
    const BOOL ok = GetThreadContext(g_mainThread, &c);
    uintptr_t chain[24];
    int n = 0;
    if (ok) {
        auto frame = reinterpret_cast<const uintptr_t*>(c.Ebp);
        for (; n < 24 && frame && !IsBadReadPtr(frame, 8); n++) {
            chain[n] = frame[1];
            frame = reinterpret_cast<const uintptr_t*>(frame[0]);
        }
    }
    ResumeThread(g_mainThread);
    if (!ok) return;
    std::fprintf(stderr, "[amostra] eip=+0x%lX pilha:", static_cast<unsigned long>(c.Eip - base));
    for (int i = 0; i < n; i++) std::fprintf(stderr, " +0x%lX", static_cast<unsigned long>(chain[i] - base));
    std::fprintf(stderr, "\n");
#endif
}

// O EE não protege memória contra escrita, e o jogo escreve em literais de texto (WrapTextLines
// quebra linhas no próprio texto, e um título pode ser um literal). No PE os literais ficam em
// .rdata, só leitura: aqui essa seção passa a aceitar escrita, como a memória do PS2.
bool PortMakeConstantsWritable()
{
    auto base = reinterpret_cast<uint8_t*>(GetModuleHandleA(nullptr));
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    bool found = false;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (std::memcmp(sec->Name, ".rdata", 7) != 0) continue;
        DWORD old = 0;
        if (!VirtualProtect(base + sec->VirtualAddress, sec->Misc.VirtualSize, PAGE_READWRITE, &old)) return false;
        found = true;
    }
    return found;
}
