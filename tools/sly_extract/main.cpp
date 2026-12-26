// sly_extract <iso> [saida]  — lista o índice do disco; com [saida], extrai e descomprime as fases.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "ps2/disc/disc_index.h"
#include "ps2/disc/lzss.h"

using namespace sly::disc;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "uso: sly_extract <iso> [pasta_de_saida]\n");
        return 2;
    }
    try {
        DiscImage disc(argv[1]);
        Executable exe(disc);
        DiscIndex idx = DiscIndex::read(exe);
        std::printf("ISO: %u setores; %zu fases\n", disc.sectorCount(), idx.levels.size());
        for (size_t i = 0; i < idx.levels.size(); ++i) {
            const auto& l = idx.levels[i];
            std::printf("%2zu  id %04x  setor %7u  %9u bytes  flags %x\n", i, l.levelId, l.key.sector,
                        l.key.size, l.flags);
        }
        if (argc >= 3) {
            std::filesystem::path out = std::filesystem::path(argv[2]) / "levels";
            std::filesystem::create_directories(out);
            for (size_t i = 0; i < idx.levels.size(); ++i) {
                const auto& l = idx.levels[i];
                auto data = unpackLzss(disc.read(l.key.sector, l.key.size));
                char name[32];
                std::snprintf(name, sizeof name, "%02zu_%04x.lvl", i, l.levelId);
                std::ofstream(out / name, std::ios::binary)
                    .write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
            }
            std::printf("fases extraídas em %s\n", out.string().c_str());
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "erro: %s\n", e.what());
        return 1;
    }
    return 0;
}
