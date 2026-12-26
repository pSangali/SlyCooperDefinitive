// SlyCooperDefinitive — conferência do disco, das texturas e dos vídeos (port_file_check.h).
#include "port_file_check.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "port_movie_upscale.h"
#include "port_texture_make.h"

namespace fs = std::filesystem;

namespace {
constexpr char kDiscSha256[] = "b7d46b478efd1455f2142c00a0c81c3cf900bf46a72d0808e6d8bc477d25f49a";  // docs/REVERSE_ENGINEERING.md
std::mutex& g_lock = *new std::mutex;
PortFileCheck g_state;
std::atomic<bool> g_stop{false};
std::thread& g_thread = *new std::thread;

template <class F> void Set(F change) { std::lock_guard<std::mutex> l(g_lock); change(g_state); }

PortCheckState Disc(const fs::path& path)
{
    std::error_code ec;
    const uint64_t total = fs::file_size(path, ec);
    FILE* f = ec ? nullptr : _wfopen(path.c_str(), L"rb");
    if (!f) return PortCheckState::Unreadable;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 && BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::vector<uint8_t> part(4 << 20);
    uint64_t done = 0;
    while (ok && !g_stop) {
        const size_t n = std::fread(part.data(), 1, part.size(), f);
        if (!n) break;
        ok = BCryptHashData(hash, part.data(), ULONG(n), 0) == 0;
        done += n;
        Set([&](PortFileCheck& s) { s.fraction = 0.8 * double(done) / double(total); });
    }
    ok = ok && done == total && !std::ferror(f);
    uint8_t sum[32] = {};
    ok = ok && BCryptFinishHash(hash, sum, sizeof sum, 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    std::fclose(f);
    if (!ok) return PortCheckState::Unreadable;
    char text[65];
    for (int i = 0; i < 32; i++) std::snprintf(text + i * 2, 3, "%02x", sum[i]);
    return std::strcmp(text, kDiscSha256) ? PortCheckState::Different : PortCheckState::Good;
}

bool WholePng(const fs::path& path)  // o começo e o fim certos: um arquivo cortado não tem o fim
{
    static const uint8_t head[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10}, tail[8] = {'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
    uint8_t a[8] = {}, b[8] = {};
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    const bool ok = std::fread(a, 1, 8, f) == 8 && std::fseek(f, -8, SEEK_END) == 0 && std::fread(b, 1, 8, f) == 8;
    std::fclose(f);
    return ok && !std::memcmp(a, head, 8) && !std::memcmp(b, tail, 8);
}

PortCheckState Textures(const char* dir)
{
    if (!dir || !*dir) return PortCheckState::Missing;
    const fs::path folder = fs::u8path(dir);
    std::set<std::string> wanted;  // as imagens de que o índice depende
    if (FILE* f = _wfopen((folder / kPortOwnIndex).c_str(), L"r")) {
        unsigned long long data, clut, base;
        unsigned bits;
        char name[64];
        while (std::fscanf(f, "%llx %llx %x %llx", &data, &clut, &bits, &base) == 4) {
            std::snprintf(name, sizeof name, "%llx-%llx-%x", data, base, bits);
            wanted.insert(name);
        }
        std::fclose(f);
    }
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == L".png") files.push_back(it->path());
    if (files.empty()) return PortCheckState::Missing;
    int bad = 0;
    for (size_t i = 0; i < files.size() && !g_stop; i++) {
        unsigned long long data = 0, clut = 0;
        unsigned bits = 0;
        char name[64];
        if (!WholePng(files[i])) bad++;
        else if (std::sscanf(files[i].stem().string().c_str(), "%llx-%llx-%8x", &data, &clut, &bits) == 3) {
            std::snprintf(name, sizeof name, "%llx-%llx-%x", data, clut, bits);
            wanted.erase(name);
        }
        if (i % 64 == 0) Set([&](PortFileCheck& s) { s.fraction = 0.8 + 0.2 * double(i) / double(files.size()); });
    }
    Set([&](PortFileCheck& s) { s.textureCount = int(files.size()); s.textureBad = std::max(bad, int(wanted.size())); });
    return bad || !wanted.empty() ? PortCheckState::Different : PortCheckState::Good;
}

void Work(std::string disc)
{
    const PortCheckState d = disc.empty() ? PortCheckState::Missing : Disc(fs::u8path(disc));
    if (!g_stop) Set([&](PortFileCheck& s) { s.disc = d; });
    const PortCheckState t = g_stop ? PortCheckState::Pending : Textures(std::getenv("SLY_TEXTURES"));
    const char* folder = std::getenv("SLY_VIDEOS");
    const int movies = folder && *folder && !g_stop ? PortMoviesReady(fs::u8path(folder)) : 0;
    Set([&](PortFileCheck& s) {
        s.running = false;
        if (g_stop) return;
        s.textures = t;
        s.movieCount = movies;
        s.movies = !movies ? PortCheckState::Missing : movies < kPortMovieCount ? PortCheckState::Different : PortCheckState::Good;
        s.finished = true;
        s.fraction = 1;
    });
}
}  // namespace

void PortFileCheckStart(const std::string& disc)
{
    PortFileCheckStop();
    g_stop = false;
    Set([](PortFileCheck& s) { s = {}; s.running = true; });
    g_thread = std::thread(Work, disc);
}

void PortFileCheckStop()
{
    g_stop = true;
    if (g_thread.joinable()) g_thread.join();
}

PortFileCheck PortFileCheckGet()
{
    std::lock_guard<std::mutex> l(g_lock);
    return g_state;
}
