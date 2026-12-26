// SlyCooperDefinitive — API do kernel do EE em alto nível (src/port/kernel.cpp) para o lado do port.
#ifndef PORT_KERNEL_H
#define PORT_KERNEL_H

// Causas do INTC usadas pelo jogo (include/ee_registers.h do decomp).
#define PORT_INTC_GS 0
#define PORT_INTC_VBLANK_START 2
#define PORT_INTC_VIF1 5

#ifdef __cplusplus
// Torna a thread do host a thread principal do EE (id 1). Chamar antes de entrar no jogo.
void PortKernelInit();
// Marca uma interrupção como pendente; é entregue na próxima chamada ao kernel.
void PortRaiseInterrupt(int cause);
// Ponto de entrega explícito (para laços que esperam sem chamar o kernel).
void PortKernelPoll();
// Tempo em que todas as threads do jogo dormiram esperando o próximo VBLANK.
double PortKernelIdleSeconds();
#endif

#endif
