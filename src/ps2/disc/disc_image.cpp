#include "ps2/disc/disc_image.h"

#include <stdexcept>
#include <string>

namespace sly::disc {

DiscImage::DiscImage(const std::filesystem::path& path) {
#ifdef _WIN32
    file_ = _wfopen(path.wstring().c_str(), L"rb");  // somente leitura
#else
    file_ = std::fopen(path.string().c_str(), "rb");
#endif
    if (!file_) throw std::runtime_error("não foi possível abrir a ISO: " + path.string());
    size_ = std::filesystem::file_size(path);
}

DiscImage::~DiscImage() {
    if (file_) std::fclose(file_);
}

std::vector<uint8_t> DiscImage::read(uint32_t sector, uint32_t bytes) const {
    const uint64_t offset = uint64_t(sector) * kSectorSize;
    if (offset + bytes > size_)
        throw std::runtime_error("leitura fora da ISO no setor " + std::to_string(sector));
    std::vector<uint8_t> out(bytes);
#ifdef _WIN32
    if (_fseeki64(file_, int64_t(offset), SEEK_SET) != 0)
#else
    if (fseeko(file_, off_t(offset), SEEK_SET) != 0)
#endif
        throw std::runtime_error("seek falhou");
    if (std::fread(out.data(), 1, bytes, file_) != bytes)
        throw std::runtime_error("leitura incompleta no setor " + std::to_string(sector));
    return out;
}

}  // namespace sly::disc
