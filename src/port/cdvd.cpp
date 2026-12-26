// SlyCooperDefinitive — biblioteca de CD do jogo (sly1-decomp src/sdk/cdvd.c) sobre a ISO do usuário.
//
// Contrato reproduzido (comentários de cdvd.c e chamadores em src/game):
//   ReadDiscSectors -> 1 quando a leitura é aceita; SyncDiscNCommand(1) -> 0 quando nada roda;
//   GetDiscReadPosition -> bytes lidos enquanto uma leitura roda, 0 fora dela;
//   GetDiscError -> 0 sem erro; GetDiscStatus -> 0x14 (DISC_STATUS_READY de disc_access.cpp);
//   WaitDiscReady -> 2 (DISC_READY de sound_system.cpp); CheckDiscChanged -> 1, *out = 0.
// Diferença documentada: a leitura termina na hora, sem a latência de um drive real. O streaming do
// jogo (buffered_stream.cpp) trata esse caso: com a leitura concluída, a posição é 0 e o
// SyncDiscNCommand(1) é 0, e ele dá a leitura por completa.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <memory>

#include "port_cdvd.h"
#include "ps2/disc/disc_image.h"

namespace {
std::unique_ptr<sly::disc::DiscImage> g_disc;
std::atomic<uint32_t> g_sectorsRead{0};
int32_t g_lastError = 0;

constexpr int32_t kStatusReady = 0x14;
constexpr int32_t kDiscReady = 2;
constexpr int32_t kErrorReadFailed = 0x30;  // valor não nulo qualquer: o jogo só testa != 0
}  // namespace

bool PortDiscOpen(const char* isoPath)
{
    try {
        g_disc = std::make_unique<sly::disc::DiscImage>(isoPath);
        return true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[cdvd] %s\n", e.what());
        return false;
    }
}

bool PortDiscReadBytes(uint32_t lsn, uint32_t bytes, std::vector<uint8_t>& out)
{
    if (!g_disc || bytes == 0) return false;
    try {
        const uint32_t sectors = (bytes + sly::disc::kSectorSize - 1) / sly::disc::kSectorSize;
        auto data = g_disc->read(lsn, sectors * sly::disc::kSectorSize);
        out.assign(data.begin(), data.begin() + bytes);
        return true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[cdvd] leitura de %u bytes em %u falhou: %s\n", bytes, lsn, e.what());
        return false;
    }
}

extern "C" {

int InitDiscLibrary(int mode)
{
    (void)mode;
    return g_disc ? 1 : 0;
}

int ReadDiscSectors(int lsn, int sectors, void* buffer, void* mode)
{
    (void)mode;  // tentativas, velocidade e padrão de leitura do drive não se aplicam
    if (!g_disc || lsn < 0 || sectors <= 0) {
        g_lastError = kErrorReadFailed;
        return 0;
    }
    try {
        auto data = g_disc->read(uint32_t(lsn), uint32_t(sectors) * sly::disc::kSectorSize);
        std::memcpy(buffer, data.data(), data.size());
        g_lastError = 0;
        g_sectorsRead.fetch_add(uint32_t(sectors), std::memory_order_relaxed);
        static const bool trace = [] { const char* v = std::getenv("SLY_TRACE"); return v && v[0] == '2'; }();
        if (trace) std::fprintf(stderr, "[cdvd] leitura setor %d, %d setores\n", lsn, sectors);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[cdvd] leitura de %d setores em %d falhou: %s\n", sectors, lsn, e.what());
        g_lastError = kErrorReadFailed;
    }
    return 1;  // aceita; o erro aparece em GetDiscError, como no driver
}

int SyncDiscNCommand(int mode)
{
    (void)mode;
    return 0;  // nenhuma leitura em andamento
}

int GetDiscReadPosition(void) { return 0; }
int GetDiscError(void) { return g_lastError; }
int GetDiscStatus(void) { return g_disc ? kStatusReady : 0; }
int StopDiscRead(void) { return 1; }
int WaitDiscReady(int mode)
{
    (void)mode;
    return kDiscReady;
}
unsigned SendDiscSCommand22(unsigned value)
{
    (void)value;
    return 1;
}
int CheckDiscChanged(int value, int* out)
{
    (void)value;
    if (out) *out = 0;  // a ISO nunca é trocada
    return 1;
}

}  // extern "C"

unsigned PortDiscSectorsRead()
{
    return g_sectorsRead.load(std::memory_order_relaxed);
}
