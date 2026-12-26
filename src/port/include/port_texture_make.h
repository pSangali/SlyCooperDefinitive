// SlyCooperDefinitive — faz as texturas em 4K a partir do disco de quem joga (texture_make.cpp), pelo launcher.
#ifndef PORT_TEXTURE_MAKE_H
#define PORT_TEXTURE_MAKE_H

#include <atomic>
#include <filesystem>
#include <functional>

inline constexpr wchar_t kPortOwnFolder[] = L"SCUS-97198-4K";  // dentro de textures
inline constexpr wchar_t kPortOwnIndex[] = L"indice.txt";  // de que imagem sai cada textura do jogo; só existe com o conjunto completo

std::filesystem::path PortTextureTools(const std::filesystem::path& exeDir);  // onde está o ampliador; vazio se não veio
enum class PortTextureResult { Done, Stopped, NoSpace, Failed };
// Continua de onde parou. `progress`: de 0 a 1.
PortTextureResult PortTexturesMake(const std::filesystem::path& iso, const std::filesystem::path& tools, const std::filesystem::path& folder,
                                   const std::atomic<bool>& stop, const std::function<void(double)>& progress);

#endif
