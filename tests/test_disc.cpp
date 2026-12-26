// Teste do leitor de disco: índice e LZSS de todas as 46 fases.
// SLY_ISO = caminho da ISO (obrigatório); SLY_REF = pasta da extração Python
// (tools/disc/sly_disc.py), para comparar byte a byte.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "ps2/disc/disc_index.h"
#include "ps2/disc/lzss.h"

using namespace sly::disc;

static int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::fprintf(stderr, "FALHA %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++failures;                                                  \
        }                                                                \
    } while (0)

int main() {
    // Sem ISO o teste não pode rodar: 77 é o código "skip" (SKIP_RETURN_CODE pode marcar isso).
    const char* iso = std::getenv("SLY_ISO");
    if (!iso) {
        std::fprintf(stderr, "SLY_ISO não definido: teste não executado\n");
        return 77;
    }
    DiscImage disc(iso);
    CHECK(disc.sectorCount() == 1368320);
    Executable exe(disc);
    DiscIndex idx = DiscIndex::read(exe);
    CHECK(idx.levels.size() == 46);
    CHECK(idx.soundBanks.size() == 7);
    CHECK(idx.levelMusic.size() == 33);
    CHECK(idx.logoMovie.sector == 0xF6A14 && idx.logoMovie.size == 0xAB4004);  // DISC.md

    const char* ref = std::getenv("SLY_REF");
    int compared = 0;
    for (size_t i = 0; i < idx.levels.size(); ++i) {
        const auto& l = idx.levels[i];
        CHECK(l.key.size > 0 && l.key.sector >= 12345 && l.key.sector < disc.sectorCount());
        auto data = unpackLzss(disc.read(l.key.sector, l.key.size));
        CHECK(data.size() > 16);
        CHECK(data[8] == 0);  // flag de debug é 0 em todas as fases retail
        if (ref) {
            char name[32];
            std::snprintf(name, sizeof name, "levels/%02zu_%04x.lvl", i, l.levelId);
            std::ifstream f(std::filesystem::path(ref) / name, std::ios::binary);
            std::vector<uint8_t> want{std::istreambuf_iterator<char>(f), {}};
            CHECK(want == data);
            ++compared;
        }
    }
    std::printf("fases verificadas: 46; comparadas com a referência Python: %d; falhas: %d\n",
                compared, failures);
    return failures ? 1 : 0;
}
