// SlyCooperDefinitive — CD do jogo sobre a ISO do usuário (src/port/cdvd.cpp).
#ifndef PORT_CDVD_H
#define PORT_CDVD_H

// Abre a ISO (somente leitura). Chamar antes de entrar no jogo.
bool PortDiscOpen(const char* isoPath);

// Lê bytes a partir de um setor, sem passar pelo estado de erro da biblioteca do jogo (áudio).
#include <cstdint>
#include <vector>
bool PortDiscReadBytes(uint32_t lsn, uint32_t bytes, std::vector<uint8_t>& out);

// Setores lidos com sucesso desde o início (diagnóstico).
unsigned PortDiscSectorsRead();

#endif
