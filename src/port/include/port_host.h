// SlyCooperDefinitive — serviços do sistema operacional usados pela camada do port.
#ifndef PORT_HOST_H
#define PORT_HOST_H

#include <cstddef>

void* PortFiberFromThread();
void* PortFiberCreate(size_t stackBytes, void (*fn)(void*), void* arg);
void PortFiberSwitch(void* fiber);
void PortFiberDelete(void* fiber);
unsigned long PortLastError();

long long PortClockNow();
long long PortClockFrequency();
void PortSleepMs(unsigned ms);
void PortInstallCrashHandler();
// Diagnóstico: registra a thread atual como a principal; imprime o EIP e a cadeia de quadros dela
// (offsets no executável, para llvm-addr2line com ImageBase 0x400000).
void PortRegisterMainThread();
bool PortOnMainThread();
// Thread de trabalho pesado (VU, GS): fora do EcoQoS e com prioridade acima do normal.
void PortHighPerformanceThread();
// Encerra o processo: descarrega stdout/stderr e sai sem destrutores estáticos (as threads VU/GS e o
// Vulkan seguem usando dados globais até o fim; std::exit os liberaria por baixo delas).
[[noreturn]] void PortExit(int code);  // a thread do jogo (as fibras do kernel)
// Deixa .rdata do executável aceitar escrita (o jogo escreve em literais de texto, como no PS2).
bool PortMakeConstantsWritable();
void PortSampleMainThread();

#endif
