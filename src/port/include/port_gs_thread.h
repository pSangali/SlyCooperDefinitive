// SlyCooperDefinitive — VIF1, VU1 e GS numa thread do host (src/port/gs_thread.cpp).
#pragma once
#include <cstdint>

bool PortGsThreadActive();
// EE: o que sai pelos canais GIF/VIF1 vai para a fila (true) ou deve ser tratado na hora (false).
bool PortGsThreadSubmit(int channel, const uint8_t* data, uint32_t bytes);
// Thread VU: o que vai ao GS pelo PATH1/PATH2 segue para a thread GS (true) ou é tratado na hora.
bool PortGsThreadPath(int path, const uint8_t* data, uint32_t bytes);
// EE (VBLANK): põe a apresentação do quadro na fila com os registradores de exibição de agora.
bool PortGsThreadPresent();
// Thread do GS, durante a apresentação: a cópia dos registradores privilegiados (ou nullptr).
const uint8_t* PortGsThreadPrivOverride();
bool PortGsThreadOnWorker();
// Interrupção (cause >= 0) ou FINISH do GS (cause < 0) gerada no caminho do GS; com `stall` a thread
// espera os tratadores rodarem. Fora da thread do GS, age na hora.
void PortGsThreadEvent(int cause, bool stall);
// EE: traz os eventos da thread como interrupções pendentes / libera o VIF1 depois dos tratadores.
void PortGsThreadPoll();
void PortGsThreadAck();
// EE: espera a fila esvaziar (entregando os eventos). Sem efeito fora da thread do jogo.
void PortGsThreadSync();
// EE ocioso: dorme até `ms` ou até chegar um evento da thread do GS.
void PortGsThreadIdleWait(unsigned ms);

// gs.cpp: liga FINISH no CSR e levanta a interrupção se não estiver mascarada (na thread do jogo).
void PortGsApplyFinish();
// kernel.cpp: entrega as interrupções pendentes agora, se possível (fora de tratador, ligadas).
bool PortKernelDeliverNow();
// kernel.cpp: roda já os tratadores de uma causa habilitada, mesmo dentro de outro tratador ou com
// interrupções desligadas (a espera que obriga a isso é do port, não do PS2). Para a do VIF1.
bool PortKernelRunCauseNow(int cause);
void PortRaiseInterrupt(int cause);
void PortGsThreadDescribe(char* out, unsigned size);
