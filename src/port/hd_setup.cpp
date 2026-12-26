// SlyCooperDefinitive — "Instalar tudo em HD", no launcher: as texturas em 4K (texture_make.cpp) e depois os vídeos
// (movie_upscale.cpp), feitos do disco da pessoa, sem internet. Fechar o jogo no meio interrompe, e na próxima vez continua.
#include "port_pack.h"
#include "port_movie_upscale.h"
#include "port_texture_make.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

namespace {
fs::path g_own, g_exe, g_videos, g_disc;
std::atomic<PortPackPhase> g_phase{PortPackPhase::Idle};
std::atomic<unsigned> g_permille{0};
std::atomic<bool> g_stop{false};
std::thread g_thread;

bool Set(const char* name) { const char* v = std::getenv(name); return v && *v; }
void Put(const char* name, const fs::path& value) { const auto utf8 = value.u8string(); _putenv_s(name, std::string(utf8.begin(), utf8.end()).c_str()); }
bool CanMake() { static const bool can = !PortTextureTools(g_exe).empty(); return can; }
bool HaveTextures() { return Set("SLY_TEXTURES"); }

PortPackPhase MakeTextures()
{
    g_phase = PortPackPhase::Making;
    const PortTextureResult r = PortTexturesMake(g_disc, PortTextureTools(g_exe), g_own, g_stop, [](double part) { g_permille = unsigned(part * 1000); });
    if (r == PortTextureResult::Done) {
        Put("SLY_TEXTURES", g_own);
        return PortPackPhase::Done;
    }
    return r == PortTextureResult::Stopped ? PortPackPhase::Idle : r == PortTextureResult::NoSpace ? PortPackPhase::NoSpace : PortPackPhase::Failed;
}

PortPackPhase Movies()
{
    const fs::path tools = PortMovieTools(g_exe);
    if (g_disc.empty() || tools.empty() || PortMoviesReady(g_videos) == kPortMovieCount) return PortPackPhase::Done;
    g_permille = 0;
    g_phase = PortPackPhase::Movies;
    const PortMovieResult r = PortMoviesMake(g_disc, tools, g_videos, g_stop, [](int done, int all) { g_permille = unsigned(uint64_t(done) * 1000 / all); });
    if (PortMoviesReady(g_videos)) Put("SLY_VIDEOS", g_videos);  // os que já estão prontos valem desde agora
    return r == PortMovieResult::Done ? PortPackPhase::Done : r == PortMovieResult::Stopped ? PortPackPhase::Idle
           : r == PortMovieResult::NoSpace ? PortPackPhase::NoSpace : PortPackPhase::MoviesFailed;
}

PortPackPhase Work()
{
    const PortPackPhase textures = HaveTextures() || !CanMake() ? PortPackPhase::Done : MakeTextures();
    if (g_stop || textures == PortPackPhase::NoSpace) return textures;
    const PortPackPhase movies = Movies();  // mesmo se as texturas falharam
    return textures == PortPackPhase::Done || movies != PortPackPhase::Done ? movies : textures;
}
}  // namespace

void PortPackInit(const std::string& exeDir)
{
    g_exe = fs::u8path(exeDir);
    const char* videos = std::getenv("SLY_VIDEOS");
    g_videos = videos && *videos ? fs::u8path(videos) : g_exe / L"videos" / L"SCUS-97198";
    g_own = g_exe / L"textures" / kPortOwnFolder;
}

bool PortPackBusy()
{
    const PortPackPhase p = g_phase;
    return p == PortPackPhase::Making || p == PortPackPhase::Movies;
}

bool PortPackStarted()
{
    std::error_code ec;
    static const bool made = CanMake() && fs::exists(g_own, ec);
    return made;
}

PortPackNeed PortPackNeeds()
{
    if (!HaveTextures() && CanMake()) return PortPackNeed::Textures;
    static uint64_t checked = 0;  // olhar a pasta a cada quadro do launcher seria à toa
    static bool movies = false;
    if (const uint64_t now = GetTickCount64(); !checked || now - checked > 1000) {
        checked = now;
        movies = !PortMovieTools(g_exe).empty() && PortMoviesReady(g_videos) < kPortMovieCount;
    }
    return movies ? PortPackNeed::Movies : PortPackNeed::Nothing;
}

void PortPackStart(const std::string& disc)
{
    if (PortPackBusy()) return;
    g_disc = fs::u8path(disc);
    if (g_thread.joinable()) g_thread.join();
    g_stop = false;
    g_permille = 0;
    g_phase = HaveTextures() || !CanMake() ? PortPackPhase::Movies : PortPackPhase::Making;
    g_thread = std::thread([] { g_phase = Work(); });
}

void PortPackStop()
{
    g_stop = true;
    if (g_thread.joinable()) g_thread.join();
}

PortPackStatus PortPackGet() { return {g_phase, g_permille / 1000.0}; }
