// SlyCooperDefinitive — memory card em arquivos do PC (src/port/memcard.cpp).
#ifndef PORT_MEMCARD_H
#define PORT_MEMCARD_H

#include <cstdint>
#include <filesystem>
#include <vector>

// A pasta (UTF-8) que faz o papel do cartão na porta 0, slot 0. É criada se não existir.
void PortCardSetRoot(const char* hostDirectory);
std::filesystem::path PortCardRoot();
std::filesystem::path PortCardBackups(const std::filesystem::path& file);  // a pasta com as versões anteriores de um arquivo
// Troca o conteúdo de um arquivo com o jogo fechado (launcher): antes guarda o atual com as outras cópias. false: nada mudou.
bool PortCardReplaceFile(const std::filesystem::path& file, const std::vector<uint8_t>& data);

#endif
