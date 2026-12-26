// SlyCooperDefinitive — substituto portátil de sly1-decomp include/system.h.
// Instruções de sistema do EE sem equivalente no PC: barreiras viram fences do compilador;
// registradores COP0 são emulados. Usos: só no SDK/inicialização (ver PROJECT_STATUS.md).
#ifndef SYSTEM_H
#define SYSTEM_H

#include "common.h"

u64 PortCycleCounter(void);  // src/port/system.cpp: contador a 294,912 MHz (clock do EE)

static __inline__ void Sync(void) { __atomic_signal_fence(__ATOMIC_SEQ_CST); }
static __inline__ void SyncAndEnableInterrupts(void) { __atomic_signal_fence(__ATOMIC_SEQ_CST); }
// Status do COP0: modo kernel com interrupções habilitadas (EIE|IE), sem significado no PC.
static __inline__ u32 ReadCop0Status(void) { return 0x00010001u; }
static __inline__ u64 ReadCop0Count(void) { return PortCycleCounter() & 0xFFFFFFFFu; }
static __inline__ void SetTlbWired(u32 n) { (void)n; }
static __inline__ s32 CurrentThreadIdFromInterrupt(void) { return 1; }

#endif
