// SlyCooperDefinitive — "Conferir os arquivos", no launcher (file_check.cpp): o disco contra a cópia certa, e as texturas e os vídeos
// feitos no PC, um por um. Só lê.
#ifndef PORT_FILE_CHECK_H
#define PORT_FILE_CHECK_H

#include <string>

enum class PortCheckState { Pending, Good, Different, Unreadable, Missing };
struct PortFileCheck {
    bool running = false, finished = false;
    double fraction = 0;
    PortCheckState disc = PortCheckState::Pending, textures = PortCheckState::Pending, movies = PortCheckState::Pending;
    int textureCount = 0, textureBad = 0, movieCount = 0;
};
void PortFileCheckStart(const std::string& disc);  // UTF-8
void PortFileCheckStop();
PortFileCheck PortFileCheckGet();

#endif
