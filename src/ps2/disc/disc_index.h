#pragma once
// O índice de dados do Sly 1 (NTSC-U): registros XOR de 32 bytes no SCUS_971.98.
// Formato: sly1-decomp docs/DISC.md. Endereços: matching/config/names/data.tsv.
#include <cstdint>
#include <string>
#include <vector>

#include "ps2/disc/disc_image.h"

namespace sly::disc {

struct KeyRecord {
    uint32_t sector = 0;  // w0 ^ w5
    uint32_t size = 0;    // w1 ^ w7 (0 = sem entrada)
    uint32_t id = 0;      // w2 ^ w6
};

struct LevelRecord {
    KeyRecord key;
    uint32_t levelId = 0;  // (episódio << 8) | número
    std::string name;      // nome interno do executável
    uint32_t flags = 0;    // LevelFlag: chave, cofre, sprint
};

class Executable {
public:
    static constexpr uint32_t kSector = 276;
    static constexpr uint32_t kSize = 1712328;

    explicit Executable(const DiscImage& disc);
    const std::vector<uint8_t>& bytes() const { return data_; }

    uint32_t u32(uint32_t va) const;
    std::string cstr(uint32_t va) const;
    KeyRecord key(uint32_t va) const;

private:
    size_t offsetOf(uint32_t va, uint32_t n) const;
    std::vector<uint8_t> data_;
    uint32_t fileOff_ = 0, va_ = 0, fileSz_ = 0;
};

struct DiscIndex {
    std::vector<LevelRecord> levels;      // g_levelInfos (46)
    std::vector<KeyRecord> soundBanks;    // g_soundBankKeys (7)
    std::vector<KeyRecord> streamVoices;  // g_streamVoiceKeys (7)
    std::vector<KeyRecord> levelMusic;    // g_levelEntries, chave em +0x08 (33)
    KeyRecord logoMovie;                  // g_logoMovieKey
    KeyRecord memcardIcon;                // g_memoryCardIconKey

    static DiscIndex read(const Executable& exe);
};

}  // namespace sly::disc
