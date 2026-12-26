// SlyCooperDefinitive — "Instalar tudo em HD", no launcher: faz do disco as texturas em 4K e os vídeos (hd_setup.cpp).
#ifndef PORT_PACK_H
#define PORT_PACK_H

#include <string>

enum class PortPackPhase { Idle, Making, Movies, Done, NoSpace, Failed, MoviesFailed };
struct PortPackStatus { PortPackPhase phase; double fraction; };

void PortPackInit(const std::string& exeDir);  // UTF-8
enum class PortPackNeed { Nothing, Textures /* e talvez os vídeos */, Movies };
PortPackNeed PortPackNeeds();
bool PortPackStarted();  // ficou uma parte de antes
void PortPackStart(const std::string& disc);   // continua de onde parou
void PortPackStop();                           // guarda o que já veio
bool PortPackBusy();
PortPackStatus PortPackGet();

#endif
