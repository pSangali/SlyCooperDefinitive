#include "ps2/disc/disc_index.h"

#include <cstring>
#include <stdexcept>

namespace sly::disc {

namespace {
uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

constexpr uint32_t kSoundBankKeys = 0x00244F40;
constexpr uint32_t kLevelInfos = 0x00247AF0;
constexpr uint32_t kStreamVoiceKeys = 0x002482D8;
constexpr uint32_t kMemoryCardIconKey = 0x00248470;
constexpr uint32_t kLogoMovieKey = 0x00248490;
constexpr uint32_t kLevelEntries = 0x00248748;
}  // namespace

Executable::Executable(const DiscImage& disc) : data_(disc.read(kSector, kSize)) {
    if (std::memcmp(data_.data(), "\x7f" "ELF", 4) != 0)
        throw std::runtime_error("SCUS_971.98 não encontrado no setor esperado (versão errada?)");
    const uint32_t phoff = le32(&data_[28]);
    if (le32(&data_[phoff]) != 1) throw std::runtime_error("ELF sem PT_LOAD inicial");
    fileOff_ = le32(&data_[phoff + 4]);
    va_ = le32(&data_[phoff + 8]);
    fileSz_ = le32(&data_[phoff + 16]);
}

size_t Executable::offsetOf(uint32_t va, uint32_t n) const {
    if (va < va_ || va + n > va_ + fileSz_) throw std::runtime_error("VA fora da imagem do ELF");
    return size_t(va - va_) + fileOff_;
}

uint32_t Executable::u32(uint32_t va) const { return le32(&data_[offsetOf(va, 4)]); }

std::string Executable::cstr(uint32_t va) const {
    size_t o = offsetOf(va, 1);
    std::string s;
    while (o < data_.size() && data_[o]) s.push_back(char(data_[o++]));
    return s;
}

KeyRecord Executable::key(uint32_t va) const {
    uint32_t w[8];
    for (int i = 0; i < 8; ++i) w[i] = u32(va + 4 * i);
    return {w[0] ^ w[5], w[1] ^ w[7], w[2] ^ w[6]};
}

DiscIndex DiscIndex::read(const Executable& exe) {
    DiscIndex idx;
    for (uint32_t i = 0; i < 46; ++i) {
        const uint32_t base = kLevelInfos + i * 0x2C;
        idx.levels.push_back({exe.key(base), exe.u32(base + 0x20), exe.cstr(exe.u32(base + 0x24)),
                              exe.u32(base + 0x28)});
    }
    for (uint32_t i = 0; i < 7; ++i) idx.soundBanks.push_back(exe.key(kSoundBankKeys + i * 0x20));
    for (uint32_t i = 0; i < 7; ++i) idx.streamVoices.push_back(exe.key(kStreamVoiceKeys + i * 0x20));
    for (uint32_t i = 0; i < 33; ++i) idx.levelMusic.push_back(exe.key(kLevelEntries + i * 0x2C + 8));
    idx.logoMovie = exe.key(kLogoMovieKey);
    idx.memcardIcon = exe.key(kMemoryCardIconKey);
    return idx;
}

}  // namespace sly::disc
