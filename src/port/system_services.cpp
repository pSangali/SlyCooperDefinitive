// SlyCooperDefinitive — serviços do sistema do PS2 que, no PC, não têm o que fazer ou viram algo do host.
//
// - Reset do IOP e carga de módulos (main_loop.cpp, LoadIopModules): não há IOP; o reset é aceito e
//   termina na hora, e cada módulo "carrega" com sucesso. Mantém o efeito colateral do original:
//   IsIopResetDone chama ClearHeapBaseRecordWord, que zera uma palavra de um registro de
//   command_channel.cpp; esse arquivo não entra no build do PC, então aqui a função não tem efeito.
// - Cliente de arquivos do IOP: o jogo retail nunca abre arquivos por ele (nenhuma chamada a
//   OpenFile; os descritores começam em -1). Ler, escrever, fechar e controlar um descritor
//   respondem como o cliente original para um descritor desconhecido: FILE_ERROR_BAD_HANDLE (-9).
// - Construtores globais: no PC o runtime C++ já os executa antes de main; RunConstructorsOnce
//   não tem o que fazer.
// - Console de depuração: as linhas vão para stderr.
// - Contador de ciclos: relógio do host convertido para 294,912 MHz (clock do EE).
#include <cstdint>
#include <cstdio>

#include "port_host.h"

namespace {
constexpr int32_t kFileErrorBadHandle = -9;
constexpr uint64_t kEeClockHz = 294912000ull;
}  // namespace

extern "C" void ClearHeapBaseRecordWord(void) {}

int ResetIop(char* argument)
{
    (void)argument;
    return 1;
}

int IsIopResetDone(void)
{
    ClearHeapBaseRecordWord();
    return 1;
}

int ForgetModuleLoader(void) { return 0; }
int ForgetFileClient(void) { return 0; }

struct ModuleBlob;
int LoadIopModuleFile(ModuleBlob* name, int size, ModuleBlob* args)
{
    (void)name;
    (void)size;
    (void)args;
    return 0;
}

extern "C" int ReadFile(int fd, void* buf, int size)
{
    (void)fd;
    (void)buf;
    (void)size;
    return kFileErrorBadHandle;
}

int WriteFile(int fd, void* buf, int size)
{
    (void)fd;
    (void)buf;
    (void)size;
    return kFileErrorBadHandle;
}

extern "C" int CloseFile(int fd)
{
    (void)fd;
    return kFileErrorBadHandle;
}

int ControlFile(int fd, int mode, unsigned* out)
{
    (void)fd;
    (void)mode;
    (void)out;
    return kFileErrorBadHandle;
}

void RunConstructorsOnce(void) {}

void PrintToDebugConsole(const uint8_t* text)
{
    std::fputs(reinterpret_cast<const char*>(text), stderr);
}

uint64_t PortCycleCounter(void)
{
    static const uint64_t start = PortClockNow();
    static const uint64_t freq = PortClockFrequency();
    const uint64_t ticks = PortClockNow() - start;
    return (ticks / freq) * kEeClockHz + (ticks % freq) * kEeClockHz / freq;
}

// Parte do jogo declara EnableInterruptCause com linkagem C++ (include/functions/system_calls.h);
// esta ponte leva à versão C do kernel (src/port/kernel.cpp).
extern "C" int PortEnableInterruptCause(int cause);
int EnableInterruptCause(int cause) { return PortEnableInterruptCause(cause); }
