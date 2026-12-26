// SlyCooperDefinitive — avisos por cima do jogo e as fotos (overlay.cpp). Não passam pelo GS: entram no quadro pronto, em alta, e
// ficam de fora das fotos.
#ifndef PORT_OVERLAY_H
#define PORT_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif
void PortPhotoTake(void);          // guarda o próximo quadro em fotos/, sem os avisos
// Para o Modo Foto (photo_mode.cpp, do lado do jogo, sem a biblioteca do C++).
void PortPhotoModeKey(void);       // a tecla F10, da thread da janela
int PortPhotoModeAsked(void);      // 1 uma vez por aperto
void PortPhotoModeShow(int active, int item, const int look[3], int help);  // o ajuste escolhido e os três valores, de -10 a 10
void PortPhotoAngles(const float forward[3], float* yaw, float* pitch);
void PortPhotoAxes(float yaw, float pitch, float forward[3], float left[3], float up[3]);
#ifdef __cplusplus
}
#endif

#if defined(__cplusplus) && !defined(PORT_GAME_SIDE)  // o código do jogo compila sem a biblioteca do C++
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// Desenhada para uma tela de 1080 linhas; quem mostra estica conforme o quadro.
struct PortOverlayImage { int w = 0, h = 0; std::vector<uint32_t> rgba; };
constexpr int kPortOverlayHeight = 1080, kPortOverlayMaxPixels = 1024 * 512;
struct PortOverlayLayer { std::shared_ptr<const PortOverlayImage> image; float x, y, alpha; };  // canto de cima, em pontos dessa tela

// As medalhas (launcher/conquistas.png, de tools/port/make_award_icons.py): uma por conquista, na ordem de kPortAchievements.
// Estas também servem fora da lista.
enum PortIcon { PORT_ICON_KEY = 0, PORT_ICON_VAULT = 2, PORT_ICON_CLOCK = 4, PORT_ICON_TROPHY = 6, PORT_ICON_BOTTLE = 7, PORT_ICON_HEART = 15, PORT_ICON_COIN = 17, PORT_ICON_CAMERA = 20 };
constexpr int kPortIconSide = 192, kPortToastIcon = 96;
std::vector<uint8_t> PortIconAtlas(int* w, int* h);  // RGBA

void PortToast(int icon, const std::wstring& title, const std::wstring& text);  // canto de cima à direita; em fila
void PortOverlayHelp(const std::vector<std::wstring>& lines);                  // embaixo, no meio; vazio: some
int PortOverlayLayers(float aspect, PortOverlayLayer out[2]);                  // o que mostrar agora

void PortPhotoFolder(const std::filesystem::path& folder);
std::filesystem::path PortPhotoFolder();
bool PortPhotoWanted();                                                         // um pedido por foto
void PortPhotoSave(std::vector<uint32_t> rgba, uint32_t w, uint32_t h, float aspect);  // grava noutra thread
#endif

#endif
