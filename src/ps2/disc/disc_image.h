#pragma once
// Leitura somente-leitura da ISO do usuário, por setor de 2048 bytes.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace sly::disc {

constexpr uint32_t kSectorSize = 2048;

class DiscImage {
public:
    explicit DiscImage(const std::filesystem::path& path);
    ~DiscImage();
    DiscImage(const DiscImage&) = delete;
    DiscImage& operator=(const DiscImage&) = delete;

    uint64_t sizeBytes() const { return size_; }
    uint32_t sectorCount() const { return static_cast<uint32_t>(size_ / kSectorSize); }

    // Lança std::runtime_error em leitura fora da imagem ou incompleta.
    std::vector<uint8_t> read(uint32_t sector, uint32_t bytes) const;

private:
    std::FILE* file_ = nullptr;
    uint64_t size_ = 0;
};

}  // namespace sly::disc
