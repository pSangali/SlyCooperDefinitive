// SlyCooperDefinitive — faz os vídeos em HD a partir do disco de quem joga (movie_upscale.cpp), pelo launcher.
#ifndef PORT_MOVIE_UPSCALE_H
#define PORT_MOVIE_UPSCALE_H

#include <atomic>
#include <filesystem>
#include <functional>

constexpr int kPortMovieCount = 13;
std::filesystem::path PortMovieTools(const std::filesystem::path& exeDir);  // onde está o ampliador; vazio se não veio
int PortMoviesReady(const std::filesystem::path& folder);                   // quantos dos 13 já estão feitos
enum class PortMovieResult { Done, Stopped, NoSpace, Failed };
// Faz os que faltam, um por vez. progress(quadros prontos, quadros de todos).
PortMovieResult PortMoviesMake(const std::filesystem::path& iso, const std::filesystem::path& tools, const std::filesystem::path& folder,
                               const std::atomic<bool>& stop, const std::function<void(int, int)>& progress);

#endif
