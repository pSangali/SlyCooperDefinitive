// SlyCooperDefinitive — perfilador por amostragem (diagnóstico, SLY_PROFILE=<arquivo>).
//
// Uma thread suspende a thread do jogo a cada ~1 ms, lê o EIP e conta. A cada 5 s o arquivo é
// regravado com "RVA contagem" (deslocamento no executável; o relatório soma o ImageBase
// do arquivo para o llvm-symbolizer: scripts/profile_report.py agrupa por função).
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <algorithm>

namespace {

HANDLE volatile g_target = nullptr;
std::unordered_map<std::string, uint32_t> g_outside;  // DLL+deslocamento (de 256 em 256 bytes)
std::string g_path;
// Amostras fora do executável atribuídas ao chamador: o primeiro endereço da pilha (a partir de ESP)
// que cai no código do executável, por RVA. Heurística (pode pegar um endereço velho na pilha), mas
// mostra quem chama a DLL.
std::unordered_map<uint32_t, uint32_t> g_callers;
std::unordered_map<uint32_t, uint32_t> g_noModule;  // endereços exatos fora de módulos (o código do JIT)

void Dump(const std::unordered_map<uint32_t, uint32_t>& counts, uint64_t total)
{
    std::vector<std::pair<uint32_t, uint32_t>> v(counts.begin(), counts.end());
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
    const std::string tmp = g_path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return;
    std::fprintf(f, "# amostras %llu\n", (unsigned long long)total);
    for (auto& [addr, n] : v) std::fprintf(f, "0x%08X %u\n", addr, n);
    for (auto& [key, n] : g_outside) std::fprintf(f, "@%s %u\n", key.c_str(), n);
    for (auto& [addr, n] : g_callers) std::fprintf(f, "C0x%08X %u\n", addr, n);
    for (auto& [addr, n] : g_noModule) std::fprintf(f, "J0x%08X %u\n", addr, n);
    std::fclose(f);
    MoveFileExA(tmp.c_str(), g_path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void Sampler()
{
    // Endereços gravados como deslocamento (RVA) a partir da base onde o executável foi carregado
    // (com ASLR ela muda; o cabeçalho na memória já vem reescrito). O relatório soma o ImageBase do arquivo.
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const uintptr_t size = nt->OptionalHeader.SizeOfImage;
    std::unordered_map<uint32_t, uint32_t> counts;
    uint64_t total = 0;
    DWORD last = GetTickCount();
    // SLY_PROFILE_FROM / SLY_PROFILE_TO: só amostra entre esses segundos (contados do início).
    const DWORD start = last;
    const char* fromVar = std::getenv("SLY_PROFILE_FROM");
    const char* toVar = std::getenv("SLY_PROFILE_TO");
    const DWORD from = fromVar ? DWORD(std::atof(fromVar) * 1000) : 0;
    const DWORD to = toVar ? DWORD(std::atof(toVar) * 1000) : ~DWORD(0);
    timeBeginPeriod(1);
    // Intervalo de ~0,5 a 1,5 ms medido no relógio de alta resolução (Sleep(1) pode valer 15,6 ms e
    // sincronizar com o VBLANK: as amostras cairiam sempre na mesma fase do quadro).
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq);
    uint32_t rng = 12345;
    for (;;) {
        rng = rng * 1664525u + 1013904223u;
        QueryPerformanceCounter(&now);
        const LONGLONG until = now.QuadPart + freq.QuadPart * (500 + (rng >> 16) % 1000) / 1000000;
        do {
            YieldProcessor();
            QueryPerformanceCounter(&now);
        } while (now.QuadPart < until);
        const DWORD elapsed = GetTickCount() - start;
        if (elapsed < from) continue;
        if (elapsed > to) {
            Dump(counts, total);
            return;
        }
        if (SuspendThread(g_target) == DWORD(-1)) return;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        const bool ok = GetThreadContext(g_target, &ctx);
        const uintptr_t eip = ctx.Eip;
        if (ok && !(eip >= base && eip < base + size)) {
            // Ainda suspensa: primeiro segue a cadeia de EBP (o exe e o ntdll de 32 bits mantêm o
            // frame pointer); sem sucesso, procura o retorno para o executável nas palavras da pilha.
            bool found = false;
            {
                uintptr_t fp = ctx.Ebp;
                for (int depth = 0; depth < 24 && fp; depth++) {
                    MEMORY_BASIC_INFORMATION fm{};
                    if (!VirtualQuery(reinterpret_cast<const void*>(fp), &fm, sizeof fm) || fm.State != MEM_COMMIT ||
                        !(fm.Protect & (PAGE_READWRITE | PAGE_READONLY)) ||
                        fp + 8 > reinterpret_cast<uintptr_t>(fm.BaseAddress) + fm.RegionSize)
                        break;
                    const uint32_t* frame = reinterpret_cast<const uint32_t*>(fp);
                    const uintptr_t r = frame[1];
                    if (r > base + 0x1000 && r < base + size) {
                        g_callers[uint32_t(r - base)]++;
                        found = true;
                        break;
                    }
                    if (frame[0] <= fp) break;
                    fp = frame[0];
                }
            }
            const auto* sp = found ? nullptr : reinterpret_cast<const uint32_t*>(ctx.Esp);
            MEMORY_BASIC_INFORMATION mi{};
            if (sp && VirtualQuery(sp, &mi, sizeof mi) && mi.State == MEM_COMMIT) {
                const uintptr_t end = reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
                for (int i = 0; i < 256 && reinterpret_cast<uintptr_t>(sp + i + 1) <= end; i++) {
                    const uintptr_t r = sp[i];
                    if (r > base + 0x1000 && r < base + size) {
                        g_callers[uint32_t(r - base)]++;
                        break;
                    }
                }
            }
        }
        ResumeThread(g_target);
        if (!ok) continue;
        total++;
        if (eip >= base && eip < base + size) counts[uint32_t(eip - base)]++;
        else {  // DLL: conta por módulo e por endereço exportado mais próximo é demais; só o módulo + deslocamento/4KB
            HMODULE mod = nullptr;
            char name[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(eip), &mod) && mod) {
                GetModuleFileNameA(mod, name, sizeof name);
                char key[MAX_PATH + 32];
                std::snprintf(key, sizeof key, "%s+0x%X", std::strrchr(name, '\\') ? std::strrchr(name, '\\') + 1 : name,
                              unsigned((eip - reinterpret_cast<uintptr_t>(mod)) & ~0xFFu));
                g_outside[key]++;
            } else {
                g_outside["(sem módulo)"]++;
                g_noModule[uint32_t(eip)]++;
            }
        }
        if (GetTickCount() - last > 5000) {
            Dump(counts, total);
            last = GetTickCount();
        }
    }
}

}  // namespace

extern "C" void PortProfilerStart()
{
    const char* path = std::getenv("SLY_PROFILE");
    if (!path || !*path) return;
    g_path = path;
    HANDLE self = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    g_target = self;
    std::thread(Sampler).detach();
    std::fprintf(stderr, "[perfil] amostrando a thread do jogo em %s\n", path);
}

// SLY_PROFILE_GS=1 (thread VU) ou 2 (thread GS): amostra essa thread de src/port/gs_thread.cpp em vez
// da do jogo; cada uma chama isto ao começar, com o seu número.
extern "C" void PortProfilerRetargetHere(int which)
{
    const char* v = std::getenv("SLY_PROFILE_GS");
    if (!v || v[0] - '0' != which) return;
    HANDLE h = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
    g_target = h;
}
