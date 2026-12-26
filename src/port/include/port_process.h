// SlyCooperDefinitive — roda um programa sem janela, que some junto com o jogo (process.cpp).
#ifndef PORT_PROCESS_H
#define PORT_PROCESS_H

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>

// `folder` é a pasta de trabalho (nomes relativos evitam programas que não entendem acentos). Devolve o código de saída, ou -1
// se não abriu ou se `stop` ficou verdadeiro. `watch` é chamada 5 vezes por segundo.
int PortRunHidden(const std::filesystem::path& program, const std::wstring& arguments, const std::filesystem::path& folder,
                  const std::atomic<bool>& stop, const std::function<void()>& watch);

#endif
