// SlyCooperDefinitive — memória que, no PS2, vem do mapa da RAM: heap, imagem do executável e $gp.
//
// g_portHeap: o heap ia do fim do executável ao topo dos 32 MB do EE (heap.cpp); aqui é uma arena
//   de 32 MB do processo (tools/port/patches.py troca g_heapBaseRoundUp e HEAP_TOP).
// g_portCodeImage: as verificações de CRC-32 do jogo (render_frame, world_update, placed_object,
//   movie_player) leem o executável carregado em 0x100000. PortLoadCodeImage carrega o ELF da ISO
//   do usuário como o PS2 carrega: cada PT_LOAD no seu endereço, o resto zerado. Os bytes vêm só da
//   ISO, nunca do repositório.
// g_globalPointer: o $gp do MIPS, passado ao criar threads (memory_card.cpp); o kernel do PC não o
//   usa, mas o símbolo precisa existir.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "port_memory_image.h"
#include "ps2/disc/disc_image.h"
#include "ps2/disc/disc_index.h"

extern "C" {
alignas(64) unsigned char g_portHeap[0x2000000];
alignas(64) unsigned char g_portCodeImage[kPortCodeImageBytes];
}
unsigned char g_globalPointer[16];

namespace {
uint32_t Le32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint16_t Le16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
}  // namespace

bool PortLoadCodeImage(const char* isoPath)
{
    try {
        const sly::disc::DiscImage disc(isoPath);
        const sly::disc::Executable exe(disc);
        const auto& elf = exe.bytes();
        if (elf.size() < 0x34 || std::memcmp(elf.data(), "\x7f" "ELF", 4) != 0) throw std::runtime_error("ELF inválido");
        const uint32_t phoff = Le32(&elf[0x1C]);
        const uint16_t phentsize = Le16(&elf[0x2A]);
        const uint16_t phnum = Le16(&elf[0x2C]);
        std::memset(g_portCodeImage, 0, sizeof g_portCodeImage);
        int loaded = 0;
        for (uint16_t i = 0; i < phnum; i++) {
            const uint8_t* ph = &elf[phoff + size_t(i) * phentsize];
            if (Le32(ph) != 1) continue;  // PT_LOAD
            const uint32_t offset = Le32(ph + 4), vaddr = Le32(ph + 8), filesz = Le32(ph + 0x10);
            if (vaddr < kPortCodeImageBase || offset + uint64_t(filesz) > elf.size())
                throw std::runtime_error("segmento fora do esperado");
            const uint64_t end = uint64_t(vaddr - kPortCodeImageBase) + filesz;
            if (end > sizeof g_portCodeImage) throw std::runtime_error("segmento maior que a imagem");
            std::memcpy(g_portCodeImage + (vaddr - kPortCodeImageBase), &elf[offset], filesz);
            loaded++;
        }
        if (loaded == 0) throw std::runtime_error("nenhum PT_LOAD");
        return true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[imagem] executável da ISO: %s\n", e.what());
        return false;
    }
}
